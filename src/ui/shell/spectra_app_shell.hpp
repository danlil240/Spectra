#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <functional>
    #include <array>
    #include <map>
    #include <memory>
    #include <optional>
    #include <string>
    #include <unordered_set>
    #include <string_view>
    #include <vector>

    #include "ui/shell/app_shell.hpp"
    #include "ui/shell/dock_slot.hpp"
    #include "ui/shell/panel_docking.hpp"
    #include "ui/theme/icons.hpp"

namespace spectra
{
class CommandRegistry;
class Figure;
class ImGuiIntegration;
}   // namespace spectra

namespace spectra::ui::shell
{
class SpectraNavRail;
class SpectraCanvasHost;

/// Core Spectra app shell — routes ImGuiIntegration chrome through shared shell components.
class SpectraAppShell : public AppShell
{
   public:
    explicit SpectraAppShell(spectra::ImGuiIntegration* imgui = nullptr);

    void set_layout_manager(spectra::LayoutManager* lm);
    void set_current_figure(spectra::Figure* figure);

    void ensure_initialized();
    void sync_before_frame();

    spectra::Figure* current_figure() const { return current_figure_; }

    void draw_nav_rail();
    void draw_status_bar();
    void draw_menus_inline();
    void draw_registered_panels();
    // The panels that may_dock(), for the start page: the others belong to a figure.
    void        draw_movable_panels();
    static bool is_core_panel_id(std::string_view id);
    static bool may_dock(const Panel& panel);
    bool        panels_settling() const { return docking_.settling(); }
    // Once a frame, before the dock space.
    void follow_shown_panels();

    // ── Dock space for panels ──────────────────────────────────────────
    // True while a panel that may_dock() is visible, docked or not: one that
    // floats needs a place to return to.  Only then does the window get a dock
    // space; otherwise its layout is exactly the classic one.
    bool wants_dock_space() const;
    // Turns docking on and submits the dock space over @p workspace.  The
    // canvas keeps the central node; returns its rect (nullopt without
    // docking support).  Call before any panel is drawn in the frame.
    std::optional<spectra::Rect> submit_dock_space(const spectra::Rect& workspace);

    SpectraNavRail&       spectra_nav_rail();
    const SpectraNavRail& spectra_nav_rail() const;
    SpectraCanvasHost&    spectra_canvas_host();

    bool panel_visible(std::string_view id) const;
    bool set_panel_visible(std::string_view id, bool visible);
    bool toggle_panel(std::string_view id);

    std::map<std::string, bool> capture_panel_visibility() const;

    // ── Panels as they were left ───────────────────────────────────────
    // The open panels, the ones beside the canvas oldest first.
    std::vector<std::string> open_panels() const;
    // Where the panels are that can be moved (docking_text()).
    std::string docking() const;
    // Opens @p open and puts the panels where @p docking has them.  Of Spectra's
    // own panels only these stay open.  Before the first frame, in the ImGui
    // context of the window.
    void restore_panels(const std::vector<std::string>& open, const std::string& docking);
    // Opens @p open only; every panel goes to its usual side, as large as at first.
    void reset_panels(const std::vector<std::string>& open);

    // Command that toggles a core panel ("core.timeline" -> "panel.toggle_timeline").
    static std::string panel_command_id(const std::string& panel_id);

    // ── Core menu model ────────────────────────────────────────────────
    // One menu definition shared by the app shell and ImGuiIntegration's
    // fallback path (no shell bound), so both show the same items.
    struct CoreMenuHooks
    {
        std::function<bool(std::string_view panel_id)>               panel_visible{};
        std::function<void(std::string_view panel_id, bool visible)> set_panel_visible{};
    };
    struct CorePanelEntry
    {
        const char* id;
        const char* title;
        Icon        icon;
    };

