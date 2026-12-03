#include "ros_app_shell.hpp"

#include <filesystem>
#include <system_error>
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
        subplot_mgr_->set_now(now_s);
        subplot_mgr_->resume_all_scroll();
    }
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
    close_bag();

    if (!bag_info_->open_bag(path))
    {
        set_status("Bag open failed: " + bag_info_->summary().last_error,
                   4.0f,
                   StatusSeverity::Error);
        return false;
    }
    if (!bag_player_->open(path))
    {
        set_status("Bag open failed: " + bag_player_->last_error(), 4.0f, StatusSeverity::Error);
        bag_info_->close_bag();
        return false;
    }

    // An empty layout gets the review layout; plots the user already has stay.
    if (switch_layout && active_plot_count() == 0)
        apply_layout_preset(LayoutPreset::BagReview);

    on_bag_opened(path);
    set_panel_visible("ros.bag_info", true);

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

    if (bag_player_)
    {
        bag_player_->stop();
        bag_player_->close();
    }
    if (bag_info_)
        bag_info_->close_bag();

    on_bag_closed();
    set_panel_visible("ros.bag_playback", false);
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
