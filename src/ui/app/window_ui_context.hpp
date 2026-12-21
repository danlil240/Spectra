#pragma once

#include <algorithm>
#include <chrono>
#include <functional>
#include <string>
#include <memory>
#include <span>
#include <spectra/figure.hpp>
#include <spectra/fwd.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include <spectra/camera.hpp>

    #include "ui/animation/animation_curve_editor.hpp"
    #include "ui/animation/camera_animator.hpp"
    #include "ui/app/commands/export_paths.hpp"
    #include "ui/app/commands/plugin_export_commands.hpp"
    #include "ui/data/axis_link.hpp"
    #include "ui/input/box_zoom_overlay.hpp"
    #include "ui/commands/command_palette.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/docking/dock_system.hpp"
    #include "ui/figures/figure_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/animation/keyframe_interpolator.hpp"
    #include "ui/overlay/knob_manager.hpp"
    #include "ui/animation/mode_transition.hpp"
    #include "ui/overlay/overlay_registry.hpp"
    #include "ui/commands/shortcut_config.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/figures/tab_bar.hpp"
    #include "ui/figures/tab_drag_controller.hpp"
    #include "ui/animation/timeline_editor.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/data_sidebar/data_sidebar.hpp"
    #include "ui/logs/log_browser_panel.hpp"
    #include "ui/topics/topics_panel.hpp"
    #include "ui/workspace/layout_session.hpp"
    #include "ui/workspace/document_session.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/settings/settings_panel.hpp"
    #include "ui/shell/spectra_app_shell.hpp"
    #include "ui/settings/settings_store.hpp"
    #include "ui/overlay/export_options_dialog.hpp"
    #include "ui/overlay/csv_export_dialog.hpp"
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/animation/animation_controller.hpp"
    #include "ui/input/gesture_recognizer.hpp"
    #include "ui/input/input.hpp"
#endif

namespace spectra
{

class PluginManager;
class OpsUndo;

// Per-window UI subsystem bundle.
// Groups all UI objects that were previously stack-local in App::run()
// so they can be instantiated per-window in multi-window mode.
// One instance per WindowContext.
struct WindowUIContext
{
    // Pointer position of the latest cursor event, in event order.  Button
    // events use it instead of asking the window system where the pointer is
    // now: when a press and its release are handled in one batch (slow
    // frame) "now" is the release point for both, and a fast drag would look
    // like a click.
    double event_cursor_x     = 0.0;
    double event_cursor_y     = 0.0;
    bool   event_cursor_valid = false;
    // The latest cursor move went to an ImGui window (or the palette), not to
    // the plot.  ImGui judges hover from the previous frame, so the move that
    // takes the pointer off a window onto the plot lands here; the frame
    // replays it to the plot once ImGui no longer wants the mouse, so the
    // hover tooltip and readout follow without waiting for another move.
    bool pointer_move_pending = false;

    // Injected ThemeManager (not owned).  Set by WindowManager::init_window_ui()
    // from the App-owned instance.  All commands and UI code that previously
    // called ThemeManager::instance() should use this pointer instead.
    ui::ThemeManager* theme_mgr = nullptr;
#ifdef SPECTRA_USE_IMGUI
    std::unique_ptr<ImGuiIntegration> imgui_ui;
    std::unique_ptr<DataInteraction>  data_interaction;
    std::unique_ptr<TabBar>           figure_tabs;

    BoxZoomOverlay box_zoom_overlay;

    FigureManager*                 fig_mgr = nullptr;   // Owned below via unique_ptr
    std::unique_ptr<FigureManager> fig_mgr_owned;

    DockSystem dock_system;
    bool       dock_tab_sync_guard = false;

    AxisLinkManager axis_link_mgr;

    TimelineEditor       timeline_editor;
    KeyframeInterpolator keyframe_interpolator;
    CameraAnimator       camera_animator;
    AnimationCurveEditor curve_editor;
    // Animated figure whose clock the timeline currently drives (the active
    // one); on a switch the playhead adopts the new figure's own time.
    FigureId timeline_figure_id = INVALID_FIGURE_ID;
    // Playhead at which keyframe tracks were last evaluated, so scrubbing or
    // stepping while paused/stopped applies the tracks once per change.
    float timeline_evaluated_playhead = -1.0f;

    ModeTransition mode_transition;
    // NOTE: per-figure home_limits live on FigureViewModel
    // to FigureViewModel (per-figure state).  Access via fig_mgr->state(id)
    // or fig_mgr->active_state().

    CommandRegistry cmd_registry;
    ShortcutManager shortcut_mgr;
    UndoManager     undo_mgr;
    // undo_mgr's edit hook when the window's undo steps are ops (in-process
    // app): its structure flips wait for the frame end (apply_deferred()).
    std::shared_ptr<OpsUndo> ops_undo;
    CommandPalette           cmd_palette;

    TabDragController tab_drag_controller;

    KnobManager knob_manager;

    // Topics panel.
    // Owned by the per-window UI bundle.  Wiring of IPC callbacks is done
    // externally (by the agent or app shell).
    ui::topics::TopicsPanel topics_panel;

