#include <cmath>

#include <algorithm>
#include <atomic>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <type_traits>
#include <set>
#include <utility>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/event_bus.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "colorbar_layout.hpp"
#include "figure_layout.hpp"
#include "contour.hpp"
#include "core/axes_data_extent.hpp"
#include "core/axis_scale.hpp"
#include "core/axis_ticks.hpp"
#include "core/color_slot.hpp"
#include "core/datetime_ticks.hpp"
#include "core/series_columns.hpp"
#include "core/series_content_key.hpp"
#include "core/state_strips.hpp"
#include "core/stored_samples.hpp"
#include "data/block_bounds.hpp"
#include "data/float_scan.hpp"
#include "data/line_decimation.hpp"
#include "core/text_metrics.hpp"
#include "core/whole_values.hpp"

namespace spectra
{

std::uint64_t AxesBase::next_instance_id()
{
    static std::atomic<std::uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

// Members of one sharex()/sharey() group, shared by all of them.
struct AxesShareGroup
{
    std::vector<Axes*> members;

    // The union of the members' data extents, as last made: every member asks
    // for it many times per frame.  `key` holds the content keys of all members.
    std::mutex                 mutex;
    std::vector<std::uint64_t> key;
    double                     extent[3] = {0.0, 0.0, 0.0};
    double                     sticky[3] = {0.0, 0.0, 0.0};
    bool                       valid     = false;
};

void AxesBase::set_viewport(const Rect& r, float outside_legend_width)
{
    Rect cell            = r;
    outside_legend_area_ = Rect{0.0f, 0.0f, 0.0f, 0.0f};
    if (outside_legend_width > 0.0f && cell.w > 0.0f)
    {
        const float w        = std::min(outside_legend_width, cell.w * 0.5f);
        outside_legend_area_ = Rect{cell.x + cell.w - w, cell.y, w, cell.h};
        cell.w -= w;
    }
    viewport_ = colorbar_layout::wants_colorbar(*this)
                    ? colorbar_layout::shrink_cell(cell, !colorbar_label_.empty(), text_scale_)
                    : cell;
}

// --- Safe series removal ---

AxesBase::~AxesBase()
{
    if (!on_destroyed_)
        return;
    try
    {
        on_destroyed_(this);
    }
    catch (...)
    {
        // A destructor must not throw; the callback only frees resources.
    }
}

Series& AxesBase::adopt_series(std::unique_ptr<Series> series)
{
    Series& ref = *series;
    ref.set_event_context(event_system_, this);
    series_.push_back(std::move(series));
    if (event_system_)
        event_system_->series_added().emit({this, &ref});
    return ref;
}

void AxesBase::clear_series()
{
    for (auto& s : series_)
    {
        if (on_series_removed_)
            on_series_removed_(s.get());
        if (event_system_)
            event_system_->series_removed().emit({this, s.get()});
    }
    series_.clear();
}

bool AxesBase::remove_series(size_t index)
{
    if (index >= series_.size())
        return false;
    auto* ptr = series_[index].get();
    if (on_series_removed_)
        on_series_removed_(ptr);
    if (event_system_)
        event_system_->series_removed().emit({this, ptr});
    series_.erase(series_.begin() + static_cast<ptrdiff_t>(index));
    return true;
}

bool AxesBase::move_series(size_t from, size_t to)
{
    if (from >= series_.size() || to >= series_.size() || from == to)
        return false;
    auto tmp = std::move(series_[from]);
    series_.erase(series_.begin() + static_cast<ptrdiff_t>(from));
    series_.insert(series_.begin() + static_cast<ptrdiff_t>(to), std::move(tmp));
    return true;
}

// --- Internal series factory ---

template <typename T, typename... Args>
T& Axes::add_series(Args&&... args)
{
    auto  s   = std::make_unique<T>(std::forward<Args>(args)...);
    auto& ref = *s;
    // Auto colour: the renderer resolves the slot from the theme's data palette.
    ref.set_auto_color_index(detail::next_color_slot(*this));
    // Plot style defaults (AxesBase::apply_style).
    if constexpr (std::is_base_of_v<LineSeries, T>)
        ref.width(default_line_width_);
    if constexpr (std::is_base_of_v<LineSeries, T> || std::is_same_v<ChunkedLineSeries, T>)
        ref.marker_size(default_line_marker_size());
    if constexpr (std::is_base_of_v<ScatterSeries, T>)
    {
        ref.marker_size(default_marker_size_);
        ref.size(default_marker_size_);   // scatter points are drawn at size()
    }
    ref.set_event_context(event_system_, this);
    series_.push_back(std::move(s));
    if (event_system_)
        event_system_->series_added().emit({this, &ref});
    return ref;
}

// --- Series creation ---

LineSeries& Axes::line(std::span<const float> x, std::span<const float> y)
{
    return add_series<LineSeries>(x, y);
}

LineSeries& Axes::line()
{
    return add_series<LineSeries>();
}

ScatterSeries& Axes::scatter(std::span<const float> x, std::span<const float> y)
{
    return add_series<ScatterSeries>(x, y);
}

ScatterSeries& Axes::scatter()
{
    return add_series<ScatterSeries>();
}

LineSeries& Axes::line_f64(std::span<const double> x, std::span<const double> y)
{
    return add_series<LineSeries>(x, y);
}

ScatterSeries& Axes::scatter_f64(std::span<const double> x, std::span<const double> y)
{
    return add_series<ScatterSeries>(x, y);
}

ChunkedLineSeries& Axes::chunked_line()
{
    return add_series<ChunkedLineSeries>();
}

// --- MATLAB-style plot ---

LineSeries& Axes::plot(std::span<const float> x, std::span<const float> y, std::string_view fmt)
{
    auto& ref = line(x, y);
    ref.format(fmt);
    return ref;
}

LineSeries& Axes::plot(std::span<const float> x, std::span<const float> y, const PlotStyle& style)
{
    auto& ref = line(x, y);
    ref.plot_style(style);
    return ref;
}

LineSeries& Axes::step(std::span<const float> x,
                       std::span<const float> y,
                       std::string_view       fmt,
                       DrawStyle              where)
{
    auto& ref = plot(x, y, fmt);
    ref.draw_style(where == DrawStyle::Default ? DrawStyle::StepsPre : where);
    return ref;
}

LineSeries& Axes::stairs(std::span<const float> values,
                         std::span<const float> edges,
                         std::string_view       fmt)
{
    std::vector<float> x;
    std::vector<float> y;
    data::stairs_points(values, edges, x, y);
    auto& ref = plot(x, y, fmt);
    ref.draw_style(DrawStyle::StepsPost);
    return ref;
}

namespace
{
constexpr float k_ref_line_span = 1e12f;
}   // namespace

LineSeries& Axes::hline(double y, std::string_view fmt)
{
    double     x_lo  = -static_cast<double>(k_ref_line_span);
    double     x_hi  = static_cast<double>(k_ref_line_span);
    const bool x_log = (xscale_ == ScaleType::Log10 || xscale_ == ScaleType::Log2);
    if (x_log || xscale_ == ScaleType::Sqrt)
    {
        const auto xl = x_limits();
        x_lo          = x_log ? std::max(1e-30, std::min(xl.min * 1e-6, 1e-12)) : 0.0;
        x_hi          = std::max(xl.max * 1e6, static_cast<double>(k_ref_line_span));
    }
    const double xs[] = {x_lo, x_hi};
    const double ys[] = {y, y};
    auto&        line = plot(std::span<const double>(xs), std::span<const double>(ys), fmt);
    line.set_excluded_from_autoscale(true);
    line.set_show_in_legend(false);
    line.set_reference_line(true);
    return line;
}

LineSeries& Axes::vline(double x, std::string_view fmt)
{
    double     y_lo  = -static_cast<double>(k_ref_line_span);
    double     y_hi  = static_cast<double>(k_ref_line_span);
    const bool y_log = (yscale_ == ScaleType::Log10 || yscale_ == ScaleType::Log2);
    if (y_log || yscale_ == ScaleType::Sqrt)
    {
        const auto yl = y_limits();
        y_lo          = y_log ? std::max(1e-30, std::min(yl.min * 1e-6, 1e-12)) : 0.0;
        y_hi          = std::max(yl.max * 1e6, static_cast<double>(k_ref_line_span));
    }
    const double xs[] = {x, x};
    const double ys[] = {y_lo, y_hi};
    auto&        line = plot(std::span<const double>(xs), std::span<const double>(ys), fmt);
    line.set_excluded_from_autoscale(true);
    line.set_show_in_legend(false);
    line.set_reference_line(true);
    return line;
}

LineSeries& Axes::fplot(std::function<double(double)> func,
                        double                        xmin,
                        double                        xmax,
                        int                           n,
                        std::string_view              fmt)
{
    n = std::max(n, 2);
    std::vector<double> xs(static_cast<size_t>(n));
    std::vector<double> ys(static_cast<size_t>(n));
    const double        dx = (xmax - xmin) / static_cast<double>(n - 1);
    for (int i = 0; i < n; ++i)
    {
        const double x             = xmin + dx * static_cast<double>(i);
        xs[static_cast<size_t>(i)] = x;
        ys[static_cast<size_t>(i)] = func(x);
    }
    return plot(std::span<const double>(xs), std::span<const double>(ys), fmt);
}

// --- Statistical series creation ---

BarSeries& Axes::bar_f64(std::span<const double> positions, std::span<const double> heights)
{
    return add_series<BarSeries>().set_data(positions, heights);
}

BandSeries& Axes::band_f64(std::span<const double> x,
                           std::span<const double> lower,
                           std::span<const double> upper)
{
    return add_series<BandSeries>().set_data(x, lower, upper);
}

StemSeries& Axes::stem_f64(std::span<const double> x, std::span<const double> y)
{
    return add_series<StemSeries>().set_data(x, y);
}

BoxPlotSeries& Axes::box_plot()
{
    return add_series<BoxPlotSeries>();
}

ViolinSeries& Axes::violin()
{
    return add_series<ViolinSeries>();
}

HistogramSeries& Axes::histogram(std::span<const float> values, int bins)
{
    return add_series<HistogramSeries>(values, bins);
}

BarSeries& Axes::bar(std::span<const float> positions, std::span<const float> heights)
{
    return add_series<BarSeries>(positions, heights);
}

BarSeries& Axes::bar(const std::vector<std::string>& categories, std::span<const float> heights)
{
    const size_t       n = std::min(categories.size(), heights.size());
    std::vector<float> positions(n);
    for (size_t i = 0; i < n; ++i)
        positions[i] = static_cast<float>(i);
    auto& s = add_series<BarSeries>(std::span<const float>(positions), heights.first(n));
    s.categories(std::vector<std::string>(categories.begin(), categories.begin() + n));
    return s;
}

BandSeries& Axes::band(std::span<const float> x,
                       std::span<const float> lower,
                       std::span<const float> upper)
{
    return add_series<BandSeries>(x, lower, upper);
}

StemSeries& Axes::stem(std::span<const float> x, std::span<const float> y)
{
    auto& ref = add_series<StemSeries>();
    ref.set_data(x, y);
    return ref;
}

StateSeries& Axes::states(std::span<const double> x, std::span<const std::string> states)
{
    return add_series<StateSeries>(x, states);
}

StateSeries& Axes::states()
{
    return add_series<StateSeries>();
}

ShapeSeries& Axes::shapes()
{
    return add_series<ShapeSeries>();
}

ImageSeries& Axes::imshow(std::span<const float> values, size_t cols, size_t rows)
{
    return add_series<ImageSeries>(values, cols, rows);
}

ImageSeries& Axes::heatmap(std::span<const float>   values,
                           size_t                   cols,
                           size_t                   rows,
                           std::vector<std::string> col_names,
                           std::vector<std::string> row_names)
{
    auto& ref = add_series<ImageSeries>(values, cols, rows);
    ref.show_values(true);
    if (!col_names.empty())
        ref.x_categories(std::move(col_names));
    if (!row_names.empty())
        ref.y_categories(std::move(row_names));
    return ref;
}

ContourSeries& Axes::contour(std::span<const float> z, size_t cols, size_t rows, int levels)
{
    auto& ref = add_series<ContourSeries>(z, cols, rows);
    ref.levels(levels);
    return ref;
}

ImageSeries& Axes::contourf(std::span<const float> z, size_t cols, size_t rows, int levels)
{
    auto& ref = add_series<ImageSeries>();
    ref.node_aligned(true);
    ref.origin(ImageOrigin::Lower);
    ref.interpolation(ImageInterpolation::Bilinear);
    ref.set_data(z, cols, rows);
    float lo  = std::numeric_limits<float>::max();
    float hi  = std::numeric_limits<float>::lowest();
    bool  any = false;
    for (float v : z)
    {
        if (!std::isfinite(v))
            continue;
        lo  = std::min(lo, v);
        hi  = std::max(hi, v);
        any = true;
    }
    if (any)
        ref.levels(contour::auto_levels(lo, hi, levels, true));
    return ref;
}

// --- Text annotations ---

void Axes::marked_ranges(std::vector<MarkedRange> ranges)
{
    std::erase_if(ranges,
                  [](const MarkedRange& r)
                  { return !std::isfinite(r.start) || !std::isfinite(r.end); });
    for (MarkedRange& r : ranges)
        if (r.end < r.start)
            std::swap(r.start, r.end);
    marked_ranges_ = std::move(ranges);
}

TextAnnotation& Axes::text(double x, double y, std::string_view text)
{
    annotations_.push_back(std::make_unique<TextAnnotation>(x, y, text));
    return *annotations_.back();
}

TextAnnotation& Axes::annotate(std::string_view text,
                               double           x,
                               double           y,
                               double           text_x,
                               double           text_y)
{
    auto& a = this->text(text_x, text_y, text);
    a.halign(TextAnnotation::HAlign::Center).valign(TextAnnotation::VAlign::Middle).arrow_to(x, y);
    return a;
}

// --- Axis configuration ---

void Axes::xlim(double min, double max)
{
    // Explicit X limits freeze live follow, but keep the configured buffer so
    // users can resume via the Live button.
    if (!std::isfinite(min) || !std::isfinite(max))
        return;   // nothing can be drawn between them
    presented_buffer_following_ = false;
    xlim_                       = widened(min, max);
    if (event_system_)
    {
        auto xl = x_limits();
        auto yl = y_limits();
        event_system_->axes_limits_changed().emit({this, xl.min, xl.max, yl.min, yl.max});
    }
    if (share_x_)
    {
        for (Axes* m : share_x_->members)
        {
            if (m == this)
                continue;
            m->presented_buffer_following_ = false;
            m->xlim_                       = AxisLimits{min, max};
            if (m->event_system_)
            {
                auto xl = m->x_limits();
                auto yl = m->y_limits();
                m->event_system_->axes_limits_changed().emit({m, xl.min, xl.max, yl.min, yl.max});
            }
        }
    }
}

void Axes::ylim(double min, double max)
{
    // Y overrides are independent from live X-follow: callers can keep a
    // streaming time window while locking or zooming the Y axis manually.
    if (!std::isfinite(min) || !std::isfinite(max))
        return;
    ylim_          = widened(min, max);
    keep_y_fitted_ = fitted_y_reversed_ = false;
    if (event_system_)
    {
        auto xl = x_limits();
        auto yl = y_limits();
        event_system_->axes_limits_changed().emit({this, xl.min, xl.max, yl.min, yl.max});
    }
    if (share_y_)
    {
        for (Axes* m : share_y_->members)
        {
            if (m == this)
                continue;
            m->ylim_          = AxisLimits{min, max};
            m->keep_y_fitted_ = m->fitted_y_reversed_ = false;
            if (m->event_system_)
            {
                auto xl = m->x_limits();
                auto yl = m->y_limits();
                m->event_system_->axes_limits_changed().emit({m, xl.min, xl.max, yl.min, yl.max});
            }
        }
    }
}

void Axes::clear_xlim()
{
    xlim_.reset();
    if (share_x_)
    {
        for (Axes* m : share_x_->members)
            m->xlim_.reset();
    }
}

void Axes::clear_ylim()
{
    ylim_.reset();
    if (share_y_)
    {
        for (Axes* m : share_y_->members)
            m->ylim_.reset();
    }
}

void Axes::keep_y_fitted(bool enabled)
{
    const auto set = [enabled](Axes& m)
    {
        if (m.keep_y_fitted_ == enabled)
            return;
        m.fitted_y_reversed_ = enabled && m.ylim_ && m.ylim_->min > m.ylim_->max;
        m.keep_y_fitted_     = enabled;
        m.held_fitted_y_.reset();
        if (enabled)
            m.ylim_.reset();
    };
    set(*this);
    if (share_y_)
        for (Axes* m : share_y_->members)
            if (m != this)
                set(*m);
}

// --- Shared axes ---

Axes::~Axes()
{
    twin_.reset();
    unshare_x();
    unshare_y();
}

namespace
{

// Calls f for every axes that shares x with `self`, itself included.
template <typename F>
void for_group(Axes& self, const std::shared_ptr<AxesShareGroup>& group, F&& f)
{
    if (!group)
    {
        f(self);
        return;
    }
    for (Axes* m : group->members)
        f(*m);
}

// Put `self` in `other`'s group (creating it), leaving its own group first.
// Explicit limits of the members are merged into their union.
void join_share_group(Axes*                            self,
                      Axes*                            other,
                      std::shared_ptr<AxesShareGroup>& self_group,
                      std::shared_ptr<AxesShareGroup>& other_group)
{
    if (!other_group)
    {
        other_group = std::make_shared<AxesShareGroup>();
        other_group->members.push_back(other);
    }
    self_group = other_group;
    self_group->members.push_back(self);
}

}   // namespace

Axes& Axes::twinx()
{
    if (twin_host_)
        return *this;
    if (twin_)
        return *twin_;
    twin_                    = std::make_unique<Axes>();
    Axes& t                  = *twin_;
    t.twin_host_             = this;
    t.event_system_          = event_system_;
    t.axis_style_            = axis_style_;
    t.tick_direction_        = tick_direction_;
    t.minor_ticks_enabled_   = minor_ticks_enabled_;
    t.despined_              = despined_;
    t.default_line_width_    = default_line_width_;
    t.default_marker_size_   = default_marker_size_;
    t.grid_enabled_          = false;   // the host draws the grid and the border
    t.border_enabled_        = false;
    t.xscale_                = xscale_;
    t.x_datetime_            = x_datetime_;
    t.date_zone_             = date_zone_;
    t.x_tick_labels_visible_ = false;
    t.viewport_              = viewport_;
    t.text_scale_            = text_scale_;
    t.sharex(*this);
    return t;
}

void Axes::set_viewport(const Rect& r, float outside_legend_width)
{
    AxesBase::set_viewport(r, outside_legend_width);
    if (!twin_)
        return;
    // The twin's labels are measured at the provisional plot area (its tick
    // count follows the height), then the plot gives up that width.
    twin_->text_scale_ = text_scale_;
    twin_->viewport_   = viewport_;
    const float right  = left_label_extent(*twin_);
    viewport_.w        = std::max(0.0f, viewport_.w - std::min(right, viewport_.w * 0.5f));
    twin_->viewport_   = viewport_;
}

void Axes::remove_twin()
{
    twin_.reset();
    twin_seen_ylim_.reset();
}

std::unique_ptr<Axes> Axes::release_twin()
{
    if (!twin_)
        return nullptr;
    twin_->unshare_x();
    twin_seen_ylim_.reset();
    return std::move(twin_);
}

bool Axes::restore_twin(std::unique_ptr<Axes>& twin)
{
    if (twin_ || !twin || twin->twin_host_ != this)
        return false;
    twin_ = std::move(twin);
    // Rejoin the x axis without carrying the twin's old x view over.
    twin_->xlim_.reset();
    twin_->presented_buffer(0.0f);
    twin_->sharex(*this);
    twin_->viewport_ = viewport_;
    twin_seen_ylim_.reset();
    return true;
}

void Axes::sync_twin_y()
{
    if (!twin_)
        return;
    const AxisLimits now  = y_limits();
    const auto       seen = twin_seen_ylim_;
    twin_seen_ylim_       = now;
    if (!ylim_ || !seen || (seen->min == now.min && seen->max == now.max) || twin_->keep_y_fitted_)
        return;
    const AxisLimits o    = axis_space_limits(yscale_, *seen);
    const AxisLimits n    = axis_space_limits(yscale_, now);
    const double     span = o.max - o.min;
    if (!(std::isfinite(span) && span > 0.0 && std::isfinite(n.min) && std::isfinite(n.max)))
        return;
    const double     f0 = (n.min - o.min) / span;
    const double     f1 = (n.max - o.min) / span;
    const ScaleType  ts = twin_->yscale_;
    const AxisLimits t  = axis_space_limits(ts, twin_->y_limits());
    const double     tw = t.max - t.min;
    const double     lo = from_axis_space(ts, t.min + f0 * tw);
    const double     hi = from_axis_space(ts, t.min + f1 * tw);
    if (std::isfinite(lo) && std::isfinite(hi) && lo < hi)
        twin_->ylim(lo, hi);
}

void Axes::sharex(Axes& other)
{
    if (&other == this || (share_x_ && share_x_ == other.share_x_))
        return;
    unshare_x();
    join_share_group(this, &other, share_x_, other.share_x_);
    // One live window for all: the group's, else the one the new member brings.
    const Axes& live = other.presented_buffer_seconds_ ? other : *this;
    for (Axes* m : share_x_->members)
    {
        m->presented_buffer_seconds_    = live.presented_buffer_seconds_;
        m->presented_buffer_following_  = live.presented_buffer_following_;
        m->presented_buffer_right_edge_ = live.presented_buffer_right_edge_;
        if (m->is_presented_buffer_following())
            m->xlim_.reset();
    }
    std::optional<AxisLimits> u;
    for (Axes* m : share_x_->members)
    {
        if (!m->xlim_)
            continue;
        u = u ? AxisLimits{std::min(u->min, m->xlim_->min), std::max(u->max, m->xlim_->max)}
              : *m->xlim_;
    }
    if (u)
    {
        for (Axes* m : share_x_->members)
            m->xlim_ = u;
    }
}

void Axes::sharey(Axes& other)
{
    if (&other == this || (share_y_ && share_y_ == other.share_y_))
        return;
    unshare_y();
    join_share_group(this, &other, share_y_, other.share_y_);
    keep_y_fitted_     = other.keep_y_fitted_;
    fitted_y_reversed_ = other.fitted_y_reversed_;
    held_fitted_y_.reset();
    if (keep_y_fitted_)
        ylim_.reset();
    std::optional<AxisLimits> u;
    for (Axes* m : share_y_->members)
    {
        if (!m->ylim_)
            continue;
        u = u ? AxisLimits{std::min(u->min, m->ylim_->min), std::max(u->max, m->ylim_->max)}
              : *m->ylim_;
    }
    if (u)
    {
        for (Axes* m : share_y_->members)
            m->ylim_ = u;
    }
}

void Axes::unshare_x()
{
    if (!share_x_)
        return;
    auto group = std::move(share_x_);
    std::erase(group->members, this);
    if (group->members.size() == 1)
        group->members.front()->share_x_.reset();   // a group of one is no group
}

void Axes::unshare_y()
{
    if (!share_y_)
        return;
    auto group = std::move(share_y_);
    std::erase(group->members, this);
    if (group->members.size() == 1)
        group->members.front()->share_y_.reset();
}

bool Axes::x_shared() const
{
    return share_x_ && share_x_->members.size() > 1;
}

bool Axes::y_shared() const
{
    return share_y_ && share_y_->members.size() > 1;
}

std::vector<Axes*> Axes::shared_x_axes() const
{
    std::vector<Axes*> out;
    if (share_x_)
    {
        for (Axes* m : share_x_->members)
            if (m != this)
                out.push_back(m);
    }
    return out;
}

std::vector<Axes*> Axes::shared_y_axes() const
{
    std::vector<Axes*> out;
    if (share_y_)
    {
        for (Axes* m : share_y_->members)
            if (m != this)
                out.push_back(m);
    }
    return out;
}

void Axes::title(const std::string& t)
{
    title_ = t;
}

void Axes::xlabel(const std::string& lbl)
{
    xlabel_ = lbl;
}

void Axes::ylabel(const std::string& lbl)
{
    ylabel_ = lbl;
}

void Axes::grid(bool enabled)
{
    grid_enabled_ = enabled;
}

void Axes::show_border(bool enabled)
{
    border_enabled_ = enabled;
}

void Axes::autoscale_mode(AutoscaleMode mode)
{
    if (mode == AutoscaleMode::Manual && autoscale_mode_ != AutoscaleMode::Manual)
    {
        // Switching TO Manual: freeze current computed limits so pan/zoom works
        if (!xlim_.has_value())
        {
            auto lim = x_limits();
            xlim_    = lim;
        }
        if (!ylim_.has_value())
        {
            auto lim       = y_limits();
            ylim_          = lim;
            keep_y_fitted_ = fitted_y_reversed_ = false;
        }
        // Manual mode should not keep a moving streaming window.  The axes
        // that share x stop with it, at the same limits.
        if (is_presented_buffer_following())
            for_group(*this,
                      share_x_,
                      [&](Axes& m)
                      {
                          m.presented_buffer_following_ = false;
                          m.xlim_                       = xlim_;
                      });
        presented_buffer_following_ = false;
    }
    else if (mode != AutoscaleMode::Manual)
    {
        // Switching to an auto mode: clear explicit limits so the
        // auto-computed limits take effect immediately.  The axes that share
        // an axis with this one (a twin shares x) drop theirs too, or they
        // would keep a fixed view of the axis this one autoscales.
        clear_xlim();
        clear_ylim();
    }
    autoscale_mode_ = mode;
}

void Axes::presented_buffer(float seconds)
{
    // Axes that share x show the same window: it is set on all of them.
    for_group(*this,
              share_x_,
              [&](Axes& m)
              {
                  if (seconds > 0.0f)
                  {
                      m.presented_buffer_seconds_   = seconds;
                      m.presented_buffer_following_ = true;
                      // Presented buffer drives the X window from data, so clear any
                      // manual X override but preserve manual Y if the user explicitly
                      // set one.
                      m.xlim_.reset();
                      if (m.autoscale_mode_ == AutoscaleMode::Manual)
                          m.autoscale_mode_ = AutoscaleMode::Padded;
                  }
                  else
                  {
                      m.presented_buffer_seconds_.reset();
                      m.presented_buffer_following_ = false;
                      m.presented_buffer_right_edge_.reset();
                  }
              });
}

void Axes::resume_follow()
{
    if (!presented_buffer_seconds_.has_value())
        return;
    for_group(*this,
              share_x_,
              [](Axes& m)
              {
                  m.presented_buffer_following_ = true;
                  m.xlim_.reset();
              });
}

std::optional<double> Axes::presented_buffer_head() const
{
    if (!presented_buffer_seconds_.has_value())
        return std::nullopt;
    if (presented_buffer_right_edge_.has_value())
        return presented_buffer_right_edge_;
    return latest_shared_x();
}

double Axes::presented_buffer_silence() const
{
    if (!presented_buffer_seconds_.has_value() || !presented_buffer_right_edge_.has_value())
        return 0.0;
    const auto latest = latest_shared_x();
    return latest ? std::max(0.0, *presented_buffer_right_edge_ - *latest) : 0.0;
}

std::optional<double> Axes::latest_shared_x() const
{
    if (!share_x_)
        return latest_data_x();
    std::optional<double> latest;
    for (const Axes* m : share_x_->members)
        if (const auto x = m->latest_data_x(); x && (!latest || *x > *latest))
            latest = x;
    return latest;
}

void Axes::set_presented_buffer_right_edge(double x)
{
    if (std::isfinite(x))
        for_group(*this, share_x_, [x](Axes& m) { m.presented_buffer_right_edge_ = x; });
}

void Axes::clear_presented_buffer_right_edge()
{
    for_group(*this, share_x_, [](Axes& m) { m.presented_buffer_right_edge_.reset(); });
}

// --- Limits ---

namespace
{

// Running min/max of one axis, plus the smallest strictly positive value so
// log-scaled axes can be fitted without crossing zero.
struct AxisExtent
{
    double min     = std::numeric_limits<double>::max();
    double max     = -std::numeric_limits<double>::max();
    double min_pos = std::numeric_limits<double>::max();

    void consume(double value)
    {
        if (!std::isfinite(value))
            return;
        min = std::min(min, value);
        max = std::max(max, value);
        if (value > 0.0)
            min_pos = std::min(min_pos, value);
    }

    bool valid() const { return min <= max; }
    bool has_positive() const { return min_pos <= max; }
};

}   // namespace

static void consume_finite_extent(std::span<const float> values,
                                  AxisExtent&            extent,
                                  double                 offset = 0.0)
{
    // Long arrays (every point of a live line, on every update): one SIMD
    // pass for the lowest, the highest and the lowest positive value, which
    // is all `extent` keeps.  It gives up on a NaN or +/-inf, and the loop
    // below then skips those one by one.
    constexpr size_t SCAN_MIN_VALUES = 64;
    if (values.size() >= SCAN_MIN_VALUES)
    {
        const data::FiniteRange r = data::finite_range(values, 0.0f);
        if (r.finite)
        {
            const double lo = static_cast<double>(r.min) + offset;
            const double hi = static_cast<double>(r.max) + offset;
            // The lowest positive logical value is the scan's own when there
            // is no offset, and `lo` or nothing when the offset leaves the
            // range on one side of zero.  Only an offset that moves the range
            // across zero needs the per-value loop.
            if (offset == 0.0 || lo > 0.0 || !(hi > 0.0))
            {
                extent.consume(lo);
                extent.consume(hi);
                if (offset == 0.0 && r.has_above)
                    extent.consume(static_cast<double>(r.min_above));
                return;
            }
        }
    }
    for (float value : values)
    {
        if (!std::isfinite(value))
            continue;
        extent.consume(static_cast<double>(value) + offset);
    }
}

static void consume_finite_value(float value, AxisExtent& extent, double offset = 0.0)
{
    if (!std::isfinite(value))
        return;
    extent.consume(static_cast<double>(value) + offset);
}

// Extents of a series that keeps them up to date as samples come and go.
struct KeptExtent
{
    data::Bounds x;
    data::Bounds y;
};

static std::optional<KeptExtent> kept_extent(const Series& s)
{
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return KeptExtent{line->columns().x_bounds(s.x_offset()),
                          line->columns().y_bounds(s.y_offset())};
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return KeptExtent{scatter->columns().x_bounds(s.x_offset()),
                          scatter->columns().y_bounds(s.y_offset())};
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        return KeptExtent{states->columns().x_bounds(s.x_offset()), {}};
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        const auto b = chunked->data_bounds();
        return KeptExtent{.x = {.has          = b.has_x,
                                .has_positive = b.has_x_positive,
                                .min          = b.x_min,
                                .max          = b.x_max,
                                .min_positive = b.x_min_positive},
                          .y = {.has          = b.has_y,
                                .has_positive = b.has_y_positive,
                                .min          = b.y_min,
                                .max          = b.y_max,
                                .min_positive = b.y_min_positive}};
    }
    return std::nullopt;
}

// Logical value = stored value + offset.
static void consume_bounds(const data::Bounds& b, AxisExtent& extent, double offset)
{
    if (!b.has)
        return;
    extent.consume(b.min + offset);
    extent.consume(b.max + offset);
    if (b.has_positive)
        extent.consume(b.min_positive + offset);
}

// Value of `v` when every finite sample equals it (NaN when there are none or
// they differ): a band whose lower (or upper) edge is one constant, such as
// fill_between(x, y) down to 0.
static float constant_value(std::span<const float> v)
{
    float value = std::numeric_limits<float>::quiet_NaN();
    for (float f : v)
    {
        if (!std::isfinite(f))
            continue;
        if (std::isnan(value))
            value = f;
        else if (f != value)
            return std::numeric_limits<float>::quiet_NaN();
    }
    return value;
}

// The edges of an image along one axis, and its first cell edge above 0: a log axis
// starts there (a spectrogram from 0 Hz) rather than at the far edge.
static void consume_cell_edges(double from, double to, size_t cells, AxisExtent& extent)
{
    extent.consume(from);
    extent.consume(to);
    const double lo   = std::min(from, to);
    const double hi   = std::max(from, to);
    const double step = (hi - lo) / static_cast<double>(cells);
    const double edge = lo + (std::floor(-lo / step) + 1.0) * step;
    if (lo <= 0.0 && edge > 0.0 && edge < hi)
        extent.consume(edge);
}

// Sticky edges of a series, matplotlib-style: autoscale padding never grows
// the limits past them when they are also the edge of all the data (see
// data_extent_with_mode).  ImageSeries contribute their extent and
// ContourSeries their node coordinates (so images fill the plot area); bars,
// histograms and stems their baseline, and a band its constant lower/upper
// edge (fill to a baseline), so bars stand on the axis instead of floating
// above it.  Every sticky value is also part of the series' own data extent.
// Returns false for series without sticky edges.
static bool consume_sticky_extent(const Series& s, AxisExtent& x, AxisExtent& y)
{
    if (const auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        if (img->empty())
            return false;
        const size_t nodes = img->node_aligned() ? 1 : 0;
        consume_cell_edges(img->x0(), img->x1(), std::max(img->cols() - nodes, size_t{1}), x);
        consume_cell_edges(img->y0(), img->y1(), std::max(img->rows() - nodes, size_t{1}), y);
        return true;
    }
    if (const auto* ct = dynamic_cast<const ContourSeries*>(&s))
    {
        if (ct->cols() < 2 || ct->rows() < 2)
            return false;
        consume_finite_extent(ct->x_coords(), x, s.x_offset() + ct->x_origin());
        consume_finite_extent(ct->y_coords(), y, s.y_offset() + ct->y_origin());
        return true;
    }

    const double xoff = s.x_offset();
    const double yoff = s.y_offset();
    if (const auto* bs = dynamic_cast<const BarSeries*>(&s))
    {
        if (bs->point_count() == 0)
            return false;
        const bool horizontal = bs->orientation() == BarOrientation::Horizontal;
        // value_origin(): the baseline, or the stack origin when stacked.
        consume_finite_value(bs->value_origin(), horizontal ? x : y, horizontal ? xoff : yoff);
        return true;
    }
    if (const auto* hs = dynamic_cast<const HistogramSeries*>(&s))
    {
        if (hs->point_count() == 0)
            return false;
        consume_finite_value(0.0f, y, yoff);   // bins rise from y = 0
        return true;
    }
    if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        if (stem->stem_x().empty())
            return false;
        consume_finite_value(stem->baseline(), y, yoff);
        return true;
    }
    if (const auto* band = dynamic_cast<const BandSeries*>(&s))
    {
        if (band->sample_count() == 0)
            return false;
        const float lo = constant_value(band->lower_values());
        const float hi = constant_value(band->upper_values());
        consume_finite_value(lo, y, yoff);
        consume_finite_value(hi, y, yoff);
        return std::isfinite(lo) || std::isfinite(hi);
    }
    return false;
}

