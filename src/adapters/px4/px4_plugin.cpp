// px4_plugin.cpp — the PX4 add-on, attached to each window of the main app.

#include "adapters/px4/px4_plugin.hpp"

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <chrono>
    #include <cstdio>
    #include <cstring>
    #include <exception>
    #include <filesystem>
    #include <memory>
    #include <optional>
    #include <string>
    #include <unordered_set>
    #include <vector>

    #include "adapters/px4/logs/px4_log_helpers.hpp"
    #include "adapters/px4/logs/px4_presets.hpp"
    #include "adapters/px4/logs/px4_session.hpp"
    #include "adapters/px4/logs/px4_timeline.hpp"
    #include "adapters/px4/px4_launch.hpp"
    #include "adapters/px4/ui/mavlink_live.hpp"
    #include "adapters/px4/ui/mavlink_provider.hpp"
    #include "adapters/px4/ui/px4_log_file_view.hpp"
    #include "adapters/px4/ui/px4_log_playhead.hpp"
    #include "adapters/px4/ui/px4_log_plots.hpp"
    #include "adapters/px4/ui/px4_ulog_binding.hpp"
    #include "io/logs/ulog_log_reader.hpp"
    #include <spectra/figure.hpp>

    #include "spectra/logger.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/data_sidebar/data_sidebar_model.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/logs/log_browser_panel.hpp"
    #include "ui/overlay/canvas_overlay_layer.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/shell/panel.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/workspace/binding_resolver.hpp"
    #include "ui/workspace/builtin_native_plugins.hpp"

    #include <imgui.h>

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

// What `spectra --addon PX4 ...` (the program spectra-px4) asked for.  Every
// window of that process looks and behaves like a PX4 viewer; the first one
// opens the log and the link of the command line.
struct AppStart
{
    Px4AppConfig config;
    std::string  error;   // a command line that could not be read
    // What the last run had open; written again as the user changes it.
    std::string session_path;
    std::string saved_session;   // as last written
    bool        done = false;
    // The window that keeps the session.  When it closes, another one with a
    // log takes over.
    const void* keeper = nullptr;
};

