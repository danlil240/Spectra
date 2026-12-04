#include <algorithm>
#include <cmath>
#include <limits>
#include <spectra/event_bus.hpp>
#include <spectra/series.hpp>

#include "data_origin.hpp"
#include "pending_series_data.hpp"

namespace spectra
{

std::uint64_t SeriesDirtyFlag::next_generation()
{
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

// --- Series (base) ---

std::uint64_t Series::next_instance_id()
{
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

void PendingSeriesDataDeleter::operator()(PendingSeriesData* ptr) const
{
    delete ptr;
}

Series::~Series() = default;

// Default double-precision streaming hooks: store relative to the current
// offsets through the float forms.
void Series::append_f64(double x, double y)
{
    append(static_cast<float>(x - x_offset_), static_cast<float>(y - y_offset_));
}

size_t Series::erase_before_f64(double x_threshold)
{
    return erase_before(static_cast<float>(x_threshold - x_offset_));
}

size_t Series::erase_after_f64(double x_threshold)
{
    return erase_after(static_cast<float>(x_threshold - x_offset_));
}

namespace
{
// Float storage for an absolute (double) streamed point.  The first point
// into an empty axis without an origin picks one (detail::choose_stream_origin).
struct StoredPoint
{
    float x;
    float y;
};

StoredPoint to_stored_point(double  x,
                            double  y,
                            bool    x_empty,
                            bool    y_empty,
                            double& x_offset,
                            double& y_offset)
{
    if (x_empty && x_offset == 0.0)
        x_offset = detail::choose_stream_origin(x);
    if (y_empty && y_offset == 0.0)
        y_offset = detail::choose_stream_origin(y);
    return {static_cast<float>(x - x_offset), static_cast<float>(y - y_offset)};
}
}   // namespace

Series::Series(const Series& other)
    : label_(other.label_), color_(other.color_), auto_color_index_(other.auto_color_index_),
      color_letter_(other.color_letter_), style_(other.style_), visible_(other.visible_),
      x_offset_(other.x_offset_), y_offset_(other.y_offset_),
      excluded_from_autoscale_(other.excluded_from_autoscale_),
      show_in_legend_(other.show_in_legend_), is_reference_line_(other.is_reference_line_),
      data_binding_(other.data_binding_), dirty_(other.dirty_.load(std::memory_order_relaxed)),
      event_system_(other.event_system_), owning_axes_(other.owning_axes_), pending_(nullptr)
{
}

Series& Series::operator=(const Series& other)
{
    if (this != &other)
    {
        label_                   = other.label_;
        color_                   = other.color_;
        auto_color_index_        = other.auto_color_index_;
        color_letter_            = other.color_letter_;
        style_                   = other.style_;
        visible_                 = other.visible_;
        x_offset_                = other.x_offset_;
        y_offset_                = other.y_offset_;
        excluded_from_autoscale_ = other.excluded_from_autoscale_;
        show_in_legend_          = other.show_in_legend_;
        is_reference_line_       = other.is_reference_line_;
        data_binding_            = other.data_binding_;
        // The content changes even when the source is clean (already uploaded).
        dirty_        = true;
        event_system_ = other.event_system_;
        owning_axes_  = other.owning_axes_;
        // Thread-safe state is NOT copied — must be re-enabled explicitly.
    }
    return *this;
}

void Series::mark_dirty()
{
    dirty_ = true;
    if (event_system_)
        event_system_->series_data_changed().emit({owning_axes_, this});
}

void Series::set_thread_safe(bool enabled)
{
    thread_safe_ = enabled;
    if (enabled && !pending_)
        pending_.reset(new PendingSeriesData());
}

bool Series::commit_pending()
{
    return false;
}

void Series::set_wake_fn(std::function<void()> fn)
{
    if (pending_)
        pending_->set_wake_fn(std::move(fn));
}

void Series::set_auto_color_index(int index)
{
    if (index < 0)
    {
        auto_color_index_ = -1;
        return;
    }
    auto_color_index_ = index;
    color_letter_     = '\0';
    color_ = palette::default_cycle[static_cast<size_t>(index) % palette::default_cycle_size];
    dirty_ = true;
}

bool Series::resolve_auto_color(const Color& c)
{
    if (auto_color_index_ < 0)
        return false;
    if (color_.r == c.r && color_.g == c.g && color_.b == c.b && color_.a == c.a)
        return false;
    color_ = c;
    // Theme-resolved, not an edit: re-upload but keep change_generation().
    dirty_.raise_same_generation();
    return true;
}

void Series::set_color_letter(char letter)
{
    if (!format_colors::is_letter(letter))
    {
        color_letter_ = '\0';
        return;
    }
    color_            = format_colors::shade(letter);
    color_letter_     = letter;
    auto_color_index_ = -1;
    dirty_            = true;
}

bool Series::resolve_letter_color(const Color& c)
{
    if (color_letter_ == '\0')
        return false;
    if (color_.r == c.r && color_.g == c.g && color_.b == c.b && color_.a == c.a)
        return false;
    color_ = c;
    // Theme-resolved, not an edit: re-upload but keep change_generation().
    dirty_.raise_same_generation();
    return true;
}

namespace
{
// A PlotStyle keeps its format letter only while its colour is still one of
// that letter's shades; a colour edited afterwards counts as explicit.
char letter_of(const PlotStyle& ps)
{
    if (!ps.color.has_value() || !format_colors::is_letter(ps.color_letter))
        return '\0';
    auto same = [&](const Color& c)
    { return ps.color->r == c.r && ps.color->g == c.g && ps.color->b == c.b; };
    if (same(format_colors::shade(ps.color_letter, false))
        || same(format_colors::shade(ps.color_letter, true)))
        return ps.color_letter;
    return '\0';
}
}   // namespace

Series& Series::plot_style(const PlotStyle& ps)
{
    style_ = ps;
    if (ps.color.has_value())
    {
        color_            = *ps.color;
        auto_color_index_ = -1;
        color_letter_     = letter_of(ps);
    }
    dirty_ = true;
    return *this;
}

Series& Series::apply_format_string(std::string_view fmt)
{
    PlotStyle ps        = parse_format_string(fmt);
    style_.line_style   = ps.line_style;
    style_.marker_style = ps.marker_style;
    if (ps.color.has_value())
    {
        color_            = *ps.color;
        auto_color_index_ = -1;
        color_letter_     = letter_of(ps);
    }
    dirty_ = true;
    return *this;
}

// --- LineSeries ---

LineSeries::LineSeries(std::span<const float> x, std::span<const float> y)
    : x_(x.begin(), x.end()), y_(y.begin(), y.end())
{
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
}

LineSeries& LineSeries::set_x(std::span<const float> x)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(x);
        return *this;
    }
    x_.assign(x.begin(), x.end());
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
    return *this;
}

LineSeries& LineSeries::set_y(std::span<const float> y)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(y);
        return *this;
    }
    y_.assign(y.begin(), y.end());
    dirty_ = true;
    return *this;
}