// Autoscale fits the visible series only: a hidden (or soloed-away) series
// must not set the range of the ones still shown.  When nothing is visible
// the hidden series are fitted instead, so the axes keep a sensible range.
static bool autoscale_includes_hidden(const std::vector<std::unique_ptr<Series>>& series)
{
    for (const auto& s : series)
    {
        if (s && !s->excluded_from_autoscale() && s->visible())
            return false;
    }
    return true;
}

// Compute the raw (unpadded) data extent across all series.  Every autoscale
// mode shares this so they all cover the same series types.
// `zoom_center` selects the view.zoom_in/out variant (see data_center()):
// visible series only, plus plugin series with host-computed bounds.
static void data_extent_raw(const std::vector<std::unique_ptr<Series>>& series,
                            AxisExtent&                                 x,
                            AxisExtent&                                 y,
                            bool                                        zoom_center = false)
{
    const bool include_hidden = !zoom_center && autoscale_includes_hidden(series);
    for (const auto& s : series)
    {
        if (!s || s->excluded_from_autoscale())
            continue;
        if (!include_hidden && !s->visible())
            continue;

        // Per-series double offsets: logical x = x_offset + stored float
        // (likewise for y).  Accumulating in double preserves precision for
        // epoch-scale offsets.
        const double xoff = s->x_offset();
        const double yoff = s->y_offset();

        auto try_xy = [&](std::span<const float> xd,
                          std::span<const float> yd,
                          double                 x_origin = 0.0,
                          double                 y_origin = 0.0)
        {
            consume_finite_extent(xd, x, xoff + x_origin);
            consume_finite_extent(yd, y, yoff + y_origin);
        };

        if (const auto kept = kept_extent(*s))
        {
            consume_bounds(kept->x, x, xoff);
            consume_bounds(kept->y, y, yoff);
        }
        // Statistical series (all expose x_data/y_data with NaN breaks)
        if (auto* bp = dynamic_cast<const BoxPlotSeries*>(s.get()))
        {
            try_xy(bp->x_data(), bp->y_data());
            // Include outlier extents
            consume_finite_extent(bp->outlier_y(), y, yoff);
        }
        if (auto* vn = dynamic_cast<const ViolinSeries*>(s.get()))
            try_xy(vn->x_data(), vn->y_data());
        if (auto* hs = dynamic_cast<const HistogramSeries*>(s.get()))
            try_xy(hs->x_data(), hs->y_data());
        if (auto* bs = dynamic_cast<const BarSeries*>(s.get()))
            try_xy(bs->x_data(), bs->y_data());
        if (auto* band = dynamic_cast<const BandSeries*>(s.get()))
        {
            consume_finite_extent(band->x_values(), x, xoff);
            consume_finite_extent(band->lower_values(), y, yoff);
            consume_finite_extent(band->upper_values(), y, yoff);
        }
        if (auto* stem = dynamic_cast<const StemSeries*>(s.get()))
        {
            try_xy(stem->stem_x(), stem->stem_y());
            consume_finite_value(stem->baseline(), y, yoff);
        }
        if (auto* sh = dynamic_cast<const ShapeSeries*>(s.get()))
            try_xy(sh->x_data(), sh->y_data(), sh->x_origin(), sh->y_origin());
        consume_sticky_extent(*s, x, y);
        if (zoom_center)
        {
            if (auto* cu = dynamic_cast<const CustomSeries*>(s.get()); cu && cu->has_bounds())
            {
                consume_finite_value(cu->bounds_x_min(), x, xoff);
                consume_finite_value(cu->bounds_x_max(), x, xoff);
                consume_finite_value(cu->bounds_y_min(), y, yoff);
                consume_finite_value(cu->bounds_y_max(), y, yoff);
            }
        }
    }
}