// One window: its live MAVLink connections and everything registered with it.
class Px4Window
{
   public:
    // `start` is null when Spectra was not started for this add-on.
    Px4Window(WindowHost& host, NativePluginHost& app, Problem& problem, AppStart* start)
        : host_(host), problem_(problem), start_(start)
    {
        live_.set_wake([&app] { app.request_redraw("MAVLink"); });
        wake_ = [&app] { app.request_redraw("PX4 plots"); };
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
            view_factory_ = logs->add_file_view(make_ulog_file_view_factory({}, live_fields()));
        host_.set_ulog_provider(&ulog_binding_);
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

        live_.set_plot_request(
            [this](uint32_t           connection,
                   const std::string& channel,
                   const std::string& field,
                   bool               new_subplot)
            {
                problem_.guard("live plot",
                               [&]
                               {
                                   const auto shown = host_.shown_figures();
                                   plot_live(
                                       connection,
                                       channel,
                                       field,
                                       nullptr,
                                       new_subplot && !shown.empty() ? shown.front() : nullptr);
                               });
            });

        PanelInfo info;
        info.id       = kMavlinkPanelId;
        info.title    = "MAVLink";
        info.category = kMavlinkPanelSection;
        info.icon     = ui::Icon::Link;
        info.slot     = start_ ? ui::shell::DockSlot::Left : ui::shell::DockSlot::Floating;
        panel_        = host_.panels().add_before(
            std::make_unique<CallbackPanel>(std::move(info),
                                            [this](bool* p_open)
                                            {
                                                live_.set_visible(true);
                                                problem_.guard("MAVLink panel",
                                                               [&] { live_.draw(); });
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
            {
                problem_.guard("live update", [&] { live_.update(figure); });
                problem_.guard("timeline", [&] { move_through_log(figure); });
                problem_.guard("flight mode names", [&] { draw_mode_names(); });
                problem_.guard("new live plot",
                               [&]
                               {
                                   if (new_live_subplot_ != 0
                                       && scroll_to_subplot(figure,
                                                            new_live_subplot_,
                                                            ui::figure_area(&figure)))
                                   {
                                       new_live_subplot_ = 0;
                                       wake_();   // seen in the next frame
                                   }
                               });
            });
        // Every pass of the main loop, also while the window is idle: every
        // figure is fed (one in a hidden tab keeps its history), only shown
        // ones ask for a draw.
        tick_ = host_.add_background_tick(
            [this]
            {
                bool redraw = false;
                problem_.guard("live tick", [&] { redraw = background_tick(); });
                if (const auto* logs = host_.log_browser())
                    problem_.guard("plots",
                                   [&]
                                   {
                                       for (const auto& f : logs->files())
                                           if (auto* view = find_px4_file_view(*logs, f.id))
                                               redraw |= view->poll_layouts();
                                   });
                if (start_)
                    problem_.guard("PX4 viewer", [&] { redraw |= app_tick(); });
                else
                    problem_.guard("new logs", [&] { redraw |= open_new_logs(); });
                return redraw;
            });

        // Switched on (again): the plots of these logs were drawn before, or not asked for.
        if (ui::logs::LogBrowserPanel* logs = host_.log_browser();
            logs && (!start_ || start_->done))
            for (const auto& f : logs->files())
                seen_logs_.insert(f.id);
        if (start_)
        {
            host_.set_app_identity("Spectra PX4", [this] { return document_name(); });
            status_segment_ = host_.add_status_segment(
                [this] { problem_.guard("status", [&] { draw_status(); }); });
        }
    }

    void detach()
    {
        if (start_)
        {
            if (start_->keeper == this)
            {
                problem_.guard("session", [&] { save_session_at_close(); });
                start_->keeper = nullptr;
            }
            host_.set_app_identity({}, nullptr);
            if (status_segment_)
                host_.remove_status_segment(status_segment_);
        }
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
        host_.set_ulog_provider(nullptr);
        if (TimelineEditor* timeline = host_.timeline())
            playhead_.release(*timeline);
        if (view_factory_)
            if (ui::logs::LogBrowserPanel* logs = host_.log_browser())
                logs->remove_file_view(view_factory_);
        status_segment_ = tick_ = frame_update_ = welcome_drop_target_ = drop_target_ =
            view_factory_                                              = 0;
        command_registered_                                            = false;
        panel_                                                         = nullptr;
        provider_                                                      = nullptr;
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
        if (payload.topic[0] == '\0')
            return;
        if (payload.live)
        {
            plot_live(payload.source_id, payload.topic, payload.field, axes);
            return;
        }
        Px4LogFileView* view = find_px4_file_view(*logs, payload.source_id);
        if (!view)
        {
            logs->set_status("That log file is no longer open", true);
            return;
        }
        view->plot_payload(payload, axes);
    }

    // A field of a MAVLink channel, or all of them when @p field is empty; as one undo step.
    // @p subplot_of: into a new subplot of this figure.
    void plot_live(uint32_t           connection,
                   const std::string& channel,
                   const std::string& field,
                   Axes*              axes,
                   Figure*            subplot_of = nullptr)
    {
        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        const auto*                c    = live_.find(connection);
        if (!logs || !c)
            return;
        const std::vector<std::string> fields =
            field.empty() ? ui::live::MavlinkLive::channel_fields(*c, channel)
                          : std::vector<std::string>{field};
        if (fields.empty())
            return;
        logs->edit(subplot_of,
                   axes,
                   fields.size() > 1 ? "Plot channel" : "Plot field",
                   [&]
                   {
                       if (subplot_of)
                       {
                           axes              = empty_subplot(*subplot_of);
                           new_live_subplot_ = axes ? axes->instance_id() : 0;
                       }
                       // One axes for all of them; without one a figure is made.
                       Axes* ax = logs->axes_for(axes);
                       if (!ax)
                           return;
                       for (const std::string& f : fields)
                       {
                           std::string error;
                           if (!live_.plot(connection, channel, f, *ax, error))
                               host_.toasts().error("Could not plot " + channel, error);
                       }
                   });
    }

    // ─── Started for PX4 (spectra --addon PX4) ───────────────────────────

    const ui::logs::LogBrowserPanel::OpenFile* current_log()
    {
        const ui::logs::LogBrowserPanel* logs = host_.log_browser();
        return logs ? logs->find_file(main_px4_file(*logs)) : nullptr;
    }

    Px4LogFileView* current_view()
    {
        const auto* log = current_log();
        return log ? find_px4_file_view(*host_.log_browser(), log->id) : nullptr;
    }

    // How layouts name and draw the live fields of this window.
    Px4LogFileView::Live live_fields()
    {
        Px4LogFileView::Live out;
        out.wake     = wake_;
        out.describe = [this](const Series& s, AutoPlotField& f)
        {
            const auto live = live_.live_field(s);
            if (!live)
                return false;
            f.live  = true;
            f.topic = live->channel;
            f.field = live->field;
            f.scale = live->scale;
            return true;
        };
        out.plot = [this](Axes& ax, const AutoPlotField& f) {
            live_.plot_when_received(f.topic,
                                     f.field,
                                     f.right_axis ? ax.twinx() : ax,
                                     f.label,
                                     f.scale);
        };
        return out;
    }

    std::string document_name()
    {
        const auto* log = current_log();
        return log ? log->name : std::string();
    }

    // Applies the command line once, then draws the usual plots of every ULog
    // the user opens in this window.
    bool app_tick()
    {
        bool redraw = false;
        if (!start_->done)
        {
            start_->done = true;
            redraw       = true;
            apply_start();
        }
        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        if (!logs)
            return redraw;
        if (!compare_path_.empty())
        {
            if (logs->is_loading(compare_path_))
                return redraw;
            take_compare_log(*logs);
        }
        redraw |= open_new_logs();
        if (!start_->keeper && current_log())
            start_->keeper = this;
        if (start_->keeper == this && !start_->session_path.empty())
            save_session();
        return redraw;
    }

    // The figure a window starts with, as long as nothing was put into it; else null.
    Figure* untouched_figure()
    {
        const auto shown = host_.shown_figures();
        if (shown.size() != 1 || !shown.front() || !shown.front()->all_axes().empty())
            return nullptr;
        for (const auto& ax : shown.front()->axes())
            if (ax && (!ax->series().empty() || !ax->annotations().empty() || !ax->title().empty()))
                return nullptr;   // a title: a preset that is being read
        return shown.front();
    }

    // Draws the usual plots of the logs the user opened since the last look.  In a Spectra
    // that was not started for PX4 only when the window shows no plot yet.
    bool open_new_logs()
    {
        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        if (!logs)
            return false;
        std::vector<uint32_t> fresh;
        for (const auto& f : logs->files())
            if (seen_logs_.insert(f.id).second)
                fresh.push_back(f.id);
        bool drawn = false;
        for (const uint32_t id : fresh)
        {
            Px4LogFileView* view  = find_px4_file_view(*logs, id);
            Figure* const   empty = start_ ? nullptr : untouched_figure();
            if (!view || (!start_ && !empty && !host_.shown_figures().empty()))
                continue;
            open_log(*view, empty);
            drawn = true;
        }
        return drawn;
    }

    // The plots of a log the user opened: those of the last run for the first
    // one (another log when the last one is gone), else the usual ones, in `empty` when it
    // is not null.
    void open_log(Px4LogFileView& view, Figure* empty)
    {
        if (compare_with_ != 0)
            view.set_comparison(std::exchange(compare_with_, 0), nullptr);
        if (restore_)
        {
            const Px4Session last = *std::exchange(restore_, std::nullopt);
            view.log().set_show_modes(last.show_flight_modes);
            view.log().set_show_events(last.show_events);
            if (view.has_time_origin(last.time_origin))
                view.set_time_origin(last.time_origin);
            if (Px4LogFileView* other = view.comparison())
            {
                if (other->has_time_origin(last.comparison_time_origin))
                    other->set_time_origin(last.comparison_time_origin);
                other->set_manual_offset(last.comparison_manual_offset_s);
            }
            std::error_code ec;
            const auto*     log = host_.log_browser()->find_file(view.file_id());
            if (log && std::filesystem::equivalent(log->path, last.last_file, ec))
                view.set_manual_offset(last.manual_offset_s);
            if (draw_last_plots(view, last))
                return;
        }
        // Drawn for the user, not asked for: a log without these fields opens
        // with its usual line, not with an error.
        ui::logs::LogBrowserPanel& logs   = *host_.log_browser();
        const std::string          status = logs.status();
        if (!view.apply_preset(default_preset_name(), empty))
            logs.set_status(status, false);
        else if (empty)
            for (const FigureId id : host_.figures().figure_ids())
                if (host_.figures().get_figure(id) == empty)
                    host_.figures().set_title(id, default_preset_name());
    }

    // The plots of the last session, each figure in its tab; false when the log has nothing of
    // them.
    bool draw_last_plots(Px4LogFileView& view, const Px4Session& last)
    {
        const auto tabs  = last.tabs();
        FigureId   front = INVALID_FIGURE_ID;
        size_t     drawn = 0;
        for (size_t i = 0; i < tabs.size(); ++i)
        {
            if (!view.draw_layout(tabs[i].title.empty() ? "Last session" : tabs[i].title,
                                  tabs[i].groups))
                continue;
            if (++drawn == 1 || i == last.tab_index)
                front = host_.figures().active_index();
        }
        if (drawn > 1)
        {
            host_.figures().queue_switch(front);
            host_.log_browser()->set_status(
                "Last session: " + std::to_string(drawn) + " tabs of plots",
                false);
        }
        return drawn > 0;
    }

    // ─── The last session ────────────────────────────────────────────────

    // Applies what the last run left, unless the command line says otherwise.
    void load_session(Px4AppConfig& cfg)
    {
        std::error_code ec;
        if (!std::filesystem::exists(start_->session_path, ec))
            return;   // first start
        Px4Session  last;
        std::string error;
        if (!last.load(start_->session_path, error))
        {
            SPECTRA_LOG_WARN("px4", "session ignored: {}", error);
            host_.toasts().warning("Session not restored", error);
            return;
        }
        if (!cfg.window_from_cli)
            cfg.time_window_s = last.history_window_s;
        // The last link is offered again, not opened.
        std::string link_error;
        if (const auto link = parse_mavlink_endpoint(last.link, link_error);
            link && !cfg.link && !cfg.port_from_cli)
            cfg.link = *link;
        if (!cfg.send_heartbeat_from_cli)
            cfg.send_heartbeat = last.send_heartbeat;
        if (!cfg.rate_requests_from_cli)
            cfg.rate_requests = last.rate_requests;
        // A log on the command line takes the place of the last one, and its plots
        // when some are of a log.  Another comparison starts unaligned.
        const auto same_file = [](const std::string& a, const std::string& b)
        {
            std::error_code differs;
            return std::filesystem::equivalent(a, b, differs) && !differs;
        };
        if (!cfg.compare_file.empty()
            && !(same_file(cfg.compare_file, last.comparison_file)
                 && (cfg.ulog_file.empty() || same_file(cfg.ulog_file, last.last_file))))
        {
            last.time_origin                = TimeOrigin::Boot;
            last.comparison_time_origin     = TimeOrigin::Boot;
            last.comparison_manual_offset_s = 0.0;
        }
        if (!cfg.ulog_file.empty())
        {
            if (only_live(last))
            {
                last.groups.clear();
                last.other_tabs.clear();
            }
        }
        else
        {
            if (std::filesystem::exists(last.last_file, ec))
            {
                cfg.ulog_file = last.last_file;
                if (cfg.compare_file.empty() && std::filesystem::exists(last.comparison_file, ec))
                    cfg.compare_file = last.comparison_file;
            }
        }
        restore_ = std::move(last);
    }

    static bool only_live(const Px4Session& session)
    {
        for (const auto& tab : session.tabs())
            for (const auto& g : tab.groups)
                for (const auto& f : g.fields)
                    if (!f.live)
                        return false;
        return true;
    }

    // Plots of live fields alone need no log.
    void restore_live_plots()
    {
        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        const auto tabs = restore_ ? restore_->tabs() : std::vector<Px4Session::Tab>{};
        if (!logs || tabs.empty() || !only_live(*restore_))
            return;
        for (const auto& tab : tabs)
            if (Figure* figure = logs->new_figure(tab.title.empty() ? "Live" : tab.title))
            {
                plot_px4_layout(*figure, tab.groups, {nullptr, nullptr, live_fields().plot});
                restore_.reset();
            }
    }

    Px4Session capture_session()
    {
        Px4Session s;
        // The next start may be in another folder.
        const auto whole_path = [](const std::string& path)
        {
            std::error_code ec;
            const auto      whole = std::filesystem::absolute(path, ec);
            return ec ? path : whole.string();
        };
        if (const auto* log = current_log())
            s.last_file = whole_path(log->path);
        Px4LogFileView* view = current_view();
        if (view)
        {
            s.show_flight_modes = view->log().show_modes();
            s.show_events       = view->log().show_events();
            s.time_origin       = view->time_origin();
            s.manual_offset_s   = view->manual_offset();
            if (const Px4LogFileView* other = view->comparison())
            {
                if (const auto* f = host_.log_browser()->find_file(other->file_id()))
                    s.comparison_file = whole_path(f->path);
                s.comparison_time_origin     = other->time_origin();
                s.comparison_manual_offset_s = other->manual_offset();
            }
        }
        s.history_window_s = live_.view_seconds();
        s.link             = live_.link_text();
        s.send_heartbeat   = live_.default_send_heartbeat();
        s.rate_requests    = live_.default_rate_requests();
        if (!live_.connections().empty())
        {
            const auto& c    = *live_.connections().front();
            s.link           = c.link;
            s.send_heartbeat = c.bridge->send_heartbeat();
            s.rate_requests  = c.bridge->rate_requests_allowed();
        }
        capture_tabs(s, view);
        // The last log did not open (moved, on another drive, cancelled): it and
        // its plots stay remembered until something else is plotted.
        if (restore_ && s.groups.empty())
        {
            Px4Session kept       = *restore_;
            kept.history_window_s = s.history_window_s;
            kept.link             = s.link;
            kept.send_heartbeat   = s.send_heartbeat;
            kept.rate_requests    = s.rate_requests;
            return kept;
        }
        return s;
    }

    // The plots of every figure of this window.  Those of another log are left out.
    void capture_tabs(Px4Session& s, Px4LogFileView* view)
    {
        const auto    shown  = host_.shown_figures();
        const Figure* active = shown.empty() ? nullptr : shown.front();
        const auto*   logs   = host_.log_browser();
        const auto*   log    = view && logs ? logs->find_file(view->file_id()) : nullptr;
        for (const FigureId id : host_.figures().figure_ids())
        {
            const Figure* figure = host_.figures().get_figure(id);
            if (!figure)
                continue;
            Px4Session::Tab tab;
            tab.groups =
                view ? view->layout_of(*figure)
                     : capture_px4_layout(*figure, nullptr, nullptr, live_fields().describe);
            if (tab.groups.empty())
                continue;
            // The name of the log is added again when several are open.
            tab.title = host_.figures().get_title(id);
            if (const std::string of = log ? " - " + log->name : std::string();
                !of.empty() && tab.title.ends_with(of))
                tab.title.resize(tab.title.size() - of.size());
            if (figure == active)
            {
                s.tab_index = s.other_tabs.size();
                s.title     = std::move(tab.title);
                s.groups    = std::move(tab.groups);
            }
            else
                s.other_tabs.push_back(std::move(tab));
        }
        if (!s.groups.empty() || s.other_tabs.empty())
            return;
        // The tab in front shows nothing of the log.
        s.title  = std::move(s.other_tabs.front().title);
        s.groups = std::move(s.other_tabs.front().groups);
        s.other_tabs.erase(s.other_tabs.begin());
        s.tab_index = 0;
    }

    // What changed since save_session() last looked.  Not when the plots or the
    // logs are not there: the window is empty, or was closed while it read them.
    void save_session_at_close()
    {
        const auto* logs = host_.log_browser();
        if (start_->session_path.empty() || !start_->done || !logs || logs->loading()
            || host_.shown_figures().empty())
            return;
        next_save_ = {};
        save_session();
    }

    // Writes the session when it changed, looking once a second.
    void save_session()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_save_)
            return;
        next_save_ = now + std::chrono::seconds(1);
        // While the last log is read there is nothing to say about it.
        if (const auto* logs = host_.log_browser(); restore_ && logs && logs->loading())
            return;
        const Px4Session s    = capture_session();
        std::string      text = s.to_json_text();
        if (text == start_->saved_session)
            return;
        std::string error;
        if (!s.save(start_->session_path, error))
            SPECTRA_LOG_WARN("px4", "session not saved: {}", error);
        start_->saved_session = std::move(text);   // also after a failure: not once a second
    }

