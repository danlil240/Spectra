#include <algorithm>
#include <cmath>
#include <limits>
#include <spectra/chunked_series.hpp>
#include <spectra/event_bus.hpp>
#include <spectra/logger.hpp>
#include <spectra/series.hpp>

#include "data_origin.hpp"
#include "pending_series_data.hpp"
#include "series_columns.hpp"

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

// The kinds of series whose points can be removed override these.

size_t Series::erase_before(float /*x_threshold*/)
{
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        SPECTRA_LOG_WARN("series", "erase_before() does nothing on this kind of series");
    return 0;
}

size_t Series::erase_after(float /*x_threshold*/)
{
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        SPECTRA_LOG_WARN("series", "erase_after() does nothing on this kind of series");
    return 0;
}

size_t Series::trim_to_max_points(size_t /*max_points*/)
{
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        SPECTRA_LOG_WARN("series", "trim_to_max_points() does nothing on this kind of series");
    return 0;
}

size_t Series::erase_before_f64(double x_threshold)
{
    return erase_before(static_cast<float>(x_threshold - x_offset_));
}

size_t Series::erase_after_f64(double x_threshold)
{
    return erase_after(static_cast<float>(x_threshold - x_offset_));
}

Series::Series(const Series& other)
    : label_(other.label_), color_(other.color_), auto_color_index_(other.auto_color_index_),
      color_letter_(other.color_letter_), style_(other.style_), visible_(other.visible_),
      x_offset_(other.x_offset_), y_offset_(other.y_offset_), time_shift_(other.time_shift_),
      excluded_from_autoscale_(other.excluded_from_autoscale_),
      show_in_legend_(other.show_in_legend_), is_reference_line_(other.is_reference_line_),
      data_binding_(other.data_binding_), computed_from_(other.computed_from_),
      value_limits_(other.value_limits_), dirty_(other.dirty_.load(std::memory_order_relaxed)),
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
        time_shift_              = other.time_shift_;
        excluded_from_autoscale_ = other.excluded_from_autoscale_;
        show_in_legend_          = other.show_in_legend_;
        is_reference_line_       = other.is_reference_line_;
        data_binding_            = other.data_binding_;
        computed_from_           = other.computed_from_;
        value_limits_            = other.value_limits_;
        // The content changes even when the source is clean (already uploaded).
        dirty_        = true;
        event_system_ = other.event_system_;
        owning_axes_  = other.owning_axes_;
        // Thread-safe state is NOT copied — must be re-enabled explicitly.
    }
    return *this;
}

Series& Series::time_shift(double shift)
{
    if (std::isfinite(shift) && shift != time_shift_)
    {
        time_shift_ = shift;
        dirty_.restyle();
    }
    return *this;
}

Series& Series::value_limits(const ValueLimits& limits)
{
    ValueLimits kept = limits;
    for (auto* level : {&kept.warning_low, &kept.warning_high, &kept.alarm_low, &kept.alarm_high})
        if (*level && !std::isfinite(**level))
            level->reset();
    if (!(kept == value_limits_))
    {
        value_limits_ = kept;
        dirty_.restyle();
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

    static std::atomic<bool> logged{false};
    if (enabled && !dynamic_cast<const LineSeries*>(this)
        && !dynamic_cast<const ScatterSeries*>(this)
        && !dynamic_cast<const ChunkedLineSeries*>(this) && !logged.exchange(true))
        SPECTRA_LOG_WARN("series",
                         "set_thread_safe() has no effect on this kind of series: change it on "
                         "the thread that draws it");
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

bool Series::has_wake_fn() const
{
    return pending_ && pending_->has_wake_fn();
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
    dirty_.restyle();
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
    dirty_.restyle();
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
    dirty_.restyle();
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
    dirty_.restyle();
    return *this;
}

// --- LineSeries ---

LineSeries::LineSeries(std::span<const float> x, std::span<const float> y)
{
    columns_->set_x(x);
    columns_->set_y(y);
}

LineSeries& LineSeries::set_x(std::span<const float> x)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(x);
        return *this;
    }
    columns_->drop_picked_x(x_offset_);
    columns_->set_x(x);
    dirty_ = true;
    return *this;
}

LineSeries& LineSeries::set_y(std::span<const float> y)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(y);
        return *this;
    }
    columns_->drop_picked_y(y_offset_);
    columns_->set_y(y);
    dirty_ = true;
    return *this;
}