bool detail::data_center(const Axes& axes, double& cx, double& cy)
{
    AxisExtent x;
    AxisExtent y;
    data_extent_raw(axes.series(), x, y, true);
    if (!x.valid() || !y.valid())
        return false;
    // Centre in axis space so a log axis zooms about the geometric middle of
    // the data it actually draws (only positive values exist on a log axis).
    auto mid = [](ScaleType s, const AxisExtent& e)
    {
        if (is_log_scale(s) && e.has_positive())
            return from_axis_space(s,
                                   (to_axis_space(s, e.min_pos) + to_axis_space(s, e.max)) * 0.5);
        if (is_sqrt_scale(s))
            return from_axis_space(s, (to_axis_space(s, e.min) + to_axis_space(s, e.max)) * 0.5);
        return (e.min + e.max) * 0.5;
    };
    cx = mid(axes.xscale(), x);
    cy = mid(axes.yscale(), y);
    return std::isfinite(cx) && std::isfinite(cy);
}

// Room on each side of data that is all one value: half a unit, but the axis
// must still tell a tiny value from 0 and a huge one from its neighbours.
static double single_value_pad(double v)
{
    const double size = std::abs(v);
    return size > 0.0 && size < 0.05 ? 0.5 * size : std::max(0.5, 1e-12 * size);
}

