#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cfloat>
    #include <cstdint>
    #include <deque>
    #include <functional>
    #include <map>
    #include <memory>
    #include <optional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <utility>
    #include <string_view>
    #include <unordered_map>
    #include <vector>

    #include "core/flat_view.hpp"
    #include "core/live_objects.hpp"
    #include "render/backend.hpp"
    #include "render/text_fit.hpp"
    #include "render/font_fallback.hpp"
    #include "ui/data/csv_loader.hpp"
    #include "ui/data/csv_picker_model.hpp"

    #include "ui/docking/dock_system.hpp"
    #include "ui/figures/spectrum_figure.hpp"
    #include "ui/figures/tab_title_fit.hpp"
    #include "ui/input/input.hpp"
    #include "ui/input/plot_cursor.hpp"
    #include "ui/commands/dimension_ops.hpp"
    #include "ui/commands/series_combine.hpp"
    #include "ui/overlay/custom_transform_dialog.hpp"
    #include "ui/overlay/filter_dialog.hpp"
    #include "ui/overlay/fit_dialog.hpp"
    #include "ui/overlay/plot_overlay_dialog.hpp"
    #include "ui/overlay/cursor_panel.hpp"
    #include "ui/overlay/events_panel.hpp"
    #include "ui/overlay/limits_panel.hpp"
    #include "ui/overlay/table_panel.hpp"
    #include "ui/overlay/statistics_panel.hpp"
    #include "ui/overlay/time_shift_panel.hpp"
    #include "ui/overlay/data_editor.hpp"
    #include "ui/overlay/data_interaction.hpp"
    #include "ui/overlay/inspector.hpp"
    #include "ui/overlay/tooltip.hpp"
    #include "ui/layout/layout_manager.hpp"
    #include "ui/input/selection_context.hpp"
    #include "ui/commands/series_ops.hpp"
    #include "ui/commands/palette_field.hpp"
    #include "ui/commands/plot_kind.hpp"
    #include "ui/commands/welcome_actions.hpp"
    #include "ui/shell/fps_badge.hpp"

    #ifdef SPECTRA_USE_GLFW
struct GLFWwindow;
    #endif
    #ifdef SPECTRA_USE_SDL3
struct SDL_Window;
    #endif
struct ImFont;
struct ImGui_ImplVulkan_InitInfo;
struct ImFontAtlas;
struct ImGuiContext;
struct ImGuiPayload;
struct ImVec2;

namespace spectra::ui
{
struct ThemeColors;
class ThemeManager;
class ToastQueue;
namespace shell
{
class MenuBar;
class SpectraAppShell;
class SpectraNavRail;
class StatusBar;
}   // namespace shell
namespace topics
{
class TopicsPanel;
}
namespace logs
{
class LogBrowserPanel;
}
namespace data_sidebar
{
class DataSidebar;
}
namespace settings
{
class SettingsPanel;
class SettingsStore;
}   // namespace settings
}   // namespace spectra::ui

namespace spectra
{

struct AxesMenuItem;
struct CsvReload;
class DocumentSession;
class LayoutSession;
class AxisLinkManager;
class BoxZoomOverlay;
class CommandPalette;
class CommandRegistry;
class KnobManager;
class DataInteraction;
class DockSystem;
class ExportFormatRegistry;
class ExportOptionsDialog;
class CsvExportDialog;
class ModeTransition;
class DimensionTransition;
class OverlayRegistry;
class PluginManager;
struct NativePluginStatus;
class Renderer;
class ShortcutManager;
class TimelineEditor;
class UndoManager;
class VulkanBackend;
class WindowManager;

class ImGuiIntegration
{
    friend class ui::shell::SpectraAppShell;
    friend class ui::shell::SpectraNavRail;

   public:
    struct MenuItem
    {
        std::string           label;
        std::function<void()> callback;            // null = disabled item
        std::string           shortcut;            // right-aligned hint, e.g. "Ctrl+Shift+T"
        std::function<bool()> checked;             // set = checkable; returns the current state
        uint16_t              icon      = 0;       // ui::Icon codepoint (0 = none)
        bool                  keep_open = false;   // clicking does not close the menu
        // Optional hover text, also shown on a disabled item (the reason).
        std::function<std::string()> tooltip;
        // Non-empty: a cascading submenu ("Export ▸") that opens on hover.
        std::vector<MenuItem> children;
        // A small caption above a group of rows (the label is its text); not clickable.
        bool heading = false;
        MenuItem(const std::string& l, std::function<void()> cb = nullptr) : label(l), callback(cb)
        {
        }
    };

    // Builds the rows of a top-level menu; called only while the menu is open.
    using MenuItemsFn = std::function<std::vector<MenuItem>()>;

    ImGuiIntegration();
    ~ImGuiIntegration();

    ImGuiIntegration(const ImGuiIntegration&)            = delete;
    ImGuiIntegration& operator=(const ImGuiIntegration&) = delete;

    #ifdef SPECTRA_USE_GLFW
    bool init(VulkanBackend& backend, GLFWwindow* window, bool install_callbacks = true);
    #endif
    #ifdef SPECTRA_USE_SDL3
    bool init_sdl3(VulkanBackend& backend, SDL_Window* window);
    #endif
    bool is_initialized() const { return initialized_; }

    // Headless init: no GLFW window, no platform backend.
    // Input is fed manually via new_frame_headless().
    // Used by EmbedSurface for offscreen ImGui rendering.
    bool init_headless(VulkanBackend& backend, uint32_t width, uint32_t height);

    void shutdown();

    // True once the logo texture is registered with ImGui (has a descriptor set).
    bool logo_texture_registered() const { return welcome_logo_texture_id_ != 0; }

    void new_frame();

    // Headless new_frame: manually set display size + input state.
    // Call instead of new_frame() when initialized with init_headless().
    struct HeadlessFrameInput
    {
        float display_w     = 800.0f;
        float display_h     = 600.0f;
        float dt            = 1.0f / 60.0f;
        float mouse_x       = -FLT_MAX;
        float mouse_y       = -FLT_MAX;
        bool  mouse_down[5] = {};
        float mouse_wheel   = 0.0f;
        float mouse_wheel_h = 0.0f;
        float dpi_scale     = 1.0f;
    };
    void new_frame_headless(const HeadlessFrameInput& input);
    void add_headless_key_event(int key, bool down, int mods = 0);
    void add_headless_char(unsigned int codepoint);

    void build_ui(Figure& figure, FigureViewModel* vm = nullptr);
    void build_empty_ui();   // Render menu bar only (no figure)

    // While the app shell has plugin panels that dock, submits the window's
    // dock space and keeps the canvas in its central node.
    void update_dock_space(bool home_screen = false);
    void render(VulkanBackend& backend) const;
    // Once the window's frame is presented.
    void after_present() const;

    // Render a tearoff preview card into a preview window.
    // If figure is provided, renders actual series data; otherwise a placeholder.
    void build_preview_ui(const std::string& title, Figure* figure = nullptr);
    // The mouse goes through this window, to what is behind it.
    void set_mouse_passthrough(bool through) { mouse_passthrough_ = through; }

    void on_swapchain_recreated(VulkanBackend& backend);

    // Layout state can be queried by commands even when ImGui init failed.
    // Lazily materialize it so those command paths degrade safely instead of
    // dereferencing a null LayoutManager.
    LayoutManager& get_layout_manager()
    {
        if (!layout_manager_)
            layout_manager_ = std::make_unique<LayoutManager>();
        return *layout_manager_;
    }
    void update_layout(float window_width, float window_height, float dt = 0.0f);
    // Panels and sections open and close at once.
    void set_reduced_motion(bool on) { reduced_motion_ = on; }

    // True while inspector/nav layout, section fold, theme, or mode transitions run.
    // Used by the event-driven render loop to avoid sleeping through UI animations.
    // @p with_timeline: also while the timeline plays, whatever it shows.
    bool has_active_chrome_animations(bool with_timeline = true) const;

    // Whether the timeline has something to show in every frame.  One that plays
    // for an animated figure moves with the frames of the animation, and nothing
    // is seen of a closed one over other figures.
    bool timeline_needs_frames(bool figure_is_animated) const;

    bool wants_capture_mouse() const;
    // Same decision from this frame's hover only, once the frame's UI is
    // built.  wants_capture_mouse() also counts the item hovered last frame,
    // so the frame after the pointer leaves a button still reports it.
    bool wants_capture_mouse_this_frame() const;
    // Same decision for a pointer jumping to (x, y) right now, before ImGui has
    // seen it there (automation clicks): a modal, an active item, the chrome
    // outside the canvas or an ImGui window (menu, popup, panel) at the point.
    bool wants_capture_mouse_at(float x, float y) const;
    bool wants_capture_keyboard() const;

   private:
    bool capture_mouse(bool count_last_frame_item) const;

   public:
    // A popup modal (Settings, export dialog, confirm prompt) is open.
    bool modal_open() const;
    // A list or menu is open on top, or a dialog has the focus; the keys are for it.
    bool               popup_open() const;
    bool               is_tab_interacting() const;
    bool               is_menu_open() const { return !open_menu_label_.empty(); }
    const std::string& open_menu_label() const { return open_menu_label_; }
    // Opens the first menu of the menu bar with the next frame (F10), or closes the open one.
    void toggle_menu_bar();
    // The same for a tap of Alt, unless a text field, a dialog or another list has the keyboard.
    void on_alt_tapped();
    // Gives the keyboard to the next panel (F6) or the one before (-1) with the next frame.
    // After the last panel comes the plot.
    void focus_panel(int step);
    // A panel got the keyboard with F6: Tab, the arrows, Enter and the letters are its own.
    bool panel_has_keys() const { return panel_keys_ != 0; }
    // Gives the keyboard back to the plot.  False when no panel had it.
    bool leave_panel();
    // Screen rect of a command-bar menu button as drawn last frame (automation
    // uses it to point at and click a menu).  Returns false when not drawn.
    bool menu_button_rect(std::string_view label, Rect& out) const;

    // Reset pane-tab drag and dock split drag (does not close open menus).
    void cancel_tab_drag_state()
    {
        pane_tab_hovered_ = false;
        pane_tab_drag_    = PaneTabDragState{};
        if (dock_system_)
            dock_system_->cancel_drag();
    }

    // Reset transient UI capture state after MCP automation clicks (tab drag, open menus).
    void dismiss_automation_capture()
    {
        open_menu_label_.clear();
        cancel_tab_drag_state();
    }

    // Returns the FigureId being torn off (preview card active), or INVALID_FIGURE_ID if none.
    FigureId tearoff_figure() const
    {
        return (pane_tab_drag_.dragging && pane_tab_drag_.preview_active)
                   ? pane_tab_drag_.dragged_figure_index
                   : INVALID_FIGURE_ID;
    }

