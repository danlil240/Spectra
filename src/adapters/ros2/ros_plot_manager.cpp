// RosPlotManager — implementation.
//
// See ros_plot_manager.hpp for design notes.

#include "ros_plot_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include <spectra/color.hpp>

#include "plot_series_pruning.hpp"
#include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Constructor / Destructor
// ---------------------------------------------------------------------------

RosPlotManager::RosPlotManager(Ros2Bridge& bridge, MessageIntrospector& intr)
    : bridge_(bridge), intr_(intr)
{
}

RosPlotManager::~RosPlotManager()
{
    clear();
}

// ---------------------------------------------------------------------------
// Plot management
// ---------------------------------------------------------------------------

PlotHandle RosPlotManager::add_plot(const std::string& topic,
                                    const std::string& field_path,
                                    const std::string& type_name,
                                    size_t             buffer_depth)
{
    PlotHandle bad;
    bad.id = -1;

    if (topic.empty() || field_path.empty())
        return bad;

    // Resolve the message type.
    std::string resolved_type = type_name;
    if (resolved_type.empty())
    {
        resolved_type = detect_type(topic);
        if (resolved_type.empty())
            return bad;
    }

    // Build the entry under the mutex so handles() / find_entry() stay consistent.
    std::lock_guard<std::mutex> lk(mutex_);

    auto entry         = std::make_unique<PlotEntry>();
    entry->id          = next_id_++;
    entry->topic       = topic;
    entry->field_path  = field_path;
    entry->type_name   = resolved_type;
    entry->color_index = color_cursor_;

    // ---------- Spectra Figure + Axes + LineSeries ----------------------
    spectra::FigureConfig cfg;
    cfg.width     = figure_width_;
    cfg.height    = figure_height_;
    entry->figure = std::make_unique<spectra::Figure>(cfg);

    // Single subplot (1×1).
    entry->axes = &entry->figure->subplot(1, 1, 1);

    // Build the label: "topic/field_path"
    std::string lbl = topic + "/" + field_path;

    // Create series: either LineSeries or ChunkedLineSeries depending on config.
    if (use_chunked_)
    {
        spectra::ChunkedLineSeries& cs = entry->axes->chunked_line();
        cs.label(lbl);
        cs.set_auto_color_index(next_color_slot());
        cs.enable_lod(chunked_lod_);
        if (chunked_memory_budget_ > 0)
            cs.set_memory_budget(chunked_memory_budget_);
        entry->chunked     = &cs;
        entry->base_series = &cs;
    }
    else
    {
        spectra::LineSeries& ls = entry->axes->line();
        ls.label(lbl);
        ls.set_auto_color_index(next_color_slot());
        entry->series      = &ls;
        entry->base_series = &ls;
    }

    // Label axes with sensible defaults.
    entry->axes->xlabel("time (s)");
    entry->axes->ylabel(lbl);

    // ---------- GenericSubscriber ---------------------------------------
    // Only create the subscription if the bridge is running.
    if (bridge_.is_ok())
    {
        auto sub = std::make_unique<GenericSubscriber>(*bridge_.hub(),
                                                       topic,
                                                       resolved_type,
                                                       intr_,
                                                       buffer_depth);

        int eid = sub->add_field(field_path);
        if (eid < 0)
        {
            // Field path not found in schema — bail out.
            return bad;
        }
        entry->extractor_id = eid;

        // Enable thread-safe series mode: the ROS2 executor thread writes
        // directly to the Series via PendingSeriesData, eliminating the
        // ring-buffer intermediary.
        entry->base_series->set_thread_safe(true);
        entry->direct_ctx = std::make_unique<DirectWriteContext>();

        auto* ctx         = entry->direct_ctx.get();
        auto* base_series = entry->base_series;
        auto* precision   = &entry->precision;
        auto* data_cb     = &on_data_cb_;
        int   entry_id    = entry->id;
        sub->set_field_callback(
            eid,
            [ctx, base_series, precision, data_cb, entry_id](double t_sec, double val)
            {
                if (!ctx->active.load(std::memory_order_acquire))
                    return;
                std::call_once(ctx->origin_once, [&]() { ctx->origin = t_sec; });
                const double t_rel = SeriesPrecision::time_x(t_sec - ctx->origin);
                precision->note_y(val);
                base_series->append(t_rel, val);
                // Release: poll() reads `origin` once it sees a sample.
                ctx->samples_written.fetch_add(1, std::memory_order_release);

                if (*data_cb)
                    (*data_cb)(entry_id, t_sec, val);
            });

        if (!sub->start())
        {
            // Subscription failed (schema introspection error).
            return bad;
        }

        entry->subscriber = std::move(sub);
    }

    // Configure presented_buffer on the axes for auto-scroll.
    entry->axes->presented_buffer(static_cast<float>(scroll_window_s_));

    // Reserve scratch buffer up front — avoids the first-poll allocation.
    entry->drain_buf.resize(std::min(buffer_depth, MAX_DRAIN_PER_POLL));
    entry->drain_buf.clear();

    PlotHandle h;
    h.id             = entry->id;
    h.topic          = entry->topic;
    h.field_path     = entry->field_path;
    h.figure         = entry->figure.get();
    h.axes           = entry->axes;
    h.base_series    = entry->base_series;
    h.series         = entry->series;
    h.chunked_series = entry->chunked;

    entries_.push_back(std::move(entry));
    return h;
}