// Turn a raw extent into axis limits.  `pad` adds 5% of the span on each side
// (Fit/Padded); otherwise the extent is used as-is (Tight).  For log axes the
// fit uses only positive values and pads multiplicatively so the lower limit
// never reaches zero or below.  Sqrt axes pad 5% of the square-root span, so
// the padding looks the same on screen as on a linear axis (a 5% data-space
// pad below zero would take up a large part of a sqrt axis).
static AxisLimits finalize_extent(const AxisExtent& e, bool pad, ScaleType scale)
{
    if (is_sqrt_scale(scale) && e.valid() && pad)
    {
        double lo = signed_sqrt(e.min);
        double hi = signed_sqrt(e.max);
        double p  = (hi - lo) * 0.05;
        if (p == 0.0)
            p = single_value_pad(lo);
        return {signed_square(lo - p), signed_square(hi + p)};
    }
    if (is_log_scale(scale) && e.has_positive())
    {
        double lo = e.min_pos;
        double hi = e.max;
        if (hi <= lo)
        {
            lo *= 0.5;
            hi *= 2.0;
        }
        else if (pad)
        {
            const double factor = std::pow(hi / lo, 0.05);
            lo /= factor;
            hi *= factor;
        }
        return {lo, hi};
    }

    double lo = 0.0;
    double hi = 1.0;
    if (e.valid())
    {
        lo = e.min;
        hi = e.max;
    }

    if (pad)
    {
        double p = (hi - lo) * 0.05;
        if (p == 0.0)
            p = single_value_pad(lo);
        lo -= p;
        hi += p;
    }
    else if (hi == lo)
    {
        const double p = single_value_pad(lo);
        lo -= p;
        hi += p;
    }
    return {lo, hi};
}

static void data_extent_with_mode(const AxisExtent& x,
                                  const AxisExtent& y,
                                  const AxisExtent& sx,
                                  const AxisExtent& sy,
                                  AutoscaleMode     mode,
                                  ScaleType         x_scale,
                                  ScaleType         y_scale,
                                  AxisLimits&       x_lim,
                                  AxisLimits&       y_lim)
{
    // Tight skips padding; Fit and Padded (and Manual's fallback) add 5%.
    const bool pad = mode != AutoscaleMode::Tight;
    x_lim          = finalize_extent(x, pad, x_scale);
    y_lim          = finalize_extent(y, pad, y_scale);
    if (!pad)
        return;

    // Sticky edges (sx/sy, see consume_sticky_extent): padding stops at an
    // image edge or a bar baseline that is also the edge of all the data.
    // Every sticky value is a data value, so only the outermost ones can
    // coincide with the data edge and the [min, max] range of them suffices.
    auto stick = [](AxisLimits& lim, const AxisExtent& all, const AxisExtent& sticky, ScaleType sc)
    {
        if (sc != ScaleType::Linear || !sticky.valid() || !all.valid())
            return;
        if (all.min >= sticky.min && lim.min < sticky.min)
            lim.min = sticky.min;
        // Data constant at the sticky value (e.g. all-zero bars): sticking both
        // sides would collapse the range, so only the lower side sticks.
        if (all.max <= sticky.max && lim.max > sticky.max && sticky.max > lim.min)
            lim.max = sticky.max;
    };
    stick(x_lim, x, sx, x_scale);
    stick(y_lim, y, sy, y_scale);
}

static bool windowed_y_extent(const std::vector<std::unique_ptr<Series>>& series,
                              double                                      window_min,
                              double                                      window_max,
                              AxisExtent&                                 y_ext);

bool detail::fitted_y_in(const Axes& axes, double x_min, double x_max, AxisLimits& y)
{
    AxisExtent ext;
    windowed_y_extent(axes.series(), x_min, x_max, ext);
    AxisExtent sticky;
    const bool include_hidden = autoscale_includes_hidden(axes.series());
    for (const auto& s : axes.series())
    {
        if (!s || s->excluded_from_autoscale() || (!include_hidden && !s->visible()))
            continue;
        AxisExtent sx;
        AxisExtent sy;
        if (!consume_sticky_extent(*s, sx, sy) || !sy.valid())
            continue;
        sticky.consume(sy.min);
        sticky.consume(sy.max);
        const bool grid = dynamic_cast<const ImageSeries*>(s.get()) != nullptr
                          || dynamic_cast<const ContourSeries*>(s.get()) != nullptr;
        if (grid && sx.valid() && sx.min <= x_max && sx.max >= x_min)
        {
            ext.consume(sy.min);
            ext.consume(sy.max);
        }
    }
    if (!ext.valid() || (is_log_scale(axes.yscale()) && !ext.has_positive()))
        return false;
    AxisLimits x;
    data_extent_with_mode(AxisExtent{},
                          ext,
                          AxisExtent{},
                          sticky,
                          axes.autoscale_mode(),
                          axes.xscale(),
                          axes.yscale(),
                          x,
                          y);
    return true;
}

static bool latest_x_value(const std::vector<std::unique_ptr<Series>>& series, double& latest_x)
{
    bool has_value = false;

    double current_xoff = 0.0;

    auto update_latest = [&](float x)
    {
        if (!std::isfinite(x))
            return;
        const double abs_x = static_cast<double>(x) + current_xoff;
        if (!has_value || abs_x > latest_x)
        {
            latest_x  = abs_x;
            has_value = true;
        }
    };

    for (const auto& s : series)
    {
        if (s->excluded_from_autoscale())
            continue;
        current_xoff = s->x_offset();
        if (const auto kept = kept_extent(*s); kept && kept->x.has)
        {
            const double newest = kept->x.max + current_xoff;
            latest_x            = has_value ? std::max(latest_x, newest) : newest;
            has_value           = true;
        }

        auto update_from_span = [&](std::span<const float> xd)
        {
            for (float x : xd)
                update_latest(x);
        };
        if (auto* bp = dynamic_cast<const BoxPlotSeries*>(s.get()))
            update_from_span(bp->x_data());
        if (auto* vn = dynamic_cast<const ViolinSeries*>(s.get()))
            update_from_span(vn->x_data());
        if (auto* hs = dynamic_cast<const HistogramSeries*>(s.get()))
            update_from_span(hs->x_data());
        if (auto* bs = dynamic_cast<const BarSeries*>(s.get()))
            update_from_span(bs->x_data());
        if (auto* band = dynamic_cast<const BandSeries*>(s.get()))
            update_from_span(band->x_values());
        if (auto* stem = dynamic_cast<const StemSeries*>(s.get()))
            update_from_span(stem->stem_x());
    }

    return has_value;
}

