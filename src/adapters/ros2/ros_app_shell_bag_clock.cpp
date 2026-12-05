#include "ros_app_shell.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

#include "ui/bag_info_panel.hpp"
#include "ui/bag_playback_panel.hpp"
#include "ui/tf_tree_panel.hpp"

namespace spectra::adapters::ros2
{

void RosAppShell::wire_bag_time_clock()
{
    if (!bag_player_)
        return;

    bag_player_->set_on_playhead(
        [this](double playhead_sec)
        {
            if (!bag_player_ || !bag_player_->is_open())
                return;
            workspace_state_.clock.update_bag_transport(playhead_sec,
                                                        bag_player_->is_playing(),
                                                        bag_player_->rate());
            sync_playhead_to_panels(playhead_sec);
        });

    bag_player_->set_on_state_change(
        [this](PlayerState state)
        { workspace_state_.clock.is_playing = (state == PlayerState::Playing); });

#ifdef SPECTRA_ROS2_BAG
    bag_player_->set_on_raw_message(
        [this](const BagMessage& msg)
        {
            if (!topic_echo_ || !bag_player_ || !bag_player_->is_open())
                return;
            topic_echo_->ingest_bag_message(msg, *intr_, bag_player_->metadata().start_time_ns);
        });
#endif
}

void RosAppShell::on_bag_opened(const std::string& path)
{
    if (!bag_player_ || !bag_player_->is_open())
        return;

    workspace_state_.clock.enter_bag_mode(bag_player_->duration_sec(),
                                          bag_player_->metadata().start_time_ns);

    if (subplot_mgr_)
    {
        subplot_mgr_->set_shared_time_origin(0.0);
        // Whole series from the bag: no live subscriptions, no scrolling window.
        begin_bag_plots();
        subplot_mgr_->resume_all_scroll();
        subplot_mgr_->set_now(0.0);
    }

    if (topic_echo_)
    {
        topic_echo_->set_bag_echo_mode(true);
        topic_echo_->set_bag_playhead(0.0);
    }

    if (bag_player_)
    {
        bag_player_->set_rate(cfg_.bag_rate);
        bag_player_->set_loop(cfg_.bag_loop);
    }

    // The TF tree shows the bag's frames, not the live graph's: the live /tf
    // subscription pauses while the bag is open.
    if (tf_tree_panel_)
    {
        tf_tree_panel_->stop();
        tf_tree_panel_->clear();
    }

    if (bag_display_sync_)
        bag_display_sync_->open(path);

    set_panel_visible("ros.bag_playback", true);
}

void RosAppShell::on_bag_closed()
{
    workspace_state_.clock.enter_live_mode();

    if (topic_echo_)
        topic_echo_->set_bag_echo_mode(false);

    if (bag_display_sync_)
    {
        bag_display_sync_->close();

        // Drop what the bag put into the TF buffer and the displays.
        if (tf_tree_panel_)
        {
            std::vector<DisplayPlugin*> display_ptrs;
            display_ptrs.reserve(displays_.size());
            for (auto& display : displays_)
            {
                if (display)
                    display_ptrs.push_back(display.get());
            }
            bag_display_sync_->reset_playback_state(tf_tree_panel_->buffer(), display_ptrs);
        }
    }

    // Plot X values are seconds from the shared origin: bag-relative while a
    // bag is open, so the plotted data goes and live time starts a new origin.
    if (subplot_mgr_)
    {
        for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
            subplot_mgr_->clear_slot_data(s);
        const double now_s = bridge_ ? bridge_->now_seconds() : 0.0;
        subplot_mgr_->set_shared_time_origin(now_s);
        // Live subscriptions come back, under the new origin, with the scrolling window.
        subplot_mgr_->set_bag_mode(false);
        subplot_mgr_->set_now(now_s);
        subplot_mgr_->resume_all_scroll();
        // The bag's Y range does not fit live data: fit again.
        for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
            subplot_mgr_->auto_fit_slot_y(s);
    }

    // The live /tf subscription comes back; the buffer starts from live data.
    if (tf_tree_panel_)
    {
        tf_tree_panel_->clear();
        tf_tree_panel_->start();
    }
}

void RosAppShell::begin_bag_plots()
{
    if (!subplot_mgr_ || !intr_)
        return;

    if (!bag_loader_)
        bag_loader_ = std::make_unique<BagSeriesLoader>(*intr_);
    bag_loader_->cancel();

    // A field added while the bag is open loads just that field.
    subplot_mgr_->set_on_bag_series(
        [this](int /*slot*/, const std::string& topic, const std::string& field, TimeSource source)
        {
            std::vector<BagSeriesRequest> one;
            one.push_back(BagSeriesRequest{topic, field, source});
            queue_bag_series(std::move(one));
        });
    subplot_mgr_->set_bag_mode(true);
    queue_bag_series(plotted_bag_series());
}

std::vector<BagSeriesRequest> RosAppShell::plotted_bag_series() const
{
    std::vector<BagSeriesRequest> requests;
    if (!subplot_mgr_)
        return requests;

    for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
    {
        const auto* se = subplot_mgr_->slot_entry_pub(s);
        if (!se || !se->active())
            continue;
        if (se->axis_mode == AxisMode::CustomAxes)
        {
            // An XY plot needs both of its fields; they are paired when they arrive.
            if (!se->series || se->topic.empty() || se->y_field_path.empty())
                continue;
            requests.push_back(BagSeriesRequest{se->topic, se->y_field_path, se->time_source});
            if (se->x_field_path != AXIS_SOURCE_TIME && se->x_field_path != se->y_field_path)
                requests.push_back(BagSeriesRequest{se->topic, se->x_field_path, se->time_source});
            continue;
        }
        if (se->series && !se->topic.empty())
            requests.push_back(BagSeriesRequest{se->topic, se->field_path, se->time_source});
        for (const auto& extra : se->extra_series)
        {
            if (!extra->series)
                continue;
            if (extra->expression)
            {
                // A computed series reads the bag fields its expression names.
                for (const auto& input : extra->expression->inputs)
                    requests.push_back(
                        BagSeriesRequest{input.topic, input.field_path, se->time_source});
                continue;
            }
            requests.push_back(BagSeriesRequest{extra->topic, extra->field_path, se->time_source});
        }
    }
    return requests;
}

void RosAppShell::queue_bag_series(std::vector<BagSeriesRequest> requests)
{
    if (!bag_loader_ || !bag_player_ || !bag_player_->is_open())
        return;
    bag_loader_->request(bag_player_->bag_path(), std::move(requests));
}

void RosAppShell::poll_bag_series()
{
    if (!bag_loader_ || !subplot_mgr_)
        return;

    for (const auto& result : bag_loader_->take_results())
    {
        if (!result.ok())
        {
            set_status("Bag load failed for " + result.request.topic + ": " + result.error,
                       4.0f,
                       StatusSeverity::Error);
            continue;
        }
        subplot_mgr_->apply_bag_series(result.request.topic,
                                       result.request.field_path,
                                       result.request.time_source,
                                       result.x,
                                       result.y);
    }
}

void RosAppShell::seek_bag(double sec)
{
    if (!bag_player_ || !bag_player_->is_open() || !std::isfinite(sec))
        return;
    bag_player_->seek(sec);
}

bool RosAppShell::show_log_time(int64_t stamp_ns)
{
    if (!subplot_mgr_ || stamp_ns <= 0)
        return false;

    if (bag_player_ && bag_player_->is_open())
    {
        const double sec =
            static_cast<double>(stamp_ns - bag_player_->metadata().start_time_ns) * 1e-9;
        if (sec < 0.0 || sec > bag_player_->duration_sec())
        {
            set_status("This log message is outside the open bag", 3.0f, StatusSeverity::Info);
            return false;
        }
        seek_bag(sec);
        subplot_mgr_->show_time(sec, false);
        return true;
    }

    if (subplot_mgr_->show_time(static_cast<double>(stamp_ns) * 1e-9, true))
        return true;
    set_status("No plotted data at the time of this log message", 3.0f, StatusSeverity::Info);
    return false;
}

void RosAppShell::step_bag(int steps)
{
    if (!bag_player_ || !bag_player_->is_open() || steps == 0)
        return;

    const int       slot = bag_reference_slot();
    const PlotXAxis axis = slot >= 1 ? plot_x_axis(slot) : PlotXAxis{};
    const double    step = playhead_key_step(axis, bag_player_->duration_sec());
    seek_bag(bag_player_->playhead_sec() + static_cast<double>(steps) * step);
}

PlotXAxis RosAppShell::plot_x_axis(int slot) const
{
    PlotXAxis   axis;
    const auto* se = subplot_mgr_ ? subplot_mgr_->slot_entry_pub(slot) : nullptr;
    if (!se || !se->axes)
        return axis;

    const auto& vp = se->axes->viewport();
    const auto  xl = se->axes->x_limits();
    axis.left_px   = static_cast<double>(vp.x);
    axis.width_px  = static_cast<double>(vp.w);
    axis.x_min     = xl.min;
    axis.x_max     = xl.max;
    return axis;
}

int RosAppShell::bag_reference_slot()
{
    if (!subplot_mgr_)
        return -1;

    const auto is_time_series = [this](int slot)
    {
        const auto* se = subplot_mgr_->slot_entry_pub(slot);
        return se && se->active() && se->axis_mode == AxisMode::TimeSeries
               && se->series_count() > 0;
    };

    const int selected = selected_slot();
    if (selected >= 1 && is_time_series(selected))
        return selected;
    for (int s = 1; s <= subplot_mgr_->capacity(); ++s)
    {
        if (is_time_series(s))
            return s;
    }
    return -1;
}

void RosAppShell::seek_bag_to_pixel(int slot, float px)
{
    if (!bag_player_ || !bag_player_->is_open())
        return;
    const double t =
        pixel_to_bag_time(plot_x_axis(slot), static_cast<double>(px), bag_player_->duration_sec());
    if (std::isfinite(t))
        seek_bag(t);
}

bool RosAppShell::open_bag(const std::string& path, bool switch_layout)
{
    if (!bag_player_ || !bag_info_)
        return false;

    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec))
    {
        set_status("Bag open failed: no such file: " + path, 4.0f, StatusSeverity::Error);
        return false;
    }

    // One bag at a time; the old one is closed (and its plots cleared) first.
    // Opening another bag keeps the layout remembered from before the first one.
    const auto layout_before = layout_before_bag_;
    layout_before_bag_.reset();
    close_bag();
    layout_before_bag_ = layout_before;

    if (!bag_info_->open_bag(path))
    {
        set_status("Bag open failed: " + bag_info_->summary().last_error,
                   4.0f,
                   StatusSeverity::Error);
        restore_layout_after_bag();
        return false;
    }
    if (!bag_player_->open(path))
    {
        set_status("Bag open failed: " + bag_player_->last_error(), 4.0f, StatusSeverity::Error);
        bag_info_->close_bag();
        restore_layout_after_bag();
        return false;
    }

    // An empty layout gets the review layout; plots the user already has stay.
    if (switch_layout && active_plot_count() == 0)
    {
        if (!layout_before_bag_)
            layout_before_bag_ = current_preset_;
        apply_layout_preset(LayoutPreset::BagReview);
    }

    on_bag_opened(path);
    set_panel_visible("ros.bag_info", true);

    // Plots still waiting for a live topic (--topics) are answered by the bag.
    const auto bag_topics = bag_player_->metadata().topics;
    for (const auto& topic : bag_topics)
    {
        if (!topic.type.empty())
            retry_pending_plots(topic.name, topic.type);
    }
    if (!pending_expression_entries_.empty())
        retry_pending_expressions();

    if (session_mgr_)
        session_mgr_->push_recent_bag(path);
    sync_recent_bags_menu();
    return true;
}