    // Interaction state getters
    bool     should_reset_view() const { return reset_view_; }
    void     clear_reset_view() { reset_view_ = false; }
    ToolMode get_interaction_mode() const
    {
        return shared_tool_mode_ ? *shared_tool_mode_ : interaction_mode_;
    }
    // The figure has no 2D plot: only Pan (it orbits) works.
    bool only_3d_plots() const;
    // The plot the pointer was on last is a 3D one, or the figure has no other.
    bool plot_is_3d() const;
    // The tool the rail and the menus mark.
    ToolMode shown_tool() const { return only_3d_plots() ? ToolMode::Pan : get_interaction_mode(); }
    // The active tool.  ImGuiIntegration owns it (nav rail, tool commands and
    // shortcuts all set it here) and mirrors it to the input handler.
    void set_interaction_mode(ToolMode mode);
    // One tool for every window of the app (QA S2-27): windows given the same
    // cell follow each other's tool, and a new window starts with it.
    void set_shared_tool_mode(std::shared_ptr<ToolMode> cell);
    // Cursor the plot area asks for this frame (set by build_ui).  Hosts that
    // have no ImGui platform backend (Qt, embed) map it to their own cursors.
    PlotCursor plot_cursor() const { return plot_cursor_; }
    // Cursor the ImGui widgets requested this frame, as a toolkit-free value.
    WidgetCursor widget_cursor() const;
    bool         is_transform_dialog_open() const { return custom_transform_dialog_.is_open(); }
    // Open the custom transform dialog on the current figure, as the nav
    // rail's Transform button does (automation / design review).
    void open_transform_dialog();

    // Transforms menu / dialogs: where the result goes (default: a copy in
    // the same plot).  Persisted in the settings store.
    SeriesTransformMode transform_output() const { return transform_output_; }
    void                set_transform_output(SeriesTransformMode mode);
    // Keeps the Plugins panel's custom scan folders in the settings.
    void save_plugin_scan_dirs();
    // Remembers whether a scan, also at the next start, leaves out the plugin file @p path.
    void save_plugin_switch(const std::string& path, bool enabled);
    // Applies a TransformRegistry transform to the current targets (selected
    // series, else the only series of the current plot) as one undoable step.
    void apply_menu_transform(const std::string& name);
    // Transforms > Combine: one series from the selected ones.
    void apply_menu_combine(SeriesCombineOp op);
    // Transforms > Filter: opens the dialog, or applies one that asks nothing.
    void        run_filter(data::FilterKind kind);
    std::string apply_filter(const std::vector<SeriesTransformTarget>& targets,
                             const data::FilterSettings&               settings);
    void        select_transform_targets(const std::vector<SeriesTransformTarget>& targets);
    // Keeps the registry's "transform." commands (transform_commands.hpp) in
    // step with the transforms there are; cheap when nothing changed.
    void sync_transform_commands();
    // The Transforms menu: targets caption, transforms, Custom Formula and
    // Show Spectrum / Spectrogram of the selected series.
    std::vector<MenuItem> transforms_menu_items();
    // The Axes menu: date/time X, add subplot, link / unlink axes.
    std::vector<MenuItem> axes_menu_items();
    // Right-click menu of the pane splitter `splitter` (a split node id).
    std::vector<MenuItem> splitter_menu_items(SplitPane::PaneId splitter);
    SeriesTransformHooks  series_transform_hooks();
    // Plot the Transforms menu targets when nothing is selected.
    Axes* transform_current_plot() const;
    // What the Transforms menu acts on: see resolve_transform_targets().
    SeriesTransformTargets transform_targets() const;
    void                   close_transform_dialog() { custom_transform_dialog_.close(); }
    bool is_plot_overlay_dialog_open() const { return plot_overlay_dialog_.is_open(); }
    ui::PlotOverlayDialog&       plot_overlay_dialog() { return plot_overlay_dialog_; }
    const ui::PlotOverlayDialog& plot_overlay_dialog() const { return plot_overlay_dialog_; }

    // ── Plot as Line / Scatter / Bar / Histogram (imgui_plot_types.cpp) ──
    // What Plot > <kind> acts on: the selected series, else the only one of
    // the current plot.
    PlotAsTargets plot_as_targets();
    // Why Plot > <kind> does nothing now ("Select the series first"), "" when
    // it acts.
    std::string plot_as_menu_reason(PlotKind kind);
    // Plot > <kind> and the plot.as_* commands (a toast says why when not).
    void plot_targets_as(PlotKind kind);
    // Draw `series` as `kind`, one undo step: line / scatter / bar in place,
    // a histogram in a new subplot below (a new figure when there is no room).
    bool plot_series_as(Figure& figure, const std::vector<PlotAsTarget>& series, PlotKind kind);
    // The series context menu's "Plot as" submenu.
    void draw_series_plot_as_menu(Figure& figure, AxesBase* owner, Series* target, float item_h);
    // "Applies to: ..." line of the Plot menu's Plot Selected Series As section.
    std::string plot_as_applies_to();
    // The Inspector's Type switch on the current figure's series `s`.
    void plot_inspected_series_as(Series& s, PlotKind kind);
    // The CSV Column Picker's "Plot as" combo.
    void draw_csv_plot_as_combo(bool is_3d);

    // Appearance is the Settings modal's first tab (the former Theme Settings).
    bool is_theme_settings_visible() const;

    // Status bar data setters (called by app loop with real data)
    // Double precision: x can sit at epoch scale (~1.7e9).
    void set_cursor_data(double x, double y, bool valid)
    {
        cursor_data_x_     = x;
        cursor_data_y_     = y;
        cursor_data_valid_ = valid;
        cursor_data_3d_    = false;
    }
    // Over a 3D axes: X/Y/Z of the picked data point (valid = something picked).
    void set_cursor_data_3d(double x, double y, double z, bool valid)
    {
        cursor_data_x_     = x;
        cursor_data_y_     = y;
        cursor_data_z_     = z;
        cursor_data_valid_ = valid;
        cursor_data_3d_    = true;
    }
    void set_zoom_level(float zoom) { zoom_level_ = zoom; }
    void set_zoom_level_y(float zoom) { zoom_level_y_ = zoom; }

    // Injected ThemeManager (not owned). Must be set before init().
    void              set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }
    ui::ThemeManager* theme_mgr() const { return theme_mgr_; }

    // Scale of the display the window is on (1 = 96 dpi, or where the window
    // system scales by itself).  The next frame uses it.
    void  set_display_scale(float scale);
    float display_scale() const { return display_scale_; }

    // Data interaction layer (owned externally by App).  The legend's
    // visibility changes go through series_ops::change_visibility() (one undo
    // step each); the hook is cleared on the previous interaction when it is
    // replaced or unset.
    void set_data_interaction(DataInteraction* di)
    {
        if (data_interaction_ != di && data_interaction_)
            data_interaction_->legend().set_visibility_edit({});
        data_interaction_ = di;
        if (data_interaction_)
        {
            data_interaction_->legend().set_visibility_edit(
                [this](AxesBase* axes, std::string label, const std::function<void()>& change)
                {
                    const UndoManager* undo = series_ops_host_.undo;
                    const bool         step = series_ops::change_visibility(series_ops_host_,
                                                                    axes,
                                                                    std::move(label),
                                                                    change);
                    legend_edit_revision_ =
                        step && undo ? std::optional(undo->revision()) : std::nullopt;
                },
                [this]()
                {
                    UndoManager* undo = series_ops_host_.undo;
                    return undo && legend_edit_revision_ == undo->revision() && undo->undo();
                });
        }
    }
    DataInteraction* data_interaction() const { return data_interaction_; }

    // Plot labels the renderer ellipsized last frame; hovering one shows its full text.
    // Titles / axis labels drawn in the previous frame: double-click edits one
    // in place (Enter commits as one undo step, Esc cancels).
    void set_plot_label_regions(std::vector<PlotLabelRegion> regions)
    {
        plot_label_regions_ = std::move(regions);
    }
    bool plot_label_edit_active() const { return plot_label_edit_.axes.get() != nullptr; }
    void set_truncated_text_regions(std::vector<TruncatedTextRegion> regions)
    {
        truncated_text_regions_ = std::move(regions);
    }

    // Box zoom overlay (owned externally by App)
    void            set_box_zoom_overlay(BoxZoomOverlay* bzo) { box_zoom_overlay_ = bzo; }
    BoxZoomOverlay* box_zoom_overlay() const { return box_zoom_overlay_; }

    // Command palette & productivity (owned externally by App)
    void set_command_palette(CommandPalette* cp) { command_palette_ = cp; }
    void set_command_registry(CommandRegistry* cr) { command_registry_ = cr; }
    void set_shortcut_manager(ShortcutManager* sm) { shortcut_manager_ = sm; }
    void set_undo_manager(UndoManager* um)
    {
        undo_manager_ = um;
        inspector_.set_undo_manager(um);
    }
    CommandPalette*  command_palette() const { return command_palette_; }
    CommandRegistry* command_registry() const { return command_registry_; }
    ShortcutManager* shortcut_manager() const { return shortcut_manager_; }
    UndoManager*     undo_manager() const { return undo_manager_; }

    // Dock system (owned externally by App)
    void        set_dock_system(DockSystem* ds) { dock_system_ = ds; }
    DockSystem* dock_system() const { return dock_system_; }

    // Axis link manager (owned externally by App)
    void             set_axis_link_manager(AxisLinkManager* alm) { axis_link_mgr_ = alm; }
    AxisLinkManager* axis_link_manager() const { return axis_link_mgr_; }

    // Input handler (for right-click context menu hit-testing)
    void set_input_handler(InputHandler* ih)
    {
        input_handler_ = ih;
        if (ih)
            ih->set_tool_mode(interaction_mode_);
        // Inspector axis-range edits join the view history (Back / Forward,
        // Ctrl+Z) and move linked axes along.
        inspector_.set_on_axes_limits_edited(
            [this](Axes& ax, AxisLimits old_x, AxisLimits old_y, const std::string& key)
            {
                if (input_handler_)
                    input_handler_->commit_axes_limits_edit(inspector_.context().figure,
                                                            &ax,
                                                            old_x,
                                                            old_y,
                                                            key);
            });
    }
    InputHandler* input_handler() const { return input_handler_; }

    // Programmatically open the pane tab context menu (for QA agent testing)
    void open_tab_context_menu(FigureId fig_id)
    {
        pane_ctx_menu_fig_  = fig_id;
        pane_ctx_menu_open_ = true;
    }

    // Programmatically close the pane tab context menu
    void close_tab_context_menu()
    {
        pane_ctx_menu_fig_             = INVALID_FIGURE_ID;
        pane_ctx_menu_open_            = false;
        pane_ctx_menu_close_requested_ = true;
    }

    // Timeline editor (owned externally by App)
    void            set_timeline_editor(TimelineEditor* te) { timeline_editor_ = te; }
    TimelineEditor* timeline_editor() const { return timeline_editor_; }

    // Series clipboard (owned externally by App)
    void set_series_clipboard(SeriesClipboard* sc)
    {
        series_clipboard_ = sc;
        inspector_.set_series_clipboard(sc);
        inspector_.set_defer_series_removal([this](AxesBase* owner, Series* s)
                                            { defer_series_removal(owner, s); });
    }
    SeriesClipboard* series_clipboard() const { return series_clipboard_; }

