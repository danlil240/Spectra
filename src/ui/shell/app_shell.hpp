#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <memory>

    #include "ui/shell/canvas_host.hpp"
    #include "ui/shell/menu_bar.hpp"
    #include "ui/shell/nav_rail.hpp"
    #include "ui/shell/panel_registry.hpp"
    #include "ui/shell/status_bar.hpp"

namespace spectra
{
class LayoutManager;
}   // namespace spectra

namespace spectra::ui::shell
{
class AppShell
{
   public:
    AppShell();
    virtual ~AppShell();

    AppShell(const AppShell&)            = delete;
    AppShell& operator=(const AppShell&) = delete;
    AppShell(AppShell&&)                 = delete;
    AppShell& operator=(AppShell&&)      = delete;

    void                    set_layout_manager(spectra::LayoutManager* lm);
    spectra::LayoutManager* layout_manager() const;

    void initialize();

    bool is_initialized() const { return initialized_; }

    PanelRegistry&       panels();
    const PanelRegistry& panels() const;
    NavRail&             nav_rail();
    const NavRail&       nav_rail() const;
    MenuBar&             menu_bar();
    StatusBar&           status_bar();
    CanvasHost&          canvas_host();

   protected:
    virtual void on_register_panels() {}
    virtual void on_populate_menus(MenuBar&) {}
    virtual void on_populate_nav_rail(NavRail&) {}
    virtual void on_build_status_bar(StatusBar&) {}
    // Hooks for the View > Panels items; the default drives the PanelRegistry directly.
    virtual PanelMenuHooks              panel_menu_hooks() { return {}; }
    virtual std::unique_ptr<CanvasHost> create_canvas_host();

    PanelRegistry               panels_;
    NavRail                     nav_rail_;
    MenuBar                     menu_bar_;
    StatusBar                   status_bar_;
    std::unique_ptr<CanvasHost> canvas_host_;
    spectra::LayoutManager*     layout_manager_ = nullptr;
    bool                        initialized_    = false;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
