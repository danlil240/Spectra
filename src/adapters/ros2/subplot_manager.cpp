// SubplotManager — implementation.
//
// See subplot_manager.hpp for design notes.

#include "subplot_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <span>
#include <spectra/color.hpp>
#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include "ui/theme/theme.hpp"
#endif

#include "plot_series_pruning.hpp"

namespace
{
constexpr size_t CUSTOM_AXES_MAX_POINTS = 100'000;

// Legend label of a series: the custom label (or the default one) plus the
// scale / offset suffix.
std::string compose_label(const spectra::adapters::ros2::SeriesTransform& transform,
                          const std::string&                              default_label)
{
    const std::string& base =
        transform.custom_label.empty() ? default_label : transform.custom_label;
    return base + transform.label_suffix();
}

// The stored samples of a series with the offsets they are relative to.
struct SavedSeriesData
{
    std::vector<float> x;
    std::vector<float> y;
    double             x_offset{0.0};
    double             y_offset{0.0};
};

SavedSeriesData save_series_data(const spectra::LineSeries& series)
{
    const auto xs = series.x_data();
    const auto ys = series.y_data();
    return {{xs.begin(), xs.end()}, {ys.begin(), ys.end()}, series.x_offset(), series.y_offset()};
}

void restore_series_data(spectra::LineSeries& series, const SavedSeriesData& data)
{
    series.x_offset(data.x_offset);
    series.y_offset(data.y_offset);
    series.set_x(std::span<const float>(data.x));
    series.set_y(std::span<const float>(data.y));
}
}   // namespace

// AxisLinkManager lives under src/ui/data/ — included here (not in the public
// header) so that adapter users don't need src/ui on their include path.
#include "ui/data/axis_link.hpp"
#include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// SeriesTransform
// ---------------------------------------------------------------------------

std::string scale_offset_suffix(double scale, double offset)
{
    std::string suffix;
    if (scale != 1.0)
        suffix += std::format(" x {:g}", scale);
    if (offset > 0.0)
        suffix += std::format(" + {:g}", offset);
    else if (offset < 0.0)
        suffix += std::format(" - {:g}", -offset);
    return suffix;
}

double SeriesTransform::scale() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return scale_;
}

double SeriesTransform::offset() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return offset_;
}

bool SeriesTransform::identity() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return scale_ == 1.0 && offset_ == 0.0;
}

std::string SeriesTransform::label_suffix() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return scale_offset_suffix(scale_, offset_);
}

void SeriesTransform::append(spectra::LineSeries& series, double x, double raw)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const double                y = raw * scale_ + offset_;
    precision_.note_y(y);
    series.append(x, y);
}

void SeriesTransform::assign_data(spectra::LineSeries&    series,
                                  std::span<const double> x,
                                  std::span<const double> raw_y)
{
    const size_t        count = std::min(x.size(), raw_y.size());
    std::vector<double> ys(count);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < count; ++i)
            ys[i] = raw_y[i] * scale_ + offset_;
    }
    series.set_x(x.first(count));
    series.set_y(std::span<const double>(ys));
}

bool SeriesTransform::rescale(spectra::LineSeries& series, double scale, double offset)
{
    if (!std::isfinite(scale) || scale == 0.0 || !std::isfinite(offset))
        return false;

    std::lock_guard<std::mutex> lock(mutex_);
    if (scale == scale_ && offset == offset_)
        return true;

    // Fold in what the executor thread has queued (it cannot queue more while
    // the mutex is held), then rewrite every buffered sample.  The copy is
    // needed because set_y() may replace the vector the span points into.
    series.commit_pending();
    const std::span<const float> current = series.y_data();
    if (!current.empty())
    {
        std::vector<double> rewritten(current.size());
        for (size_t i = 0; i < current.size(); ++i)
        {
            const double presented = series.y_offset() + static_cast<double>(current[i]);
            rewritten[i]           = (presented - offset_) / scale_ * scale + offset;
        }
        series.set_y(std::span<const double>(rewritten));
    }

    scale_  = scale;
    offset_ = offset;
    return true;
}

void SeriesTransform::assign(double scale, double offset)
{
    if (!std::isfinite(scale) || scale == 0.0 || !std::isfinite(offset))
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    scale_  = scale;
    offset_ = offset;
}

// ---------------------------------------------------------------------------
// Constructor / Destructor
// ---------------------------------------------------------------------------

SubplotManager::SubplotManager(Ros2Bridge&          bridge,
                               MessageIntrospector& intr,
                               int                  rows,
                               int                  cols,
                               spectra::Figure*     external_figure)
    : bridge_(bridge), intr_(intr), rows_(rows < 1 ? 1 : rows), cols_(cols < 1 ? 1 : cols)
{
    if (external_figure)
    {
        figure_ = external_figure;
    }
    else
    {
        // Create the shared Figure with default size.
        spectra::FigureConfig cfg;
        cfg.width  = 1280;
        cfg.height = static_cast<uint32_t>(720 * rows_ / std::max(1, cols_));
        if (cfg.height < 400)
            cfg.height = 400;

        owned_figure_ = std::make_unique<spectra::Figure>(cfg);
        figure_       = owned_figure_.get();
    }

    if (figure_)
    {
        auto& style              = figure_->style();
        style.margin_left        = 52.0f;
        style.margin_right       = 14.0f;
        style.margin_top         = 24.0f;
        style.margin_bottom      = 40.0f;
        style.subplot_hgap       = 20.0f;
        style.subplot_vgap       = 24.0f;
        style.min_subplot_height = 100.0f;
        hide_figure_legend();
        // Night-theme bg_canvas fallback until apply_plot_theme() runs on first draw.
        style.background = spectra::Color(0.075f, 0.125f, 0.196f, 1.0f);
    }

    // Pre-create all subplot Axes so they exist in the figure's axes_ list.
    // This also sets the figure's grid_rows_ / grid_cols_ to the final values.
    const int n = rows_ * cols_;
    for (int i = 1; i <= n; ++i)
        figure_->subplot(rows_, cols_, i);

    // Create the AxisLinkManager.
    link_manager_ = std::make_unique<spectra::AxisLinkManager>();

    // Initialise the slots vector — one SlotEntry per grid cell.
    // SlotEntry is non-copyable (unique_ptr member), so emplace_back each entry.
    slots_.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        slots_.emplace_back();
        slots_.back().slot = i + 1;
        // Axes pointer — pre-created above, index i corresponds to subplot(rows,cols,i+1).
        slots_.back().axes = figure_->axes()[static_cast<size_t>(i)].get();
        slots_.back().axes->presented_buffer(static_cast<float>(scroll_window_s_));
    }
}

void SubplotManager::hide_figure_legend()
{
    // The series rows in each plot's header are the legend (name, value, range, visibility,
    // colour).  A second one inside the axes would sit on top of the header text and, when it
    // does not fit, take a strip from the right of some plots only, so that plots of one column
    // end up with different widths and their time axes do not line up.
    if (!figure_)
        return;
    figure_->legend().visible  = false;
    figure_->legend().position = spectra::LegendPosition::None;
}

void SubplotManager::apply_plot_theme()
{
    if (!figure_)
        return;
    plot_theme_applied_ = true;

    auto& style              = figure_->style();
    style.margin_left        = 52.0f;
    style.margin_right       = 14.0f;
    style.margin_top         = 24.0f;
    style.margin_bottom      = 40.0f;
    style.subplot_hgap       = 20.0f;
    style.subplot_vgap       = 24.0f;
    style.min_subplot_height = 100.0f;
    hide_figure_legend();

#ifdef SPECTRA_USE_IMGUI
    const auto& th   = ui::theme();
    style.background = spectra::Color(th.bg_canvas.r, th.bg_canvas.g, th.bg_canvas.b, 1.0f);

    const spectra::Color tick_color(th.tick_label.r, th.tick_label.g, th.tick_label.b, 1.0f);
    for (const auto& ax_ptr : figure_->axes())
    {
        if (!ax_ptr)
            continue;
        ax_ptr->grid(true);
        ax_ptr->show_border(true);
        auto& axis_style       = ax_ptr->axis_style();
        axis_style.tick_color  = tick_color;
        axis_style.label_color = tick_color;
        axis_style.grid_color  = {0.0f, 0.0f, 0.0f, 0.0f};
    }
#else
    style.background = spectra::Color(0.075f, 0.125f, 0.196f, 1.0f);
#endif
}

void SubplotManager::detach_external_figure()
{
    if (owned_figure_)
        return;

    for (auto& se : slots_)
    {
        if (se.direct_ctx)
            se.direct_ctx->active.store(false, std::memory_order_release);

        if (se.subscriber)
        {
            se.subscriber->stop();
            se.subscriber.reset();
        }

        for (auto& es : se.extra_series)
        {
            if (es->direct_ctx)
                es->direct_ctx->active.store(false, std::memory_order_release);
            if (es->subscriber)
            {
                es->subscriber->stop();
                es->subscriber.reset();
            }
            if (es->expression)
                stop_expression_inputs(*es);
            es->series = nullptr;
        }

        se.extra_series.clear();
        se.series = nullptr;
        se.axes   = nullptr;
        se.topic.clear();
        se.field_path.clear();
        se.type_name.clear();
        se.extractor_id     = -1;
        se.samples_received = 0;
        se.auto_fitted      = false;
        se.drain_buf.clear();
        se.direct_ctx.reset();
    }
}

SubplotManager::~SubplotManager()
{
    // When bound to an external Figure (spectra-ros main canvas), that figure
    // can be destroyed by WindowManager before RosAppShell shutdown runs.
    if (!owned_figure_)
    {
        detach_external_figure();
        return;
    }

    clear();
}

// ---------------------------------------------------------------------------
// Grid helpers
// ---------------------------------------------------------------------------

int SubplotManager::index_of(int row, int col) const
{
    if (row < 1 || row > rows_ || col < 1 || col > cols_)
        return -1;
    return (row - 1) * cols_ + col;
}

// ---------------------------------------------------------------------------
// Plot management
// ---------------------------------------------------------------------------

SubplotHandle SubplotManager::add_plot(int                slot,
                                       const std::string& topic,
                                       const std::string& field_path,
                                       const std::string& type_name,
                                       size_t             buffer_depth)
{
    SubplotHandle bad;
    bad.slot = -1;

    if (slot < 1 || slot > capacity())
        return bad;
    if (topic.empty() || field_path.empty())
        return bad;

    // Resolve message type.
    std::string resolved_type = type_name;
    if (resolved_type.empty())
    {
        resolved_type = detect_type(topic);
        if (resolved_type.empty())
            return bad;
    }

    SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];

    // Check if this exact topic:field is already in the slot.
    if (se.topic == topic && se.field_path == field_path)
        return bad;   // already plotting this
    for (const auto& es : se.extra_series)
    {
        if (es->topic == topic && es->field_path == field_path)
            return bad;
    }

    // If the slot already has a primary series, add as extra.
    if (!se.topic.empty() && se.series != nullptr)
    {
        if (se.axis_mode == AxisMode::CustomAxes)
            return bad;

        auto entry        = std::make_unique<SeriesEntry>();
        entry->topic      = topic;
        entry->field_path = field_path;
        entry->type_name  = resolved_type;
        if (initial_transform_)
            entry->transform->assign(initial_transform_->first, initial_transform_->second);

        std::string lbl        = topic + "/" + field_path;
        const int   color_slot = next_color_slot();
        entry->color_index     = static_cast<size_t>(color_slot);

        spectra::LineSeries& ls = se.axes->line();
        ls.label(lbl);
        ls.set_auto_color_index(color_slot);
        ls.width(3.0f);
        entry->series = &ls;

        // Configure the live subscription (none in bag mode).
        if (!start_live_extra(se, *entry, buffer_depth))
            return bad;

        SubplotHandle h;
        h.slot       = slot;
        h.topic      = topic;
        h.field_path = field_path;
        h.axes       = se.axes;
        h.series     = entry->series;
        h.transform  = entry->transform;

        se.extra_series.push_back(std::move(entry));

        // Update labels to reflect the slot state.
        update_slot_labels(se);

        rebuild_x_links();
        notify_bag_series(se, topic, field_path);
        return h;
    }

    // Primary series (slot was empty).
    // If there was a previous subscription, stop it.
    if (se.subscriber)
    {
        se.subscriber->stop();
        se.subscriber.reset();
    }

    se.topic        = topic;
    se.field_path   = field_path;
    se.type_name    = resolved_type;
    se.buffer_depth = buffer_depth;
    se.transform    = std::make_shared<SeriesTransform>();
    if (initial_transform_)
        se.transform->assign(initial_transform_->first, initial_transform_->second);

    // Clear any stale series data.
    if (se.series)
    {
        se.axes->clear_series();
        se.series = nullptr;
    }

    // Build the label.
    std::string lbl = topic + "/" + field_path;

    // Add a LineSeries to the subplot axes.
    const int color_slot    = next_color_slot();
    se.color_index          = static_cast<size_t>(color_slot);
    spectra::LineSeries& ls = se.axes->line();
    ls.label(lbl);
    ls.set_auto_color_index(color_slot);
    ls.width(3.0f);
    se.series = &ls;

    // Reset auto-fit state.
    se.samples_received = 0;
    se.auto_fitted      = false;

    std::string error;
    if (!configure_slot_axes(slot, AxisMode::TimeSeries, AXIS_SOURCE_TIME, field_path, &error))
        return bad;

    // Re-link X axes across all active slots.
    rebuild_x_links();
    notify_bag_series(se, topic, field_path);

    SubplotHandle h;
    h.slot       = slot;
    h.topic      = topic;
    h.field_path = field_path;
    h.axes       = se.axes;
    h.series     = se.series;
    h.transform  = se.transform;
    return h;
}