    // Opened layout files: binding providers, recent layouts, Data Bindings window.
    LayoutSession layout_session;

    // Notifications (save/export/open results), drawn bottom-right.
    ui::ToastQueue toasts;

    // This window's .spectra file: path, unsaved changes, close prompt,
    // autosave (wired by make_file_commands / build_window_ui_context).
    DocumentSession document;

    // OS window title.  spectra-px4 and spectra-ros name themselves here and
    // supply what they have open (log, session, bag) as the title's document;
    // their windows show one app view, so the internal "Figure 1" is left out.
    std::string                  title_app_name = "Spectra";
    std::function<std::string()> title_document;

    // Opens any file the user hands to this window (File > Open..., drag and
    // drop): .spectra, CSV/TSV, ULog/MCAP.  Set by make_file_commands().
    std::function<bool(const std::string&)> open_file_fn;
    // Set by the App: offers a path to the plugins' file-open handlers
    // (FileOpenHandlers) before the built-in file types; true when one took it.
    std::function<bool(const std::string&)> plugin_file_open;

    // Log browser (ULog / MCAP files).  Readers come from the app's
    // LogReaderRegistry when one is wired, else the built-in set.
    ui::logs::LogBrowserPanel log_browser_panel;

    // Docked Data sidebar: log files, CSV files, topics and plugin sources in
    // one searchable tree.  Declared after the panels its providers wrap.
    ui::data_sidebar::DataSidebar data_sidebar;

    // Settings panel — owned by this context, wired to the process-scoped
    // SettingsStore during window_ui_context_builder.
    ShortcutConfig               settings_cfg;
    ui::settings::SettingsPanel  settings_panel;
    ui::settings::SettingsStore* settings_store = nullptr;

    // Export options dialog (file.export_dialog): format, theme, style, size /
    // DPI, transparency, preview.  Wired to settings_store and imgui_ui.
    ExportOptionsDialog export_dialog;
    // Options for File > Export > CSV Data (file.export_csv).
    CsvExportDialog csv_export_dialog;

    std::unique_ptr<ui::shell::SpectraAppShell> app_shell;

    // Plugin overlay registry (shared across windows, not owned — owned by PluginManager)
    OverlayRegistry* overlay_registry = nullptr;

    // Plugin manager (shared across windows, not owned — owned by AppRuntime)
    PluginManager* plugin_manager = nullptr;

    // Per-window active figure pointer, updated each frame by the render loop.
    // Used by command lambdas (register_standard_commands) so clipboard/view
    // commands always reference the correct figure in secondary windows.
    Figure*  per_window_active_figure    = nullptr;
    FigureId per_window_active_figure_id = INVALID_FIGURE_ID;

    // NOTE: cached_data_min/max, cached_zoom_series_count, zoom_cache_valid
    // have been migrated to FigureViewModel (per-figure state).
#endif

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    AnimationController anim_controller;
    GestureRecognizer   gesture;
    InputHandler        input_handler;

    bool                                  needs_resize = false;
    uint32_t                              new_width    = 0;
    uint32_t                              new_height   = 0;
    std::chrono::steady_clock::time_point resize_requested_time;
    std::chrono::steady_clock::time_point last_swapchain_recreate_time;

    // Raw window handle (not owned). Set by app_step after window creation.
    // Used by automation resize_window to call the appropriate resize API.
    void* glfw_window = nullptr;

    // Cached minimum window size — avoids redundant platform calls each frame.
    float applied_min_window_w_ = 0.0f;
    float applied_min_window_h_ = 0.0f;
    // Title bar darkness last requested from the OS (-1: not yet).
    int applied_dark_title_bar_ = -1;
#endif

    // Runtime copy of last export directory. Synced to WorkspaceData on save/load.
    // Empty until something is exported from this window (or a workspace
    // that remembers one is opened).
    std::string last_export_dir;

#ifdef SPECTRA_USE_IMGUI
    // Folder an export's save dialog starts in: the last export from this
    // window, else next to the data on screen (see choose_export_start_dir).
    std::string export_start_dir() const
    {
        return choose_export_start_dir(
            last_export_dir,
            imgui_ui ? imgui_ui->data_folder() : std::string(),
            document.path(),
            settings_store ? settings_store->data().last_export_dir : std::string());
    }
    // An export was written to @p path: its folder is where the next export
    // from this window starts, and (settings.json) the next session's fallback.
    void remember_export_dir(const std::string& path)
    {
        const std::string dir = std::filesystem::path(path).parent_path().string();
        if (dir.empty())
            return;
        last_export_dir = dir;
        if (settings_store && settings_store->data().last_export_dir != dir)
        {
            settings_store->data_mut().last_export_dir = dir;
            settings_store->notify_change();
        }
    }
#endif

#ifdef SPECTRA_USE_IMGUI
    // "file.export_plugin.<name>" commands mirroring the shared export format
    // registry.  Declared last so it detaches (and unregisters its commands)
    // before anything its command callbacks reference is destroyed.
    PluginExportCommands plugin_export_commands;
#endif