void LineSeries::set_x_f64(std::span<const double> x)
{
    const double origin = detail::choose_data_origin(x);
    auto         xf     = detail::to_float_offsets(x, origin);
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(std::move(xf), origin);
        return;
    }
    x_        = std::move(xf);
    x_offset_ = origin;
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
}

void LineSeries::set_y_f64(std::span<const double> y)
{
    const double origin = detail::choose_data_origin(y);
    auto         yf     = detail::to_float_offsets(y, origin);
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(std::move(yf), origin);
        return;
    }
    y_        = std::move(yf);
    y_offset_ = origin;
    dirty_    = true;
}

void LineSeries::append_f64(double x, double y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append_f64(x, y);
        return;
    }
    const StoredPoint p = to_stored_point(x, y, x_.empty(), y_.empty(), x_offset_, y_offset_);
    append(p.x, p.y);
}

size_t LineSeries::erase_before_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold, /*absolute=*/true);
        return 0;   // Actual count available after commit.
    }
    return erase_before(static_cast<float>(x_threshold - x_offset_));
}

size_t LineSeries::erase_after_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold, /*absolute=*/true);
        return 0;
    }
    return erase_after(static_cast<float>(x_threshold - x_offset_));
}

void LineSeries::append(float x, float y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append(x, y);
        return;
    }
    if (std::isnan(x) || (!x_.empty() && x < x_.back()))
        x_sorted_ = false;
    x_.push_back(x);
    y_.push_back(y);
    dirty_ = true;
}

size_t LineSeries::erase_before(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold);
        return 0;   // Actual count available after commit.
    }
    const size_t count = point_count();
    if (count == 0)
        return 0;

    // Binary search for the first element >= x_threshold (x_ is sorted ascending).
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        if (x_[mid] < x_threshold)
            lo = mid + 1;
        else
            hi = mid;
    }

    if (lo == 0)
        return 0;

    x_.erase(x_.begin(), x_.begin() + static_cast<ptrdiff_t>(lo));
    y_.erase(y_.begin(), y_.begin() + static_cast<ptrdiff_t>(lo));
    dirty_ = true;
    return lo;
}