SubplotHandle SubplotManager::add_plot(int                row,
                                       int                col,
                                       const std::string& topic,
                                       const std::string& field_path,
                                       const std::string& type_name,
                                       size_t             buffer_depth)
{
    return add_plot(index_of(row, col), topic, field_path, type_name, buffer_depth);
}

// ---------------------------------------------------------------------------
// Live subscriptions and bag mode
// ---------------------------------------------------------------------------

bool SubplotManager::live_enabled() const
{
    return !bag_mode_ && bridge_.is_ok();
}

bool SubplotManager::start_live_extra(SlotEntry& se, SeriesEntry& entry, size_t buffer_depth)
{
    if (!live_enabled())
        return true;

    auto      sub = std::make_unique<GenericSubscriber>(*bridge_.hub(),
                                                   entry.topic,
                                                   entry.type_name,
                                                   intr_,
                                                   buffer_depth);
    const int eid = sub->add_field(entry.field_path);
    if (eid < 0)
        return false;
    sub->set_field_time_source(eid, se.time_source);

    // Thread-safe series + direct-write callback.
    entry.series->set_thread_safe(true);
    entry.direct_ctx   = std::make_unique<DirectWriteContext>();
    entry.extractor_id = eid;

    auto*      ctx     = entry.direct_ctx.get();
    auto*      origin  = &shared_time_origin_;
    auto*      has_o   = &has_shared_origin_;
    auto*      series  = entry.series;
    auto*      data_cb = &on_data_cb_;
    const int  slot_id = se.slot;
    const auto xf      = entry.transform;
    sub->set_field_callback(
        eid,
        [ctx, origin, has_o, series, xf, data_cb, slot_id](double t_sec, double val)
        {
            if (!ctx->active.load(std::memory_order_acquire))
                return;
            if (!*has_o)
            {
                *origin = t_sec;
                *has_o  = true;
            }
            const double t_rel = SeriesPrecision::time_x(t_sec - *origin);
            xf->append(*series, t_rel, val);
            ctx->samples_written.fetch_add(1, std::memory_order_relaxed);

            if (*data_cb)
                (*data_cb)(slot_id, t_sec, val);
        });

    // Started last: the hub may deliver the kept message of a latched topic at once.
    if (!sub->start())
    {
        entry.direct_ctx.reset();
        entry.extractor_id = -1;
        entry.series->set_thread_safe(false);
        return false;
    }
    entry.subscriber = std::move(sub);
    return true;
}

void SubplotManager::stop_live_subscriptions(SlotEntry& se)
{
    // Silence every executor-thread callback first, then stop them one by one.
    for (auto& es : se.extra_series)
    {
        if (es->direct_ctx)
            es->direct_ctx->active.store(false, std::memory_order_release);
    }
    if (se.direct_ctx)
        se.direct_ctx->active.store(false, std::memory_order_release);

    if (se.subscriber)
    {
        se.subscriber->stop();
        se.subscriber.reset();
    }
    for (auto& es : se.extra_series)
    {
        if (es->subscriber)
        {
            es->subscriber->stop();
            es->subscriber.reset();
        }
        if (es->expression)
            stop_expression_inputs(*es);
    }

    // No callback can run any more: the contexts and the series' thread-safe
    // mode can go.
    se.direct_ctx.reset();
    se.extractor_id   = -1;
    se.x_extractor_id = -1;
    se.y_extractor_id = -1;
    if (se.series)
        se.series->set_thread_safe(false);
    for (auto& es : se.extra_series)
    {
        es->direct_ctx.reset();
        es->extractor_id = -1;
        if (es->series)
            es->series->set_thread_safe(false);
    }
}

void SubplotManager::restart_live_subscriptions(SlotEntry& se)
{
    // A plot made only of expression series has no primary series.
    if (se.series && !se.topic.empty())
    {
        // A plot made by add_plot() names its field only in field_path.
        if (se.axis_mode == AxisMode::TimeSeries && se.y_field_path.empty())
            se.y_field_path = se.field_path;

        std::string error;
        rebuild_primary_slot_subscription(se, se.buffer_depth, &error);
    }

    for (auto& es : se.extra_series)
    {
        if (!es->series)
            continue;
        if (es->expression)
        {
            std::string error;
            start_expression_inputs(se, *es, se.buffer_depth, &error);
        }
        else
        {
            start_live_extra(se, *es, se.buffer_depth);
        }
    }
}

void SubplotManager::notify_bag_series(const SlotEntry&   se,
                                       const std::string& topic,
                                       const std::string& field)
{
    if (bag_mode_ && on_bag_series_)
        on_bag_series_(se.slot, topic, field, se.time_source);
}

void SubplotManager::set_bag_mode(bool enabled)
{
    if (bag_mode_ == enabled)
        return;
    bag_mode_ = enabled;

    for (auto& se : slots_)
    {
        if (!se.axes)
            continue;

        // The data was in the other time domain; the loader or the live
        // subscription refills the plot.
        se.bag_custom_x.clear();
        se.bag_custom_y.clear();
        se.bag_custom_has_x = false;
        se.bag_custom_has_y = false;

        if (enabled)
        {
            stop_live_subscriptions(se);
            clear_slot_data(se.slot);
        }
        else
        {
            clear_slot_data(se.slot);
            restart_live_subscriptions(se);
        }
        apply_slot_presented_buffer(se);
    }
    rebuild_x_links();
}

int SubplotManager::apply_bag_series(const std::string&      topic,
                                     const std::string&      field_path,
                                     TimeSource              time_source,
                                     std::span<const double> x,
                                     std::span<const double> y)
{
    if (!bag_mode_)
        return 0;

    const size_t count   = std::min(x.size(), y.size());
    int          updated = 0;
    for (auto& se : slots_)
    {
        if (!se.axes || se.time_source != time_source)
            continue;

        if (se.axis_mode == AxisMode::CustomAxes)
        {
            // Both fields come from the same messages, so the two loaded series
            // have one value per message and pair up by index.
            if (!se.series || se.topic != topic)
                continue;
            bool matched = false;
            if (field_path == se.y_field_path)
            {
                se.bag_custom_y.assign(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(count));
                se.bag_custom_has_y = true;
                matched             = true;
                if (se.x_field_path == AXIS_SOURCE_TIME)
                {
                    se.bag_custom_x.assign(x.begin(),
                                           x.begin() + static_cast<std::ptrdiff_t>(count));
                    se.bag_custom_has_x = true;
                }
            }
            if (field_path == se.x_field_path)
            {
                se.bag_custom_x.assign(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(count));
                se.bag_custom_has_x = true;
                matched             = true;
            }
            if (matched && se.bag_custom_has_x && se.bag_custom_has_y)
            {
                const size_t n = std::min(se.bag_custom_x.size(), se.bag_custom_y.size());
                se.transform->assign_data(*se.series,
                                          std::span<const double>(se.bag_custom_x.data(), n),
                                          std::span<const double>(se.bag_custom_y.data(), n));
                se.samples_received = n;
                se.auto_fitted      = n > 0;
                ++updated;
            }
            continue;
        }

        if (se.series && se.topic == topic && se.field_path == field_path)
        {
            se.transform->assign_data(*se.series, x, y);
            se.samples_received = count;
            se.auto_fitted      = count > 0;
            ++updated;
        }
        for (auto& es : se.extra_series)
        {
            if (es->expression && es->series)
            {
                // The loaded series of one input; the expression is computed
                // once all its inputs are in.
                bool  matched = false;
                auto& rt      = *es->expression;
                for (size_t v = 0; v < rt.inputs.size(); ++v)
                {
                    if (rt.inputs[v].topic != topic || rt.inputs[v].field_path != field_path)
                        continue;
                    auto& in = rt.bag[v];
                    in.t.assign(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(count));
                    in.v.assign(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(count));
                    in.loaded = true;
                    matched   = true;
                }
                if (matched && fill_expression_from_bag(*es))
                    ++updated;
                continue;
            }
            if (es->series && es->topic == topic && es->field_path == field_path)
            {
                es->transform->assign_data(*es->series, x, y);
                es->samples_received = count;
                es->auto_fitted      = count > 0;
                ++updated;
            }
        }
    }
    return updated;
}

// ---------------------------------------------------------------------------
// Expression series
// ---------------------------------------------------------------------------

std::string SeriesEntry::default_label() const
{
    if (expression)
        return expression->label.empty() ? expression->series.expression() : expression->label;
    return field_path.empty() ? topic : topic + "/" + field_path;
}

void SubplotManager::remove_line_series(SlotEntry& se, spectra::LineSeries* line)
{
    if (!se.axes || !line)
        return;
    const auto& all_series = se.axes->series();
    for (size_t i = 0; i < all_series.size(); ++i)
    {
        if (all_series[i].get() == line)
        {
            se.axes->remove_series(i);
            return;
        }
    }
}

bool SubplotManager::start_expression_inputs(SlotEntry&   se,
                                             SeriesEntry& entry,
                                             size_t       buffer_depth,
                                             std::string* error)
{
    auto& rt = *entry.expression;
    stop_expression_inputs(entry);
    if (!live_enabled())
        return true;

    const auto fail = [&](std::string message)
    {
        if (error)
            *error = std::move(message);
        stop_expression_inputs(entry);
        return false;
    };

    // One subscription per topic: a message is deserialized once for all the
    // fields the expression reads from it.
    for (size_t v = 0; v < rt.inputs.size(); ++v)
    {
        const ExpressionInput& in = rt.inputs[v];

        std::string type = in.type_name.empty() ? detect_type(in.topic) : in.type_name;
        if (type.empty())
            return fail("The type of " + in.topic + " is not known yet.");

        ExpressionRuntime::Source* src = nullptr;
        for (auto& candidate : rt.sources)
        {
            if (candidate.topic == in.topic && candidate.type_name == type)
            {
                src = &candidate;
                break;
            }
        }
        if (!src)
        {
            rt.sources.emplace_back();
            src             = &rt.sources.back();
            src->topic      = in.topic;
            src->type_name  = type;
            src->subscriber = std::make_unique<GenericSubscriber>(*bridge_.hub(),
                                                                  in.topic,
                                                                  type,
                                                                  intr_,
                                                                  buffer_depth);
        }

        const int eid = src->subscriber->add_field(in.field_path);
        if (eid < 0)
            return fail("Cannot read " + in.field_path + " of " + in.topic + ".");
        src->subscriber->set_field_time_source(eid, se.time_source);
        src->input_index.push_back(v);
        src->extractor_id.push_back(eid);
    }

    for (auto& src : rt.sources)
    {
        if (!src.subscriber->start())
            return fail("Cannot subscribe to " + src.topic + ".");
    }
    rt.drain.resize(MAX_DRAIN_PER_POLL);
    return true;
}