    // Undoable add / remove / move of series (cut, paste, delete, legend
    // "Move to", drops): figure lookup, deferred removal and the undo stack.
    void set_series_ops_host(series_ops::Host host)
    {
        series_ops_host_ = std::move(host);
        // Inspector > Series "Y Axis" field: left / right, undoable.
        inspector_.set_on_series_y_axis(
            [this](AxesBase* owner, Series& s, bool right)
            { move_series_y_axis({series_ops::find_axes(series_ops_host_, owner), &s}, right); });
        inspector_.set_paste_series(
            [this](AxesBase& target)
            {
                if (!series_clipboard_)
                    return;
                const auto& snaps = series_clipboard_->peek_all();
                series_ops::add_series(series_ops_host_,
                                       series_ops::find_axes(series_ops_host_, &target),
                                       snaps,
                                       snaps.size() > 1
                                           ? "Paste " + std::to_string(snaps.size()) + " series"
                                           : "Paste series");
            });
    }
    const series_ops::Host& series_ops_host() const { return series_ops_host_; }

    // Told of every series the user's operations take out of an axes or put
    // into one, and their undo and redo: series_ops::Host::removed / added,
    // the inspector's row buttons and paste (a window attached to a backend
    // sends them to it).
    void set_series_structure_hooks(
        std::function<void(AxesBase&, Series&, bool moved)>               removed,
        std::function<void(AxesBase&, Series&, bool moved, size_t index)> added)
    {
        series_ops_host_.removed = removed;
        series_ops_host_.added   = added;
        inspector_.set_series_structure_hooks(std::move(removed), std::move(added));
    }

    // The figure and axes under a screen point, among the figures on screen:
    // with split panes the figure of the pane under the point (looked up with
    // the series ops host), else `active`.  Canvas drops land there.
    struct CanvasSpot
    {
        Figure*   figure     = nullptr;             // never null
        FigureId  figure_id  = INVALID_FIGURE_ID;   // set for a pane's figure
        AxesBase* axes       = nullptr;             // nullptr: not over an axes
        int       axes_index = -1;                  // slot in axes() (2D) or all_axes() (3D)
    };
    CanvasSpot canvas_spot_at(Figure& active, float x, float y) const;

    // Mode transition (owned externally by App)
    void            set_mode_transition(ModeTransition* mt) { mode_transition_ = mt; }
    ModeTransition* mode_transition() const { return mode_transition_; }
    void set_dimension_transition(const DimensionTransition* t) { dimension_transition_ = t; }

    // (Text renderer removed — plot text now rendered by Renderer::render_plot_text)

    // Knob manager (interactive parameter controls, owned externally by WindowUIContext)
    void         set_knob_manager(KnobManager* km) { knob_manager_ = km; }
    KnobManager* knob_manager() const { return knob_manager_; }

    // Plugin overlay registry (shared, not owned — owned by PluginManager)
    void             set_overlay_registry(OverlayRegistry* reg) { overlay_registry_ = reg; }
    OverlayRegistry* overlay_registry() const { return overlay_registry_; }

    // Plugin export format registry (shared, not owned — owned by PluginManager)
    void set_export_format_registry(ExportFormatRegistry* reg) { export_format_registry_ = reg; }
    ExportFormatRegistry* export_format_registry() const { return export_format_registry_; }

    // Plugin manager (shared, not owned — owned by AppRuntime)
    void set_plugin_manager(PluginManager* mgr) { plugin_manager_ = mgr; }
    // The last result shown in the Plugins panel.
    void set_plugins_panel_status(std::string text) { plugin_panel_status_ = std::move(text); }
    PluginManager* plugin_manager() const { return plugin_manager_; }
    // Native plugins found at start-up (loaded or why not), for the Plugins panel.
    void set_native_plugin_status_provider(std::function<std::vector<NativePluginStatus>()> fn)
    {
        native_status_provider_ = std::move(fn);
    }
    // Called when the user switches a native plugin on or off in the Plugins
    // panel (name, enabled).  No switch is shown without it.
    void set_native_plugin_enable_handler(std::function<void(const std::string&, bool)> fn)
    {
        native_enable_handler_ = std::move(fn);
    }

    // Plugins panel visibility
    // Shortcut sheet (?, F1): every command that has a key, then the mouse
    // gestures, with a link to the online documentation.
    bool is_shortcut_sheet_open() const { return shortcut_sheet_open_; }
    void set_shortcut_sheet_open(bool open) { shortcut_sheet_open_ = open; }
    // Help > About: a small window naming the app, its version and docs.
    void show_about(std::string app_name, std::string tagline)
    {
        about_app_name_ = std::move(app_name);
        about_tagline_  = std::move(tagline);
        about_open_     = true;
    }
    bool               is_about_open() const { return about_open_; }
    const std::string& about_app_name() const { return about_app_name_; }
    bool               is_plugins_panel_visible() const { return show_plugins_panel_; }
    void               set_plugins_panel_visible(bool v) { show_plugins_panel_ = v; }

    // Topics panel.
    // The panel is owned externally (WindowUIContext); ImGuiIntegration only
    // calls draw() on it during the UI pass.  May be nullptr when no
    // transport is wired (e.g. in-process mode for now).
    void set_topics_panel(ui::topics::TopicsPanel* p);
    void set_layout_session(LayoutSession* s)
    {
        layout_session_ = s;
        recent_.recheck();
    }
    LayoutSession* layout_session() const { return layout_session_; }
    // The recent files of the start page and File > Open Recent, up to date.
    const WelcomeRecent&     recent();
    ui::topics::TopicsPanel* topics_panel() const { return topics_panel_; }

    // Log browser panel (ULog / MCAP files) — owned externally (WindowUIContext).
    void set_log_browser_panel(ui::logs::LogBrowserPanel* p) { log_browser_panel_ = p; }
    ui::logs::LogBrowserPanel* log_browser_panel() const { return log_browser_panel_; }

    // Docked Data sidebar (owned by WindowUIContext; drawn by the "core.data" shell panel).
    void set_data_sidebar(ui::data_sidebar::DataSidebar* s) { data_sidebar_ = s; }
    ui::data_sidebar::DataSidebar* data_sidebar() const { return data_sidebar_; }

    // Native "Open Log" dialog (File > Open Log...); opens the chosen file in
    // the log browser.  No-op without a log browser or native dialogs.
    // Asks for a log, starting in `folder` ("": where data came from last), and
    // opens it.  `chosen` gets its path before that.
    void open_log_with_dialog(const std::string&                      folder = {},
                              std::function<void(const std::string&)> chosen = {});

    // Native "Open File" dialog (File > Open File..., start page): CSV/TSV,
    // ULog, MCAP and .spectra layouts, routed by open_path().
    void open_file_with_dialog();
    // Folder of the most recently opened data file ("" = home).
    std::string data_folder() const;

    // Opens @p path as if it were dropped on the window (classify_open_file()):
    // CSV/TSV -> column picker, ULog/MCAP -> log browser, .spectra/.json ->
    // layout.  Data files are added to the recent-files list.  Returns false
    // (and logs why) for unsupported or missing files.
    bool open_path(const std::string& path);
    // The point a CSV was dropped at; its "same axes" plot goes to the axes
    // under it.  Forgotten when the file is opened again another way.
    void set_csv_drop_point(const std::string& path, float x, float y)
    {
        csv_drop_points_[path] = {x, y};
    }
    // When set (by the window's File commands), open_path() hands existing
    // files to @p handler instead of routing them itself: it also opens
    // .spectra workspaces and figures and reports results as toasts.
    void set_open_file_handler(std::function<bool(const std::string&)> handler)
    {
        open_file_handler_ = std::move(handler);
    }
    // open_path() on the next frame (menu items whose click would edit the
    // recent list the menu is built from).
    void request_open_path(std::string path) { pending_open_paths_.push_back(std::move(path)); }
    // Opens @p path in the log browser and records it as a recent file.  A large
    // log is read on a worker thread: true then means that it has started, and
    // a failure is reported as a toast.
    bool                         open_log_file(const std::string& path);
    ui::settings::SettingsStore* settings_store() const { return settings_store_; }

    // Settings panel — owned externally (WindowUIContext).
    void set_settings_panel(ui::settings::SettingsPanel* p);
    // Settings store — owned externally; supplies persisted UI choices and
    // the recent data files shown on the start page.
    void                         set_settings_store(ui::settings::SettingsStore* store);
    ui::settings::SettingsPanel* settings_panel() const { return settings_panel_; }

    // Export options dialog (file.export_dialog) — owned externally
    // (WindowUIContext); drawn on top of the window each frame.  Wires its
    // preview texture upload to this window's Vulkan backend.
    void                 set_export_dialog(ExportOptionsDialog* d);
    ExportOptionsDialog* export_dialog() const { return export_dialog_; }
    void                 set_csv_export_dialog(CsvExportDialog* d) { csv_export_dialog_ = d; }
    // Opens the CSV export options (File > Export > CSV Data) for the active figure.
    void open_csv_export_options();
    // ROI tool: copy (or export to a .csv) the rows of @p axes in [x_min, x_max].
    void region_action(RegionSelect::Action action, const Axes& axes, double x_min, double x_max);

    // Tab drag controller (owned externally by WindowUIContext)
    void set_tab_drag_controller(TabDragController* tdc) { tab_drag_controller_ = tdc; }
    TabDragController* tab_drag_controller() const { return tab_drag_controller_; }

    // Window identity (for dock highlight overlay)
    void set_window_id(uint32_t id) { window_id_ = id; }
    void set_window_manager(class WindowManager* wm) { window_manager_ = wm; }

    // Pane tab context menu callbacks (wired by App)
    using PaneTabCallback = std::function<void(FigureId figure_id)>;
    using PaneTabDetachCallback =
        std::function<void(FigureId figure_id, float screen_x, float screen_y)>;
    using PaneTabRenameCallback =
        std::function<void(FigureId figure_id, const std::string& new_title)>;

    // Returns the per-window ImGui context — used by automation to inject into
    // the correct context when multiple windows are active.
    ImGuiContext* imgui_context() const { return imgui_context_; }

    void set_pane_tab_duplicate_cb(PaneTabCallback cb) { pane_tab_duplicate_cb_ = std::move(cb); }
    void set_pane_tab_close_cb(PaneTabCallback cb) { pane_tab_close_cb_ = std::move(cb); }
    // Closes several tabs of the pane in which the tab @p stays was clicked.
    using PaneTabCloseSeveralCallback =
        std::function<void(std::vector<FigureId> ids, FigureId stays)>;
    void set_pane_tab_close_several_cb(PaneTabCloseSeveralCallback cb)
    {
        pane_tab_close_several_cb_ = std::move(cb);
    }
    const PaneTabCallback& pane_tab_close_cb() const { return pane_tab_close_cb_; }
    void                   set_pane_tab_split_right_cb(PaneTabCallback cb)
    {
        pane_tab_split_right_cb_ = std::move(cb);
    }
    void set_pane_tab_split_down_cb(PaneTabCallback cb) { pane_tab_split_down_cb_ = std::move(cb); }
    void set_pane_tab_detach_cb(PaneTabDetachCallback cb) { pane_tab_detach_cb_ = std::move(cb); }
    void set_pane_tab_rename_cb(PaneTabRenameCallback cb) { pane_tab_rename_cb_ = std::move(cb); }