static bool windowed_y_extent(const std::vector<std::unique_ptr<Series>>& series,
                              double                                      window_min,
                              double                                      window_max,
                              AxisExtent&                                 y_ext)
{
    y_ext      = AxisExtent{};
    bool has_y = false;

    double current_xoff = 0.0;
    double current_yoff = 0.0;

    auto consume_xy = [&](const data::SampleView& xd,
                          const data::SampleView& yd,
                          double                  x_origin = 0.0,
                          double                  y_origin = 0.0)
    {
        const size_t n = std::min(xd.size(), yd.size());
        for (size_t i = 0; i < n; ++i)
        {
            const double x = xd[i] + x_origin + current_xoff;
            const double y = yd[i] + y_origin + current_yoff;
            if (!std::isfinite(x) || !std::isfinite(y) || x < window_min || x > window_max)
                continue;
            y_ext.consume(y);
            has_y = true;
        }
    };

    // Ascending x: the points [lo, hi) of the window, without looking at each.
    auto consume_sorted = [&](size_t n, auto&& x_at, auto&& y_bounds)
    {
        const auto position = [&](auto&& before)
        {
            size_t lo = 0;
            for (size_t hi = n; lo < hi;)
            {
                const size_t mid = lo + (hi - lo) / 2;
                if (before(x_at(mid) + current_xoff))
                    lo = mid + 1;
                else
                    hi = mid;
            }
            return lo;
        };
        const size_t lo = position([&](double x) { return x < window_min; });
        const size_t hi = position([&](double x) { return x <= window_max; });
        if (lo >= hi)
            return;
        const data::Bounds b = y_bounds(lo, hi);
        consume_bounds(b, y_ext, current_yoff);
        has_y = has_y || b.has;
    };
    auto consume_points = [&](const auto& s)
    {
        const detail::SeriesColumns& c = s.columns();
        if (c.x_sorted())
            consume_sorted(
                c.point_count(),
                [&](size_t i) { return c.x()[i]; },
                [&](size_t lo, size_t hi) { return c.y_bounds(current_yoff, lo, hi); });
        else
            consume_xy(c.x(), c.y());
    };

    auto consume_stems = [&](const StemSeries& stem)
    {
        const auto   xd = stem.stem_x();
        const auto   yd = stem.stem_y();
        const size_t n  = std::min(xd.size(), yd.size());
        for (size_t i = 0; i < n; ++i)
        {
            if (!std::isfinite(xd[i]) || !std::isfinite(yd[i]))
                continue;
            const double abs_x = static_cast<double>(xd[i]) + current_xoff;
            if (abs_x < window_min || abs_x > window_max)
                continue;
            y_ext.consume(static_cast<double>(yd[i]) + current_yoff);
            consume_finite_value(stem.baseline(), y_ext, current_yoff);
            has_y = true;
        }
    };

    const bool include_hidden = autoscale_includes_hidden(series);
    for (const auto& s : series)
    {
        if (!s || s->excluded_from_autoscale())
            continue;
        if (!include_hidden && !s->visible())
            continue;
        current_xoff = s->x_offset();
        current_yoff = s->y_offset();
        if (auto* ls = dynamic_cast<const LineSeries*>(s.get()))
            consume_points(*ls);
        if (auto* ss = dynamic_cast<const ScatterSeries*>(s.get()))
            consume_points(*ss);
        if (auto* bp = dynamic_cast<const BoxPlotSeries*>(s.get()))
            consume_xy(bp->x_data(), bp->y_data());
        if (auto* vn = dynamic_cast<const ViolinSeries*>(s.get()))
            consume_xy(vn->x_data(), vn->y_data());
        if (auto* hs = dynamic_cast<const HistogramSeries*>(s.get()))
            consume_xy(hs->x_data(), hs->y_data());
        if (auto* bs = dynamic_cast<const BarSeries*>(s.get()))
            consume_xy(bs->x_data(), bs->y_data());
        if (auto* band = dynamic_cast<const BandSeries*>(s.get()))
        {
            consume_xy(band->x_values(), band->lower_values());
            consume_xy(band->x_values(), band->upper_values());
        }
        if (auto* stem = dynamic_cast<const StemSeries*>(s.get()))
            consume_stems(*stem);
        if (auto* sh = dynamic_cast<const ShapeSeries*>(s.get()))
            consume_xy(sh->x_data(), sh->y_data(), sh->x_origin(), sh->y_origin());
        if (auto* cs = dynamic_cast<const ChunkedLineSeries*>(s.get()))
        {
            using detail::StoredSamples;
            if (cs->x_is_sorted())
                consume_sorted(
                    cs->point_count(),
                    [&](size_t i) { return cs->x_at(i); },
                    [&](size_t lo, size_t hi) { return StoredSamples::y_bounds(*cs, lo, hi); });
            else
                consume_xy(StoredSamples::x(*cs), StoredSamples::y(*cs));
        }
    }

    return has_y;
}

// Log axes cannot show non-positive limits (e.g. a user xlim(0, 100)): clamp
// the lower limit to the smallest positive datum so ticks, rendering and
// interaction all agree on one valid range.
static AxisLimits sanitize_limits(ScaleType scale, AxisLimits lim, const AxisExtent& data)
{
    if (!is_log_scale(scale) || (lim.min > 0.0 && lim.max > 0.0))
        return lim;
    return sanitize_log_limits(scale, lim, data.has_positive() ? data.min_pos : 0.0);
}

static AxisExtent to_extent(const double (&v)[3])
{
    AxisExtent e;
    e.min     = v[0];
    e.max     = v[1];
    e.min_pos = v[2];
    return e;
}

// ─── Bar layout (Axes::bar_mode()) ──────────────────────────────────────────

// Gap between neighbouring bars of a group, as a fraction of a slot.
static constexpr float BAR_GROUP_GAP = 0.1f;

// Offsets of a bar series along its category and value axes: logical value =
// stored float + offset (Series::x_offset()/y_offset(), as drawn and autoscaled).
static double bar_category_offset(const BarSeries& b)
{
    return b.orientation() == BarOrientation::Vertical ? b.x_offset() : b.y_offset();
}

static double bar_value_offset(const BarSeries& b)
{
    return b.orientation() == BarOrientation::Vertical ? b.y_offset() : b.x_offset();
}

// Side-by-side layout of the series that share a bar position (in logical,
// offset-applied coordinates) with another series; the others keep the
// plain layout.
static void layout_grouped_bars(const std::vector<BarSeries*>& bars)
{
    std::map<double, int> users;   // logical position -> number of series with a bar there
    for (const BarSeries* b : bars)
    {
        const double     off = bar_category_offset(*b);
        std::set<double> own;
        for (float p : b->bar_positions())
            if (std::isfinite(p))
                own.insert(static_cast<double>(p) + off);
        for (double p : own)
            ++users[p];
    }

    std::vector<BarSeries*> group;
    for (BarSeries* b : bars)
    {
        const double off    = bar_category_offset(*b);
        const bool   shared = std::any_of(b->bar_positions().begin(),
                                        b->bar_positions().end(),
                                        [&](float p)
                                        {
                                            const auto it =
                                                users.find(static_cast<double>(p) + off);
                                            return it != users.end() && it->second > 1;
                                        });
        if (shared)
            group.push_back(b);
        else
            b->reset_layout();
    }
    if (group.size() < 2)
    {
        for (BarSeries* b : group)
            b->reset_layout();
        return;
    }

    float width = 0.0f;
    for (const BarSeries* b : group)
        width = std::max(width, b->bar_width());
    const float slot = width / static_cast<float>(group.size());
    for (size_t k = 0; k < group.size(); ++k)
    {
        const float offset = -0.5f * width + slot * (static_cast<float>(k) + 0.5f);
        group[k]->set_layout(offset, slot * (1.0f - BAR_GROUP_GAP), {}, false, std::nullopt);
    }
}

// Stacked layout: each bar starts where the bars of the earlier series at the
// same logical position end.  Positive and negative values stack separately,
// both from the first series' baseline.  Stacking runs in logical
// (offset-applied) coordinates; each series stores its bases relative to its
// own value offset.
static void layout_stacked_bars(const std::vector<BarSeries*>& bars)
{
    if (bars.size() < 2)
    {
        for (BarSeries* b : bars)
            b->reset_layout();
        return;
    }
    const BarSeries& first = *bars.front();
    const double     origin =
        static_cast<double>(first.baseline()) + bar_value_offset(first);   // logical
    struct Stack
    {
        double   top;
        uint8_t* outermost = nullptr;   // `covered` of the bar that ends there
    };
    std::map<double, std::pair<Stack, Stack>> stacks;   // position -> {positive, negative}
    std::vector<std::vector<uint8_t>>         covered(bars.size());
    std::vector<std::vector<float>>           all_bases(bars.size());
    for (size_t k = 0; k < bars.size(); ++k)
    {
        const BarSeries*    b          = bars[k];
        const double        cat_off    = bar_category_offset(*b);
        const double        val_off    = bar_value_offset(*b);
        const auto&         pos        = b->bar_positions();
        const auto&         h          = b->bar_heights();
        const size_t        n          = std::min(pos.size(), h.size());
        const float         own_origin = static_cast<float>(origin - val_off);
        std::vector<float>& bases      = all_bases[k];
        bases.assign(n, own_origin);
        covered[k].assign(n, 0);
        for (size_t i = 0; i < n; ++i)
        {
            if (!std::isfinite(pos[i]))
                continue;
            auto& at = stacks
                           .try_emplace(static_cast<double>(pos[i]) + cat_off,
                                        Stack{origin},
                                        Stack{origin})
                           .first->second;
            if (!std::isfinite(h[i]))
            {
                bases[i] = static_cast<float>(at.first.top - val_off);
                continue;
            }
            Stack& stack = h[i] >= 0.0f ? at.first : at.second;
            bases[i]     = static_cast<float>(stack.top - val_off);
            if (h[i] == 0.0f)
                continue;
            stack.top += static_cast<double>(h[i]);
            if (stack.outermost)
                *stack.outermost = 1;
            stack.outermost = &covered[k][i];
        }
    }
    for (size_t k = 0; k < bars.size(); ++k)
        bars[k]->set_layout(0.0f,
                            -1.0f,
                            std::move(all_bases[k]),
                            true,
                            static_cast<float>(origin - bar_value_offset(*bars[k])),
                            std::move(covered[k]));
}

// Bars with their own bottoms start there, in every mode.
static void layout_own_bottoms(BarSeries& b)
{
    const double       off    = bar_value_offset(b);
    const size_t       n      = std::min(b.bar_positions().size(), b.bar_heights().size());
    const auto&        starts = b.bottoms();
    std::vector<float> bases(n, b.baseline());
    double             origin = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < std::min(n, starts.size()); ++i)
    {
        bases[i] = static_cast<float>(starts[i] - off);
        if (std::isfinite(starts[i]))
            origin = std::min(origin, starts[i] - off);
    }
    const float value_origin = std::isfinite(origin) ? static_cast<float>(origin) : b.baseline();
    b.set_layout(0.0f, -1.0f, std::move(bases), true, value_origin);
}

static void apply_bar_layout(BarMode mode, const std::vector<BarSeries*>& bars)
{
    for (BarOrientation o : {BarOrientation::Vertical, BarOrientation::Horizontal})
    {
        std::vector<BarSeries*> shown;
        for (BarSeries* b : bars)
        {
            if (b->orientation() != o)
                continue;
            if (!b->bottoms().empty())
                layout_own_bottoms(*b);
            else if (b->visible() && mode != BarMode::Overlay)
                shown.push_back(b);
            else
                b->reset_layout();
        }
        if (mode == BarMode::Grouped)
            layout_grouped_bars(shown);
        else if (mode == BarMode::Stacked)
            layout_stacked_bars(shown);
    }
}