void SubplotManager::stop_expression_inputs(SeriesEntry& entry)
{
    if (!entry.expression)
        return;
    for (auto& src : entry.expression->sources)
    {
        if (src.subscriber)
            src.subscriber->stop();
    }
    entry.expression->sources.clear();
}

void SubplotManager::reset_expression(SeriesEntry& entry)
{
    if (!entry.expression)
        return;
    entry.expression->series.reset();
    for (auto& in : entry.expression->bag)
    {
        in.t.clear();
        in.v.clear();
        in.loaded = false;
    }
    entry.samples_received = 0;
    entry.auto_fitted      = false;
}

bool SubplotManager::poll_expression(SlotEntry& se, SeriesEntry& entry)
{
    auto& rt = *entry.expression;
    if (rt.sources.empty() || !entry.series)
        return false;

    // Everything that arrived since the last frame goes in before anything is
    // evaluated, so the time order across the topics is respected.
    for (auto& src : rt.sources)
    {
        if (!src.subscriber || !src.subscriber->is_running())
            continue;
        for (size_t k = 0; k < src.input_index.size(); ++k)
        {
            const int    eid = src.extractor_id[k];
            const size_t n   = src.subscriber->pop_bulk(eid, rt.drain.data(), rt.drain.size());
            for (size_t i = 0; i < n; ++i)
            {
                rt.series.push(src.input_index[k],
                               static_cast<double>(rt.drain[i].timestamp_ns) * 1e-9,
                               rt.drain[i].value);
            }
        }
    }

    std::vector<ExpressionPoint> points;
    rt.series.evaluate_pending(points);
    if (points.empty())
        return false;

    const double origin = shared_time_origin_;
    for (const auto& pt : points)
    {
        entry.transform->append(*entry.series, SeriesPrecision::time_x(pt.t - origin), pt.value);
        if (on_data_cb_)
            on_data_cb_(se.slot, pt.t, pt.value);
    }
    entry.samples_received += points.size();
    entry.auto_fitted = (entry.samples_received >= auto_fit_samples_);
    return true;
}

bool SubplotManager::fill_expression_from_bag(SeriesEntry& entry)
{
    auto& rt = *entry.expression;
    if (!entry.series || rt.bag.empty())
        return false;
    for (const auto& in : rt.bag)
    {
        if (!in.loaded)
            return false;
    }

    std::vector<ExpressionSeries::InputSeries> inputs;
    inputs.reserve(rt.bag.size());
    for (const auto& in : rt.bag)
        inputs.push_back({std::span<const double>(in.t), std::span<const double>(in.v)});

    std::vector<ExpressionPoint> points;
    rt.series.evaluate_series(inputs, points);

    std::vector<double> x;
    std::vector<double> y;
    x.reserve(points.size());
    y.reserve(points.size());
    for (const auto& pt : points)
    {
        x.push_back(pt.t);
        y.push_back(pt.value);
    }
    entry.transform->assign_data(*entry.series, x, y);
    entry.samples_received = points.size();
    entry.auto_fitted      = !points.empty();
    return true;
}

void SubplotManager::notify_bag_expression(const SlotEntry& se, SeriesEntry& entry)
{
    if (!entry.expression)
        return;
    // The loaded inputs are dropped: the series is computed again once every
    // input has arrived (a source or time-source change reloads them all).
    for (auto& in : entry.expression->bag)
    {
        in.t.clear();
        in.v.clear();
        in.loaded = false;
    }
    for (const auto& in : entry.expression->inputs)
        notify_bag_series(se, in.topic, in.field_path);
}

int SubplotManager::add_expression_series(int                                 slot,
                                          const std::string&                  expression,
                                          const std::string&                  label,
                                          const std::vector<ExpressionInput>& inputs,
                                          std::string*                        error)
{
    const auto fail = [&](std::string message)
    {
        if (error)
            *error = std::move(message);
        return -1;
    };

    if (slot < 1 || slot > capacity())
        return fail("No such plot.");
    SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    if (!se.axes)
        return fail("No such plot.");
    if (se.axis_mode == AxisMode::CustomAxes)
        return fail("An XY plot cannot hold a computed series.");

    auto rt                      = std::make_unique<ExpressionRuntime>();
    rt->label                    = label;
    const CompileResult compiled = rt->series.compile(expression);
    if (!compiled.ok)
        return fail(compiled.error);
    if (rt->series.variables().empty())
        return fail("The expression needs at least one $variable.");

    // The inputs in the order of the expression's variables.
    for (const auto& variable : rt->series.variables())
    {
        const auto it =
            std::find_if(inputs.begin(),
                         inputs.end(),
                         [&](const ExpressionInput& in) { return in.variable == variable; });
        if (it == inputs.end() || it->topic.empty() || it->field_path.empty())
            return fail("No topic and field for " + variable + ".");
        rt->inputs.push_back(*it);
    }
    rt->bag.resize(rt->inputs.size());

    auto entry = std::make_unique<SeriesEntry>();

    // The key tells the series apart from its siblings; the legend shows its label.
    const std::string base_key = "= " + expression;
    std::string       key      = base_key;
    for (int n = 2;; ++n)
    {
        const bool taken = std::any_of(se.extra_series.begin(),
                                       se.extra_series.end(),
                                       [&](const auto& e) { return e->field_path == key; });
        if (!taken)
            break;
        key = base_key + " #" + std::to_string(n);
    }
    entry->field_path = key;
    entry->expression = std::move(rt);

    const int color_slot = next_color_slot();
    entry->color_index   = static_cast<size_t>(color_slot);

    spectra::LineSeries& ls = se.axes->line();
    ls.label(entry->default_label());
    ls.set_auto_color_index(color_slot);
    ls.width(3.0f);
    entry->series = &ls;

    std::string start_error;
    if (!start_expression_inputs(se, *entry, se.buffer_depth, &start_error))
    {
        remove_line_series(se, entry->series);
        return fail(start_error);
    }

    SeriesEntry& added = *entry;
    se.extra_series.push_back(std::move(entry));

    apply_slot_presented_buffer(se);
    update_slot_labels(se);
    rebuild_x_links();
    notify_bag_expression(se, added);

    return se.series_count() - 1;
}

std::vector<SubplotManager::ExpressionSeriesInfo> SubplotManager::expression_series() const
{
    std::vector<ExpressionSeriesInfo> result;
    for (const auto& se : slots_)
    {
        int index = se.topic.empty() ? 0 : 1;
        for (const auto& es : se.extra_series)
        {
            if (es->expression)
            {
                ExpressionSeriesInfo info;
                info.slot         = se.slot;
                info.series_index = index;
                info.expression   = es->expression->series.expression();
                info.label        = es->expression->label;
                info.inputs       = es->expression->inputs;
                info.entry        = es.get();
                info.line         = es->series;
                info.transform    = es->transform;
                result.push_back(std::move(info));
            }
            ++index;
        }
    }
    return result;
}

bool SubplotManager::remove_plot(int slot)
{
    if (slot < 1 || slot > capacity())
        return false;

    SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    if (!se.active() || (se.topic.empty() && se.extra_series.empty()))
        return false;

    // Stop every producer before releasing contexts or series.
    if (se.subscriber)
    {
        se.subscriber->stop();
        se.subscriber.reset();
    }
    for (auto& es : se.extra_series)
    {
        if (es->subscriber)
        {
            es->subscriber->stop();
            es->subscriber.reset();
        }
        if (es->expression)
            stop_expression_inputs(*es);
    }
    const bool had_extra_series = !se.extra_series.empty();
    se.extra_series.clear();

    // A plot made only of computed series has no primary series, but its
    // series are in the axes all the same.
    if (se.series || had_extra_series)
    {
        se.axes->clear_series();
        se.series = nullptr;
    }

    se.topic.clear();
    se.field_path.clear();
    se.type_name.clear();
    se.extractor_id     = -1;
    se.x_extractor_id   = -1;
    se.y_extractor_id   = -1;
    se.samples_received = 0;
    se.auto_fitted      = false;
    se.drain_buf.clear();
    se.x_drain_buf.clear();
    se.y_drain_buf.clear();
    se.manual_ylim.reset();
    se.direct_ctx.reset();
    se.transform = std::make_shared<SeriesTransform>();
    reset_slot_axis_config(se);
    apply_slot_presented_buffer(se);
    update_slot_labels(se);

    // Re-link (may have fewer active slots now).
    rebuild_x_links();

    return true;
}

bool SubplotManager::remove_series_from_slot(int                slot,
                                             const std::string& topic,
                                             const std::string& field_path)
{
    if (slot < 1 || slot > capacity())
        return false;

    SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];

    // Check extra series first.
    for (auto it = se.extra_series.begin(); it != se.extra_series.end(); ++it)
    {
        if ((*it)->topic == topic && (*it)->field_path == field_path)
        {
            if ((*it)->direct_ctx)
                (*it)->direct_ctx->active.store(false, std::memory_order_release);
            if ((*it)->expression)
                stop_expression_inputs(**it);
            if ((*it)->subscriber)
            {
                (*it)->subscriber->stop();
                (*it)->subscriber.reset();
            }
            // Remove the LineSeries from axes.
            const auto& all_series = se.axes->series();
            for (size_t i = 0; i < all_series.size(); ++i)
            {
                if (all_series[i].get() == (*it)->series)
                {
                    se.axes->remove_series(i);
                    break;
                }
            }
            se.extra_series.erase(it);
            update_slot_labels(se);
            return true;
        }
    }

    // Check primary series.
    if (!se.topic.empty() && se.topic == topic && se.field_path == field_path)
    {
        if (se.extra_series.empty())
        {
            // Only primary; full clear.
            return remove_plot(slot);
        }

        // Computed series cannot become the primary series (it is a field of a
        // topic): without another field to promote the plot keeps only them.
        const bool only_expressions =
            std::all_of(se.extra_series.begin(),
                        se.extra_series.end(),
                        [](const auto& e) { return e->expression != nullptr; });
        if (only_expressions)
        {
            if (se.direct_ctx)
                se.direct_ctx->active.store(false, std::memory_order_release);
            if (se.subscriber)
            {
                se.subscriber->stop();
                se.subscriber.reset();
            }
            remove_line_series(se, se.series);
            se.series = nullptr;
            se.topic.clear();
            se.field_path.clear();
            se.type_name.clear();
            se.extractor_id     = -1;
            se.x_extractor_id   = -1;
            se.y_extractor_id   = -1;
            se.samples_received = 0;
            se.auto_fitted      = false;
            se.drain_buf.clear();
            se.x_drain_buf.clear();
            se.y_drain_buf.clear();
            se.direct_ctx.reset();
            se.transform = std::make_shared<SeriesTransform>();
            se.axis_mode = AxisMode::TimeSeries;
            update_slot_labels(se);
            rebuild_x_links();
            return true;
        }

        // Promote the first field series among the extras.
        auto first_field = std::find_if(se.extra_series.begin(),
                                        se.extra_series.end(),
                                        [](const auto& e) { return e->expression == nullptr; });
        if (first_field != se.extra_series.begin())
            std::rotate(se.extra_series.begin(), first_field, first_field + 1);

        // Promote first extra to primary.  stop() waits for an in-flight callback, so
        // the series can be released afterwards.
        if (se.direct_ctx)
            se.direct_ctx->active.store(false, std::memory_order_release);
        if (se.subscriber)
            se.subscriber->stop();

        // Remove the primary LineSeries from axes.
        const auto& all_series = se.axes->series();
        for (size_t i = 0; i < all_series.size(); ++i)
        {
            if (all_series[i].get() == se.series)
            {
                se.axes->remove_series(i);
                break;
            }
        }

        auto& first         = se.extra_series.front();
        se.topic            = first->topic;
        se.field_path       = first->field_path;
        se.type_name        = first->type_name;
        se.series           = first->series;
        se.subscriber       = std::move(first->subscriber);
        se.extractor_id     = first->extractor_id;
        se.x_extractor_id   = -1;
        se.y_extractor_id   = first->extractor_id;
        se.samples_received = first->samples_received;
        se.auto_fitted      = first->auto_fitted;
        se.color_index      = first->color_index;
        se.transform        = first->transform;
        se.drain_buf        = std::move(first->drain_buf);
        se.x_drain_buf.clear();
        se.y_drain_buf.clear();
        se.direct_ctx   = std::move(first->direct_ctx);
        se.axis_mode    = AxisMode::TimeSeries;
        se.x_field_path = AXIS_SOURCE_TIME;
        se.y_field_path = se.field_path;
        se.extra_series.erase(se.extra_series.begin());
        update_slot_labels(se);
        return true;
    }

    return false;
}