    // Runs a change of the pane layout as one undo step (description, action).
    using DockStepFn = std::function<void(const std::string&, std::function<void()>)>;
    void set_dock_step(DockStepFn fn) { dock_step_ = std::move(fn); }

    // Move a tab into another pane of this window (undoable); the tab stays
    // the shown one.  Used by the tab menu and by a drop on a pane's tabs.
    void move_tab_to_pane(FigureId figure, uint32_t pane_id, size_t insert_idx = SIZE_MAX);

    // CSV plot callback: called when the user confirms the column picker.
    // The request names the file, the shared parsed data, the X / Y / Z
    // columns and the layout (same axes, subplots, new figure); the host
    // plots it with plot_csv_selection() (ui/data/csv_plot.hpp).
    using CsvPlotCallback = std::function<void(const CsvPlotRequest& request)>;
    void set_csv_plot_callback(CsvPlotCallback cb) { csv_plot_cb_ = std::move(cb); }
    const CsvPlotCallback& csv_plot_callback() const { return csv_plot_cb_; }

    // Queue a CSV file for loading (e.g. from OS drag-and-drop).
    // The file is parsed and the column picker dialog is opened on the next build_ui() call.
    // Several files dropped at once are queued and opened one after another: the next
    // one is loaded once the column picker of the previous one is closed.  Those with
    // the columns of the file in the picker can be plotted with it (csv_more_files()).
    void request_csv_load(const std::string& path);
    // Show the "Open Table" file dialog on the next build_ui() call.
    void request_open_csv_dialog() { pending_open_csv_ = true; }

    // CSV column picker state (read by tests and automation).
    bool               csv_dialog_open() const { return csv_dialog_open_; }
    const std::string& csv_file_path() const { return csv_file_path_; }
    const CsvData&     csv_data() const;
    const std::string& csv_error() const { return csv_error_; }
    size_t             pending_csv_load_count() const { return pending_csv_loads_.size(); }
    // Waiting files with the same columns as the one in the picker ("runs"), and
    // whether they are plotted with it ("Apply to all 5 files").
    const std::vector<std::string>& csv_runs() const { return csv_runs_; }
    void                            set_csv_apply_to_all(bool on) { csv_apply_to_all_ = on; }
    // How many files "Plot" plots with the one in the picker.
    size_t csv_more_files() const
    {
        return csv_apply_to_all_ && csv_picker_.z_col() < 0 ? csv_runs_.size() : 0;
    }
    // True while a large file is being parsed on the worker thread.
    bool                  csv_loading() const { return csv_load_ != nullptr; }
    CsvPickerModel&       csv_picker() { return csv_picker_; }
    const CsvPickerModel& csv_picker() const { return csv_picker_; }
    // Reads the file in the picker again, with these import options, after the frame.
    void read_csv_again(const CsvOptions& options) { csv_read_again_ = options; }
    // Picker window title: "Plot columns from wide60.csv (1 of 3)", or "Plot columns
    // from run1.csv + 4 files" for runs.
    std::string csv_dialog_title() const;

    // Why the columns cannot go on the plots that show them already
    // (CsvPlotLayout::MatchByName), "" when they can.
    std::string csv_match_problem() const;
    // Why "Plot" is disabled, "" when it can plot.
    std::string csv_plot_problem() const;

    // Plots the column picker's current selection through the CSV plot callback
    // and closes the picker, as its "Plot" button does.  With other files, once
    // they are read: large ones on a worker thread.  Returns false (and
    // leaves the picker open) when there is nothing plottable.
    bool plot_csv_selection();
    // The file in the picker was plotted before and has changed since: gives
    // those curves its new samples and closes the picker, as its "Reload"
    // button does.  Returns how many got them.
    size_t reload_csv_curves();
    // How many curves that button is for, 0 when it is not there.
    size_t csv_reload_count() const { return csv_reload_count_; }

    // Replace File...: asks for the CSV file that takes the place of the one at
    // `path`, then calls replace_csv_file().
    void ask_csv_replacement(const std::string& path);
    // Reads the file `to` (on a frame, a large one on a worker thread) and gives its
    // columns to every curve that is of the file `from` now, as one undo step:
    // replace_csv().
    void replace_csv_file(const std::string& from, const std::string& to);
    // Reads the file at `path` again, for the curves that are of it now.
    void reload_csv_file(const std::string& path) { replace_csv_file(path, path); }
    // Called when a CSV file was read, for the first time or again.
    void set_csv_read_callback(std::function<void(const std::string& path)> cb)
    {
        csv_read_cb_ = std::move(cb);
    }
    // The same for the log at `from`, which other logs of its kind can take the place of:
    // ui::logs::replace_log().  "" as `from`: the curves that name no log.
    void ask_log_replacement(const std::string& path);
    void replace_log_file(const std::string& from, const std::string& to);
    // Called inside that undo step once curves show the file `to`.
    using CsvReplacedCallback = std::function<void(const std::string& from, const std::string& to)>;
    void set_csv_replaced_callback(CsvReplacedCallback cb) { csv_replaced_cb_ = std::move(cb); }

    // Extra draw callback — called at the end of build_ui() within the active
    // ImGui frame.  For a host that draws panels of its own.
    using ExtraDrawCallback = std::function<void()>;
    void set_extra_draw_callback(ExtraDrawCallback cb) { extra_draw_cb_ = std::move(cb); }

    // Scene render callbacks — called by the render loop DURING the active
    // Vulkan render pass, right after figure content and before ImGui overlay
    // (the 3D view of the ROS 2 add-on draws here).  Ids are never reused.
    using SceneRenderCallback = std::function<void(Renderer&)>;
    uint64_t add_scene_render_callback(SceneRenderCallback cb);
    bool     remove_scene_render_callback(uint64_t id);
    void     for_each_scene_render_callback(
            const std::function<void(const SceneRenderCallback&)>& fn) const;

    // Canvas drop targets of plugins: while an ImGui drag-drop payload of
    // `payload_type` is dragged over the figure, the axes under the mouse is
    // highlighted; on release `fn` gets the payload bytes and that axes (the
    // first axes when the mouse is not over one).  Ids are never reused.
    using CanvasDropFn = std::function<void(const void* data, size_t size, Axes* axes)>;
    uint64_t add_canvas_drop_target(std::string payload_type, CanvasDropFn fn);
    bool     remove_canvas_drop_target(uint64_t id);
    size_t   canvas_drop_target_count() const { return canvas_drop_targets_.size(); }
    // The same on the empty window (no figure yet): `fn` gets the payload
    // bytes when it is released over the background.
    using WelcomeDropFn = std::function<void(const void* data, size_t size)>;
    uint64_t add_welcome_drop_target(std::string payload_type, WelcomeDropFn fn);
    bool     remove_welcome_drop_target(uint64_t id);

    // Run once per drawn frame with the figure on screen, before it is drawn
    // (plugins keep live series and overlays current).  Ids are never reused.
    using FrameUpdateFn = std::function<void(Figure&)>;
    uint64_t add_frame_update(FrameUpdateFn fn);
    bool     remove_frame_update(uint64_t id);

    // Panel visibility toggles
    bool is_timeline_visible() const { return show_timeline_; }
    void set_timeline_visible(bool v) { show_timeline_ = v; }
    bool is_nav_rail_visible() const { return show_nav_rail_; }
    // Settings -> Startup Panels.  init() replaces the LayoutManager, so the
    // choice is kept here and applied to each new one.
    void set_startup_inspector_visible(bool v);
    void set_nav_rail_visible(bool v);

    // Chrome visibility — an embedding host turns off what it draws itself.
    bool is_command_bar_visible() const { return command_bar_visible_; }
    void set_command_bar_visible(bool v) { command_bar_visible_ = v; }
    bool is_status_bar_visible() const { return status_bar_visible_; }
    void set_status_bar_visible(bool v) { status_bar_visible_ = v; }
    // Unit of a series' x for Show Spectrum / Spectrogram (axes menu "Spectrum
    // Time Unit"); Auto reads it from the x axis label.
    SpectrumTimeUnit spectrum_time_unit() const { return spectrum_time_unit_; }
    void             set_spectrum_time_unit(SpectrumTimeUnit u) { spectrum_time_unit_ = u; }
    // Spectrum Options (window, segment, overlap, scale) for Show Spectrum /
    // Spectrogram.  The dialog's Apply stores them and redraws the active
    // spectrum figure through the handler (false: the active figure is none).
    // `active_settings` gives the active spectrum figure's own settings (none
    // when it is none): what the dialog starts from.
    const SpectrumSettings& spectrum_settings() const { return spectrum_settings_; }
    void                    open_spectrum_options();
    bool                    is_spectrum_options_open() const { return spectrum_options_open_; }
    // Statistics window (Tools > Statistics..., S5-27): the active figure's
    // series, or the selection.
    void                 open_statistics() { statistics_panel_.set_open(true); }
    ui::StatisticsPanel& statistics_panel() { return statistics_panel_; }
    ui::CursorPanel&     cursor_panel() { return cursor_panel_; }
    // The Limits window, on @p series or, when null, on one with limits.
    void                   open_limits(Series* series) { limits_panel_.open(series); }
    const limits::Monitor& limit_monitor() const { return limit_monitor_; }
    // The Fit window, on this series or, when null, on the selected or first one.
    void             open_fit(Series* series);
    ui::EventsPanel& events_panel() { return events_panel_; }
    // The Data Table panel.
    ui::TablePanel&       table_panel() { return table_panel_; }
    const ui::TablePanel& table_panel() const { return table_panel_; }
    // The panel with the keyboard acts on this key itself: Ctrl+C in the cells of the
    // Data Table copies those, and Delete does not take a series away from there.
    bool panel_uses_key(int key, int glfw_mods) const;
    // The Shift in Time window, on @p series or, when null, on a curve it chooses.
    void                open_time_shift(Series* series) { time_shift_panel_.open(series); }
    void                open_time_shift_of_file(const std::string& path);
    ui::TimeShiftPanel& time_shift_panel() { return time_shift_panel_; }
    // A curve of the file at @p path, the first of the figure shown if it has one.
    Series* curve_of_file(const std::string& path) const;
    // Closes the Statistics, the Events or the Data Bindings window if it has the focus (Esc).
    bool close_focused_tool_window();
    // The next window, @p title, opens at the right of the plot area for the first time,
    // beside the legend.  @p size: its first one.
    void place_tool_window(const char* title, ImVec2 size) const;
    void draw_layout_session();
    void set_spectrum_redraw_handler(
        std::function<bool(const SpectrumSettings&)>     redraw,
        std::function<bool()>                            active_is_spectrum,
        std::function<std::optional<SpectrumSettings>()> active_settings = {})
    {
        spectrum_redraw_          = std::move(redraw);
        spectrum_is_active_       = std::move(active_is_spectrum);
        spectrum_active_settings_ = std::move(active_settings);
    }
    // Right-click on a line, or on its legend entry, adds Hide/Show, Rename and Remove for that
    // series to the top of the axes menu, whatever the tool mode.  Off by default: the menu then
    // offers series actions only for a selected series.
    void set_series_context_menu() { series_context_menu_enabled_ = true; }