void Axes::sync_bar_layout() const
{
    std::lock_guard         lock(bar_layout_mutex_);
    std::vector<BarSeries*> bars;
    auto                    make_key = [&]()
    {
        std::vector<std::uint64_t> key{static_cast<std::uint64_t>(bar_mode_)};
        for (const BarSeries* b : bars)
        {
            key.push_back(reinterpret_cast<std::uintptr_t>(b));
            key.push_back(b->change_generation());
            key.push_back(b->visible() ? 1 : 0);
        }
        return key;
    };
    for (const auto& s : series_)
        if (auto* b = dynamic_cast<BarSeries*>(s.get()))
            bars.push_back(b);
    if (bars.empty() && bar_layout_key_.size() <= 1)
        return;
    if (make_key() == bar_layout_key_)
        return;
    apply_bar_layout(bar_mode_, bars);
    // Keyed after applying: set_layout() bumps the generation of what it changed.
    bar_layout_key_ = make_key();
}

const Axes::DataExtentCache& Axes::data_extent_cached() const
{
    sync_bar_layout();
    if (extent_cache_.valid && detail::series_content_key_matches(extent_cache_.key, series_))
        return extent_cache_;
    auto key = detail::make_series_content_key(series_);

    AxisExtent x;
    AxisExtent y;
    data_extent_raw(series_, x, y);
    AxisExtent sx;
    AxisExtent sy;
    const bool include_hidden = autoscale_includes_hidden(series_);
    extent_cache_.states      = false;
    for (const auto& s : series_)
    {
        if (s && !s->excluded_from_autoscale() && (include_hidden || s->visible()))
            consume_sticky_extent(*s, sx, sy);
        if (dynamic_cast<const StateSeries*>(s.get()))
            extent_cache_.states = true;
    }
    extent_cache_.key   = std::move(key);
    extent_cache_.x[0]  = x.min;
    extent_cache_.x[1]  = x.max;
    extent_cache_.x[2]  = x.min_pos;
    extent_cache_.y[0]  = y.min;
    extent_cache_.y[1]  = y.max;
    extent_cache_.y[2]  = y.min_pos;
    extent_cache_.sx[0] = sx.min;
    extent_cache_.sx[1] = sx.max;
    extent_cache_.sx[2] = sx.min_pos;
    extent_cache_.sy[0] = sy.min;
    extent_cache_.sy[1] = sy.max;
    extent_cache_.sy[2] = sy.min_pos;
    extent_cache_.valid = true;
    return extent_cache_;
}

void Axes::refresh_live_cache() const
{
    if (live_cache_.valid && detail::series_content_key_matches(live_cache_.key, series_))
        return;
    live_cache_       = LiveWindowCache{};
    live_cache_.key   = detail::make_series_content_key(series_);
    live_cache_.valid = true;
}

std::optional<double> Axes::latest_data_x() const
{
    std::lock_guard lock(extent_mutex_);
    refresh_live_cache();
    if (!live_cache_.has_latest_x)
    {
        double latest_x = 0.0;
        if (latest_x_value(series_, latest_x))
            live_cache_.latest_x = latest_x;
        live_cache_.has_latest_x = true;
    }
    return live_cache_.latest_x;
}

bool Axes::windowed_y(double window_min, double window_max, double (&y)[3]) const
{
    std::lock_guard lock(extent_mutex_);
    refresh_live_cache();
    LiveWindowCache& c = live_cache_;
    if (!c.has_window || c.window_min != window_min || c.window_max != window_max)
    {
        AxisExtent ext;
        c.y_found    = windowed_y_extent(series_, window_min, window_max, ext);
        c.y[0]       = ext.min;
        c.y[1]       = ext.max;
        c.y[2]       = ext.min_pos;
        c.window_min = window_min;
        c.window_max = window_max;
        c.has_window = true;
    }
    std::copy(std::begin(c.y), std::end(c.y), std::begin(y));
    return c.y_found;
}

void Axes::group_extent(AxesShareGroup& g, bool x_axis, double (&ext)[3], double (&sticky)[3])
{
    std::lock_guard group_lock(g.mutex);
    const auto      each_key = [&g](auto&& use)
    {
        for (const Axes* m : g.members)
        {
            if (!use(reinterpret_cast<std::uintptr_t>(m)))
                return false;
            for (const auto& s : m->series_)
                if (!use(s ? s->change_generation() : 0)
                    || !use(detail::series_autoscale_flags(s.get())))
                    return false;
        }
        return true;
    };
    std::size_t at = 0;
    const bool  current =
        g.valid && each_key([&](std::uint64_t v) { return at < g.key.size() && g.key[at++] == v; })
        && at == g.key.size();
    if (current)
    {
        std::copy(std::begin(g.extent), std::end(g.extent), ext);
        std::copy(std::begin(g.sticky), std::end(g.sticky), sticky);
        return;
    }

    const AxisExtent empty;
    ext[0] = sticky[0] = empty.min;
    ext[1] = sticky[1] = empty.max;
    ext[2] = sticky[2] = empty.min_pos;
    for (const Axes* m : g.members)
    {
        std::lock_guard lock(m->extent_mutex_);
        const auto&     c = m->data_extent_cached();
        const double*   e = x_axis ? c.x : c.y;
        const double*   s = x_axis ? c.sx : c.sy;
        ext[0]            = std::min(ext[0], e[0]);
        ext[1]            = std::max(ext[1], e[1]);
        ext[2]            = std::min(ext[2], e[2]);
        sticky[0]         = std::min(sticky[0], s[0]);
        sticky[1]         = std::max(sticky[1], s[1]);
        sticky[2]         = std::min(sticky[2], s[2]);
    }
    g.key.clear();
    each_key(
        [&](std::uint64_t v)
        {
            g.key.push_back(v);
            return true;
        });
    std::copy(std::begin(ext), std::end(ext), g.extent);
    std::copy(std::begin(sticky), std::end(sticky), g.sticky);
    g.valid = true;
}

AxisLimits Axes::auto_limits(bool x_axis) const
{
    double ex[3];
    double ey[3];
    double esx[3];
    double esy[3];
    bool   strips = twin_ || twin_host_;   // or the other one of the two may have them
    {
        std::lock_guard lock(extent_mutex_);
        const auto&     c = data_extent_cached();
        strips            = strips || c.states;
        std::copy(std::begin(c.x), std::end(c.x), ex);
        std::copy(std::begin(c.y), std::end(c.y), ey);
        std::copy(std::begin(c.sx), std::end(c.sx), esx);
        std::copy(std::begin(c.sy), std::end(c.sy), esy);
    }
    // Shared axes autoscale to the data of the whole group.
    if (x_axis && x_shared())
        group_extent(*share_x_, true, ex, esx);
    if (!x_axis && y_shared())
        group_extent(*share_y_, false, ey, esy);
    AxisLimits xl;
    AxisLimits yl;
    data_extent_with_mode(to_extent(ex),
                          to_extent(ey),
                          to_extent(esx),
                          to_extent(esy),
                          autoscale_mode_,
                          xscale_,
                          yscale_,
                          xl,
                          yl);
    if (x_axis)
        return xl;
    if (!y_shared())
        return strips ? with_strip_room(*this, yl) : yl;
    AxisLimits widest = yl;
    for (const Axes* m : share_y_->members)
        widest.min = std::min(widest.min, with_strip_room(*m, yl).min);
    return widest;
}

AxisLimits Axes::x_limits() const
{
    const AxisLimits lim = x_limits_unclamped();
    if (!is_log_scale(xscale_))
        return lim;
    std::lock_guard lock(extent_mutex_);
    return sanitize_limits(xscale_, lim, to_extent(data_extent_cached().x));
}

AxisLimits Axes::y_limits() const
{
    const AxisLimits lim = y_limits_unclamped();
    if (!is_log_scale(yscale_))
        return lim;
    std::lock_guard lock(extent_mutex_);
    return sanitize_limits(yscale_, lim, to_extent(data_extent_cached().y));
}

AxisLimits Axes::x_limits_unclamped() const
{
    if (presented_buffer_following_ && presented_buffer_seconds_.has_value()
        && presented_buffer_seconds_.value() > 0.0f)
    {
        if (const auto head = presented_buffer_head())
            return {*head - static_cast<double>(presented_buffer_seconds_.value()), *head};
    }

    if (xlim_.has_value() || autoscale_mode_ == AutoscaleMode::Manual)
        return xlim_.value_or(AxisLimits{0.0, 1.0});
    return auto_limits(true);
}

bool Axes::fitted_y_limits(const AxisLimits& x, AxisLimits& y, bool strip_room) const
{
    const auto [lo, hi] = std::minmax(x.min, x.max);
    std::lock_guard lock(extent_mutex_);
    sync_bar_layout();
    refresh_live_cache();
    LiveWindowCache& c = live_cache_;
    if (!c.has_fit || c.fit_x.min != lo || c.fit_x.max != hi || c.fit_mode != autoscale_mode_
        || c.fit_scale != yscale_)
    {
        c.fit_found = detail::fitted_y_in(*this, lo, hi, c.fit);
        c.fit_x     = {lo, hi};
        c.fit_mode  = autoscale_mode_;
        c.fit_scale = yscale_;
        c.has_fit   = true;
    }
    // The room for strips depends on more: the height of the plot, and the other axis.
    if (c.fit_found)
        y = strip_room ? with_strip_room(*this, c.fit) : c.fit;
    return c.fit_found;
}

// The automatic y range while keep_y_fitted() is on.
AxisLimits Axes::kept_y_fit() const
{
    std::optional<AxisLimits> all;
    const auto                each = [this](const auto& f)
    {
        f(*this);
        if (share_y_)
            for (const Axes* m : share_y_->members)
                if (m != this)
                    f(*m);
    };
    each(
        [&all](const Axes& m)
        {
            AxisLimits y;
            if (m.fitted_y_limits(m.x_limits(), y, false))
                all = all ? AxisLimits{std::min(all->min, y.min), std::max(all->max, y.max)} : y;
        });
    AxisLimits y = all ? *all : auto_limits(false);
    if (all)   // the strips of each stand below the data of all
        each([&](const Axes& m) { y.min = std::min(y.min, with_strip_room(m, *all).min); });
    if (fitted_y_reversed_)
        std::swap(y.min, y.max);
    return y;
}

AxisLimits Axes::y_limits_unclamped() const
{
    if (keep_y_fitted_)
        return held_fitted_y_ ? *held_fitted_y_ : kept_y_fit();

    if (ylim_.has_value() || autoscale_mode_ == AutoscaleMode::Manual)
        return ylim_.value_or(AxisLimits{0.0, 1.0});

    if (presented_buffer_seconds_.has_value() && presented_buffer_seconds_.value() > 0.0f)
    {
        double window_min  = 0.0;
        double window_max  = 0.0;
        bool   have_window = false;

        if (presented_buffer_following_)
        {
            if (const auto head = presented_buffer_head())
            {
                window_max  = *head;
                window_min  = window_max - static_cast<double>(presented_buffer_seconds_.value());
                have_window = true;
            }
        }
        else if (xlim_.has_value())
        {
            window_min  = xlim_->min;
            window_max  = xlim_->max;
            have_window = true;
        }

        if (have_window)
        {
            double y[3];
            if (windowed_y(window_min, window_max, y))
            {
                return with_strip_room(*this,
                                       finalize_extent(to_extent(y),
                                                       autoscale_mode_ != AutoscaleMode::Tight,
                                                       yscale_));
            }
        }
    }

    return auto_limits(false);
}

void Axes::auto_fit()
{
    xlim_.reset();
    ylim_.reset();
    if (twin_)
        twin_->ylim_.reset();
    if (share_x_)
    {
        for (Axes* m : share_x_->members)
            m->xlim_.reset();
    }
    if (share_y_)
    {
        for (Axes* m : share_y_->members)
            m->ylim_.reset();
    }
}