void SubplotManager::clear()
{
    for (int i = 1; i <= capacity(); ++i)
        remove_plot(i);
}

bool SubplotManager::has_plot(int slot) const
{
    if (slot < 1 || slot > capacity())
        return false;
    const SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    return (!se.topic.empty() && se.series != nullptr) || !se.extra_series.empty();
}

int SubplotManager::active_count() const
{
    int count = 0;
    for (const auto& se : slots_)
    {
        if ((!se.topic.empty() && se.series != nullptr) || !se.extra_series.empty())
            ++count;
    }
    return count;
}

int SubplotManager::slot_series_count(int slot) const
{
    if (slot < 1 || slot > capacity())
        return 0;
    return slots_[static_cast<size_t>(slot - 1)].series_count();
}

const SeriesEntry* SubplotManager::slot_series(int slot, int series_idx) const
{
    if (slot < 1 || slot > capacity())
        return nullptr;
    const SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    if (series_idx < 0 || series_idx >= se.series_count())
        return nullptr;

    // Index 0 = the primary series (wrapped as a static local).
    if (series_idx == 0 && !se.topic.empty())
    {
        static thread_local SeriesEntry primary;
        primary.topic       = se.topic;
        primary.field_path  = se.field_path;
        primary.type_name   = se.type_name;
        primary.series      = se.series;
        primary.color_index = se.color_index;
        primary.transform   = se.transform;
        return &primary;
    }

    // Adjust index: if primary exists, extra starts at index 1.
    int extra_idx = se.topic.empty() ? series_idx : (series_idx - 1);
    if (extra_idx < 0 || extra_idx >= static_cast<int>(se.extra_series.size()))
        return nullptr;
    return se.extra_series[static_cast<size_t>(extra_idx)].get();
}

SubplotHandle SubplotManager::handle(int slot) const
{
    SubplotHandle bad;
    bad.slot = -1;

    if (slot < 1 || slot > capacity())
        return bad;

    const SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    if (!se.active() || se.topic.empty())
        return bad;

    SubplotHandle h;
    h.slot       = slot;
    h.topic      = se.topic;
    h.field_path = se.field_path;
    h.axes       = se.axes;
    h.series     = se.series;
    h.transform  = se.transform;
    return h;
}

std::vector<SubplotHandle> SubplotManager::handles() const
{
    std::vector<SubplotHandle> result;
    for (const auto& se : slots_)
    {
        if (!se.topic.empty() && se.series != nullptr)
        {
            SubplotHandle h;
            h.slot       = se.slot;
            h.topic      = se.topic;
            h.field_path = se.field_path;
            h.axes       = se.axes;
            h.series     = se.series;
            h.transform  = se.transform;
            result.push_back(h);
        }
        for (const auto& es : se.extra_series)
        {
            if (es->active())
            {
                SubplotHandle h;
                h.slot       = se.slot;
                h.topic      = es->topic;
                h.field_path = es->field_path;
                h.axes       = se.axes;
                h.series     = es->series;
                h.transform  = es->transform;
                result.push_back(h);
            }
        }
    }
    return result;
}

bool SubplotManager::slot_supports_custom_axes(int slot, std::string* reason_out) const
{
    const SlotEntry* se = slot_entry(slot);
    if (!se || !se->series || se->topic.empty())
    {
        if (reason_out)
            *reason_out = "Select a live plot first.";
        return false;
    }
    if (se->series_count() != 1)
    {
        if (reason_out)
            *reason_out = "Custom axes are available only for slots with a single live series from "
                          "one topic.";
        return false;
    }

    std::string resolved_type = se->type_name.empty() ? detect_type(se->topic) : se->type_name;
    const auto  numeric       = numeric_fields_for_type(resolved_type);
    if (numeric.empty())
    {
        if (reason_out)
            *reason_out = "No numeric fields are available for this topic type.";
        return false;
    }

    if (reason_out)
        reason_out->clear();
    return true;
}

std::vector<std::string> SubplotManager::slot_numeric_fields(int slot) const
{
    const SlotEntry* se = slot_entry(slot);
    if (!se)
        return {};
    const std::string resolved_type =
        se->type_name.empty() ? detect_type(se->topic) : se->type_name;
    return numeric_fields_for_type(resolved_type);
}

bool SubplotManager::configure_slot_axes(int                slot,
                                         AxisMode           mode,
                                         const std::string& x_field_path,
                                         const std::string& y_field_path,
                                         std::string*       error_out)
{
    SlotEntry* se = slot_entry(slot);
    if (!se || !se->series || se->topic.empty())
    {
        if (error_out)
            *error_out = "Select a live plot first.";
        return false;
    }

    const std::string resolved_type =
        se->type_name.empty() ? detect_type(se->topic) : se->type_name;
    if (resolved_type.empty())
    {
        if (error_out)
            *error_out = "Topic type could not be resolved.";
        return false;
    }

    const std::string desired_x = (mode == AxisMode::TimeSeries || x_field_path.empty())
                                      ? std::string(AXIS_SOURCE_TIME)
                                      : x_field_path;
    const std::string desired_y = y_field_path.empty() ? se->field_path : y_field_path;

    const bool live_path_ready =
        !live_enabled() || (se->subscriber != nullptr)
        || (se->axis_mode == AxisMode::TimeSeries && se->direct_ctx != nullptr)
        || (se->axis_mode == AxisMode::TimeSeries && se->extractor_id >= 0)
        || (se->axis_mode == AxisMode::CustomAxes && se->y_extractor_id >= 0);

    if (live_path_ready && se->axis_mode == mode && se->x_field_path == desired_x
        && se->y_field_path == desired_y && se->type_name == resolved_type)
    {
        if (error_out)
            error_out->clear();
        return true;
    }

    if (!validate_axis_config(*se, mode, resolved_type, desired_x, desired_y, error_out))
        return false;

    const auto old_type_name    = se->type_name;
    const auto old_field_path   = se->field_path;
    const auto old_axis_mode    = se->axis_mode;
    const auto old_x_field_path = se->x_field_path;
    const auto old_y_field_path = se->y_field_path;
    const bool old_thread_safe  = se->series->is_thread_safe();

    se->type_name    = resolved_type;
    se->field_path   = desired_y;
    se->axis_mode    = mode;
    se->x_field_path = desired_x;
    se->y_field_path = desired_y;

    if (!rebuild_primary_slot_subscription(*se, se->buffer_depth, error_out))
    {
        se->type_name    = old_type_name;
        se->field_path   = old_field_path;
        se->axis_mode    = old_axis_mode;
        se->x_field_path = old_x_field_path;
        se->y_field_path = old_y_field_path;
        se->series->set_thread_safe(old_thread_safe);
        return false;
    }

    se->samples_received = 0;
    se->auto_fitted      = false;
    se->manual_ylim.reset();
    se->drain_buf.clear();
    se->x_drain_buf.clear();
    se->y_drain_buf.clear();

    if (se->series)
    {
        se->series->set_x(std::span<const double>{});
        se->series->set_y(std::span<const double>{});
    }

    apply_slot_presented_buffer(*se);
    update_slot_labels(*se);
    rebuild_x_links();

    if (error_out)
        error_out->clear();
    return true;
}

// ---------------------------------------------------------------------------
// poll() — hot path (render thread, called every frame)
// ---------------------------------------------------------------------------