    // Drop every raw Axes / Series pointer the UI cached for `fig`.  Call it
    // when the figure is destroyed, and before its axes are replaced (e.g.
    // loading a file into an existing figure): the hover readout, status bar
    // and input handler would otherwise keep reading freed axes until the
    // cursor moves again.
    void clear_figure_caches(Figure* fig)
    {
        // Drop figure-scoped undo entries so Ctrl+Z cannot dereference freed
        // Figure/Axes/Series pointers after a tab closes or reloads.
        if (fig)
            undo_mgr.remove_owned(fig);
        else
            undo_mgr.clear();
#ifdef SPECTRA_USE_IMGUI
        if (data_interaction)
            data_interaction->clear_figure_cache(fig);
        // Link groups hold raw axes pointers (also across figures).
        if (fig)
        {
            for (auto& ax : fig->axes_mut())
                if (ax)
                    axis_link_mgr.remove_from_all(ax.get());
            for (auto& ab : fig->all_axes_mut())
                if (auto* a3 = dynamic_cast<Axes3D*>(ab.get()))
                    axis_link_mgr.remove_from_all_3d(a3);
        }
        if (imgui_ui)
            imgui_ui->clear_figure_cache(fig);
#endif
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        input_handler.clear_figure_cache(fig);
#endif
        (void)fig;
    }

    // Ops took @p series and @p axes out of figure @p fig, which stays (an
    // undo's flip, another window's ops; between frames): drop the pointers
    // into those only (data tips, selection, the inspector and dialogs, axis
    // links, view models, the input handler); the rest of the figure's state
    // stays.  The series by the address they had: keys to drop, never read.
    // The axes are alive while this runs.  An input handler whose active
    // axes went shows the figure's first.
    void forget_nodes(Figure&                        fig,
                      std::span<const Series* const> series,
                      std::span<Axes* const>         axes)
    {
#ifdef SPECTRA_USE_IMGUI
        for (const Series* s : series)
        {
            if (data_interaction)
                data_interaction->notify_series_removed(s);
            if (imgui_ui)
                imgui_ui->notify_series_removed(s);
        }
        for (Axes* ax : axes)
        {
            axis_link_mgr.remove_from_all(ax);
            if (data_interaction)
                data_interaction->forget_axes(ax);
            if (imgui_ui)
                imgui_ui->forget_axes(ax);
        }
        if (fig_mgr)
            for (const FigureId id : fig_mgr->figure_ids())
                if (fig_mgr->get_figure(id) == &fig)
                {
                    // Keyed by address: a new object there must not take a
                    // gone one's view state.
                    FigureState& st = fig_mgr->state(id);
                    for (const Series* s : series)
                        st.remove_series_vm(const_cast<Series*>(s));
                    for (Axes* ax : axes)
                    {
                        st.remove_axes_vm(ax);
                        st.home_limits_mut().erase(ax);
                    }
                }
#endif
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
        if (!axes.empty())
        {
            for (Axes* ax : axes)
                input_handler.forget_axes(&fig, ax);
            if (input_handler.figure() == &fig && !input_handler.active_axes())
            {
                Axes* first = fig.axes().empty() ? nullptr : fig.axes()[0].get();
                input_handler.set_active_axes(first);
                if (first)
                {
                    const auto& vp = first->viewport();
                    input_handler.set_viewport(vp.x, vp.y, vp.w, vp.h);
                }
            }
        }
#endif
        (void)fig;
        (void)series;
        (void)axes;
    }

    // ── Background ticks (plugins) ──────────────────────────────────────
    // Run on every main-loop pass, also while the window idles (see
    // WindowRuntime::background_tick); returning true asks for a redraw.
    using BackgroundTick = std::function<bool()>;
    uint64_t add_background_tick(BackgroundTick tick)
    {
        const uint64_t id = next_background_tick_id_++;
        background_ticks_.emplace_back(id, std::move(tick));
        return id;
    }
    bool remove_background_tick(uint64_t id)
    {
        return std::erase_if(background_ticks_, [id](const auto& e) { return e.first == id; }) > 0;
    }
    // Runs every tick; true when any asked for a redraw.
    bool run_background_ticks()
    {
        bool redraw = false;
        // A copy, so a tick may add or remove ticks.
        const auto ticks = background_ticks_;
        for (const auto& [id, tick] : ticks)
        {
            if (tick && tick())
                redraw = true;
        }
        return redraw;
    }

    // Non-copyable, non-movable (contains unique_ptrs and non-movable types)
    WindowUIContext()                                  = default;
    ~WindowUIContext()                                 = default;
    WindowUIContext(const WindowUIContext&)            = delete;
    WindowUIContext& operator=(const WindowUIContext&) = delete;
    WindowUIContext(WindowUIContext&&)                 = delete;
    WindowUIContext& operator=(WindowUIContext&&)      = delete;

   private:
    std::vector<std::pair<uint64_t, BackgroundTick>> background_ticks_;
    uint64_t                                         next_background_tick_id_ = 1;
};

}   // namespace spectra