bool RosPlotManager::remove_plot(int id)
{
    std::unique_ptr<PlotEntry> removed;
    {
        std::lock_guard<std::mutex> lk(mutex_);

        auto it = std::find_if(entries_.begin(),
                               entries_.end(),
                               [id](const std::unique_ptr<PlotEntry>& e) { return e->id == id; });
        if (it == entries_.end())
            return false;
        removed = std::move(*it);
        entries_.erase(it);
    }

    // stop() waits for a running callback, which may be in an on-data handler that
    // calls handle(): the mutex must be free.
    if (removed->subscriber)
        removed->subscriber->stop();
    return true;
}

void RosPlotManager::clear()
{
    std::vector<std::unique_ptr<PlotEntry>> removed;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        removed.swap(entries_);
    }
    for (auto& e : removed)   // without the mutex, see remove_plot()
    {
        if (e->subscriber)
            e->subscriber->stop();
    }
}

size_t RosPlotManager::plot_count() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return entries_.size();
}

PlotHandle RosPlotManager::handle(int id) const
{
    std::lock_guard<std::mutex> lk(mutex_);
    const PlotEntry*            e = find_entry(id);
    if (!e)
    {
        PlotHandle bad;
        bad.id = -1;
        return bad;
    }

    PlotHandle h;
    h.id             = e->id;
    h.topic          = e->topic;
    h.field_path     = e->field_path;
    h.figure         = e->figure.get();
    h.axes           = e->axes;
    h.base_series    = e->base_series;
    h.series         = e->series;
    h.chunked_series = e->chunked;
    return h;
}

std::vector<PlotHandle> RosPlotManager::handles() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<PlotHandle>     result;
    result.reserve(entries_.size());
    for (const auto& e : entries_)
    {
        PlotHandle h;
        h.id             = e->id;
        h.topic          = e->topic;
        h.field_path     = e->field_path;
        h.figure         = e->figure.get();
        h.axes           = e->axes;
        h.base_series    = e->base_series;
        h.series         = e->series;
        h.chunked_series = e->chunked;
        result.push_back(h);
    }
    return result;
}

// ---------------------------------------------------------------------------
// poll() — hot path (render thread, called every frame)
// ---------------------------------------------------------------------------