void SubplotManager::poll()
{
    const double wall_now = explicit_now_s_.value_or(bridge_.now_seconds());

    for (auto& se : slots_)
    {
        if (!se.active())
            continue;

        bool slot_received_new_data = false;

        // Establish shared time origin on first frame so all subplots are
        // synchronized and x-values use small relative seconds.
        if (!has_shared_origin_)
            set_shared_time_origin(wall_now);

        // -- Drain primary series --
        // TimeSeries keeps the existing direct-write path. CustomAxes uses
        // ring-buffer extraction so x/y can be paired from the same message.
        if (se.axis_mode == AxisMode::CustomAxes)
        {
            if (se.subscriber && se.subscriber->is_running() && se.y_extractor_id >= 0)
            {
                if (se.y_field_path.empty())
                    continue;

                if (se.x_field_path == AXIS_SOURCE_TIME)
                {
                    if (se.y_drain_buf.capacity() < MAX_DRAIN_PER_POLL)
                        se.y_drain_buf.resize(MAX_DRAIN_PER_POLL);

                    const size_t pending_y =
                        std::min(se.subscriber->pending(se.y_extractor_id), MAX_DRAIN_PER_POLL);
                    const size_t n = se.subscriber->pop_bulk(se.y_extractor_id,
                                                             se.y_drain_buf.data(),
                                                             pending_y);

                    if (n > 0)
                    {
                        for (size_t i = 0; i < n; ++i)
                        {
                            const FieldSample& y_s   = se.y_drain_buf[i];
                            const double       t_sec = static_cast<double>(y_s.timestamp_ns) * 1e-9;
                            se.transform->append(*se.series, t_sec, y_s.value);

                            if (on_data_cb_)
                                on_data_cb_(se.slot, t_sec, y_s.value);
                        }

                        se.samples_received += n;
                        se.auto_fitted         = (se.samples_received >= auto_fit_samples_);
                        slot_received_new_data = true;
                    }
                }
                else if (se.x_extractor_id >= 0)
                {
                    if (se.x_drain_buf.capacity() < MAX_DRAIN_PER_POLL)
                        se.x_drain_buf.resize(MAX_DRAIN_PER_POLL);
                    if (se.y_drain_buf.capacity() < MAX_DRAIN_PER_POLL)
                        se.y_drain_buf.resize(MAX_DRAIN_PER_POLL);

                    const size_t pending_x =
                        std::min(se.subscriber->pending(se.x_extractor_id), MAX_DRAIN_PER_POLL);
                    const size_t pending_y =
                        std::min(se.subscriber->pending(se.y_extractor_id), MAX_DRAIN_PER_POLL);
                    const size_t pair_count = std::min(pending_x, pending_y);
                    const size_t nx         = se.subscriber->pop_bulk(se.x_extractor_id,
                                                              se.x_drain_buf.data(),
                                                              pair_count);
                    const size_t ny         = se.subscriber->pop_bulk(se.y_extractor_id,
                                                              se.y_drain_buf.data(),
                                                              pair_count);
                    const size_t n          = std::min(nx, ny);

                    if (n > 0)
                    {
                        for (size_t i = 0; i < n; ++i)
                        {
                            const FieldSample& x_s   = se.x_drain_buf[i];
                            const FieldSample& y_s   = se.y_drain_buf[i];
                            const double       t_sec = static_cast<double>(y_s.timestamp_ns) * 1e-9;
                            se.transform->append(*se.series, x_s.value, y_s.value);

                            if (on_data_cb_)
                                on_data_cb_(se.slot, t_sec, y_s.value);
                        }

                        se.samples_received += n;
                        se.auto_fitted         = (se.samples_received >= auto_fit_samples_);
                        slot_received_new_data = true;
                    }
                }
            }
        }
        else if (se.direct_ctx)
        {
            // Commit pending data from the executor thread to the series.
            if (se.series)
                se.series->commit_pending();

            se.samples_received = se.direct_ctx->samples_written.load(std::memory_order_relaxed);
            se.auto_fitted      = (se.samples_received >= auto_fit_samples_);
            if (se.samples_received > 0)
                slot_received_new_data = true;
        }
        else if (se.subscriber && se.subscriber->is_running() && se.extractor_id >= 0)
        {
            if (se.drain_buf.capacity() < MAX_DRAIN_PER_POLL)
                se.drain_buf.resize(MAX_DRAIN_PER_POLL);

            const size_t pending =
                std::min(se.subscriber->pending(se.extractor_id), MAX_DRAIN_PER_POLL);
            const size_t n = se.subscriber->pop_bulk(se.extractor_id, se.drain_buf.data(), pending);

            if (n > 0)
            {
                const double origin = shared_time_origin_;
                for (size_t i = 0; i < n; ++i)
                {
                    const FieldSample& s     = se.drain_buf[i];
                    const double       t_sec = static_cast<double>(s.timestamp_ns) * 1e-9;
                    const double       t_rel = SeriesPrecision::time_x(t_sec - origin);
                    se.transform->append(*se.series, t_rel, s.value);

                    if (on_data_cb_)
                        on_data_cb_(se.slot, t_sec, s.value);
                }

                se.samples_received += n;
                se.auto_fitted         = (se.samples_received >= auto_fit_samples_);
                slot_received_new_data = true;
            }
        }

        // -- Drain extra series --
        for (auto& es : se.extra_series)
        {
            // A computed series is evaluated here, on the UI thread.
            if (es->expression)
            {
                if (poll_expression(se, *es))
                    slot_received_new_data = true;
                continue;
            }

            // Direct-write mode for extra series.
            if (es->direct_ctx)
            {
                if (es->series)
                    es->series->commit_pending();

                es->samples_received =
                    es->direct_ctx->samples_written.load(std::memory_order_relaxed);
                es->auto_fitted = (es->samples_received >= auto_fit_samples_);
                if (es->samples_received > 0)
                    slot_received_new_data = true;
                continue;
            }

            if (!es->subscriber || !es->subscriber->is_running() || es->extractor_id < 0)
                continue;

            if (es->drain_buf.capacity() < MAX_DRAIN_PER_POLL)
                es->drain_buf.reserve(MAX_DRAIN_PER_POLL);

            const size_t n = es->subscriber->pop_bulk(es->extractor_id,
                                                      es->drain_buf.data(),
                                                      MAX_DRAIN_PER_POLL);

            if (n > 0)
            {
                const double origin = shared_time_origin_;
                for (size_t i = 0; i < n; ++i)
                {
                    const FieldSample& s     = es->drain_buf[i];
                    const double       t_sec = static_cast<double>(s.timestamp_ns) * 1e-9;
                    const double       t_rel = SeriesPrecision::time_x(t_sec - origin);
                    es->transform->append(*es->series, t_rel, s.value);

                    if (on_data_cb_)
                        on_data_cb_(se.slot, t_sec, s.value);
                }

                es->samples_received += n;
                es->auto_fitted        = (es->samples_received >= auto_fit_samples_);
                slot_received_new_data = true;
            }
        }

        bool ready_for_live_autofit = (se.samples_received >= auto_fit_samples_);
        if (!ready_for_live_autofit)
        {
            for (const auto& es : se.extra_series)
            {
                if (es->samples_received >= auto_fit_samples_)
                {
                    ready_for_live_autofit = true;
                    break;
                }
            }
        }

        if (slot_received_new_data && ready_for_live_autofit && !se.manual_ylim.has_value())
            se.auto_fitted = true;

        // Apply manual Y limits if set.
        if (se.manual_ylim.has_value())
            se.axes->ylim(se.manual_ylim->min, se.manual_ylim->max);

        if (!bag_mode_ && se.axis_mode == AxisMode::TimeSeries)
        {
            if (se.series)
                se.transform->recenter(*se.series);
            for (auto& es : se.extra_series)
            {
                if (es->series)
                    es->transform->recenter(*es->series);
            }
        }

        // Custom-axis slots retain conservative FIFO caps because arbitrary
        // x-values are not guaranteed to be safe for time-window pruning.
        if (se.axis_mode == AxisMode::CustomAxes)
        {
            if (se.series)
                se.series->trim_to_max_points(CUSTOM_AXES_MAX_POINTS);
            for (auto& es : se.extra_series)
            {
                if (es->series)
                    es->series->trim_to_max_points(CUSTOM_AXES_MAX_POINTS);
            }
        }
        else if (pruning_enabled_ && !bag_mode_ && se.axis_mode == AxisMode::TimeSeries && se.axes)
        {
            if (se.series)
                prune_time_series(*se.series, *se.axes, prune_buffer_s_, true);
            for (auto& es : se.extra_series)
            {
                if (es->series)
                    prune_time_series(*es->series, *se.axes, prune_buffer_s_, true);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Shared cursor
// ---------------------------------------------------------------------------

void SubplotManager::notify_cursor(spectra::Axes* source_axes,
                                   float          data_x,
                                   float          data_y,
                                   double         screen_x,
                                   double         screen_y)
{
    if (!source_axes)
    {
        clear_cursor();
        return;
    }

    spectra::SharedCursor cur;
    cur.valid       = true;
    cur.data_x      = data_x;
    cur.data_y      = data_y;
    cur.screen_x    = screen_x;
    cur.screen_y    = screen_y;
    cur.source_axes = source_axes;
    link_manager_->update_shared_cursor(cur);
}

void SubplotManager::clear_cursor()
{
    link_manager_->clear_shared_cursor();
}

// ---------------------------------------------------------------------------
// Auto-scroll
// ---------------------------------------------------------------------------

void SubplotManager::set_time_window(double seconds)
{
    scroll_window_s_ = seconds;
    for (auto& se : slots_)
        apply_slot_presented_buffer(se);
}

void SubplotManager::set_prune_buffer(double seconds)
{
    prune_buffer_s_ = std::max(0.0, seconds);
}

void SubplotManager::set_now(double wall_time_s)
{
    explicit_now_s_ = wall_time_s;

    if (!has_shared_origin_)
        set_shared_time_origin(wall_time_s);

    // The plots of a bag are not scrolled by the clock; the playhead moves over them.
    if (bag_mode_)
        return;

    const double now_rel = wall_time_s - shared_time_origin_;
    for (auto& se : slots_)
    {
        if (se.axes && se.axis_mode == AxisMode::TimeSeries)
            se.axes->set_presented_buffer_right_edge(now_rel);
    }
}

void SubplotManager::pause_scroll(int slot)
{
    if (slot < 1 || slot > capacity())
        return;
    auto& se = slots_[static_cast<size_t>(slot - 1)];
    if (se.axes && se.axis_mode == AxisMode::TimeSeries)
    {
        auto lim = se.axes->x_limits();
        se.axes->xlim(lim.min, lim.max);
    }
}

void SubplotManager::resume_scroll(int slot)
{
    if (slot < 1 || slot > capacity())
        return;
    auto& se = slots_[static_cast<size_t>(slot - 1)];
    if (se.axes && se.axis_mode == AxisMode::TimeSeries)
    {
        se.axes->resume_follow();
        rebuild_x_links();   // pause_scroll_alone() may have taken it out of the group
    }
}

void SubplotManager::pause_scroll_alone(int slot)
{
    if (slot < 1 || slot > capacity())
        return;
    const auto& se = slots_[static_cast<size_t>(slot - 1)];
    if (!se.axes || se.axis_mode != AxisMode::TimeSeries)
        return;

    // Leave the X-link group only while another slot is still following;
    // otherwise the paused plots keep panning together.
    bool other_following = false;
    for (const auto& other : slots_)
    {
        if (&other != &se && other.axes && other.axis_mode == AxisMode::TimeSeries
            && other.axes->is_presented_buffer_following())
        {
            other_following = true;
            break;
        }
    }
    if (other_following)
        link_manager_->unlink(se.axes);
    pause_scroll(slot);
}

bool SubplotManager::is_scroll_paused(int slot) const
{
    if (slot < 1 || slot > capacity())
        return false;
    const auto& se = slots_[static_cast<size_t>(slot - 1)];
    return se.axes ? !se.axes->is_presented_buffer_following() : false;
}

bool SubplotManager::show_time(double time_s, bool center)
{
    // A message between two samples, or just after the last one, still counts.
    constexpr double TOLERANCE_S = 1.0;

    const double x        = time_s - shared_time_origin_;
    const auto   has_data = [x](const spectra::LineSeries* series)
    {
        if (!series || series->x_data().empty())
            return false;
        const double first = series->x_offset() + static_cast<double>(series->x_data().front());
        const double last  = series->x_offset() + static_cast<double>(series->x_data().back());
        return x >= first - TOLERANCE_S && x <= last + TOLERANCE_S;
    };

    bool covered = false;
    for (const auto& se : slots_)
    {
        if (!se.axes || se.axis_mode != AxisMode::TimeSeries)
            continue;
        covered = covered || has_data(se.series);
        for (const auto& es : se.extra_series)
            covered = covered || has_data(es->series);
    }
    if (!covered)
        return false;

    for (auto& se : slots_)
    {
        if (!se.axes || !se.active() || se.axis_mode != AxisMode::TimeSeries)
            continue;
        const auto lim = se.axes->x_limits();
        if (!center && x >= lim.min && x <= lim.max)
            continue;
        const double half = 0.5 * (lim.max - lim.min);
        se.axes->xlim(x - half, x + half);
    }
    return true;
}

void SubplotManager::pause_all_scroll()
{
    for (auto& se : slots_)
    {
        if (se.axes && se.axis_mode == AxisMode::TimeSeries)
        {
            auto lim = se.axes->x_limits();
            se.axes->xlim(lim.min, lim.max);
        }
    }
}

void SubplotManager::resume_all_scroll()
{
    for (auto& se : slots_)
    {
        if (se.axes && se.axis_mode == AxisMode::TimeSeries)
            se.axes->resume_follow();
    }
    rebuild_x_links();
}

size_t SubplotManager::total_memory_bytes() const
{
    size_t total = 0;
    for (const auto& se : slots_)
    {
        if (se.series)
            total += se.series->memory_bytes();
        for (const auto& es : se.extra_series)
        {
            if (es->series)
                total += es->series->memory_bytes();
        }
    }
    return total;
}

size_t SubplotManager::total_point_count() const
{
    size_t total = 0;
    for (const auto& se : slots_)
    {
        if (se.series)
            total += se.series->point_count();
        for (const auto& es : se.extra_series)
        {
            if (es->series)
                total += es->series->point_count();
        }
    }
    return total;
}

// ---------------------------------------------------------------------------
// Per-slot time-window override
// ---------------------------------------------------------------------------

void SubplotManager::set_slot_time_window(int slot, double seconds)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;
    if (seconds > 0.0)
    {
        se->time_window_override_s = seconds;
    }
    else
    {
        se->time_window_override_s = -1.0;
    }
    apply_slot_presented_buffer(*se);
}

double SubplotManager::slot_time_window(int slot) const
{
    const SlotEntry* se = slot_entry(slot);
    if (!se)
        return scroll_window_s_;
    return (se->time_window_override_s > 0.0) ? se->time_window_override_s : scroll_window_s_;
}

void SubplotManager::clear_slot_time_window(int slot)
{
    set_slot_time_window(slot, -1.0);
}

// ---------------------------------------------------------------------------
// Per-slot time source
// ---------------------------------------------------------------------------

void SubplotManager::set_slot_time_source(int slot, TimeSource source)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;

    const bool changed = se->time_source != source;
    se->time_source    = source;

    // Samples extracted from now on use the new source; buffered ones keep their
    // time (they are not re-keyed).
    if (se->subscriber)
    {
        se->subscriber->set_field_time_source(se->extractor_id, source);
        se->subscriber->set_field_time_source(se->x_extractor_id, source);
        se->subscriber->set_field_time_source(se->y_extractor_id, source);
    }
    for (auto& es : se->extra_series)
    {
        if (es->expression)
        {
            for (auto& src : es->expression->sources)
            {
                for (const int eid : src.extractor_id)
                    src.subscriber->set_field_time_source(eid, source);
            }
            continue;
        }
        if (es->subscriber)
            es->subscriber->set_field_time_source(es->extractor_id, source);
    }

    // A bag plot is reloaded: its X values were placed by the old source.
    if (bag_mode_ && changed && se->axis_mode == AxisMode::TimeSeries)
    {
        if (se->series && !se->topic.empty())
            notify_bag_series(*se, se->topic, se->field_path);
        for (auto& es : se->extra_series)
        {
            if (!es->series)
                continue;
            if (es->expression)
                notify_bag_expression(*se, *es);
            else
                notify_bag_series(*se, es->topic, es->field_path);
        }
    }
}

TimeSource SubplotManager::slot_time_source(int slot) const
{
    const SlotEntry* se = slot_entry(slot);
    return se ? se->time_source : TimeSource::Receive;
}

double SubplotManager::slot_stamp_skew_s(int slot) const
{
    const SlotEntry* se = slot_entry(slot);
    if (!se || se->time_source != TimeSource::HeaderStamp || !se->subscriber)
        return 0.0;

    const double skew = se->subscriber->stamp_skew_s(se->extractor_id);
    return std::abs(skew) > STAMP_SKEW_WARN_S ? skew : 0.0;
}

// ---------------------------------------------------------------------------
// Subplot context menu
// ---------------------------------------------------------------------------

SubplotManager::SubplotAction SubplotManager::draw_slot_context_menu(int slot, const char* popup_id)
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::BeginPopupContextItem(popup_id))
        return SubplotAction::None;

    SubplotAction action = SubplotAction::None;

    const bool        has         = has_plot(slot);
    const std::string topic_label = has ? slots_[static_cast<size_t>(slot - 1)].topic : "";

    // Header.
    if (has)
        ImGui::TextDisabled("Slot %d: %s", slot, topic_label.c_str());
    else
        ImGui::TextDisabled("Slot %d (empty)", slot);
    ImGui::Separator();

    if (ImGui::MenuItem("Clear", nullptr, false, has))
        action = SubplotAction::Clear;

    if (ImGui::MenuItem("Duplicate to next slot", nullptr, false, has))
        action = SubplotAction::Duplicate;

    if (ImGui::MenuItem("Detach to new window", nullptr, false, has))
        action = SubplotAction::Detach;

    ImGui::Separator();

    // Per-slot time-window submenu.
    if (ImGui::BeginMenu("Time window", has))
    {
        const double current_win = slot_time_window(slot);
        const bool   has_override =
            (slot < 1 || slot > capacity())
                  ? false
                  : (slots_[static_cast<size_t>(slot - 1)].time_window_override_s > 0.0);

        static const double kPresets[] = {5.0, 10.0, 30.0, 60.0, 300.0, 600.0};
        static const char*  kLabels[]  = {"5 s", "10 s", "30 s", "1 min", "5 min", "10 min"};
        for (int i = 0; i < 6; ++i)
        {
            const bool sel = std::abs(current_win - kPresets[i]) < 0.1;
            if (ImGui::MenuItem(kLabels[i], nullptr, sel))
                set_slot_time_window(slot, kPresets[i]);
        }
        ImGui::Separator();
        if (has_override && ImGui::MenuItem("Reset to global"))
            clear_slot_time_window(slot);

        ImGui::EndMenu();
    }

    ImGui::EndPopup();
    return action;
#else
    (void)slot;
    (void)popup_id;
    return SubplotAction::None;
#endif
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void SubplotManager::set_figure_size(uint32_t w, uint32_t h)
{
    if (figure_)
        figure_->set_size(w, h);
}

// ---------------------------------------------------------------------------
// Dynamic grid management
// ---------------------------------------------------------------------------

int SubplotManager::add_row()
{
    ++rows_;
    const int new_n = rows_ * cols_;

    // Create new subplot axes in the figure for each cell in the new row.
    for (int c = 1; c <= cols_; ++c)
    {
        const int idx = (rows_ - 1) * cols_ + c;
        figure_->subplot(rows_, cols_, idx);
    }

    // Re-register existing axes with the new grid dimensions.
    for (int i = 0; i < new_n - cols_; ++i)
    {
        figure_->subplot(rows_, cols_, i + 1);
    }

    // Add SlotEntries for the new row.
    const int old_n = static_cast<int>(slots_.size());

    // With Link on, a new row starts on the linked time range.  A plot that follows the
    // clock gets it from set_now(); a bag plot or a paused one does not, and the empty
    // row showed 0..1 next to the plotted range (QA S7-33).
    std::optional<spectra::AxisLimits> linked_x;
    if (x_links_enabled_)
    {
        for (int i = 0; i < old_n && !linked_x; ++i)
        {
            const auto& se = slots_[static_cast<size_t>(i)];
            if (se.axes && se.series_count() > 0 && se.axis_mode == AxisMode::TimeSeries
                && !se.axes->is_presented_buffer_following())
                linked_x = se.axes->x_limits();
        }
    }

    for (int i = old_n; i < new_n; ++i)
    {
        slots_.emplace_back();
        slots_.back().slot = i + 1;
        slots_.back().axes = figure_->axes()[static_cast<size_t>(i)].get();
        apply_slot_presented_buffer(slots_.back());
        if (linked_x)
            slots_.back().axes->xlim(linked_x->min, linked_x->max);
    }

    return (rows_ - 1) * cols_ + 1;   // first slot in new row
}

bool SubplotManager::remove_last_row()
{
    if (rows_ <= 1)
        return false;

    // Remove plots from the last row's slots.
    const int first_slot = (rows_ - 1) * cols_ + 1;
    for (int s = first_slot; s <= rows_ * cols_; ++s)
        remove_plot(s);

    // Remove the slot entries.
    const int new_n = (rows_ - 1) * cols_;
    slots_.resize(static_cast<size_t>(new_n));

    // Remove the axes from the figure.
    auto& axes_vec = figure_->axes_mut();
    while (static_cast<int>(axes_vec.size()) > new_n)
        axes_vec.pop_back();
    auto& all_axes = figure_->all_axes_mut();
    while (static_cast<int>(all_axes.size()) > new_n)
        all_axes.pop_back();

    --rows_;

    // Re-register all axes with updated grid and shrink the grid dimensions
    // so compute_layout() redistributes axes to fill available space.
    figure_->set_grid(rows_, cols_);
    for (int i = 0; i < new_n; ++i)
        figure_->subplot(rows_, cols_, i + 1);

    rebuild_x_links();
    return true;
}

bool SubplotManager::set_grid_size(int rows, int cols)
{
    rows = std::max(rows, 1);
    cols = std::max(cols, 1);
    if (rows == rows_ && cols == cols_)
        return true;
    if (active_count() > 0)
        return false;

    if (cols == cols_)
    {
        while (rows_ < rows)
            add_row();
        while (rows_ > rows && remove_last_row())
        {
        }
        return true;
    }

    // The column count changed: rebuild every axes of the (empty) grid.
    for (auto& se : slots_)
    {
        if (se.axes)
            link_manager_->unlink(se.axes);
    }
    slots_.clear();
    figure_->axes_mut().clear();
    figure_->all_axes_mut().clear();

    rows_ = rows;
    cols_ = cols;
    figure_->set_grid(rows_, cols_);

    const int n = rows_ * cols_;
    for (int i = 1; i <= n; ++i)
        figure_->subplot(rows_, cols_, i);

    slots_.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
    {
        slots_.emplace_back();
        slots_.back().slot = i + 1;
        slots_.back().axes = figure_->axes()[static_cast<size_t>(i)].get();
        slots_.back().axes->presented_buffer(static_cast<float>(scroll_window_s_));
    }

    // Before the first draw there may be no theme yet; the shell applies it then.
    if (plot_theme_applied_)
        apply_plot_theme();
    rebuild_x_links();
    return true;
}

void SubplotManager::compact()
{
    // Collect active slot data in order.
    struct ActiveSlot
    {
        std::string                               topic;
        std::string                               field_path;
        std::string                               type_name;
        SavedSeriesData                           data;
        std::unique_ptr<GenericSubscriber>        subscriber;
        int                                       extractor_id{};
        int                                       x_extractor_id{};
        int                                       y_extractor_id{};
        size_t                                    samples_received{};
        bool                                      auto_fitted{};
        size_t                                    color_index{};
        std::shared_ptr<SeriesTransform>          transform;
        std::vector<FieldSample>                  drain_buf;
        std::vector<FieldSample>                  x_drain_buf;
        std::vector<FieldSample>                  y_drain_buf;
        double                                    time_window_override_s{};
        TimeSource                                time_source{TimeSource::Receive};
        std::optional<spectra::AxisLimits>        manual_ylim;
        std::vector<std::unique_ptr<SeriesEntry>> extra_series;
        std::unique_ptr<DirectWriteContext>       direct_ctx;
        AxisMode                                  axis_mode{};
        std::string                               x_field_path;
        std::string                               y_field_path;
        size_t                                    buffer_depth{};
        // Saved x/y data for each extra series (parallel to extra_series).
        std::vector<SavedSeriesData> extra_data;
    };

    std::vector<ActiveSlot> actives;
    for (auto& se : slots_)
    {
        if (se.topic.empty() && se.extra_series.empty())
            continue;
        ActiveSlot a;
        a.topic      = std::move(se.topic);
        a.field_path = std::move(se.field_path);
        a.type_name  = std::move(se.type_name);
        if (se.series)
            a.data = save_series_data(*se.series);
        a.subscriber             = std::move(se.subscriber);
        a.extractor_id           = se.extractor_id;
        a.x_extractor_id         = se.x_extractor_id;
        a.y_extractor_id         = se.y_extractor_id;
        a.samples_received       = se.samples_received;
        a.auto_fitted            = se.auto_fitted;
        a.color_index            = se.color_index;
        a.transform              = std::move(se.transform);
        a.drain_buf              = std::move(se.drain_buf);
        a.x_drain_buf            = std::move(se.x_drain_buf);
        a.y_drain_buf            = std::move(se.y_drain_buf);
        a.time_window_override_s = se.time_window_override_s;
        a.time_source            = se.time_source;
        a.manual_ylim            = se.manual_ylim;
        a.direct_ctx             = std::move(se.direct_ctx);
        a.axis_mode              = se.axis_mode;
        a.x_field_path           = se.x_field_path;
        a.y_field_path           = se.y_field_path;
        a.buffer_depth           = se.buffer_depth;
        a.extra_series           = std::move(se.extra_series);
        for (auto& es : a.extra_series)
        {
            if (es->series)
                a.extra_data.push_back(save_series_data(*es->series));
            else
                a.extra_data.emplace_back();
        }

        // Clear source slot.
        se.topic.clear();
        se.field_path.clear();
        se.type_name.clear();
        se.series           = nullptr;
        se.extractor_id     = -1;
        se.x_extractor_id   = -1;
        se.y_extractor_id   = -1;
        se.samples_received = 0;
        se.auto_fitted      = false;
        se.drain_buf.clear();
        se.x_drain_buf.clear();
        se.y_drain_buf.clear();
        se.manual_ylim.reset();
        se.direct_ctx.reset();
        se.extra_series.clear();
        se.transform = std::make_shared<SeriesTransform>();
        reset_slot_axis_config(se);
        if (se.axes)
            se.axes->clear_series();
        actives.push_back(std::move(a));
    }

    if (actives.empty())
    {
        // All empty — shrink to 1 row.
        while (rows_ > 1)
            remove_last_row();
        return;
    }

    // Determine how many rows we need.
    int needed_rows = (static_cast<int>(actives.size()) + cols_ - 1) / cols_;
    if (needed_rows < 1)
        needed_rows = 1;

    // Shrink to needed rows (remove from bottom).
    while (rows_ > needed_rows && rows_ > 1)
        remove_last_row();

    // Re-place active data into consecutive slots.
    for (size_t i = 0; i < actives.size(); ++i)
    {
        const int slot_idx = static_cast<int>(i);
        if (slot_idx >= static_cast<int>(slots_.size()))
            break;
        auto& se = slots_[static_cast<size_t>(slot_idx)];
        auto& a  = actives[i];

        // Move series data from old axes to new axes (re-add to the axes).
        se.topic            = std::move(a.topic);
        se.field_path       = std::move(a.field_path);
        se.type_name        = std::move(a.type_name);
        se.subscriber       = std::move(a.subscriber);
        se.extractor_id     = a.extractor_id;
        se.x_extractor_id   = a.x_extractor_id;
        se.y_extractor_id   = a.y_extractor_id;
        se.samples_received = a.samples_received;
        se.auto_fitted      = a.auto_fitted;
        se.color_index      = a.color_index;
        if (a.transform)
            se.transform = std::move(a.transform);
        se.drain_buf              = std::move(a.drain_buf);
        se.x_drain_buf            = std::move(a.x_drain_buf);
        se.y_drain_buf            = std::move(a.y_drain_buf);
        se.time_window_override_s = a.time_window_override_s;
        se.time_source            = a.time_source;
        se.manual_ylim            = a.manual_ylim;
        se.direct_ctx             = std::move(a.direct_ctx);
        se.axis_mode              = a.axis_mode;
        se.x_field_path           = std::move(a.x_field_path);
        se.y_field_path           = std::move(a.y_field_path);
        se.buffer_depth           = a.buffer_depth;

        // Create new primary LineSeries in the target axes (a plot made only
        // of computed series has none).
        if (!se.topic.empty())
        {
            std::string          lbl = se.topic + "/" + se.field_path;
            spectra::LineSeries& ls  = se.axes->line();
            ls.label(compose_label(*se.transform, lbl));
            ls.set_auto_color_index(static_cast<int>(se.color_index));
            ls.width(3.0f);

            // Copy saved data into the new series.
            if (!a.data.x.empty())
                restore_series_data(ls, a.data);
            se.series = &ls;
        }

        // Move extra series.
        se.extra_series = std::move(a.extra_series);
        for (size_t ei = 0; ei < se.extra_series.size(); ++ei)
        {
            auto&                es  = se.extra_series[ei];
            spectra::LineSeries& els = se.axes->line();
            els.label(compose_label(
                *es->transform,
                es->expression ? es->default_label() : es->topic + "/" + es->field_path));
            els.set_auto_color_index(static_cast<int>(es->color_index));
            els.width(3.0f);
            if (ei < a.extra_data.size() && !a.extra_data[ei].x.empty())
                restore_series_data(els, a.extra_data[ei]);
            es->series = &els;
        }

        apply_slot_presented_buffer(se);
        update_slot_labels(se);
    }

    rebuild_x_links();
}

// ---------------------------------------------------------------------------
// Shared time origin
// ---------------------------------------------------------------------------

void SubplotManager::set_shared_time_origin(double epoch_seconds)
{
    shared_time_origin_ = epoch_seconds;
    has_shared_origin_  = true;
}

// ---------------------------------------------------------------------------
// Y-axis limit controls
// ---------------------------------------------------------------------------

void SubplotManager::set_slot_ylim(int slot, double ymin, double ymax)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;
    se->manual_ylim = spectra::AxisLimits{ymin, ymax};
    se->axes->ylim(ymin, ymax);
}

