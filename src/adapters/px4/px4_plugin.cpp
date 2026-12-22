// px4_plugin.cpp — the PX4 add-on, attached to each window of the main app.

#include "adapters/px4/px4_plugin.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <cstring>
    #include <exception>
    #include <memory>
    #include <string>
    #include <vector>

    #include "adapters/px4/logs/px4_log_helpers.hpp"
    #include "adapters/px4/ui/mavlink_live.hpp"
    #include "adapters/px4/ui/mavlink_provider.hpp"
    #include "adapters/px4/ui/px4_log_file_view.hpp"
    #include "spectra/logger.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/data_sidebar/data_sidebar_model.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/logs/log_browser_panel.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/workspace/builtin_native_plugins.hpp"

namespace spectra::px4
{

namespace
{

// The MAVLink panel.  Not a "core." id: the shell draws it on the empty
// window too, like every plugin panel.
constexpr const char* kMavlinkPanelId      = "px4.mavlink";
constexpr const char* kMavlinkToggleCmd    = "panel.toggle_mavlink";
constexpr const char* kMavlinkPanelBefore  = "core.settings";
constexpr const char* kMavlinkPanelSection = "Panels";

// What went wrong first, for the Plugins panel.
struct Problem
{
    std::string text;

    // Runs @p fn.  Nothing may be thrown into the host: a release build of the
    // plugin has its own C++ runtime, and the host's cannot catch it.
    template <typename Fn>
    bool guard(const char* what, Fn&& fn)
    {
        std::string error;
        try
        {
            fn();
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
        }
        catch (...)
        {
            error = "unknown exception";
        }
        if (text.empty())
        {
            text = std::string(what) + ": " + error;
            SPECTRA_LOG_WARN("px4", "{}", text);
        }
        return false;
    }
};

// One window: its live MAVLink connections and everything registered with it.
class Px4Window
{
   public:
    Px4Window(WindowHost& host, Problem& problem) : host_(host), problem_(problem)
    {
        try
        {
            attach();
        }
        catch (...)
        {
            detach();
            throw;
        }
    }

    ~Px4Window() { detach(); }

    Px4Window(const Px4Window&)            = delete;
    Px4Window& operator=(const Px4Window&) = delete;

    WindowHost& host() const { return host_; }

   private:
    void attach()
    {
        using ui::shell::CallbackPanel;
        using ui::shell::PanelInfo;

        // ULog files in the Log Browser.
        if (ui::logs::LogBrowserPanel* logs = host_.log_browser())
            view_factory_ = logs->add_file_view(make_ulog_file_view_factory());
        drop_target_ = host_.add_canvas_drop_target(
            PX4_FIELD_DRAG_TYPE,
            [this](const void* data, size_t size, Axes* axes)
            { problem_.guard("field drop", [&] { drop_field(data, size, axes); }); });
        welcome_drop_target_ = host_.add_welcome_drop_target(
            PX4_FIELD_DRAG_TYPE,
            [this](const void* data, size_t size)
            { problem_.guard("field drop", [&] { drop_field(data, size, nullptr); }); });

        // Live MAVLink: data sidebar source, panel, command, feeds.
        provider_ = host_.data_sidebar().add_provider(
            std::make_unique<ui::data_sidebar::MavlinkProvider>(&live_));

        PanelInfo info;
        info.id       = kMavlinkPanelId;
        info.title    = "MAVLink";
        info.category = kMavlinkPanelSection;
        info.icon     = ui::Icon::Link;
        info.slot     = ui::shell::DockSlot::Floating;
        panel_        = host_.panels().add_before(
            std::make_unique<CallbackPanel>(std::move(info),
                                            [this](bool* p_open)
                                            {
                                                live_.set_visible(true);
                                                live_.draw();
                                                if (p_open && !live_.is_visible())
                                                    *p_open = false;
                                            }),
            kMavlinkPanelBefore);

        host_.commands().register_command(
            kMavlinkToggleCmd,
            "Toggle MAVLink Panel",
            [this] { host_.panels().toggle(kMavlinkPanelId); },
            "",
            "Panel",
            static_cast<uint16_t>(ui::Icon::Link));
        command_registered_ = true;

        // New samples of live series on the figure on screen, every frame.
        frame_update_ = host_.add_frame_update(
            [this](Figure& figure)
            { problem_.guard("live update", [&] { live_.update(figure); }); });
        // Every pass of the main loop, also while the window is idle: every
        // figure is fed (one in a hidden tab keeps its history), only shown
        // ones ask for a draw.
        tick_ = host_.add_background_tick(
            [this]
            {
                bool redraw = false;
                problem_.guard("live tick", [&] { redraw = background_tick(); });
                return redraw;
            });
    }