void Axes::set_topic_auto_zoom(bool enabled)
{
    topic_auto_zoom_ = enabled;
    if (!enabled)
    {
        last_auto_xlim_.reset();
        last_auto_ylim_.reset();
    }
}

void Axes::topic_auto_zoom_tick()
{
    if (!topic_auto_zoom_)
        return;

    // ── Step 0: defer to presented-buffer follow ────────────────────────────
    //
    // While the axes follows a live presented buffer, x_limits() ignores
    // xlim_ and slides with every sample, and y_limits() already autoscales Y
    // over the visible window.  Auto-zoom would misread each slide as a user
    // override and leave its own stale ylim_ frozen, so hand control over to
    // the follow logic and release any limits this tick installed.
    if (presented_buffer_following_ && presented_buffer_seconds_.has_value()
        && presented_buffer_seconds_.value() > 0.0f)
    {
        auto same = [](const std::optional<AxisLimits>& a, const std::optional<AxisLimits>& b)
        { return a.has_value() && b.has_value() && a->min == b->min && a->max == b->max; };
        if (same(xlim_, last_auto_xlim_))
            xlim_.reset();
        if (same(ylim_, last_auto_ylim_))
            ylim_.reset();
        topic_auto_zoom_ = false;
        last_auto_xlim_.reset();
        last_auto_ylim_.reset();
        return;
    }

    // ── Step 1: detect user override ────────────────────────────────────────
    //
    // If the limits we set on the previous tick no longer match the current
    // ones (i.e. user panned/zoomed/typed an explicit range), disable
    // auto-zoom so the user's view is preserved.
    const AxisLimits cur_x = x_limits();
    const AxisLimits cur_y = y_limits();

    if (last_auto_xlim_.has_value() && last_auto_ylim_.has_value())
    {
        const AxisLimits& lx    = *last_auto_xlim_;
        const AxisLimits& ly    = *last_auto_ylim_;
        const double      eps_x = std::max(std::abs(lx.max - lx.min), 1.0) * 1e-9;
        const double      eps_y = std::max(std::abs(ly.max - ly.min), 1.0) * 1e-9;
        const bool        y_moved =
            !keep_y_fitted_
            && (std::abs(cur_y.min - ly.min) > eps_y || std::abs(cur_y.max - ly.max) > eps_y);
        if (std::abs(cur_x.min - lx.min) > eps_x || std::abs(cur_x.max - lx.max) > eps_x || y_moved)
        {
            topic_auto_zoom_ = false;
            last_auto_xlim_.reset();
            last_auto_ylim_.reset();
            return;
        }
    }

    // ── Step 2: recompute auto-fit limits from current data ────────────────
    //
    // Fit directly from the data rather than via x_limits()/y_limits(): those
    // return a fixed [0,1] fallback in Manual mode instead of the data extent.
    // Manual axes get the default padded fit.
    const AutoscaleMode fit_mode =
        autoscale_mode_ == AutoscaleMode::Manual ? AutoscaleMode::Padded : autoscale_mode_;
    AxisLimits new_x;
    AxisLimits new_y;
    {
        std::lock_guard lock(extent_mutex_);
        const auto&     ext = data_extent_cached();
        data_extent_with_mode(to_extent(ext.x),
                              to_extent(ext.y),
                              to_extent(ext.sx),
                              to_extent(ext.sy),
                              fit_mode,
                              xscale_,
                              yscale_,
                              new_x,
                              new_y);
    }

    if (!std::isfinite(new_x.min) || !std::isfinite(new_x.max) || !std::isfinite(new_y.min)
        || !std::isfinite(new_y.max))
    {
        // Degenerate; keep the previous limits and try again next frame.
        return;
    }

    new_y = with_strip_room(*this, new_y);
    xlim_ = new_x;
    if (!keep_y_fitted_)
        ylim_ = new_y;
    last_auto_xlim_ = new_x;
    last_auto_ylim_ = new_y;

    if (event_system_)
        event_system_->axes_limits_changed().emit(
            {this, new_x.min, new_x.max, new_y.min, new_y.max});
}

// --- Tick generation ---
// Linear ticks and their labels come from core/axis_ticks.cpp.

// Format a tick value smartly: use enough decimal digits so that ticks at
// the given spacing are distinguishable.  Falls back to scientific notation
// when the offset is large relative to the spacing (deep-zoom regime).
static std::string format_tick_value(double value, double spacing)
{
    // Snap near-zero to exactly zero
    if (std::abs(value) < spacing * 1e-6)
    {
        return "0";
    }

    double abs_val     = std::abs(value);
    double abs_spacing = std::abs(spacing);

    // How many significant digits do we need?
    // We need enough digits to distinguish value from value±spacing.
    // digits_needed = ceil(-log10(spacing)) + 1, but at least 1.
    int digits_after_decimal = 0;
    if (abs_spacing > 0 && std::isfinite(abs_spacing))
    {
        digits_after_decimal = static_cast<int>(std::ceil(-std::log10(abs_spacing))) + 1;
        if (digits_after_decimal < 0)
            digits_after_decimal = 0;
    }

    // If the absolute value is much larger than the spacing, we need
    // scientific/engineering notation to show the difference.
    // e.g. value=7.9000012, spacing=1e-6 → need "7.9000012" not "7.9"
    int total_sig_digits = 0;
    if (abs_val > 0 && abs_spacing > 0)
    {
        // Total significant digits = log10(abs_val / abs_spacing) + 1
        total_sig_digits = static_cast<int>(std::ceil(std::log10(abs_val / abs_spacing))) + 2;
        if (total_sig_digits < 4)
            total_sig_digits = 4;
        if (total_sig_digits > 15)
            total_sig_digits = 15;
    }
    else
    {
        total_sig_digits = 6;
    }

    // Use fixed notation if it results in a reasonable string,
    // otherwise switch to scientific notation.  The 1e12 bound keeps
    // epoch-scale timestamps (~1.7e9) in plain fixed notation like
    // PlotJuggler/rqt instead of scientific notation.
    if (digits_after_decimal <= 9 && abs_val < 1e12 && abs_val >= 0.001)
    {
        // Fixed notation with enough decimals
        std::string str = std::format("{:.{}f}", value, digits_after_decimal);
        // Trim trailing zeros after decimal point, but keep at least
        // min_digits digits so all ticks at this spacing have consistent
        // digit counts (e.g. "6.0819710" stays, not "6.081971").
        int min_digits = 0;
        if (abs_spacing > 0 && std::isfinite(abs_spacing))
        {
            min_digits = static_cast<int>(std::ceil(-std::log10(abs_spacing)));
            if (min_digits < 0)
                min_digits = 0;
        }
        auto dot_pos = str.find('.');
        if (dot_pos != std::string::npos)
        {
            size_t current_decimals = str.size() - dot_pos - 1;
            while (current_decimals > static_cast<size_t>(min_digits) && str.back() == '0')
            {
                str.pop_back();
                current_decimals--;
            }
            if (str.back() == '.')
                str.pop_back();
        }
        return str;
    }

    // Scientific notation with enough significant digits
    return std::format("{:.{}e}", value, total_sig_digits - 1);
}

// Plain-number range of log tick labels, as exponents of the base:
// 0.0001 .. 10000 on Log10, 1/16 .. 65536 on Log2.
static bool log_tick_plain(double base, int e)
{
    return base == 10.0 ? (e >= -4 && e <= 4) : (e >= -4 && e <= 16);
}