void SubplotManager::clear_slot_ylim(int slot)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;
    se->manual_ylim.reset();
    if (se->axes)
        se->axes->clear_ylim();
}

void SubplotManager::auto_fit_slot_y(int slot)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;
    se->manual_ylim.reset();
    if (se->axes)
        se->axes->clear_ylim();
}

void SubplotManager::clear_slot_data(int slot)
{
    SlotEntry* se = slot_entry(slot);
    if (!se)
        return;

    // Clear data from primary series.
    if (se->series)
    {
        se->series->set_x(std::span<const double>{});
        se->series->set_y(std::span<const double>{});
    }

    // Clear data from extra series.
    for (auto& es : se->extra_series)
    {
        if (es->series)
        {
            es->series->set_x(std::span<const double>{});
            es->series->set_y(std::span<const double>{});
        }
        // A computed series starts from nothing again: no held values, no
        // history for deriv / integ / lowpass.
        reset_expression(*es);
    }

    se->samples_received = 0;
    se->auto_fitted      = false;
}

// ---------------------------------------------------------------------------
// Slot axis configuration helpers
// ---------------------------------------------------------------------------

std::vector<std::string> SubplotManager::numeric_fields_for_type(const std::string& type_name) const
{
    if (type_name.empty())
        return {};
    auto schema = intr_.introspect(type_name);
    if (!schema)
        return {};
    return schema->numeric_paths();
}