    // Enable ImGui docking support.  Must be called BEFORE the first
    // NewFrame() to avoid an ImGui assertion.
    void enable_docking();

    // ImGui multi-viewport stays off: overlay positions are window-relative, and
    // ViewportsEnable would switch them to screen-absolute.

    // Series selection from canvas click (updates inspector context, toggles on re-click)
    void select_series(Figure* fig, Axes* ax, int ax_idx, Series* s, int s_idx);

    // Select series without toggle behavior (for right-click context menu)
    void select_series_no_toggle(Figure* fig, Axes* ax, int ax_idx, Series* s, int s_idx);
    // Select @p series and show its properties in the inspector's Series tab
    // (opens the inspector when hidden).
    void show_series_in_inspector(Figure& figure, Series* series);
    // The command palette's Inspector fields (ui/overlay/inspector_fields.hpp), and the way to
    // one: its tab, axes or series, and then the field with the keyboard.
    std::vector<PaletteField> inspector_palette_fields(Figure& figure) const;
    void                      show_inspector_field(Figure& figure, const PaletteField& field);
    // Move @p target to the left or right Y axis (with the rest of the series
    // selection when it is part of it), as one undo step.
    void move_series_y_axis(const series_ops::SeriesRef& target, bool right);
    // A series changed axes (left <-> right Y axis): selection and data tips follow it.
    void on_series_changed_axes(Series* series, Axes* from, Axes* to);
    // Make @p series of @p figure the only selected series; false when not found.
    bool select_only_series(Figure& figure, Series* series);
    // Show the inspector panel; no-op when it is visible.
    void open_inspector_panel();
    // Run a choice of the axes context menu's scale / legend submenus.
    void apply_axes_menu_choice(Figure& figure, Axes* ax_2d, const AxesMenuItem& item);

    // Add/toggle a series in multi-selection (shift-click)
    void toggle_series_in_selection(Figure*   fig,
                                    Axes*     ax,
                                    AxesBase* ab,
                                    int       ax_idx,
                                    Series*   s,
                                    int       s_idx);

    // Deselect any currently selected series (canvas click on empty area)
    void deselect_series();
    // Shift or Ctrl is held: a click or a box adds to the series selection.
    bool multi_select_key_held() const;

    // Select multiple series from rectangle drag (replaces current selection)
    void select_series_in_rect(const std::vector<DataInteraction::RectSelectedEntry>& entries);

    // Switch inspector to Series section (for programmatic series cycling)
    void set_inspector_section_series() { active_section_ = Section::Series; }
    // Switch inspector to the Axes section (shows the selected/first axes' properties).
    void set_inspector_section_axes() { active_section_ = Section::Axes; }
    // Switch inspector to the tabular Data Editor section.
    void set_inspector_section_data_editor() { active_section_ = Section::DataEditor; }
    bool is_inspector_section_axes() const { return active_section_ == Section::Axes; }
    bool is_inspector_section_series() const { return active_section_ == Section::Series; }
    bool is_inspector_section_data_editor() const { return active_section_ == Section::DataEditor; }
    // Figure whose pane-tab context menu is open or pending (INVALID_FIGURE_ID = none).
    FigureId tab_context_menu_figure() const { return pane_ctx_menu_fig_; }

    // Get/set selection context for programmatic series cycling
    ui::SelectionContext&       selection_context() { return selection_ctx_; }
    const ui::SelectionContext& selection_context() const { return selection_ctx_; }

    // Invalidate cached figure/axes/series pointers when a figure is destroyed,
    // preventing dangling pointer dereference in inspector rendering.
    void clear_figure_cache(Figure* fig)
    {
        if (selection_ctx_.figure == fig)
            selection_ctx_.clear();
        if (inspector_.context().figure == fig)
            inspector_.set_context({});
        if (custom_transform_dialog_.is_open())
            custom_transform_dialog_.close();
        if (plot_overlay_dialog_.is_open())
            plot_overlay_dialog_.close();
        xform_param_open_ = false;
    }

    // ── Deferred series removal ──────────────────────────────────────
    // Series deletion must be deferred so the user's on_frame callback
    // (which may hold raw Series& references) runs before the series is
    // destroyed.  Commands push entries here; WindowRuntime flushes them
    // after drive_figure_anim.
    struct PendingSeriesRemoval
    {
        AxesBase* owner;
        Series*   series;
    };

    void defer_series_removal(AxesBase* owner, Series* series)
    {
        pending_series_removals_.push_back({owner, series});
    }

    // Execute all pending removals.  Called by WindowRuntime::update()
    // after the user's on_frame callback has finished.
    void flush_deferred_series_removals()
    {
        if (pending_series_removals_.empty())
            return;
        for (auto& r : pending_series_removals_)
        {
            if (!r.owner || !r.series)
                continue;
            auto& svec = r.owner->series_mut();
            for (size_t i = 0; i < svec.size(); ++i)
            {
                if (svec[i].get() == r.series)
                {
                    r.owner->remove_series(i);
                    break;
                }
            }
        }
        pending_series_removals_.clear();
    }

    bool has_pending_series_removals() const { return !pending_series_removals_.empty(); }

    // Runs @p change after build_ui(), when nothing holds the figures' axes any more: for
    // changes that take axes away.
    void defer_figure_change(std::function<void()> change)
    {
        deferred_figure_changes_.push_back(std::move(change));
    }
    // Called by WindowRuntime::update() after flush_deferred_series_removals().
    void flush_deferred_figure_changes();
    // Gives curves of @p axes their third coordinate at the end of the frame, which shows a 2D
    // plot in 3D (dimension_ops::raise_with(), fill_z()), then calls @p done.
    void set_depth(AxesBase&                         axes,
                   std::vector<dimension_ops::Depth> depths,
                   const std::string&                label,
                   const std::function<void()>&      done);

    // ── 2D and 3D form of a plot (ui/commands/dimension_ops.hpp) ────────
    // The plot of @p fig that a command changes: the one the keyboard acts on, else the
    // first that has the other form.  Null when there is none.
    AxesBase* dimension_target(Figure& fig, bool to_2d) const;
    // Show @p axes as a 2D plot of a plane, or in 3D, at the end of the frame.
    void show_in_2d(Figure& fig, AxesBase* axes, FlatPlane plane);
    void show_in_3d(Figure& fig, AxesBase* axes);
    // Why that cannot be done, "" when it can.
    std::string show_in_2d_blocked(const Figure& fig, const AxesBase* axes, FlatPlane plane) const;
    std::string show_in_3d_blocked(const Figure& fig, const AxesBase* axes) const;

    // Shared shell framework.
    void populate_status_bar(ui::shell::StatusBar& bar);
    void render_menubar_menu(const char* label, const MenuItemsFn& items);
    // Width of a menu's button in the command bar.
    float menubar_menu_width(const char* label) const;

    ui::shell::SpectraAppShell* app_shell() const { return app_shell_; }
    void set_app_shell(ui::shell::SpectraAppShell* shell) { app_shell_ = shell; }

    // Menus drawn when no app shell is bound. Built on first use from the same
    // model as the shell (SpectraAppShell::populate_core_menus).
    ui::shell::MenuBar& fallback_menu_bar();

    // Called by SpectraCanvasHost — core canvas window + glass frame + scrollbar.
    void draw_canvas_content(Figure& figure);

    bool icon_label_button_rail(const char* icon_codepoint,
                                const char* label,
                                bool        active,
                                ImFont*     icon_font,
                                ImFont*     label_font,
                                float       width,
                                float       scale   = 1.0f,
                                const char* tooltip = nullptr);

    // Rail tooltip for a tool button: "Pan (P)" when the tool's command has a
    // key bound, else just the label.
    std::string tool_tooltip(const char* label, ToolMode mode) const;
    // One MenuItem per tool (with its key), checked on the active one.
    void draw_tool_menu_items();

    ImFont* icon_font() const { return font_icon_; }
    ImFont* heading_font() const { return font_heading_; }
    ImFont* menubar_font() const { return font_menubar_; }
    ImFont* title_font() const { return font_title_; }
    ImFont* body_font() const { return font_body_; }
    ImFont* section_font() const { return font_section_; }

    // Vision command-bar window frame (styled backdrop). Pair with end_command_bar().
    bool begin_command_bar();
    void end_command_bar();

   private:
    void apply_modern_style();
    void load_fonts();

    void draw_chrome_backdrops();
    void draw_command_bar();
    void draw_nav_rail();
    void draw_canvas(Figure& figure);
    void draw_inspector(Figure& figure);
    void draw_inspector_toggle(const Figure& figure);
    void draw_status_bar();
    void draw_split_view_splitters();
    void draw_splitter_menu();
    void draw_pane_tab_headers();
    void draw_axes_context_menu(Figure& figure);
    void draw_series_rename_popup(Figure& figure);
    void draw_axis_link_indicators(Figure& figure);
    void draw_timeline_panel();
    // Height of the Timeline panel, set by the user at a UI scale of 100 %, in
    // this window, with room for the rows that its controls need.
    float timeline_panel_height(float unscaled) const;
    void  draw_plugins_panel();
    bool  draw_native_plugins();   // part of it; false when there are none
    void  draw_knobs_panel();
    void  draw_csv_dialog();
    void  draw_custom_transform_dialog();
    // apply_series_transform() with the output choice, and what the user is
    // told about it (gaps, no subplot).  `name`: see transform_gaps_message().
    void run_transform(const std::vector<SeriesTransformTarget>& targets,
                       SeriesTransformSpec                       spec,
                       SeriesTransformMode                       mode,
                       const std::string&                        name);
    // The second half of it.
    void tell_transform(const SeriesTransformResult& result,
                        const SeriesTransformSpec&   spec,
                        SeriesTransformMode          mode,
                        const std::string&           name);
    // Pill at the top of the canvas naming the active CVD preview, with "Off".
    void draw_cvd_preview_badge();
    void draw_plot_overlay_dialog();
    void draw_shortcut_sheet();
    void draw_about_window();