    // ─── Overlays ────────────────────────────────────────────────────────

    // The Timeline panel, while open, runs over the log of `figure` (the active one).
    void move_through_log(Figure& figure)
    {
        TimelineEditor* timeline = host_.timeline();
        const auto*     logs     = host_.log_browser();
        const auto*     panel    = host_.panels().find("core.timeline");
        if (!timeline || !logs)
            return;
        Px4LogFileView* view = nullptr;
        if (panel && panel->visible() && !figure.has_animation())
            for (const auto& f : logs->files())
                if (Px4LogFileView* v = find_px4_file_view(*logs, f.id);
                    v && !view && !v->log().time_axes(figure).empty())
                    view = v;
        if (!view)
        {
            playhead_.release(*timeline);
            return;
        }
        const double offset      = view->log().time_offset();
        const bool   time_of_day = view->time_origin() == TimeOrigin::Utc;
        const auto   shown =
            playhead_.update(*timeline,
                             view->file_id(),
                             px4_log_time_span(view->log().fields().reader()),
                             offset,
                             [=](double t) { return ruler_time_text(t, time_of_day); });
        if (!shown)
            return;
        timeline->set_marks(timeline_marks(view->log(), figure));
        if (shown->moved)
            view->log().follow(figure, shown->t);
        for (Figure* f : host_.shown_figures())
            if (f)
                view->draw_playhead(*f, shown->t);
    }