bool SubplotManager::validate_axis_config(const SlotEntry&   se,
                                          AxisMode           mode,
                                          const std::string& resolved_type,
                                          const std::string& x_field_path,
                                          const std::string& y_field_path,
                                          std::string*       error_out) const
{
    if (!se.series || se.topic.empty())
    {
        if (error_out)
            *error_out = "Select a live plot first.";
        return false;
    }
    if (mode == AxisMode::CustomAxes && se.series_count() != 1)
    {
        if (error_out)
            *error_out = "Custom axes are available only for slots with a single live series from "
                         "one topic.";
        return false;
    }

    const auto numeric = numeric_fields_for_type(resolved_type);
    if (numeric.empty())
    {
        if (error_out)
            *error_out = "No numeric fields are available for this topic type.";
        return false;
    }

    // "position[3]" is an element of the numeric field "position".
    const auto is_numeric_path = [&](const std::string& path)
    {
        const std::string plain = strip_field_path_indices(path);
        return std::find(numeric.begin(), numeric.end(), plain) != numeric.end();
    };

    if (y_field_path.empty() || !is_numeric_path(y_field_path))
    {
        if (error_out)
            *error_out = "Y source must be a numeric field.";
        return false;
    }

    if (mode == AxisMode::TimeSeries)
    {
        if (error_out)
            error_out->clear();
        return true;
    }

    if (x_field_path != AXIS_SOURCE_TIME && !is_numeric_path(x_field_path))
    {
        if (error_out)
            *error_out = "X source must be time or a numeric field.";
        return false;
    }

    if (error_out)
        error_out->clear();
    return true;
}

bool SubplotManager::rebuild_primary_slot_subscription(SlotEntry&   se,
                                                       size_t       buffer_depth,
                                                       std::string* error_out)
{
    std::unique_ptr<GenericSubscriber>  new_subscriber;
    std::unique_ptr<DirectWriteContext> new_direct_ctx;
    int                                 new_x_extractor_id = -1;
    int                                 new_y_extractor_id = -1;
    // Switching the series out of thread-safe mode is deferred until the old
    // producer (executor-thread direct-write callback) has been quiesced, so the
    // old callback can never append straight into the live x_/y_ vectors.
    bool disable_thread_safe = false;

    if (live_enabled())
    {
        auto sub = std::make_unique<GenericSubscriber>(*bridge_.hub(),
                                                       se.topic,
                                                       se.type_name,
                                                       intr_,
                                                       buffer_depth);

        if (se.axis_mode == AxisMode::TimeSeries)
        {
            new_y_extractor_id = sub->add_field(se.y_field_path);
            if (new_y_extractor_id < 0)
            {
                if (error_out)
                    *error_out = "The selected Y field could not be subscribed.";
                return false;
            }
            sub->set_field_time_source(new_y_extractor_id, se.time_source);

            se.series->set_thread_safe(true);
            new_direct_ctx = std::make_unique<DirectWriteContext>();

            auto* ctx     = new_direct_ctx.get();
            auto* origin  = &shared_time_origin_;
            auto* has_o   = &has_shared_origin_;
            auto* series  = se.series;
            auto* data_cb = &on_data_cb_;
            int   slot_id = se.slot;
            auto  xf      = se.transform;
            sub->set_field_callback(
                new_y_extractor_id,
                [ctx, origin, has_o, series, xf, data_cb, slot_id](double t_sec, double val)
                {
                    if (!ctx->active.load(std::memory_order_acquire))
                        return;
                    if (!*has_o)
                    {
                        *origin = t_sec;
                        *has_o  = true;
                    }
                    const double t_rel = SeriesPrecision::time_x(t_sec - *origin);
                    xf->append(*series, t_rel, val);
                    ctx->samples_written.fetch_add(1, std::memory_order_relaxed);

                    if (*data_cb)
                        (*data_cb)(slot_id, t_sec, val);
                });
        }
        else
        {
            new_y_extractor_id = sub->add_field(se.y_field_path);
            if (new_y_extractor_id < 0)
            {
                if (error_out)
                    *error_out = "The selected Y field could not be subscribed.";
                return false;
            }
            sub->set_field_time_source(new_y_extractor_id, se.time_source);
            if (se.x_field_path != AXIS_SOURCE_TIME)
            {
                new_x_extractor_id = sub->add_field(se.x_field_path);
                if (new_x_extractor_id < 0)
                {
                    if (error_out)
                        *error_out = "The selected X field could not be subscribed.";
                    return false;
                }
                sub->set_field_time_source(new_x_extractor_id, se.time_source);
            }

            disable_thread_safe = true;
        }

        // Both subscribers share the hub's subscription, so the old one is silenced
        // before the new one starts (or a message would be plotted twice) and is let
        // go only afterwards (or the subscription would be made again).
        if (se.direct_ctx)
            se.direct_ctx->active.store(false, std::memory_order_release);
        if (!sub->start())
        {
            if (se.direct_ctx)
                se.direct_ctx->active.store(true, std::memory_order_release);
            if (error_out)
                *error_out = "Failed to rebuild the live subscription for this slot.";
            return false;
        }

        new_subscriber = std::move(sub);
    }
    else
    {
        disable_thread_safe = true;
    }

    // Quiesce the old producer before touching the series' threading mode:
    // late executor callbacks must see an inactive context and become no-ops.
    if (se.direct_ctx)
        se.direct_ctx->active.store(false, std::memory_order_release);
    if (se.subscriber)
        se.subscriber->stop();

    if (disable_thread_safe)
        se.series->set_thread_safe(false);

    se.subscriber     = std::move(new_subscriber);
    se.direct_ctx     = std::move(new_direct_ctx);
    se.extractor_id   = new_y_extractor_id;
    se.x_extractor_id = new_x_extractor_id;
    se.y_extractor_id = new_y_extractor_id;

    if (se.drain_buf.capacity() < MAX_DRAIN_PER_POLL)
        se.drain_buf.resize(MAX_DRAIN_PER_POLL);
    if (se.x_drain_buf.capacity() < MAX_DRAIN_PER_POLL)
        se.x_drain_buf.resize(MAX_DRAIN_PER_POLL);
    if (se.y_drain_buf.capacity() < MAX_DRAIN_PER_POLL)
        se.y_drain_buf.resize(MAX_DRAIN_PER_POLL);

    return true;
}

void SubplotManager::apply_slot_presented_buffer(SlotEntry& se)
{
    if (!se.axes)
        return;

    // A bag plot shows the whole recording: nothing scrolls.
    if (se.axis_mode == AxisMode::CustomAxes || bag_mode_)
    {
        se.axes->presented_buffer(0.0f);
        return;
    }

    const double seconds =
        (se.time_window_override_s > 0.0) ? se.time_window_override_s : scroll_window_s_;
    se.axes->presented_buffer(static_cast<float>(seconds));
}

