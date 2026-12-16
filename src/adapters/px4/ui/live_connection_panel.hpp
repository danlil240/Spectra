#pragma once

// LiveConnectionPanel — ImGui panel for real-time PX4/MAVLink telemetry.
//
// Provides controls for connecting to a PX4 instance (UDP, TCP or serial,
// chosen by one connection string), displays the connection status and the rate
// of every message, allows selecting channels/fields to add to the live plot,
// and can ask the vehicle for other message rates.

#include "adapters/px4/mavlink/px4_bridge.hpp"
#include "../px4_plot_manager.hpp"

#include <ui/panel/panel_detach_controller.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace spectra
{
class WindowManager;
}

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// LiveConnectionPanel
// ---------------------------------------------------------------------------

class LiveConnectionPanel
{
   public:
    explicit LiveConnectionPanel(Px4Bridge& bridge, Px4PlotManager& plot_mgr);

    // Retarget field adds/listing (spectra-px4 keeps one manager per figure).
    void set_plot_manager(Px4PlotManager& plot_mgr) { plot_mgr_ = &plot_mgr; }
    ~LiveConnectionPanel();

    LiveConnectionPanel(const LiveConnectionPanel&)            = delete;
    LiveConnectionPanel& operator=(const LiveConnectionPanel&) = delete;

    /// Connect / Disconnect go through the app shell (it also hands the bridge
    /// to the plot managers), so the panel never drives the bridge itself.
    void set_connect_callback(std::function<void(const MavlinkEndpoint&)> cb)
    {
        connect_cb_ = std::move(cb);
    }
    void set_disconnect_callback(std::function<void()> cb) { disconnect_cb_ = std::move(cb); }

    /// Seed / update the connection string (from the command line, the session
    /// or the active link).
    void set_link(const MavlinkEndpoint& link)
    {
        link_text_ = link.to_string();
        link_error_.clear();
    }
    /// The same for "listen for UDP on this port".
    void set_port(uint16_t port)
    {
        MavlinkEndpoint link;
        link.port = port;
        set_link(link);
    }
    /// What the connection field holds, and what is wrong with it (empty when
    /// nothing is, or it was not tried yet).
    void               set_link_text(std::string text) { link_text_ = std::move(text); }
    const std::string& link_text() const { return link_text_; }
    const std::string& link_error() const { return link_error_; }

    /// Same action as the Connect / Disconnect buttons (also used by tests).
    void request_connect();
    void request_disconnect()
    {
        if (disconnect_cb_)
            disconnect_cb_();
    }

    // Optional live-plot control hooks wired by Px4AppShell (Pause/Freeze, Follow Live, History
    // Window).
    struct LiveViewHooks
    {
        std::function<bool()>       is_paused;
        std::function<void(bool)>   set_paused;
        std::function<bool()>       is_following;
        std::function<void(bool)>   set_following;
        std::function<double()>     history_window_s;
        std::function<void(double)> set_history_window_s;
    };
    void set_live_view_hooks(LiveViewHooks hooks) { live_hooks_ = std::move(hooks); }

    /// Draw the panel — handles ImGui Begin/End and controller state.
    void draw(bool* p_open = nullptr);

    /// Process deferred OS window create/destroy.
    void process_pending() { detach_ctrl_.process_pending(); }

    /// Wire WindowManager for OS-level panel tearoff.
    void set_window_manager(spectra::WindowManager* wm) { detach_ctrl_.set_window_manager(wm); }

    /// Access the detach controller.
    spectra::PanelDetachController&       detach_controller() { return detach_ctrl_; }
    const spectra::PanelDetachController& detach_controller() const { return detach_ctrl_; }

    // Convenience forwarders.
    const std::string& title() const { return detach_ctrl_.title(); }
    void               set_dock_id(uint32_t id) { detach_ctrl_.set_dock_id(id); }
    bool               is_detached() const { return detach_ctrl_.is_detached(); }
    void               detach() { detach_ctrl_.detach(); }
    void               attach() { detach_ctrl_.attach(); }

   private:
    void draw_content();
    void draw_context_menu();
    void draw_connection_controls();
    void draw_status();
    void draw_rate_request(const std::vector<TelemetryChannelInfo>& channels);
    void draw_channel_list(const std::vector<TelemetryChannelInfo>& channels);
    void draw_channel(const TelemetryChannelInfo& channel);

    spectra::PanelDetachController detach_ctrl_;

    // Track docked state for undock-transition detection.
    bool was_docked_{true};

    Px4Bridge&      bridge_;
    Px4PlotManager* plot_mgr_;

    // Connection config.
    std::string link_text_{MavlinkEndpoint{}.to_string()};
    std::string link_error_;

    // Message rate request being edited.
    uint16_t      rate_target_{0};    // system id << 8 | component id; 0 until one is known
    uint32_t      rate_msg_id_{30};   // ATTITUDE
    float         rate_hz_{10.0f};
    std::string   rate_filter_;
    double        stop_confirm_until_{0.0};
    std::string   channel_filter_;
    LiveViewHooks live_hooks_;

    std::function<void(const MavlinkEndpoint&)> connect_cb_;
    std::function<void()>                       disconnect_cb_;
};

}   // namespace spectra::adapters::px4