    void draw_mode_names()
    {
        const auto* logs = host_.log_browser();
        if (!logs || logs->files().empty())
            return;
        for (Figure* figure : host_.shown_figures())
            for (const auto& f : logs->files())
                if (const Px4LogFileView* view = find_px4_file_view(*logs, f.id); view && figure)
                {
                    view->draw_mode_names(*figure);
                    view->draw_time_mark(*figure);
                    view->draw_loading_notes(*figure);
                }
    }

    void draw_status()
    {
        std::vector<StatusItem> items;
        if (Px4LogFileView* view = current_view())
        {
            const auto*           log   = current_log();
            const Px4LogFileView* other = view->comparison();
            const auto* b = other ? host_.log_browser()->find_file(other->file_id()) : nullptr;
            items.push_back({(b ? "A: " : "ULog: ") + log->name, 0});
            if (b)
                items.push_back({"B: " + b->name, 0});
            if (const auto span = px4_log_time_span(view->log().fields().reader()))
            {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "Duration: %.1f s", span->duration_s());
                items.push_back({buf, 1});
            }
        }
        for (const auto& c : live_.connections())
            items.push_back({c->link + ": " + ui::live::MavlinkLive::status_text(*c), 0});
        if (items.empty())
            return;
        // Room is left for the frame rate, which follows.
        const std::string line =
            fit_status_line(items,
                            ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 5.0f,
                            [](const std::string& t) { return ImGui::CalcTextSize(t.c_str()).x; });
        if (!line.empty())
            ImGui::TextUnformatted(line.c_str());
    }

    void apply_start()
    {
        Px4AppConfig& cfg = start_->config;
        start_->keeper    = this;
        if (!start_->session_path.empty())
            load_session(cfg);
        // Logs and the link beside the plots, as tabs of one column, unless the app
        // remembers where the user moved them.
        if (ui::shell::Panel* logs = host_.panels().find("core.logs"))
            logs->dock_at(ui::shell::DockSlot::Left, 0.32f);
        if (panel_)
            panel_->dock_at(ui::shell::DockSlot::Left, 0.32f);
        // The plots drawn now are on screen by then.
        next_save_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);

        if (!start_->error.empty())
            host_.toasts().error("The PX4 options were not read", start_->error);
        for (const std::string& option : cfg.unused_options)
            SPECTRA_LOG_WARN("px4", "{} has no effect any more", option);

        live_.set_history_seconds(std::max(cfg.time_window_s, live_.history_seconds()));
        live_.set_view_seconds(cfg.time_window_s);

        const std::string link =
            cfg.link ? cfg.link->to_string() : "udp://:" + std::to_string(cfg.port);
        live_.set_link_text(link);
        live_.set_default_send_heartbeat(cfg.send_heartbeat);
        live_.set_default_rate_requests(cfg.rate_requests);
        if (cfg.auto_connect)
        {
            std::string error;
            if (live_.connect(link, error) == 0)
                host_.toasts().error("Could not connect to " + link, error);
            live_.set_visible(true);
            if (panel_)
                panel_->set_visible(true);
        }

        ui::logs::LogBrowserPanel* logs = host_.log_browser();
        if (logs)
            logs->set_visible(true);
        // Before the first log: they are read in this order.
        if (logs && !cfg.compare_file.empty())
        {
            compare_path_ = cfg.compare_file;
            if (logs->open(cfg.compare_file) == ui::logs::LogBrowserPanel::OpenState::Failed)
            {
                host_.toasts().error("Could not open " + compare_path_, logs->status());
                compare_path_.clear();
            }
        }
        if (cfg.ulog_file.empty())
            restore_live_plots();
        else if (!host_.open_path(cfg.ulog_file))
            SPECTRA_LOG_WARN("px4", "could not open {}", cfg.ulog_file);
    }

    // The log to compare with has been read, or cannot be: it is drawn with the
    // first log instead of by itself.
    void take_compare_log(const ui::logs::LogBrowserPanel& logs)
    {
        const auto file = std::find_if(logs.files().begin(),
                                       logs.files().end(),
                                       [&](const auto& f) { return f.path == compare_path_; });
        if (file != logs.files().end())
        {
            compare_with_ = file->id;
            seen_logs_.insert(compare_with_);
        }
        else
            host_.toasts().error("Could not open " + compare_path_, logs.status());
        compare_path_.clear();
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
    AppStart*   start_;
    // Any thread: another pass of the main loop.
    std::function<void()> wake_;
    // Logs whose plots were drawn, by their id in the Log Browser.
    std::unordered_set<uint32_t>          seen_logs_;
    std::string                           compare_path_;       // log B while it is read
    uint32_t                              compare_with_ = 0;   // log B of the next log opened
    std::optional<Px4Session>             restore_;            // for the first log opened
    std::chrono::steady_clock::time_point next_save_{};
    // Layouts with ulog:// bindings read the current log.
    Px4UlogBindingProvider ulog_binding_{
        [this]() -> Px4LogFields
        {
            const Px4LogFileView* view = current_view();
            return view ? view->log().fields() : Px4LogFields{};
        },
        [this](const Series&      series,
               const std::string& topic,
               const std::string& path,
               uint8_t            multi_id)
        {
            for (const auto& f : host_.log_browser()->files())
                if (Px4LogFileView* view = find_px4_file_view(*host_.log_browser(), f.id))
                    view->log().filled(series, f.id == bound_log_, topic, path, multi_id);
        },
        [this](const std::string& file) -> Px4UlogBindingProvider::Log
        {
            const auto* log  = file.empty() ? current_log() : host_.log_browser()->file_named(file);
            const auto* view = log ? find_px4_file_view(*host_.log_browser(), log->id) : nullptr;
            bound_log_       = view ? log->id : 0;
            return view ? Px4UlogBindingProvider::Log{view->log().fields(), log->source}
                        : Px4UlogBindingProvider::Log{};
        }};
    uint32_t bound_log_ = 0;   // the log that the provider read last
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
    uint64_t                        status_segment_      = 0;
    uint64_t                        new_live_subplot_    = 0;   // to scroll to
    Px4LogPlayhead                  playhead_;
};