    // File / Edit / View / Tools / Plot menus (without the "Panels" section).
    static void populate_core_menus(MenuBar&                   bar,
                                    spectra::ImGuiIntegration* imgui,
                                    const CoreMenuHooks&       hooks);
    // Plot > Line / Scatter / Bar / Histogram section.
    static void add_plot_as_section(Menu& plot, spectra::ImGuiIntegration* imgui);
    // The core panels in menu / nav-rail order.
    static const std::vector<CorePanelEntry>& core_panels();
    // View > Panels section for hosts without a PanelRegistry (fallback path).
    static void add_core_panel_menu(MenuBar&                   bar,
                                    spectra::ImGuiIntegration* imgui,
                                    const PanelMenuHooks&      hooks);
    // Plugin export formats under File (rebuilt each frame; formats can change).
    static void sync_plugin_export_menu(MenuBar& bar, spectra::ImGuiIntegration* imgui);
    // File > Open Recent submenu, from ImGuiIntegration::recent(); rebuilt when
    // that changes.
    static constexpr const char* RECENT_LAYOUTS_MENU = "Open Recent";
    // File > Export submenu (PNG, SVG, PDF, CSV, layout, plugin formats).
    static constexpr const char* EXPORT_MENU = "Export";
    static void sync_recent_layouts_menu(MenuBar& bar, spectra::ImGuiIntegration* imgui);
    // The same recent files as commands for the command palette (QA S1-32):
    // "file.recent.0".. labelled "Open Recent: <name>", replacing the ones
    // registered before.
    static constexpr const char* RECENT_FILE_COMMAND_PREFIX = "file.recent.";
    static void                  sync_recent_file_commands(spectra::CommandRegistry&  registry,
                                                           spectra::ImGuiIntegration* imgui);

   protected:
    void                        on_register_panels() override;
    void                        on_populate_menus(MenuBar& bar) override;
    PanelMenuHooks              panel_menu_hooks() override;
    void                        on_populate_nav_rail(NavRail& rail) override;
    void                        on_build_status_bar(StatusBar& bar) override;
    std::unique_ptr<CanvasHost> create_canvas_host() override;

   private:
    void sync_panel_state_from_imgui();
    void sync_panel_state_to_imgui();
    void sync_status_bar_segments();
    void sync_file_menu();
    // Gives a panel that ImGui does not know yet its place at the side of its slot.
    // False while it has none: draw it from the next frame on.
    bool prepare_dock(const Panel& panel);
    void open_only(const std::vector<std::string>& open, bool addons_too);
    // Closes the side panels that were opened first when a new one leaves the
    // canvas no room.
    void make_room_for_new_panels();
    int  columns_beside_canvas() const;
    void draw_panel(Panel& panel);

    spectra::ImGuiIntegration*      imgui_          = nullptr;
    spectra::Figure*                current_figure_ = nullptr;
    std::unique_ptr<SpectraNavRail> spectra_nav_;
    SpectraCanvasHost*              spectra_canvas_  = nullptr;
    bool                            menus_populated_ = false;
    // PanelRegistry::revision() the View > Panels menu was last built from.
    uint64_t     bound_panels_revision_ = 0;
    uint64_t     recent_menu_revision_  = 0;
    unsigned int main_dockspace_id_     = 0;
    Rect         dock_workspace_{};
    PanelDocking docking_;
    CanvasRoom   canvas_room_;
    // Panels with a dock_share() that were put in their place.
    std::unordered_set<std::string> placed_panels_;
    // Panels that go to their usual side when they are drawn next.
    std::unordered_set<std::string> reset_panels_;
    std::vector<std::string>        side_panels_;   // ids of the open ones, oldest first
};

/// Nav rail with core tool-mode buttons + registry panel toggles (Vision icon+label style).
class SpectraNavRail : public NavRail
{
   public:
    SpectraNavRail(spectra::ImGuiIntegration* imgui, PanelRegistry* registry);

    void build_items(std::vector<NavItem>& out) const override;
    void draw() override;

    bool markers_popover_open() const { return markers_popover_open_; }

   private:
    // "Markers" popover: lists the current figure's data tips (go to / remove)
    // with "Clear all"; removals are undoable.
    void draw_markers_popover();
    // Arrow in a row of its own at the top (step < 0) or bottom of the scrolled part of the
    // rail, while items are out of view there.  A click scrolls by `step`.
    void scroll_arrow(const char* id, const spectra::Rect& row, float step);

    spectra::ImGuiIntegration* imgui_ = nullptr;
    // Toggled by the rail button (build_items() callbacks are const).
    mutable bool markers_popover_open_  = false;
    bool         markers_popover_fresh_ = false;   // opened this frame
    float        markers_btn_x_ = 0.0f, markers_btn_y_ = 0.0f;
    float        markers_btn_x1_ = 0.0f, markers_btn_y1_ = 0.0f;
    float        markers_popover_y_ = 0.0f;
};

/// Canvas host wrapping core draw_canvas (glass frame, welcome screen, scrollbar).
class SpectraCanvasHost : public CanvasHost
{
   public:
    SpectraCanvasHost(spectra::ImGuiIntegration* imgui, spectra::LayoutManager* lm);

    void draw() override;

   private:
    spectra::ImGuiIntegration* imgui_ = nullptr;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