size_t LineSeries::erase_after(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold);
        return 0;
    }
    const size_t count = point_count();
    if (count == 0)
        return 0;

    auto         it     = std::upper_bound(x_.begin(), x_.begin() + count, x_threshold);
    const size_t keep   = static_cast<size_t>(it - x_.begin());
    const size_t remove = count - keep;
    if (remove == 0)
        return 0;

    x_.erase(it, it + static_cast<ptrdiff_t>(remove));
    y_.erase(y_.begin() + static_cast<ptrdiff_t>(keep),
             y_.begin() + static_cast<ptrdiff_t>(keep + remove));
    dirty_ = true;
    return remove;
}

size_t LineSeries::trim_to_max_points(size_t max_points)
{
    if (thread_safe_ && pending_)
    {
        pending_->trim_to_max_points(max_points);
        return 0;
    }
    const size_t count = point_count();
    if (count <= max_points)
        return 0;

    const size_t remove = count - max_points;
    x_.erase(x_.begin(), x_.begin() + static_cast<ptrdiff_t>(remove));
    y_.erase(y_.begin(), y_.begin() + static_cast<ptrdiff_t>(remove));
    dirty_ = true;
    return remove;
}

LineSeries& LineSeries::format(std::string_view fmt)
{
    Series::apply_format_string(fmt);
    return *this;
}

bool LineSeries::commit_pending()
{
    if (!pending_ || !pending_->has_pending())
        return false;
    if (pending_->commit(x_, y_, &x_sorted_, &x_offset_, &y_offset_))
    {
        mark_dirty();
        return true;
    }
    return false;
}

// --- ScatterSeries ---

ScatterSeries::ScatterSeries(std::span<const float> x, std::span<const float> y)
    : x_(x.begin(), x.end()), y_(y.begin(), y.end())
{
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
}

ScatterSeries& ScatterSeries::set_x(std::span<const float> x)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(x);
        return *this;
    }
    x_.assign(x.begin(), x.end());
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
    return *this;
}

ScatterSeries& ScatterSeries::set_y(std::span<const float> y)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(y);
        return *this;
    }
    y_.assign(y.begin(), y.end());
    dirty_ = true;
    return *this;
}

void ScatterSeries::set_x_f64(std::span<const double> x)
{
    const double origin = detail::choose_data_origin(x);
    auto         xf     = detail::to_float_offsets(x, origin);
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(std::move(xf), origin);
        return;
    }
    x_        = std::move(xf);
    x_offset_ = origin;
    x_sorted_ = x_sorted_without_nan(x_.begin(), x_.end());
    dirty_    = true;
}

void ScatterSeries::set_y_f64(std::span<const double> y)
{
    const double origin = detail::choose_data_origin(y);
    auto         yf     = detail::to_float_offsets(y, origin);
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(std::move(yf), origin);
        return;
    }
    y_        = std::move(yf);
    y_offset_ = origin;
    dirty_    = true;
}

void ScatterSeries::append_f64(double x, double y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append_f64(x, y);
        return;
    }
    const StoredPoint p = to_stored_point(x, y, x_.empty(), y_.empty(), x_offset_, y_offset_);
    append(p.x, p.y);
}

void ScatterSeries::append(float x, float y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append(x, y);
        return;
    }
    if (std::isnan(x) || (!x_.empty() && x < x_.back()))
        x_sorted_ = false;
    x_.push_back(x);
    y_.push_back(y);
    dirty_ = true;
}

ScatterSeries& ScatterSeries::format(std::string_view fmt)
{
    Series::apply_format_string(fmt);
    return *this;
}

bool ScatterSeries::commit_pending()
{
    if (!pending_ || !pending_->has_pending())
        return false;
    if (pending_->commit(x_, y_, &x_sorted_, &x_offset_, &y_offset_))
    {
        mark_dirty();
        return true;
    }
    return false;
}

ScatterSeries& ScatterSeries::color_values(std::span<const float> values)
{
    color_values_.assign(values.begin(), values.end());
    if (!colormap_set_ && !color_values_.empty())
        recompute_colormap_range();
    dirty_ = true;
    return *this;
}

void ScatterSeries::clear_colormap_range()
{
    colormap_set_ = false;
    recompute_colormap_range();
    dirty_ = true;
}

void ScatterSeries::recompute_colormap_range()
{
    // Ignore missing samples when deriving the scalar range. NaN values
    // can still be uploaded, but they must not poison every point's map.
    float min_value = std::numeric_limits<float>::infinity();
    float max_value = -std::numeric_limits<float>::infinity();
    for (float value : color_values_)
    {
        if (!std::isfinite(value))
            continue;
        min_value = std::min(min_value, value);
        max_value = std::max(max_value, value);
    }
    if (min_value <= max_value)
    {
        colormap_min_ = min_value;
        colormap_max_ = max_value;
    }
    else
    {
        colormap_min_ = 0.0f;
        colormap_max_ = 1.0f;
    }
}

}   // namespace spectra
