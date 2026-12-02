#pragma once

// LiveConnectionPanel — ImGui panel for real-time PX4/MAVLink telemetry.
//
// Provides controls for connecting to a PX4 instance via UDP, displays
// connection status, message rates, and allows selecting channels/fields
// to add to the live plot.

#include "../px4_bridge.hpp"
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
    void set_connect_callback(std::function<void(uint16_t)> cb) { connect_cb_ = std::move(cb); }
    void set_disconnect_callback(std::function<void()> cb) { disconnect_cb_ = std::move(cb); }

    /// Seed / update the port field (from --port or the active link).
    void set_port(uint16_t port) { port_ = port; }
    int  port() const { return port_; }

    /// Same action as the Connect / Disconnect buttons (also used by tests).
    void request_connect()
    {
        if (connect_cb_)
            connect_cb_(static_cast<uint16_t>(port_));
    }
    void request_disconnect()
    {
        if (disconnect_cb_)
            disconnect_cb_();
    }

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
    void draw_channel_list();

    spectra::PanelDetachController detach_ctrl_;

    // Track docked state for undock-transition detection.
    bool was_docked_{true};

    Px4Bridge&      bridge_;
    Px4PlotManager* plot_mgr_;

    // Connection config.
    int port_{14540};

    std::function<void(uint16_t)> connect_cb_;
    std::function<void()>         disconnect_cb_;
};

}   // namespace spectra::adapters::px4