void RosPlotManager::poll()
{
    // We do NOT hold the mutex during the ring-buffer drain to keep the
    // hot path lock-free.  entries_ must not be mutated concurrently with
    // poll(); this contract is documented in the header (render thread only).

    // "Now" for all plots this frame: the node clock, the same clock the
    // subscribers stamp received samples with (seconds since epoch, or sim time).
    const double wall_now = bridge_.now_seconds();

    for (auto& entry : entries_)
    {
        // ── Direct-write mode (thread-safe series) ──────────────────
        // In direct-write mode, data is written to PendingSeriesData by the
        // executor thread callback and committed by commit_thread_safe_series()
        // at frame boundary.  We skip ring-buffer draining and use the
        // DirectWriteContext for time origin and sample tracking.
        if (entry->direct_ctx)
        {
            // Use the time origin set by the first direct-write callback.
            const bool has_origin =
                entry->direct_ctx->samples_written.load(std::memory_order_acquire) > 0;

            if (has_origin)
            {
                if (!entry->has_time_origin)
                {
                    entry->time_origin     = entry->direct_ctx->origin;
                    entry->has_time_origin = true;
                }

                const double now_rel = wall_now - entry->time_origin;
                entry->axes->set_presented_buffer_right_edge(now_rel);
            }

            // Commit pending data from the executor thread to the series.
            entry->base_series->commit_pending();

            // Prune old data (erase_before/after routes through PendingSeriesData
            // in thread-safe mode).
            if (entry->base_series && pruning_enabled_ && has_origin && entry->axes)
                prune_time_series(*entry->base_series, *entry->axes, prune_buffer_s_, true);
            if (entry->series)
                entry->precision.recenter(*entry->series);

            // Track samples for auto-fit.
            entry->samples_received =
                entry->direct_ctx->samples_written.load(std::memory_order_relaxed);
            if (!entry->auto_fitted && entry->samples_received >= auto_fit_samples_)
            {
                entry->axes->auto_fit();
                entry->auto_fitted = true;
            }
            continue;
        }

        // ── Legacy ring-buffer mode (non-thread-safe series) ────────
        // Set the time origin on first frame so that all series x-values
        // use small relative seconds instead of epoch seconds (~1.7e9),
        // which exceed float's ~7-digit precision.
        if (!entry->has_time_origin)
        {
            entry->time_origin     = wall_now;
            entry->has_time_origin = true;
        }

        const double now_rel = wall_now - entry->time_origin;
        entry->axes->set_presented_buffer_right_edge(now_rel);

        // Prune data outside the visible view plus the configured history buffer.
        if (entry->base_series && pruning_enabled_ && entry->axes)
            prune_time_series(*entry->base_series, *entry->axes, prune_buffer_s_, true);
        if (entry->series)
            entry->precision.recenter(*entry->series);

        if (!entry->subscriber || !entry->subscriber->is_running())
            continue;

        const int eid = entry->extractor_id;
        if (eid < 0)
            continue;

        // Ensure scratch buffer is large enough (grows only).
        if (entry->drain_buf.capacity() < MAX_DRAIN_PER_POLL)
            entry->drain_buf.reserve(MAX_DRAIN_PER_POLL);

        // Drain up to MAX_DRAIN_PER_POLL samples.
        const size_t n =
            entry->subscriber->pop_bulk(eid, entry->drain_buf.data(), MAX_DRAIN_PER_POLL);

        if (n > 0)
        {
            // Append to the series using relative time (seconds since
            // origin) so that float precision is not lost at epoch-scale
            // timestamps (~1.7e9 exceeds float's ~7-digit mantissa).
            const double origin = entry->time_origin;
            for (size_t i = 0; i < n; ++i)
            {
                const FieldSample& s     = entry->drain_buf[i];
                const double       t_sec = static_cast<double>(s.timestamp_ns) * 1e-9;
                const double       t_rel = SeriesPrecision::time_x(t_sec - origin);
                entry->precision.note_y(s.value);
                entry->base_series->append(t_rel, s.value);

                if (on_data_cb_)
                    on_data_cb_(entry->id, t_sec, s.value);
            }

            entry->samples_received += n;

            // Auto-fit Y once we have enough samples.
            if (!entry->auto_fitted && entry->samples_received >= auto_fit_samples_)
            {
                entry->axes->auto_fit();
                entry->auto_fitted = true;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void RosPlotManager::set_figure_size(uint32_t w, uint32_t h)
{
    figure_width_  = w;
    figure_height_ = h;
}

void RosPlotManager::set_default_buffer_depth(size_t depth)
{
    default_buffer_depth_ = depth;
}

void RosPlotManager::set_auto_fit_samples(size_t n)
{
    auto_fit_samples_ = n;
}

void RosPlotManager::set_prune_buffer(double seconds)
{
    prune_buffer_s_ = std::max(0.0, seconds);
}

double RosPlotManager::prune_buffer() const
{
    return prune_buffer_s_;
}

void RosPlotManager::set_pruning_enabled(bool enabled)
{
    pruning_enabled_ = enabled;
}

bool RosPlotManager::pruning_enabled() const
{
    return pruning_enabled_;
}

void RosPlotManager::set_time_window(double seconds)
{
    if (seconds < MIN_WINDOW_S)
        seconds = MIN_WINDOW_S;
    if (seconds > MAX_WINDOW_S)
        seconds = MAX_WINDOW_S;
    scroll_window_s_ = seconds;
    // Apply to all existing entries immediately.
    for (auto& e : entries_)
        e->axes->presented_buffer(static_cast<float>(seconds));
}

double RosPlotManager::time_window() const
{
    return scroll_window_s_;
}

void RosPlotManager::pause_scroll(int id)
{
    PlotEntry* e = find_entry(id);
    if (e && e->axes)
    {
        // Freeze current view by setting explicit xlim (pauses follow).
        auto lim = e->axes->x_limits();
        e->axes->xlim(lim.min, lim.max);
    }
}

void RosPlotManager::resume_scroll(int id)
{
    PlotEntry* e = find_entry(id);
    if (e && e->axes)
        e->axes->resume_follow();
}

void RosPlotManager::toggle_scroll_paused(int id)
{
    PlotEntry* e = find_entry(id);
    if (e && e->axes)
    {
        if (e->axes->is_presented_buffer_following())
        {
            auto lim = e->axes->x_limits();
            e->axes->xlim(lim.min, lim.max);
        }
        else
        {
            e->axes->resume_follow();
        }
    }
}

bool RosPlotManager::is_scroll_paused(int id) const
{
    const PlotEntry* e = find_entry(id);
    return e && e->axes ? !e->axes->is_presented_buffer_following() : false;
}

void RosPlotManager::pause_all_scroll()
{
    for (auto& e : entries_)
    {
        if (e->axes)
        {
            auto lim = e->axes->x_limits();
            e->axes->xlim(lim.min, lim.max);
        }
    }
}

void RosPlotManager::resume_all_scroll()
{
    for (auto& e : entries_)
    {
        if (e->axes)
            e->axes->resume_follow();
    }
}

size_t RosPlotManager::memory_bytes(int id) const
{
    const PlotEntry* e = find_entry(id);
    return (e && e->base_series) ? e->base_series->memory_bytes() : 0;
}

size_t RosPlotManager::total_memory_bytes() const
{
    size_t total = 0;
    for (const auto& e : entries_)
    {
        if (e->base_series)
            total += e->base_series->memory_bytes();
    }
    return total;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

RosPlotManager::PlotEntry* RosPlotManager::find_entry(int id)
{
    for (auto& e : entries_)
    {
        if (e->id == id)
            return e.get();
    }
    return nullptr;
}

const RosPlotManager::PlotEntry* RosPlotManager::find_entry(int id) const
{
    for (const auto& e : entries_)
    {
        if (e->id == id)
            return e.get();
    }
    return nullptr;
}

std::string RosPlotManager::detect_type(const std::string& topic) const
{
    // Prefer the TopicDiscovery cache — queries DDS on the executor thread,
    // never deadlocks with rmw_fastrtps.
    if (discovery_)
    {
        if (discovery_->has_topic(topic))
        {
            TopicInfo ti = discovery_->topic(topic);
            if (!ti.types.empty())
                return ti.types.front();
        }
        return {};
    }

    // Do NOT fall back to node_->get_topic_names_and_types() — that DDS
    // graph call can deadlock with rmw_fastrtps's discovery thread when
    // namespaced participants are present.  Return empty and let the caller
    // retry after TopicDiscovery has refreshed.
    return {};
}

int RosPlotManager::next_color_slot()
{
    return static_cast<int>(color_cursor_++);
}

}   // namespace spectra::adapters::ros2