    void detach()
    {
        if (tick_)
            host_.remove_background_tick(tick_);
        if (frame_update_)
            host_.remove_frame_update(frame_update_);
        if (command_registered_)
            host_.commands().unregister_command(kMavlinkToggleCmd);
        if (panel_)
            host_.panels().remove(kMavlinkPanelId);
        if (provider_)
            host_.data_sidebar().remove_provider(provider_);
        if (welcome_drop_target_)
            host_.remove_welcome_drop_target(welcome_drop_target_);
        if (drop_target_)
            host_.remove_canvas_drop_target(drop_target_);
        if (view_factory_)
            if (ui::logs::LogBrowserPanel* logs = host_.log_browser())
                logs->remove_file_view(view_factory_);
        tick_ = frame_update_ = welcome_drop_target_ = drop_target_ = view_factory_ = 0;
        command_registered_                                                         = false;
        panel_                                                                      = nullptr;
        provider_                                                                   = nullptr;
    }

    // A field (or a whole topic) dragged from a ULog panel of the Log Browser,
    // plotted like a log field with the log's flight modes.  `axes` null: the
    // empty window, the Log Browser makes a figure.
    void drop_field(const void* data, size_t size, Axes* axes)
    {
        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        if (!logs || !logs->has_axes_provider() || size != sizeof(Px4FieldDragPayload))
            return;
        Px4FieldDragPayload payload;
        std::memcpy(&payload, data, sizeof(payload));
        payload.topic[sizeof(payload.topic) - 1] = '\0';
        payload.field[sizeof(payload.field) - 1] = '\0';
        if (payload.live || payload.topic[0] == '\0')
            return;
        Px4LogFileView* view = find_px4_file_view(*logs, payload.source_id);
        if (!view)
        {
            logs->set_status("That log file is no longer open", true);
            return;
        }
        view->plot_payload(payload, axes);
    }

    bool background_tick()
    {
        // The panel's switch (menu, nav rail, command) and the panel's own
        // state (closed with its X, opened from the data sidebar) agree.
        if (panel_)
        {
            const bool shown = panel_->visible();
            if (shown != last_panel_visible_)
                live_.set_visible(shown);
            else if (live_.is_visible() != shown)
                panel_->set_visible(live_.is_visible());
            last_panel_visible_ = panel_->visible();
        }

        if (live_.connections().empty() && live_.feed_count() == 0)
            return false;
        std::vector<Figure*> all;
        FigureManager&       figures = host_.figures();
        for (const FigureId id : figures.figure_ids())
            if (Figure* fig = figures.get_figure(id))
                all.push_back(fig);
        const std::vector<Figure*> shown = host_.shown_figures();
        for (Figure* fig : shown)
            if (std::find(all.begin(), all.end(), fig) == all.end())
                all.push_back(fig);
        return live_.tick(all, shown);
    }

    WindowHost& host_;
    Problem&    problem_;
    // Outlives the registrations above: detach() runs before it is destroyed.
    ui::live::MavlinkLive           live_;
    ui::data_sidebar::DataProvider* provider_            = nullptr;
    ui::shell::Panel*               panel_               = nullptr;
    bool                            command_registered_  = false;
    bool                            last_panel_visible_  = false;
    uint64_t                        view_factory_        = 0;
    uint64_t                        drop_target_         = 0;
    uint64_t                        welcome_drop_target_ = 0;
    uint64_t                        frame_update_        = 0;
    uint64_t                        tick_                = 0;
};

class Px4Plugin final : public NativePlugin
{
   public:
    void attach_window(WindowHost& window) override
    {
        problem_.guard("window setup",
                       [&] { windows_.push_back(std::make_unique<Px4Window>(window, problem_)); });
    }

    void detach_window(WindowHost& window) override
    {
        problem_.guard("window teardown",
                       [&]
                       {
                           std::erase_if(windows_,
                                         [&](const std::unique_ptr<Px4Window>& w)
                                         { return &w->host() == &window; });
                       });
    }

    void shutdown() override
    {
        problem_.guard("shutdown", [&] { windows_.clear(); });
    }

    std::string problem() const override { return problem_.text; }

   private:
    Problem                                 problem_;   // outlives the windows
    std::vector<std::unique_ptr<Px4Window>> windows_;
};

}   // namespace

NativePluginCreateResult create_px4_plugin(NativePluginHost& /*host*/)
{
    return {std::make_unique<Px4Plugin>(), {}};
}

void register_px4_builtin_plugin()
{
    register_builtin_native_plugin(kPx4PluginName, &create_px4_plugin);
}

}   // namespace spectra::px4

#else   // !SPECTRA_USE_IMGUI

namespace spectra::px4
{

NativePluginCreateResult create_px4_plugin(NativePluginHost& /*host*/)
{
    return {nullptr, "the PX4 add-on needs the ImGui window UI"};
}

void register_px4_builtin_plugin() {}

}   // namespace spectra::px4

#endif   // SPECTRA_USE_IMGUI