    void draw_plot_overlays(Figure& figure);
    // Measure tool: line, Δx/Δy legs, snap rings and the readout label.
    // Only while the measured plot is on screen: @p figure, or one in a split pane.
    void draw_measure_overlay(const Figure& figure);
    // Live pill of one presented-buffer axes (live_index: its order among them).
    void draw_live_pill(Figure& figure, Axes& axes, size_t live_index);
    void draw_topic_drop_target(Figure& figure);
    void draw_topic_drop_target_welcome();
    void draw_log_field_drop_target(Figure& figure);
    void draw_log_field_drop_target_welcome();
    void draw_data_field_drop_target_welcome();
    // Data sidebar fields without a native drop target (DATA_FIELD_DRAG_TYPE).
    void draw_data_field_drop_target(Figure& figure);
    // A legend entry dragged onto another plot, of any visible pane: the
    // series moves there (Ctrl: is copied), as one undo step.
    void draw_series_drop_target();
    // The plugins' canvas drop targets (add_canvas_drop_target), and those of
    // the empty window (add_welcome_drop_target).
    void draw_plugin_drop_targets(Figure& figure);
    void draw_plugin_drop_targets_welcome();
    // Invisible canvas-wide drop overlay shared by the topic and log-field
    // drop targets: highlights the axes under the mouse, in whichever pane,
    // while a `payload_type` payload is dragged and calls
    // `on_drop(payload, spot)` on release with canvas_spot_at() the mouse.
    void draw_canvas_drop_overlay(
        Figure&                                                            figure,
        const char*                                                        payload_type,
        const char*                                                        window_id,
        const std::function<void(const ImGuiPayload*, const CanvasSpot&)>& on_drop,
        const std::function<const char*(const CanvasSpot&)>&               hint = {});
    // The 2D axes a drop at `spot` plots into: the hovered one, else the
    // first of the spot's figure (nullptr when it has none).
    static Axes* drop_axes(const CanvasSpot& spot);
    // Viewport-wide drop zone used on the empty-app welcome screen.
    void draw_welcome_drop_overlay(const char*                                     payload_type,
                                   const std::function<void(const ImGuiPayload*)>& on_drop);
    void draw_menubar_menu(const char* label, const MenuItemsFn& items);
    void draw_fallback_menus();

    bool initialized_ = false;
    bool headless_    = false;   // True when initialized via init_headless()
    void use_main_format_for_panels(const VulkanBackend& backend, ImGui_ImplVulkan_InitInfo& ii);
    void route_panel_window_input();
    std::shared_ptr<const void> panel_surface_format_;   // a VkFormat
    uint64_t cached_render_pass_ = 0;   // Opaque VkRenderPass handle for change detection
    bool     mouse_passthrough_  = false;
    std::unique_ptr<LayoutManager> layout_manager_;

    // Inspector system
    ui::Inspector        inspector_;
    ui::SelectionContext selection_ctx_;

    // Data editor (tabular series data view + inline editing)
    ui::DataEditor data_editor_;

    // Custom transform dialog (user-defined formula transforms)
    ui::CustomTransformDialog custom_transform_dialog_;
    ui::PlotOverlayDialog     plot_overlay_dialog_;
    FilterDialog              filter_dialog_;
    FitDialog                 fit_dialog_;

    // Lightweight parameter dialog for Scale / Offset / Clamp / FFT transforms
    bool        xform_param_open_ = false;
    std::string xform_param_name_;
    double      xform_param_scale_     = 2.0;
    double      xform_param_offset_    = 0.0;
    double      xform_param_clamp_min_ = 0.0;
    double      xform_param_clamp_max_ = 1.0;
    bool        xform_param_fft_db_    = true;
    bool        xform_param_fft_hann_  = true;
    bool        xform_param_fft_rm_dc_ = true;
    double      xform_param_fft_fs_    = 0.0;
    void        draw_transform_params_dialog();
    void        draw_spectrum_options_dialog();

    // Deferred series removal queue (flushed after on_frame callback)
    std::vector<PendingSeriesRemoval>  pending_series_removals_;
    std::vector<std::function<void()>> deferred_figure_changes_;

    // The selected series that are alive, in the order they were selected.
    std::vector<const Series*> selected_curves() const;
    // Makes the other form of @p axes and returns it.
    using DimensionChange = std::function<
        AxesBase*(UndoManager*, Figure&, AxesBase&, const std::function<void(AxesBase&)>& gone)>;
    void defer_dimension_change(Figure& fig, AxesBase* axes, DimensionChange change);

    // Panel state
    bool panel_open_                = false;
    bool show_nav_rail_             = true;   // Nav rail toolbar visibility
    bool startup_inspector_visible_ = false;
    // ThemeManager::theme_version() last applied to this window's ImGui style.
    uint32_t applied_theme_version_ = ~0u;
    void     restyle_if_theme_changed();
    void     enable_docking_for_panels();
    void     apply_startup_panels();

    // Chrome an embedding host can turn off (on by default)
    bool             command_bar_visible_ = true;   // Spectra command bar / menu
    bool             command_bar_began_ = false;   // ImGui::Begin succeeded for begin_command_bar()
    bool             status_bar_visible_   = true;    // Spectra status bar
    bool             dock_canvas_override_ = false;   // canvas override set by update_dock_space()
    SpectrumTimeUnit spectrum_time_unit_   = SpectrumTimeUnit::Auto;
    SpectrumSettings spectrum_settings_;
    SpectrumSettings spectrum_options_edit_;   // what the open dialog shows
    bool             spectrum_options_open_ = false;
    std::string      spectrum_options_status_;
    ui::StatisticsPanel statistics_panel_;
    ui::CursorPanel     cursor_panel_;
    void                draw_cursor_panel();
    // Limits of series: read once per frame, for all figures of the window.
    limits::Monitor limit_monitor_;
    ui::LimitsPanel limits_panel_;
    void            update_limits(const Figure& shown);
    void            draw_limits_panel();
    ui::EventsPanel events_panel_;
    void            draw_events_panel();
    void            run_event_action(const ui::EventsPanel::Action& action);
    ui::TablePanel  table_panel_;
    void            draw_table_panel();
    // The cursors are in use: a row of the table moves cursor A.
    bool row_moves_cursor() const;

    ui::TimeShiftPanel time_shift_panel_;
    void               draw_time_shift_panel();
    // Every figure, the one shown before the others.
    std::vector<Figure*> figures_shown_first() const;

    std::function<bool(const SpectrumSettings&)>     spectrum_redraw_;
    std::function<bool()>                            spectrum_is_active_;
    std::function<std::optional<SpectrumSettings>()> spectrum_active_settings_;

    enum class Section
    {
        Figure,
        Series,
        Axes,
        DataEditor
    };
    Section active_section_ = Section::Figure;

    float panel_anim_ = 0.0f;

    // Per-window ImGui context and font atlas (owned).
    // Each window gets its own context+atlas so secondary window init
    // mid-frame doesn't touch the primary's locked shared atlas.
    ImGuiContext* imgui_context_ = nullptr;
    float         display_scale_ = 1.0f;

    // Fonts at different sizes
    ImFont* font_body_    = nullptr;   // FONT_BODY (16px) — body text, controls
    ImFont* font_heading_ = nullptr;   // FONT_SM (11.5px) — compact caps labels, rail labels
    ImFont* font_icon_    = nullptr;   // ICON_MD (20px) — icon bar symbols
    ImFont* font_title_   = nullptr;   // FONT_2XL (20px) SemiBold — panel / dialog titles
    ImFont* font_menubar_ = nullptr;   // FONT_MD (14px) — menubar items
    ImFont* font_section_ = nullptr;   // FONT_XL (17px) SemiBold — section headings

    // System fallback fonts (maths symbols, CJK) merged behind Inter; the
    // atlas references this data, so it must outlive imgui_context_.
    std::vector<FontFileData> fallback_font_files_;

    // Interaction state
    bool     reset_view_       = false;
    ToolMode interaction_mode_ = ToolMode::Pan;
    // The tool shared with the app's other windows (S2-27); null: own tool.
    std::shared_ptr<ToolMode> shared_tool_mode_;

    // Plot-area cursor (see plot_cursor()).  The GLFW crosshair cursor is
    // applied by hand since ImGui has no crosshair; crosshair_applied_ tracks
    // whether it is currently set on the window.
    void       update_plot_cursor();
    void       apply_os_cursor_before_backend();
    void       apply_os_cursor_after_backend();
    PlotCursor plot_cursor_       = PlotCursor::Default;
    void*      crosshair_cursor_  = nullptr;   // GLFWcursor*, owned
    void*      arrow_cursor_      = nullptr;   // GLFWcursor*, owned (restores)
    bool       crosshair_applied_ = false;

    // Status bar data
    double cursor_data_x_     = 0.0;
    double cursor_data_y_     = 0.0;
    double cursor_data_z_     = 0.0;
    bool   cursor_data_valid_ = false;
    bool   cursor_data_3d_    = false;
    bool   reduced_motion_    = false;
    int    frames_due_        = 0;   // see ui::frames_due_after_input()
    float  zoom_level_        = 1.0f;
    float  zoom_level_y_      = 1.0f;

    // Status-bar FPS badge: "Idle" when rendering on demand, live FPS otherwise.
    ui::FpsBadgeState fps_badge_;

    // Injected ThemeManager (not owned)
    ui::ThemeManager* theme_mgr_ = nullptr;

    // Contextual theme accessor — uses the injected per-window ThemeManager
    // instead of the global ui::theme() singleton, enabling per-window theming.
    const ui::ThemeColors& theme_colors() const;

    // Data interaction layer (not owned)
    DataInteraction* data_interaction_ = nullptr;

    // Box zoom overlay (not owned)
    BoxZoomOverlay* box_zoom_overlay_ = nullptr;

    // Command palette & productivity (not owned)
    CommandPalette*  command_palette_  = nullptr;
    CommandRegistry* command_registry_ = nullptr;
    // What sync_transform_commands() registered last, and where.
    std::vector<std::string> transform_command_names_;
    const CommandRegistry*   transform_commands_in_ = nullptr;
    // A menu row that runs a command and shows its keys; without a registry
    // (headless) it calls `direct`.
    MenuItem         command_menu_item(const std::string&    label,
                                       const std::string&    command_id,
                                       std::function<void()> direct,
                                       bool                  enabled = true);
    ShortcutManager* shortcut_manager_ = nullptr;
    UndoManager*     undo_manager_     = nullptr;

    // Dock system (not owned)
    DockSystem* dock_system_ = nullptr;

    // Axis link manager (not owned)
    AxisLinkManager* axis_link_mgr_ = nullptr;

    // Input handler (not owned)
    InputHandler* input_handler_ = nullptr;

    // Timeline & animation (not owned)
    TimelineEditor* timeline_editor_   = nullptr;
    bool            show_timeline_     = false;
    float           timeline_height_   = 175.0f;   // at 100 % UI scale
    float           timeline_rows_h_   = 0.0f;     // pixels its controls need for more rows
    bool            timeline_resizing_ = false;

    // Height the timeline slides to, in pixels; 0 while it is hidden.
    float timeline_target_height() const;

    // Series clipboard (not owned)
    SeriesClipboard* series_clipboard_ = nullptr;
    series_ops::Host series_ops_host_;
    // UndoManager::revision() after the last visibility change from the legend.
    std::optional<std::uint64_t> legend_edit_revision_;

    // Mode transition (not owned)
    ModeTransition*            mode_transition_      = nullptr;
    const DimensionTransition* dimension_transition_ = nullptr;

    // (text_renderer_ removed — plot text now rendered by Renderer::render_plot_text)

    // Knob manager (not owned)
    KnobManager* knob_manager_ = nullptr;

    // Plugin overlay registry (not owned)
    OverlayRegistry* overlay_registry_ = nullptr;

    // Plugin export format registry (not owned)
    ExportFormatRegistry* export_format_registry_ = nullptr;

    // Plugin manager (not owned)
    PluginManager*                                   plugin_manager_ = nullptr;
    std::function<std::vector<NativePluginStatus>()> native_status_provider_;
    std::function<void(const std::string&, bool)>    native_enable_handler_;