void LineSeries::set_x_f64(std::span<const double> x)
{
    const double origin = detail::choose_data_origin(x);
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(detail::to_offsets(x, origin), origin);
        return;
    }
    columns_->set_x(x, origin);
    x_offset_ = origin;
    dirty_    = true;
}

void LineSeries::set_y_f64(std::span<const double> y)
{
    const double origin = detail::choose_data_origin(y);
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(detail::to_offsets(y, origin), origin);
        return;
    }
    columns_->set_y(y, origin);
    y_offset_ = origin;
    dirty_    = true;
}

void LineSeries::append(float x, float y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append(x, y);
        return;
    }
    columns_->append(x, y);
    dirty_ = true;
}

void LineSeries::append_f64(double x, double y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append_f64(x, y);
        return;
    }
    columns_->append_absolute(x, y, x_offset_, y_offset_);
    dirty_ = true;
}

size_t LineSeries::point_count() const
{
    return columns_->point_count();
}

bool LineSeries::x_is_sorted() const
{
    return columns_->x_sorted();
}

double LineSeries::x_at(size_t index) const
{
    return columns_->x()[index];
}

double LineSeries::y_at(size_t index) const
{
    return columns_->y()[index];
}

size_t LineSeries::storage_chunk_count() const
{
    return std::max(columns_->x().chunk_count(), columns_->y().chunk_count());
}

SampleChunk LineSeries::x_chunk(size_t index) const
{
    const auto c = columns_->x().chunk(index);
    return {c.floats, c.doubles};
}

SampleChunk LineSeries::y_chunk(size_t index) const
{
    const auto c = columns_->y().chunk(index);
    return {c.floats, c.doubles};
}

std::span<const float> LineSeries::x_data() const
{
    return columns_->x_floats();
}

std::span<const float> LineSeries::y_data() const
{
    return columns_->y_floats();
}

bool LineSeries::set_point_x(size_t idx, float value)
{
    if (!columns_->set_x_at(idx, value))
        return false;
    mark_dirty();
    return true;
}

bool LineSeries::set_point_y(size_t idx, float value)
{
    if (!columns_->set_y_at(idx, value))
        return false;
    mark_dirty();
    return true;
}

size_t LineSeries::erase_before(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold);
        return 0;   // Actual count available after commit.
    }
    return erased(columns_->erase_before(x_threshold));
}

size_t LineSeries::erase_before_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold);
        return 0;   // Actual count available after commit.
    }
    return erased(columns_->erase_before(x_threshold - x_offset_));
}

size_t LineSeries::erase_after(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold);
        return 0;
    }
    return erased(columns_->erase_after(x_threshold));
}

size_t LineSeries::erase_after_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold);
        return 0;
    }
    return erased(columns_->erase_after(x_threshold - x_offset_));
}

size_t LineSeries::trim_to_max_points(size_t max_points)
{
    if (thread_safe_ && pending_)
    {
        pending_->trim_to_max_points(max_points);
        return 0;
    }
    return erased(columns_->trim(max_points));
}

size_t LineSeries::erased(size_t count)
{
    if (count > 0)
        dirty_ = true;
    return count;
}

size_t LineSeries::memory_bytes() const
{
    return columns_->memory_bytes();
}

LineSeries& LineSeries::format(std::string_view fmt)
{
    Series::apply_format_string(fmt);
    return *this;
}

bool LineSeries::commit_pending()
{
    if (!pending_ || !pending_->has_pending() || !pending_->commit(*columns_, x_offset_, y_offset_))
        return false;
    mark_dirty();
    return true;
}

// --- ScatterSeries ---

ScatterSeries::ScatterSeries(std::span<const float> x, std::span<const float> y)
{
    columns_->set_x(x);
    columns_->set_y(y);
}

ScatterSeries& ScatterSeries::set_x(std::span<const float> x)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(x);
        return *this;
    }
    columns_->drop_picked_x(x_offset_);
    columns_->set_x(x);
    dirty_ = true;
    return *this;
}

ScatterSeries& ScatterSeries::set_y(std::span<const float> y)
{
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(y);
        return *this;
    }
    columns_->drop_picked_y(y_offset_);
    columns_->set_y(y);
    dirty_ = true;
    return *this;
}

void ScatterSeries::set_x_f64(std::span<const double> x)
{
    const double origin = detail::choose_data_origin(x);
    if (thread_safe_ && pending_)
    {
        pending_->replace_x(detail::to_offsets(x, origin), origin);
        return;
    }
    columns_->set_x(x, origin);
    x_offset_ = origin;
    dirty_    = true;
}