void SubplotManager::reset_slot_axis_config(SlotEntry& se)
{
    se.axis_mode    = AxisMode::TimeSeries;
    se.x_field_path = AXIS_SOURCE_TIME;
    se.y_field_path.clear();
    se.buffer_depth = 10000;
    se.time_source  = TimeSource::Receive;
}

void SubplotManager::update_slot_labels(SlotEntry& se)
{
    if (!se.axes)
        return;

    if (se.series_count() == 0)
    {
        se.axes->xlabel("time (s)");
        se.axes->ylabel("");
        return;
    }

    if (se.axis_mode == AxisMode::CustomAxes && se.series_count() == 1 && se.series)
    {
        const std::string x_label =
            (se.x_field_path == AXIS_SOURCE_TIME) ? "time (s)" : se.x_field_path;
        se.axes->xlabel(x_label);
        se.axes->ylabel(se.y_field_path);
        se.series->label(compose_label(*se.transform, default_primary_label(se)));
        return;
    }

    se.axes->xlabel("time (s)");
    if (se.series_count() <= 1)
    {
        // A plot with one series: the primary one, or a lone computed series.
        if (se.topic.empty() && !se.extra_series.empty())
        {
            SeriesEntry&      only = *se.extra_series.front();
            const std::string lbl  = only.default_label();
            se.axes->ylabel(lbl);
            if (only.series)
                only.series->label(compose_label(*only.transform, lbl));
            return;
        }
        std::string lbl = se.topic + "/" + se.field_path;
        se.axes->ylabel(lbl);
        if (se.series)
            se.series->label(compose_label(*se.transform, lbl));
        return;
    }

    // Multiple series: use short field names.
    std::string lbl;
    if (!se.topic.empty())
    {
        lbl = se.field_path;
    }
    for (const auto& es : se.extra_series)
    {
        if (!lbl.empty())
            lbl += ", ";
        lbl += es->expression ? es->default_label() : es->field_path;
    }
    se.axes->ylabel(lbl);
}

// ---------------------------------------------------------------------------
// Per-series look
// ---------------------------------------------------------------------------

SubplotManager::SeriesRef SubplotManager::locate_series(int slot, int series_idx)
{
    SeriesRef ref;
    if (slot < 1 || slot > capacity())
        return ref;

    SlotEntry& se = slots_[static_cast<size_t>(slot - 1)];
    if (series_idx < 0 || series_idx >= se.series_count())
        return ref;

    if (series_idx == 0 && !se.topic.empty())
    {
        ref.slot      = &se;
        ref.series    = se.series;
        ref.transform = se.transform;
        return ref;
    }

    const int extra_idx = se.topic.empty() ? series_idx : (series_idx - 1);
    if (extra_idx < 0 || extra_idx >= static_cast<int>(se.extra_series.size()))
        return ref;

    SeriesEntry* extra = se.extra_series[static_cast<size_t>(extra_idx)].get();
    ref.slot           = &se;
    ref.extra          = extra;
    ref.series         = extra->series;
    ref.transform      = extra->transform;
    return ref;
}

std::string SubplotManager::default_primary_label(const SlotEntry& se) const
{
    if (se.axis_mode == AxisMode::CustomAxes && se.series_count() == 1)
    {
        const std::string x_label =
            (se.x_field_path == AXIS_SOURCE_TIME) ? "time (s)" : se.x_field_path;
        return se.topic + ": " + se.y_field_path + " vs " + x_label;
    }
    return se.topic + "/" + se.field_path;
}

void SubplotManager::relabel_series(const SeriesRef& ref)
{
    if (!ref.valid())
        return;
    const std::string default_label =
        ref.extra ? (ref.extra->expression ? ref.extra->default_label()
                                           : ref.extra->topic + "/" + ref.extra->field_path)
                  : default_primary_label(*ref.slot);
    ref.series->label(compose_label(*ref.transform, default_label));
}

bool SubplotManager::set_series_style(int                           slot,
                                      int                           series_idx,
                                      std::optional<spectra::Color> color,
                                      float                         width,
                                      spectra::LineStyle            line_style)
{
    const SeriesRef ref = locate_series(slot, series_idx);
    if (!ref.valid())
        return false;

    if (color.has_value())
        ref.series->color(*color);
    if (width > 0.0f)
        ref.series->width(width);
    ref.series->line_style(line_style);
    return true;
}

bool SubplotManager::set_series_scale_offset(int slot, int series_idx, double scale, double offset)
{
    const SeriesRef ref = locate_series(slot, series_idx);
    if (!ref.valid())
        return false;

    if (!ref.transform->rescale(*ref.series, scale, offset))
        return false;
    relabel_series(ref);
    return true;
}

bool SubplotManager::rename_series(int slot, int series_idx, const std::string& label)
{
    const SeriesRef ref = locate_series(slot, series_idx);
    if (!ref.valid())
        return false;

    const std::string default_label =
        ref.extra ? (ref.extra->expression ? ref.extra->default_label()
                                           : ref.extra->topic + "/" + ref.extra->field_path)
                  : default_primary_label(*ref.slot);
    ref.transform->custom_label = (label == default_label) ? std::string() : label;
    relabel_series(ref);
    return true;
}

bool SubplotManager::move_series(int from_slot, int series_idx, int to_slot)
{
    if (from_slot == to_slot || to_slot < 1 || to_slot > capacity())
        return false;

    const SeriesRef ref = locate_series(from_slot, series_idx);
    if (!ref.valid())
        return false;

    SlotEntry&       src = *ref.slot;
    const SlotEntry& dst = slots_[static_cast<size_t>(to_slot - 1)];

    // A custom-axis series has no time base to share; a custom-axis plot takes
    // no second series.
    if (!ref.extra && src.axis_mode == AxisMode::CustomAxes)
        return false;
    if (dst.axis_mode == AxisMode::CustomAxes)
        return false;

    const std::string topic = ref.extra ? ref.extra->topic : src.topic;
    const std::string field = ref.extra ? ref.extra->field_path : src.field_path;
    const std::string type  = ref.extra ? ref.extra->type_name : src.type_name;

    // A computed series is moved by building it again from its expression.
    const bool        is_expression = ref.extra && ref.extra->expression;
    const std::string expr_text =
        is_expression ? ref.extra->expression->series.expression() : std::string();
    const std::string expr_label = is_expression ? ref.extra->expression->label : std::string();
    const std::vector<ExpressionInput> expr_inputs =
        is_expression ? ref.extra->expression->inputs : std::vector<ExpressionInput>();

    if (!is_expression)
    {
        if (dst.topic == topic && dst.field_path == field)
            return false;
        for (const auto& es : dst.extra_series)
        {
            if (es->topic == topic && es->field_path == field)
                return false;
        }
    }

    // Everything the new series must inherit, read before the old one goes.
    ref.series->commit_pending();
    const SavedSeriesData    history     = save_series_data(*ref.series);
    const bool               auto_color  = ref.series->has_auto_color();
    const size_t             color_index = ref.extra ? ref.extra->color_index : src.color_index;
    const spectra::Color     color       = ref.series->color();
    const float              width       = ref.series->width();
    const spectra::LineStyle line_style  = ref.series->line_style();
    const bool               visible     = ref.series->visible();
    const std::string        custom      = ref.transform->custom_label;
    const double             scale       = ref.transform->scale();
    const double             offset      = ref.transform->offset();
    const size_t             depth       = src.buffer_depth;

    if (!remove_series_from_slot(from_slot, topic, field))
        return false;

    // The new series gets its scale and offset before its subscription starts,
    // so no sample is queued through the identity transform.
    initial_transform_ = std::make_pair(scale, offset);
    SubplotHandle h;
    if (is_expression)
    {
        const int idx = add_expression_series(to_slot, expr_text, expr_label, expr_inputs);
        if (idx >= 0)
        {
            const SeriesRef added = locate_series(to_slot, idx);
            h.slot                = to_slot;
            h.axes                = slots_[static_cast<size_t>(to_slot - 1)].axes;
            h.series              = added.series;
            h.transform           = added.transform;
        }
    }
    else
    {
        h = add_plot(to_slot, topic, field, type, depth);
    }
    if (!h.valid())
    {
        // Put the subscription back; its history is gone.
        if (is_expression)
            add_expression_series(from_slot, expr_text, expr_label, expr_inputs);
        else
            add_plot(from_slot, topic, field, type, depth);
        initial_transform_.reset();
        return false;
    }
    initial_transform_.reset();

    spectra::LineSeries& moved = *h.series;
    if (!history.x.empty() && history.x.size() == history.y.size())
        restore_series_data(moved, history);
    if (auto_color)
        moved.set_auto_color_index(static_cast<int>(color_index));
    else
        moved.color(color);
    moved.width(width);
    moved.line_style(line_style);
    moved.visible(visible);

    // The history is already presented, so only the setting moves over.
    h.transform->assign(scale, offset);
    h.transform->custom_label = custom;

    const SeriesRef landed = locate_series(to_slot, slot_series_count(to_slot) - 1);
    if (landed.valid())
    {
        if (landed.extra)
            landed.extra->color_index = color_index;
        else
            landed.slot->color_index = color_index;
        relabel_series(landed);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

SubplotManager::SlotEntry* SubplotManager::slot_entry(int slot)
{
    if (slot < 1 || slot > capacity())
        return nullptr;
    return &slots_[static_cast<size_t>(slot - 1)];
}

const SubplotManager::SlotEntry* SubplotManager::slot_entry(int slot) const
{
    if (slot < 1 || slot > capacity())
        return nullptr;
    return &slots_[static_cast<size_t>(slot - 1)];
}

std::string SubplotManager::detect_type(const std::string& topic) const
{
    // Use the TopicDiscovery cache — it queries DDS on a dedicated background
    // thread, avoiding the ABBA deadlock between the executor's wait-set and
    // FastDDS's participant lock that occurs with rmw_fastrtps.
    if (discovery_)
    {
        if (discovery_->has_topic(topic))
        {
            TopicInfo ti = discovery_->topic(topic);
            if (!ti.types.empty())
                return ti.types.front();
        }
        return {};   // topic not yet discovered; will succeed on retry
    }

    // Do NOT fall back to node_->get_topic_names_and_types() — that DDS
    // graph call can deadlock with rmw_fastrtps's discovery thread when
    // namespaced participants are present.  Return empty and let the caller
    // retry after TopicDiscovery has refreshed.
    return {};
}

int SubplotManager::next_color_slot()
{
    return static_cast<int>(color_cursor_++);
}

void SubplotManager::rebuild_x_links()
{
    // Collect all active axes pointers.
    std::vector<spectra::Axes*> active_axes;
    // The active axes that still follow the clock.
    std::vector<spectra::Axes*> following_axes;
    // Also collect inactive (but non-null) axes to ensure stale groups are cleaned.
    std::vector<spectra::Axes*> all_axes;
    for (const auto& se : slots_)
    {
        if (se.axes)
        {
            all_axes.push_back(se.axes);
            if (se.series_count() > 0 && se.axis_mode == AxisMode::TimeSeries)
            {
                active_axes.push_back(se.axes);
                if (se.axes->is_presented_buffer_following())
                    following_axes.push_back(se.axes);
            }
        }
    }

    // While any plot follows, a paused plot stays on its own (see
    // pause_scroll_alone()): linking it back would let a zoom on it pause the
    // followers.  With every plot paused they pan together again.
    if (!following_axes.empty())
        active_axes = std::move(following_axes);

    // Always unlink ALL axes first to remove stale groups.
    for (auto* ax : all_axes)
        link_manager_->unlink(ax);

    if (!x_links_enabled_ || active_axes.size() < 2)
        return;

    // Link all active axes together on X.
    spectra::Axes* leader = active_axes[0];
    for (size_t i = 1; i < active_axes.size(); ++i)
        link_manager_->link(leader, active_axes[i], spectra::LinkAxis::X);
}

void SubplotManager::set_x_links_enabled(bool enabled)
{
    if (x_links_enabled_ == enabled)
        return;
    x_links_enabled_ = enabled;
    rebuild_x_links();
}

}   // namespace spectra::adapters::ros2