    // Plugins panel state
    bool                     show_plugins_panel_  = false;
    bool                     shortcut_sheet_open_ = false;
    bool                     about_open_          = false;
    std::string              about_app_name_;
    std::string              about_tagline_;
    std::vector<std::string> plugin_scan_dirs_;
    char                     plugin_scan_dir_buf_[512] = {};
    bool                     plugin_scan_dir_chosen_   = false;   // by the folder dialog
    std::string              plugin_panel_status_;

    // Topics panel — not owned.
    ui::topics::TopicsPanel* topics_panel_   = nullptr;
    LayoutSession*           layout_session_ = nullptr;

    // Log browser panel — not owned.
    ui::logs::LogBrowserPanel*     log_browser_panel_ = nullptr;
    ui::data_sidebar::DataSidebar* data_sidebar_      = nullptr;

    // Settings panel — not owned.
    ui::settings::SettingsPanel* settings_panel_ = nullptr;

    // Export options dialog — not owned.
    ExportOptionsDialog* export_dialog_     = nullptr;
    CsvExportDialog*     csv_export_dialog_ = nullptr;

    // Settings store — not owned.
    ui::settings::SettingsStore*            settings_store_ = nullptr;
    std::function<bool(const std::string&)> open_file_handler_;
    std::vector<std::string>                pending_open_paths_;
    SeriesTransformMode                     transform_output_ = SeriesTransformMode::Copy;

    // Tab bar (not owned)

    // Tab drag controller (not owned)
    TabDragController* tab_drag_controller_ = nullptr;

    // Window identity for dock highlight
    uint32_t             window_id_      = 0;
    class WindowManager* window_manager_ = nullptr;

    // GLFW window pointer (not owned) — stored for direct mouse queries
    void* glfw_window_ = nullptr;

    // Pane tab context menu callbacks
    PaneTabCallback             pane_tab_duplicate_cb_;
    PaneTabCallback             pane_tab_close_cb_;
    PaneTabCloseSeveralCallback pane_tab_close_several_cb_;
    PaneTabCallback             pane_tab_split_right_cb_;
    PaneTabCallback             pane_tab_split_down_cb_;
    PaneTabDetachCallback       pane_tab_detach_cb_;
    PaneTabRenameCallback       pane_tab_rename_cb_;

    // Pane tab context menu state
    FigureId pane_ctx_menu_fig_             = INVALID_FIGURE_ID;   // Figure id of right-clicked tab
    bool     pane_ctx_menu_open_            = false;
    bool     pane_ctx_menu_close_requested_ = false;

    // "All tabs" list of a pane header (opened from its overflow button).
    uint32_t   pane_overflow_menu_pane_ = 0;
    bool       pane_overflow_menu_open_ = false;
    float      pane_overflow_menu_x_    = 0.0f;
    float      pane_overflow_menu_y_    = 0.0f;
    DockStepFn dock_step_;

    // Pane tab rename state
    bool     pane_tab_renaming_        = false;
    FigureId pane_tab_rename_fig_      = INVALID_FIGURE_ID;
    char     pane_tab_rename_buf_[256] = {};

    // Current figure pointer (set each frame in build_ui for menu callbacks)
    Figure* current_figure_ = nullptr;

    // Axes context menu state (right-click on canvas)
    LivePtr<AxesBase> context_menu_axes_  = nullptr;   // Which axes was right-clicked (2D or 3D)
    bool              context_menu_armed_ = false;
    LivePtr<AxesBase> context_menu_pressed_axes_ = nullptr;
    float             context_menu_press_x_      = 0.0f;
    float             context_menu_press_y_      = 0.0f;

    // Series under the right-click (see set_series_context_menu) and its rename popup.
    // The series may be removed while the menu is open: the refs resolve to
    // nullptr once it is gone, so the menu never acts on a dead series.
    bool            series_context_menu_enabled_ = false;
    LivePtr<Series> context_menu_series_         = nullptr;
    LivePtr<Series> context_menu_selected_       = nullptr;   // selected only by opening the menu
    // The point under the right-click, for Copy Point Data: read at the click, so
    // a stream that goes on under the open menu does not change what is copied.
    LivePtr<Series>         context_menu_point_series_ = nullptr;
    std::vector<PointField> context_menu_point_;
    LivePtr<Series>         rename_series_    = nullptr;
    bool                    rename_requested_ = false;
    char                    rename_buf_[256]  = {};

    // Per-pane tab drag state
    struct PaneTabDragState
    {
        bool     dragging             = false;
        uint32_t source_pane_id       = 0;
        FigureId dragged_figure_index = INVALID_FIGURE_ID;
        float    drag_start_x         = 0.0f;
        float    drag_start_y         = 0.0f;
        bool     cross_pane           = false;   // Dragged outside source pane header
        bool dock_dragging = false;   // Dragged far enough vertically → dock system handles split
        uint32_t hover_pane_id    = 0;          // Target pane for header drop/reorder
        size_t   hover_insert_idx = SIZE_MAX;   // 0-based insertion slot in hover_pane_id

        // Tearoff preview card animation
        bool preview_active = false;   // True once drag exceeds vertical threshold
    };
    PaneTabDragState pane_tab_drag_;
    bool             pane_tab_hovered_ = false;   // True when mouse is over a pane tab header
    // The splitter whose right-click menu is open (S2-21).
    SplitPane::PaneId splitter_menu_pane_ = 0;

    // Animated tab positions: keyed by (pane_id, figure_index) so each
    // pane gets independent animation state (prevents shaking after splits)
    struct PaneTabAnim
    {
        float current_x      = 0.0f;
        float target_x       = 0.0f;
        float opacity        = 1.0f;
        float target_opacity = 1.0f;
    };
    struct PaneTabAnimKey
    {
        uint32_t pane_id;
        FigureId fig_idx;
        bool     operator==(const PaneTabAnimKey& o) const
        {
            return pane_id == o.pane_id && fig_idx == o.fig_idx;
        }
    };
    struct PaneTabAnimKeyHash
    {
        size_t operator()(const PaneTabAnimKey& k) const
        {
            return std::hash<uint64_t>()((static_cast<uint64_t>(k.pane_id) << 32)
                                         | (k.fig_idx & 0xFFFFFFFF));
        }
    };
    std::unordered_map<PaneTabAnimKey, PaneTabAnim, PaneTabAnimKeyHash> pane_tab_anims_;
    bool pane_tabs_moving_ = false;   // a tab, its look or the insertion gap is on its way

    // The run of tabs each pane shows when they do not all fit, by pane id.
    std::unordered_map<uint32_t, ui::TabStripScroll> pane_tab_scroll_;
    float                                            pane_tab_wheel_ = 0.0f;   // part of a step
    // The tab whose close button the mouse was pressed on.
    FigureId pane_tab_close_pressed_ = INVALID_FIGURE_ID;

    // Tab insertion gap animation state (for drag-between-tabs)
    struct InsertionGap
    {
        uint32_t target_pane_id    = 0;          // Pane where the gap is shown
        size_t   insert_before_idx = SIZE_MAX;   // Tab behind the gap (number of tabs: at the end)
        float    current_gap       = 0.0f;       // Animated gap width
        float    target_gap        = 0.0f;       // Target gap width
    };
    InsertionGap insertion_gap_;

    // Figure title lookup callback (set by App)
    std::function<std::string(FigureId)> get_figure_title_;

   public:
    void set_figure_title_callback(std::function<std::string(FigureId)> cb)
    {
        get_figure_title_ = std::move(cb);
    }

    // Opens a new figure and calls `on_created` with its id once it exists
    // (the series context menu's "Move to > New Figure").  Unset: no item.
    using NewFigureFn = std::function<void(std::function<void(FigureId)> on_created)>;
    void set_new_figure_callback(NewFigureFn fn) { new_figure_fn_ = std::move(fn); }

   private:
    NewFigureFn new_figure_fn_;

   public:
    // Closes a figure (undo of a plot that opened one) and returns what opens
    // it again (redo).  Unset: such a figure stays open on undo.
    void set_close_figure_callback(std::function<std::function<void()>(FigureId)> fn)
    {
        close_figure_fn_ = std::move(fn);
    }

   private:
    std::function<std::function<void()>(FigureId)> close_figure_fn_;

   public:
    // ── File model: unsaved changes, recovery, toasts (imgui_file_model.cpp) ──
    // Owned by WindowUIContext.  Without them nothing is drawn.
    void set_document_session(DocumentSession* doc) { document_ = doc; }
    void set_toast_queue(ui::ToastQueue* toasts)
    {
        toasts_ = toasts;
        inspector_.set_toast_queue(toasts);
    }
    // Figures alive right now (all windows): undo steps of inspector edits
    // resolve their target through it.
    void set_live_figures(ui::LiveFiguresFn fn) { inspector_.set_live_figures(std::move(fn)); }
    DocumentSession* document_session() const { return document_; }
    void             set_recovery_quiet(bool quiet) { recovery_quiet_ = quiet; }
    ui::ToastQueue*  toast_queue() const { return toasts_; }
    // Draws the toast stack, the Save / Don't Save / Cancel prompt and the
    // crash-recovery prompt.  Called at the end of build_ui()/build_empty_ui().
    void draw_file_model_overlays();

   private:
    void draw_toasts();
    // A question about the window's document: lose something, keep it (Enter)
    // or cancel (Esc).
    struct DocumentQuestion
    {
        std::string headline;
        std::string body;
        const char* lose = "";
        const char* keep = "";
    };
    enum class DocumentAnswer
    {
        None,
        Keep,
        Lose,
        Cancel,
    };
    // Shown while @p open; the popup is closed when it returns an answer.
    DocumentAnswer   draw_document_modal(const char*             popup_id,
                                         bool                    open,
                                         const DocumentQuestion& question);
    void             draw_unsaved_changes_prompt();
    void             draw_overwrite_prompt();
    void             draw_recovery_prompt();
    DocumentSession* document_ = nullptr;
    // Recovery is offered once per window; quietly (a notification, no modal)
    // when the launch already opens files or a layout.
    bool            recovery_offered_ = false;
    bool            recovery_quiet_   = false;
    ui::ToastQueue* toasts_           = nullptr;
    std::string     open_submenu_label_;   // cascading submenu open in the command bar

    // Draws the rows of a command-bar menu (and cascading submenus) in the
    // current popup.  Returns true when an item ran and the menu should close.
    bool draw_menu_rows(const std::vector<MenuItem>& items, int depth);

   public:
    // Figure pointer resolver (set by WindowManager, used for split-mode legend drawing)
    std::function<Figure*(FigureId)>            get_figure_ptr_;
    std::function<std::vector<const Figure*>()> get_figures_;

   public:
    // Every figure of this window, shown or not.
    void set_figures_callback(std::function<std::vector<const Figure*>()> cb)
    {
        get_figures_ = std::move(cb);
    }
    void set_figure_ptr_callback(std::function<Figure*(FigureId)> cb)
    {
        get_figure_ptr_ = std::move(cb);
    }