void ScatterSeries::set_y_f64(std::span<const double> y)
{
    const double origin = detail::choose_data_origin(y);
    if (thread_safe_ && pending_)
    {
        pending_->replace_y(detail::to_offsets(y, origin), origin);
        return;
    }
    columns_->set_y(y, origin);
    y_offset_ = origin;
    dirty_    = true;
}

void ScatterSeries::append(float x, float y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append(x, y);
        return;
    }
    columns_->append(x, y);
    dirty_ = true;
}

void ScatterSeries::append_f64(double x, double y)
{
    if (thread_safe_ && pending_)
    {
        pending_->append_f64(x, y);
        return;
    }
    columns_->append_absolute(x, y, x_offset_, y_offset_);
    dirty_ = true;
}

size_t ScatterSeries::point_count() const
{
    return columns_->point_count();
}

bool ScatterSeries::x_is_sorted() const
{
    return columns_->x_sorted();
}

double ScatterSeries::x_at(size_t index) const
{
    return columns_->x()[index];
}

double ScatterSeries::y_at(size_t index) const
{
    return columns_->y()[index];
}

size_t ScatterSeries::storage_chunk_count() const
{
    return std::max(columns_->x().chunk_count(), columns_->y().chunk_count());
}

SampleChunk ScatterSeries::x_chunk(size_t index) const
{
    const auto c = columns_->x().chunk(index);
    return {c.floats, c.doubles};
}

SampleChunk ScatterSeries::y_chunk(size_t index) const
{
    const auto c = columns_->y().chunk(index);
    return {c.floats, c.doubles};
}

std::span<const float> ScatterSeries::x_data() const
{
    return columns_->x_floats();
}

std::span<const float> ScatterSeries::y_data() const
{
    return columns_->y_floats();
}

bool ScatterSeries::set_point_x(size_t idx, float value)
{
    if (!columns_->set_x_at(idx, value))
        return false;
    mark_dirty();
    return true;
}

bool ScatterSeries::set_point_y(size_t idx, float value)
{
    if (!columns_->set_y_at(idx, value))
        return false;
    mark_dirty();
    return true;
}

size_t ScatterSeries::erase_before(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold);
        return 0;   // Actual count available after commit.
    }
    const size_t had = point_count();
    return erased(had, 0, columns_->erase_before(x_threshold));
}

size_t ScatterSeries::erase_before_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_before(x_threshold);
        return 0;   // Actual count available after commit.
    }
    const size_t had = point_count();
    return erased(had, 0, columns_->erase_before(x_threshold - x_offset_));
}

size_t ScatterSeries::erase_after(float x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold);
        return 0;
    }
    const size_t had   = point_count();
    const size_t count = columns_->erase_after(x_threshold);
    return erased(had, had - count, count);
}

size_t ScatterSeries::erase_after_f64(double x_threshold)
{
    if (thread_safe_ && pending_)
    {
        pending_->erase_after(x_threshold);
        return 0;
    }
    const size_t had   = point_count();
    const size_t count = columns_->erase_after(x_threshold - x_offset_);
    return erased(had, had - count, count);
}

size_t ScatterSeries::trim_to_max_points(size_t max_points)
{
    if (thread_safe_ && pending_)
    {
        pending_->trim_to_max_points(max_points);
        return 0;
    }
    const size_t had = point_count();
    return erased(had, 0, columns_->trim(max_points));
}

size_t ScatterSeries::erased(size_t had, size_t first, size_t count)
{
    if (count == 0)
        return 0;
    if (color_values_.size() == had)
    {
        const auto begin = color_values_.begin() + static_cast<std::ptrdiff_t>(first);
        color_values_.erase(begin, begin + static_cast<std::ptrdiff_t>(count));
        if (!colormap_set_)
            recompute_colormap_range();
    }
    dirty_ = true;
    return count;
}

ScatterSeries& ScatterSeries::format(std::string_view fmt)
{
    Series::apply_format_string(fmt);
    return *this;
}

bool ScatterSeries::commit_pending()
{
    if (!pending_ || !pending_->has_pending()
        || !pending_->commit(*columns_,
                             x_offset_,
                             y_offset_,
                             [this](size_t had, size_t first, size_t count)
                             { erased(had, first, count); }))
        return false;
    mark_dirty();
    return true;
}

bool ScatterSeries::has_colormap() const
{
    const size_t count = columns_->x().size();
    return !colormap_.is_none() && count > 0 && color_values_.size() == count
           && columns_->y().size() == count;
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
    dirty_.restyle();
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