class Px4Plugin final : public NativePlugin
{
   public:
    Px4Plugin(NativePluginHost&                              app,
              const std::optional<std::vector<std::string>>& launch_args,
              const std::string&                             config_dir)
        : app_(app)
    {
        if (!launch_args)
            return;
        start_         = std::make_unique<AppStart>();
        start_->config = parse_px4_args(*launch_args, start_->error);
        if (!config_dir.empty())
            start_->session_path =
                (std::filesystem::path(config_dir) / "px4_session.json").string();
    }

    void attach_window(WindowHost& window) override
    {
        problem_.guard("window setup",
                       [&] {
                           windows_.push_back(
                               std::make_unique<Px4Window>(window, app_, problem_, start_.get()));
                       });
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

    std::unique_ptr<UlogBindingProvider> log_fields(const ui::logs::LogBrowserPanel& logs) override
    {
        return std::make_unique<Px4UlogBindingProvider>(
            Px4UlogBindingProvider::SourceFn{},
            Px4UlogBindingProvider::LineFn{},
            [&logs](const std::string& file)
            {
                Px4UlogBindingProvider::Log out;
                const auto use = [&](const ui::logs::LogBrowserPanel::OpenFile& log)
                {
                    const auto* ulog = dynamic_cast<const logs::ULogLogReader*>(log.reader.get());
                    if (ulog)
                        out = {Px4LogFields(*ulog), log.source};
                };
                if (!file.empty())
                {
                    if (const auto* log = logs.file_named(file))
                        use(*log);
                }
                else   // the one opened last
                    for (const auto& log : logs.files())
                        use(log);
                return out;
            });
    }

    std::string problem() const override { return problem_.text; }

   private:
    NativePluginHost&                       app_;
    Problem                                 problem_;   // outlives the windows
    std::unique_ptr<AppStart>               start_;     // so does this
    std::vector<std::unique_ptr<Px4Window>> windows_;
};

}   // namespace

NativePluginCreateResult create_px4_plugin(NativePluginHost& host)
{
    return {std::make_unique<Px4Plugin>(host, host.launch_args(kPx4PluginName), host.config_dir()),
            {}};
}

void register_px4_builtin_plugin()
{
    register_builtin_native_plugin(kPx4PluginName, &create_px4_plugin, /*opt_in=*/true);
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