    // Reverse lookup Figure* -> FigureId (0 / INVALID_FIGURE_ID when unknown).
    // With get_figure_ptr_ it lets undo entries re-resolve a figure by id
    // instead of keeping a pointer that dies when its tab is closed.
    std::function<FigureId(const Figure*)> get_figure_id_;
    void set_figure_id_callback(std::function<FigureId(const Figure*)> cb)
    {
        get_figure_id_ = std::move(cb);
    }

   private:
    // Theme settings window state

    // CSV plot callback (set by App)
    CsvPlotCallback     csv_plot_cb_;
    CsvReplacedCallback csv_replaced_cb_;

    std::function<void(const std::string&)> csv_read_cb_;
    // replace_csv_file(), read one after another.  What `from` was at the call: the one
    // before may give its name to other curves.
    struct CsvReplacement
    {
        std::string                    from;
        std::string                    to;
        std::vector<uint64_t>          curves;   // csv_series_ids()
        std::shared_ptr<const CsvData> was;      // null when the Data panel has not read it
        CsvOptions                     options;
    };
    std::deque<CsvReplacement> pending_csv_replacements_;
    CsvReplacement             csv_replacement_;   // the one being read
    // The log at `to` is open now.
    void finish_log_replacement(const std::string& from, const std::string& to, bool was_open);
    std::map<std::string, std::pair<float, float>> csv_drop_points_;

    // Extra draw callback (see set_extra_draw_callback)
    ExtraDrawCallback                   extra_draw_cb_;
    ui::shell::SpectraAppShell*         app_shell_ = nullptr;
    std::unique_ptr<ui::shell::MenuBar> fallback_menu_bar_;
    uint64_t                            fallback_recent_revision_ = 0;
    WelcomeRecent                       recent_;
    int                                 welcome_frame_ = -1;   // last frame with the start page

    // Scene render callbacks (see add_scene_render_callback)
    std::vector<std::pair<uint64_t, SceneRenderCallback>> scene_render_cbs_;
    uint64_t                                              next_scene_render_cb_id_ = 1;

    struct CanvasDropTarget
    {
        uint64_t     id = 0;
        std::string  type;
        std::string  window_id;   // ImGui id of its overlay
        CanvasDropFn fn;
    };
    std::vector<CanvasDropTarget> canvas_drop_targets_;
    uint64_t                      next_canvas_drop_id_ = 1;
    struct WelcomeDropTarget
    {
        uint64_t      id = 0;
        std::string   type;
        WelcomeDropFn fn;
    };
    std::vector<WelcomeDropTarget>                  welcome_drop_targets_;
    std::vector<std::pair<uint64_t, FrameUpdateFn>> frame_updates_;

    // CSV column picker dialog state (file selected via native OS dialog)
    bool pending_open_csv_ = false;   // Set by welcome screen, handled in draw()
    // A log file was opened into the Data sidebar while no figure exists: the
    // welcome screen has no sidebar, so an empty figure is created for it.
    bool                    pending_log_reveal_          = false;
    bool                    log_reveal_figure_requested_ = false;
    std::deque<std::string> pending_csv_loads_;   // Set by OS drag-and-drop, handled in draw()
    bool                    csv_dialog_open_ = false;
    std::string             csv_file_path_;
    CsvPickerModel          csv_picker_;   // data + X / Y / Z selection, filter, layout
    bool                    csv_data_loaded_      = false;
    bool                    csv_dialog_appearing_ = false;   // focus filter, reset scroll
    // The formula of x: the cursor or selection in its field, and whether the
    // field takes the focus, with the cursor there.
    size_t csv_formula_begin_ = 0;
    size_t csv_formula_end_   = 0;
    bool   csv_formula_focus_ = false;
    // All of it is selected since "Formula..." was chosen.
    bool csv_formula_prefilled_ = false;
    // Window size the picker was last placed for: a resize centres it again.
    float csv_dialog_display_w_ = 0.0f;
    float csv_dialog_display_h_ = 0.0f;
    float csv_dialog_scale_     = 0.0f;
    // What the last frame measured: its height with all of its content, and with the
    // shortest list.
    float csv_dialog_height_       = 0.0f;
    float csv_dialog_least_height_ = 0.0f;
    // On the next frame it takes that height, and its place in the middle.
    bool csv_dialog_fit_    = false;
    bool csv_dialog_centre_ = false;
    // The file of the picker is read with other options: it stays where it is.
    bool csv_dialog_read_again_ = false;
    // "1 of 3": position in the batch of files queued together.
    size_t csv_batch_total_ = 0;
    size_t csv_batch_index_ = 0;
    // See csv_runs().
    std::vector<std::string> csv_runs_;
    bool                     csv_apply_to_all_ = true;
    // "Plot" was pressed for several files: they are read one after another, then
    // all are plotted at once.
    struct CsvRunsPlot
    {
        CsvPlotRequest           request;
        std::deque<std::string>  files;             // still to read
        std::vector<std::string> other_columns{};   // read, and not like the first
        std::string              problems{};
        size_t                   with_problems = 0;
        bool                     large         = false;
    };
    std::optional<CsvRunsPlot> csv_runs_plot_;
    // Large files are parsed on a worker thread; the UI shows "Loading... N%".
    struct CsvLoadJob;
    std::unique_ptr<CsvLoadJob> csv_load_;
    std::string                 csv_error_;
    bool                        csv_import_options_ = false;   // their row is shown
    size_t                      csv_reload_count_   = 0;       // see csv_reload_count()
    uint64_t                    csv_listed_         = 0;       // in the Data panel, by this picker
    bool                        csv_focus_filter_   = false;   // on the next frame
    // The user chose other ones: the file is read again after the frame.
    std::optional<CsvOptions> csv_read_again_;

    // Menubar hover-switch state: tracks which menu popup is currently open
    // so hovering another menu button auto-opens it
    std::string open_menu_label_;   // label of currently open menu ("" = none)
    // Command-bar menu button rects drawn last frame (label -> screen rect).
    std::vector<std::pair<std::string, Rect>> menu_button_rects_;
    int                                       menu_button_rects_frame_ = -1;
    // What a key asked of the menu bar, done when its first button is drawn: by then the
    // buttons of the last frame are all known.
    enum class MenuMove : uint8_t
    {
        None,
        First,
        Previous,
        Next,
        Close,
    };
    void        resolve_menu_move();
    MenuMove    menu_move_ = MenuMove::None;
    std::string menu_to_open_;              // the menu a key opens this frame
    bool        menu_arrow_used_ = false;   // Left or Right acted on a submenu

    void         update_panel_keys();
    unsigned int panel_keys_ = 0;   // ImGuiID of the panel that got the keyboard with F6
    int          panel_step_ = 0;   // see focus_panel()

    // Deferred tooltip rendering to ensure tooltips appear above all UI elements
    const char* deferred_tooltip_ = nullptr;

    // Ellipsized plot labels (screen rects + full text), see set_truncated_text_regions().
    std::vector<TruncatedTextRegion> truncated_text_regions_;
    std::vector<PlotLabelRegion>     plot_label_regions_;
    struct PlotLabelEdit
    {
        LivePtr<Axes> axes = nullptr;
        PlotLabelKind kind = PlotLabelKind::Title;
        Rect          rect;
        std::string   text;
        bool          focus = false;
    };
    PlotLabelEdit plot_label_edit_;
    void          draw_plot_label_edit(Figure& figure);

    // Knobs panel screen rect (updated each frame) — used to suppress tab bar
    // foreground rendering when the mouse is over the knobs panel.
    struct
    {
        float x = 0, y = 0, w = 0, h = 0;
    } knobs_panel_rect_;
    bool knobs_panel_placed_ = false;   // it opened at the corner that hides the least

    // Branded textures used by the empty-state welcome screen and top-left app mark
    VulkanBackend* backend_ = nullptr;

    uint64_t welcome_logo_texture_id_ = 0;   // ImTextureID / VkDescriptorSet bits
    uint64_t corner_logo_texture_id_  = 0;   // ImTextureID / VkDescriptorSet bits
    int      welcome_logo_width_      = 0;
    int      welcome_logo_height_     = 0;
    int      corner_logo_width_       = 0;
    int      corner_logo_height_      = 0;
    bool     logo_loaded_             = false;

    TextureHandle welcome_logo_texture_{};
    TextureHandle corner_logo_texture_{};

    void load_logo_textures(VulkanBackend& backend);
    void destroy_logo_textures();
    // Over the width @p display_w from @p left: the part of the window that no
    // docked panel covers.
    // In the part of the window that no panel takes.
    void draw_welcome_screen(const spectra::Rect& area);
    // Runs a welcome-screen action (registry command or WELCOME_*_ID pseudo id).
    void run_welcome_action(const std::string& id);
    // Shows the Topics panel (start page "Topics / connect...").
    void show_topics_panel();
    // In-canvas "drop a file" hint over each empty axes of @p figure.
    void draw_empty_axes_hints(Figure& figure);
    void draw_page_scrollbar(Figure& figure);
    // Opens the deferred CSV dialog request and queued CSV files (drops,
    // command line).  Called from build_ui() and build_empty_ui().
    void process_pending_opens();

    // Native "Open Table" dialog; on success parses the file and opens the column picker.
    // Shared by the canvas welcome button and the empty-app welcome.
    void open_csv_with_dialog();
    // Parses `path` and opens the column picker.  Files above a few MB are
    // parsed on a worker thread (see csv_load_); a parse error is reported as
    // a toast.
    void load_csv_into_dialog(const std::string& file);
    void start_csv_load(const std::string& path,
                        const CsvOptions&  options,
                        const std::string& replaces  = {},
                        bool               on_worker = false);
    // Hands a read file to the picker, to the replacement or to the runs it is for.
    void csv_loaded(const std::string&             path,
                    const std::string&             replaces,
                    std::shared_ptr<const CsvData> data);
    // Adds those of `files` with the columns of the file in the picker to csv_runs_.
    void find_csv_runs(const std::deque<std::string>& files);
    void read_csv_runs();
    void add_csv_run(const std::string& path, std::shared_ptr<const CsvData> data);
    void plot_csv_request(const CsvPlotRequest& request);
    void leave_csv_picker();   // Cancel
    void finish_csv_replacement(std::shared_ptr<const CsvData> data);
    // The curves of the file at `path` were given what is in it now.
    void csv_reloaded(const std::string& path, const CsvReload& done);
    void draw_csv_import_options(const CsvData& data);
    void draw_csv_tables(const CsvData& data);
    // The rows below "X axis" when x is made from several columns.  True while
    // the formula has the keys.
    bool        draw_csv_computed_x(const CsvData& data);
    std::string csv_computed_x_text(size_t row);
    void        finish_csv_load(const std::string& path, std::shared_ptr<const CsvData> data);
    void        draw_csv_loading();
    void        finish_log_open(const std::string& path, bool in_sidebar);
    void        draw_log_loading();
    bool        csv_target_has_other_data() const;
};

// Helper factory to construct an ImGuiIntegration instance from translation units
// that only have forward declarations for ImGui internals.
std::unique_ptr<ImGuiIntegration> make_imgui_integration();

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