void RosAppShell::close_bag()
{
    const bool player_open = bag_player_ && bag_player_->is_open();
    const bool info_open   = bag_info_ && bag_info_->is_open();
    if (!player_open && !info_open && !workspace_state_.clock.is_bag_mode())
        return;

    // The loader reads the file the player is about to close.
    if (bag_loader_)
        bag_loader_->cancel();

    if (bag_player_)
    {
        bag_player_->stop();
        bag_player_->close();
    }
    if (bag_info_)
        bag_info_->close_bag();

    on_bag_closed();
    set_panel_visible("ros.bag_playback", false);
    restore_layout_after_bag();
}

void RosAppShell::restore_layout_after_bag()
{
    const auto before = layout_before_bag_;
    layout_before_bag_.reset();
    // A layout the user chose while the bag was open stays.
    if (before && *before != LayoutPreset::BagReview && current_preset_ == LayoutPreset::BagReview)
        apply_layout_preset(*before);
}

bool RosAppShell::bag_needs_fields() const
{
    return bag_player_ && bag_player_->is_open() && active_plot_count() == 0;
}

void RosAppShell::sync_playhead_to_panels(double playhead_sec)
{
    if (subplot_mgr_ && workspace_state_.clock.is_bag_mode())
        subplot_mgr_->set_now(playhead_sec);

    if (topic_echo_ && workspace_state_.clock.is_bag_mode())
        topic_echo_->set_bag_playhead(playhead_sec);
}

}   // namespace spectra::adapters::ros2