static std::string log_tick_superscript(int e)
{
    static constexpr const char* DIGITS[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
    std::string out;
    if (e < 0)
        out += "⁻";
    for (char c : std::to_string(std::abs(e)))
        out += DIGITS[c - '0'];
    return out;
}

// Label for base^e on a log axis.  `plain` is decided once per axis (every
// labelled power inside the plain range) so one axis never mixes "10000"
// with an exponent form: either all plain numbers ("0.01", "1", "100") or all
// powers ("10⁻⁶", "10⁰", "10⁶" / "2⁻¹⁸", "2⁰").
static std::string format_log_tick(double base, int e, bool plain)
{
    if (!plain)
        return (base == 10.0 ? "10" : "2") + log_tick_superscript(e);
    const double v = std::pow(base, static_cast<double>(e));
    if (e >= 0)
        return std::format("{:.0f}", v);
    // 10^-e and 2^-e need exactly -e decimals.
    return std::format("{:.{}f}", v, -e);
}

// Logarithmic ticks at integer powers of `base` within [lo, hi] (both > 0).
// Wide ranges step over decades so at most ~8 labels appear; ranges holding
// fewer than two powers fall back to ordinary "nice" ticks, which still read
// correctly on the log axis.
static TickResult generate_log_ticks(double                   lo,
                                     double                   hi,
                                     double                   base,
                                     const LinearTickOptions& opt)
{
    TickResult result;
    if (hi < lo)
        std::swap(lo, hi);
    if (!(lo > 0.0) || !(hi > lo) || !std::isfinite(hi))
    {
        const double v = lo > 0.0 ? lo : 1.0;
        result.positions.push_back(v);
        result.labels.push_back(format_tick_value(v, v * 0.1));
        return result;
    }

    const double log_base = std::log(base);
    const double a_lo     = std::log(lo) / log_base;
    const double a_hi     = std::log(hi) / log_base;
    // Tolerance so a limit sitting exactly on a power still gets its tick.
    constexpr double EPS  = 1e-9;
    const int        e_lo = static_cast<int>(std::ceil(a_lo - EPS));
    // 2^1023 is the last power of two in a double.
    const int e_hi = std::min(static_cast<int>(std::floor(a_hi + EPS)),
                              std::numeric_limits<double>::max_exponent - 1);

    if (e_hi - e_lo + 1 < 2)
    {
        const TickResult lin = generate_linear_ticks(lo, hi, opt);
        for (size_t i = 0; i < lin.positions.size(); ++i)
        {
            if (lin.positions[i] > 0.0)
            {
                result.positions.push_back(lin.positions[i]);
                result.labels.push_back(lin.labels[i]);
            }
        }
        result.offset_label = lin.offset_label;
        if (result.positions.empty())
        {
            result.positions.push_back(lo);
            result.labels.push_back(format_tick_value(lo, hi - lo));
        }
        return result;
    }

    constexpr int MAX_LOG_TICKS = 8;
    const int     n_powers      = e_hi - e_lo + 1;
    const int     stride        = (n_powers + MAX_LOG_TICKS - 1) / MAX_LOG_TICKS;
    // Align strided ticks to multiples of the stride so they include 10^0.
    int first = e_lo;
    if (stride > 1)
    {
        const int rem = ((e_lo % stride) + stride) % stride;
        if (rem != 0)
            first += stride - rem;
    }
    bool plain = true;
    for (int e = first; e <= e_hi; e += stride)
        plain = plain && log_tick_plain(base, e);
    for (int e = first; e <= e_hi; e += stride)
    {
        result.positions.push_back(std::pow(base, static_cast<double>(e)));
        result.labels.push_back(format_log_tick(base, e, plain));
    }
    return result;
}

// Positions of category-like series (box, violin, bar) along one axis.
// `along_x` selects vertical categories (box, violin, vertical bars) or
// horizontal bars.  Sets `any` when such a series is present.
static std::vector<double> category_positions(const std::vector<std::unique_ptr<Series>>& series,
                                              bool                                        along_x,
                                              bool&                                       any)
{
    std::vector<double> out;
    any = false;
    for (const auto& s : series)
    {
        if (!s || !s->visible())
            continue;
        const double offset = along_x ? s->x_offset() : s->y_offset();
        if (along_x)
        {
            if (const auto* box = dynamic_cast<const BoxPlotSeries*>(s.get()))
            {
                any = true;
                for (const float p : box->positions())
                    out.push_back(p + offset);
            }
            else if (const auto* vio = dynamic_cast<const ViolinSeries*>(s.get()))
            {
                any = true;
                for (const auto& v : vio->violins())
                    out.push_back(v.x_position + offset);
            }
        }
        if (const auto* bar = dynamic_cast<const BarSeries*>(s.get()))
        {
            if ((bar->orientation() == BarOrientation::Vertical) == along_x)
            {
                any = true;
                for (const float p : bar->bar_positions())
                    out.push_back(p + offset);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    // Ticks sit exactly on categories only when every category is an integer
    // (grouped bars at 0.8 / 1.2 get ordinary integer-step ticks instead).
    for (double v : out)
    {
        if (!std::isfinite(v) || v != std::round(v))
            return {};
    }
    return out;
}

// One tick per named bar category (BarSeries::categories()) along one axis,
// labelled with the category name.  nullopt when no visible bar series on that
// axis has names.  Names that would collide are thinned to every k-th one.
static std::optional<TickResult> named_category_ticks(
    const std::vector<std::unique_ptr<Series>>& series,
    bool                                        along_x,
    AxisLimits                                  lim,
    double                                      axis_px)
{
    std::vector<std::pair<double, std::string>> cats;
    for (const auto& s : series)
    {
        if (const auto* img = dynamic_cast<const ImageSeries*>(s.get()); img && img->visible())
        {
            // One tick per named column / row, at the cell centre.
            const auto&  names = along_x ? img->x_categories() : img->y_categories();
            const size_t n     = along_x ? img->cols() : img->rows();
            for (size_t i = 0; i < names.size() && i < n; ++i)
            {
                double cx = 0.0;
                double cy = 0.0;
                img->cell_center(along_x ? i : 0, along_x ? 0 : i, cx, cy);
                cats.emplace_back(along_x ? cx : cy, names[i]);
            }
            continue;
        }
        const auto* bar = dynamic_cast<const BarSeries*>(s.get());
        if (!bar || !bar->visible() || bar->categories().empty()
            || (bar->orientation() == BarOrientation::Vertical) != along_x)
            continue;
        const auto& pos   = bar->bar_positions();
        const auto& names = bar->categories();
        for (size_t i = 0; i < pos.size() && i < names.size(); ++i)
            cats.emplace_back(
                static_cast<double>(pos[i]) + (along_x ? bar->x_offset() : bar->y_offset()),
                names[i]);
    }
    if (cats.empty())
        return std::nullopt;
    std::stable_sort(cats.begin(),
                     cats.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    cats.erase(std::unique(cats.begin(),
                           cats.end(),
                           [](const auto& a, const auto& b) { return a.first == b.first; }),
               cats.end());

    double lo = lim.min;
    double hi = lim.max;
    if (hi < lo)
        std::swap(lo, hi);
    const double tol = (hi - lo) * 1e-9;
    TickResult   all;
    for (const auto& [p, name] : cats)
    {
        if (p >= lo - tol && p <= hi + tol)
        {
            all.positions.push_back(p);
            all.labels.push_back(name);
        }
    }
    if (all.positions.size() < 2 || !(hi > lo))
        return all;

    // Thin out names that would overlap: x labels sit side by side, y labels
    // are stacked one text row apart.
    double gap = std::numeric_limits<double>::max();
    for (size_t i = 1; i < all.positions.size(); ++i)
        gap = std::min(gap, all.positions[i] - all.positions[i - 1]);
    const double px     = axis_px > 1.0 ? axis_px : DEFAULT_TICK_AXIS_PX;
    const double gap_px = gap * px / (hi - lo);
    double       need   = CATEGORY_ROW_PX;
    if (along_x)
    {
        float w = 0.0f;
        for (const auto& l : all.labels)
            w = std::max(w, inter_text_width(l, TICK_LABEL_FONT_PX));
        need = static_cast<double>(w) + TICK_LABEL_GAP_PX;
    }
    if (gap_px >= need)
        return all;
    // Zoomed far out, only the first name is left.  There k no longer fits in a
    // size_t, and a stride of 0 would never end.
    size_t stride = all.positions.size();
    if (gap_px * static_cast<double>(stride) > need)
        stride = static_cast<size_t>(std::ceil(need / gap_px));
    TickResult thinned;
    for (size_t i = 0; i < all.positions.size(); i += stride)
    {
        thinned.positions.push_back(all.positions[i]);
        thinned.labels.push_back(all.labels[i]);
    }
    return thinned;
}

static LinearTickOptions tick_options(const std::vector<std::unique_ptr<Series>>& series,
                                      bool                                        along_x,
                                      double                                      axis_px)
{
    LinearTickOptions opt;
    opt.axis_px             = axis_px;
    opt.target_px           = along_x ? X_TICK_TARGET_PX : Y_TICK_TARGET_PX;
    opt.labels_side_by_side = along_x;
    opt.categories          = category_positions(series, along_x, opt.integer_steps);
    return opt;
}

// Sqrt axes get nice data values placed at their square-root positions
// (generate_sqrt_ticks), labelled in data units.
// Fixed ticks inside the limits; labels as given or formatted at the tick spacing.
// Decimals that write every position exactly (1, 2.5, 3.14: two), or -1 when
// that takes more than nine (thirds): then the spacing decides.
static int decimals_for(const std::vector<double>& positions, double spacing)
{
    double scale = 1.0;
    for (int d = 0; d <= 9; ++d, scale *= 10.0)
    {
        if (std::all_of(positions.begin(),
                        positions.end(),
                        [&](double v)
                        {
                            const double noise = std::max(spacing * 1e-9, std::abs(v) * 1e-15);
                            return std::abs(v - std::round(v * scale) / scale) <= noise;
                        }))
            return d;
    }
    return -1;
}

static TickResult fixed_ticks(const TickResult& manual,
                              AxisLimits        lim,
                              bool              datetime,
                              const TimeZone*   zone)
{
    TickResult   out;
    const auto&  pos     = manual.positions;
    const bool   own     = manual.labels.size() == pos.size();
    const double lo      = std::min(lim.min, lim.max);
    const double hi      = std::max(lim.min, lim.max);
    const double eps     = (hi - lo) * 1e-9;
    double       spacing = hi - lo;
    for (size_t i = 1; i < pos.size(); ++i)
        if (const double d = std::abs(pos[i] - pos[i - 1]); d > 0.0)
            spacing = std::min(spacing, d);
    for (size_t i = 0; i < pos.size(); ++i)
    {
        if (!std::isfinite(pos[i]) || pos[i] < lo - eps || pos[i] > hi + eps)
            continue;
        out.positions.push_back(pos[i]);
        if (own)
            out.labels.push_back(manual.labels[i]);
    }
    if (own || out.positions.empty())
        return out;
    if (datetime)
        return label_datetime_ticks(std::move(out.positions), lim.max < lim.min, zone);

    const int decimals = decimals_for(out.positions, spacing);
    for (double v : out.positions)
    {
        if (decimals < 0 || v == 0.0 || std::abs(v) >= 1e12)
            out.labels.push_back(format_tick_value(v, spacing));
        else
            out.labels.push_back(format_tick_label(v, TickFormat{0.0, 0, decimals}));
    }
    return out;
}

static TickResult make_manual_ticks(std::vector<double> positions, std::vector<std::string> labels)
{
    TickResult t;
    if (labels.size() != positions.size())
        labels.clear();
    t.positions = std::move(positions);
    t.labels    = std::move(labels);
    return t;
}

void Axes::xticks(std::vector<double> positions, std::vector<std::string> labels)
{
    manual_xticks_ = make_manual_ticks(std::move(positions), std::move(labels));
}

void Axes::yticks(std::vector<double> positions, std::vector<std::string> labels)
{
    manual_yticks_ = make_manual_ticks(std::move(positions), std::move(labels));
}

static TickResult make_ticks(const std::vector<std::unique_ptr<Series>>& series,
                             bool                                        along_x,
                             AxisLimits                                  lim,
                             double                                      axis_px,
                             ScaleType                                   scale,
                             bool                                        datetime,
                             const TimeZone*                             zone,
                             std::vector<std::uint64_t>&                 whole)
{
    if (scale == ScaleType::Linear)
    {
        if (auto named = named_category_ticks(series, along_x, lim, axis_px))
            return std::move(*named);
    }
    auto opt = tick_options(series, along_x, axis_px);
    if (is_log_scale(scale))
        return generate_log_ticks(lim.min, lim.max, log_scale_base(scale), opt);
    if (is_sqrt_scale(scale))
        return generate_sqrt_ticks(lim.min, lim.max, opt);
    if (datetime)
        return generate_datetime_ticks(lim.min, lim.max, opt, zone);
    // Values that are all whole numbers have no ticks between them.  Between the points
    // of a line there are such values: 0, 1 and 2 alone are too few ticks for one.
    const double px   = axis_px > 1.0 ? axis_px : DEFAULT_TICK_AXIS_PX;
    const double step = std::abs(lim.max - lim.min) * opt.target_px / px;   // the preferred one
    if (!along_x && !opt.integer_steps && step < 4.0)
    {
        const auto values = detail::whole_values(series, whole);
        opt.whole_numbers = values == detail::WholeValues::None   ? 0
                            : values == detail::WholeValues::Only ? 2
                                                                  : 4;
    }
    return generate_linear_ticks(lim.min, lim.max, opt);
}

// The names of the strips at the height of their rows, for a plot with nothing else.
static TickResult state_ticks(const Axes& axes, AxisLimits lim)
{
    TickResult      ticks;
    const Rect&     vp    = axes.viewport();
    const ScaleType scale = axes.yscale();
    const double    lo    = to_axis_space(scale, lim.min);
    const double    hi    = to_axis_space(scale, lim.max);
    for (const StateStrip& strip : state_strips(axes))
    {
        const double down = (strip.row.y + strip.row.h * 0.5 - vp.y) / vp.h;
        ticks.positions.push_back(from_axis_space(scale, hi - down * (hi - lo)));
        ticks.labels.push_back(strip.series->label());
    }
    return ticks;
}

TickResult Axes::ticks_of(bool x_axis) const
{
    const AxisLimits lim      = x_axis ? x_limits() : y_limits();
    const bool       datetime = x_axis ? x_datetime_ : y_datetime_;
    if (const auto& manual = x_axis ? manual_xticks_ : manual_yticks_)
        return fixed_ticks(*manual, lim, datetime, date_zone_);
    if (!x_axis && only_state_strips(*this))
        return state_ticks(*this, lim);
    // The distances between ticks are for labels at text scale 1.
    const double    axis_px = (x_axis ? viewport_.w : viewport_.h) / text_scale_;
    const ScaleType scale   = x_axis ? xscale_ : yscale_;

    std::lock_guard lock(tick_mutex_);
    TickCache&      c     = tick_cache_[x_axis ? 0 : 1];
    const auto      label = tick_label_style();
    const int       style = static_cast<int>(label.format) * 256 + label.decimal_separator;
    if (c.valid && c.limits.min == lim.min && c.limits.max == lim.max && c.axis_px == axis_px
        && c.scale == scale && c.datetime == datetime && c.zone == date_zone_ && c.style == style
        && detail::series_content_key_matches(c.content, series_))
        return c.ticks;
    c.content  = detail::make_series_content_key(series_);
    c.limits   = lim;
    c.axis_px  = axis_px;
    c.scale    = scale;
    c.datetime = datetime;
    c.zone     = date_zone_;
    c.style    = style;
    c.ticks    = make_ticks(series_, x_axis, lim, axis_px, scale, datetime, date_zone_, c.whole);
    c.valid    = true;
    return c.ticks;
}

TickResult Axes::compute_x_ticks() const
{
    return ticks_of(true);
}

TickResult Axes::compute_y_ticks() const
{
    return ticks_of(false);
}

}   // namespace spectra
