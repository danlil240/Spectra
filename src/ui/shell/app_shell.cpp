#ifdef SPECTRA_USE_IMGUI
    #include "ui/shell/app_shell.hpp"

namespace spectra::ui::shell
{
AppShell::AppShell() = default;

AppShell::~AppShell() = default;

void AppShell::set_layout_manager(spectra::LayoutManager* lm)
{
    layout_manager_ = lm;
    status_bar_.set_layout_manager(lm);
    nav_rail_.set_layout_manager(lm);
    if (canvas_host_)
        canvas_host_->set_layout_manager(lm);
}

spectra::LayoutManager* AppShell::layout_manager() const
{
    return layout_manager_;
}

void AppShell::initialize()
{
    if (initialized_)
        return;

    if (!canvas_host_)
        canvas_host_ = create_canvas_host();

    on_register_panels();
    nav_rail_.set_registry(&panels_);
    on_populate_nav_rail(nav_rail_);
    on_populate_menus(menu_bar_);
    menu_bar_.bind_panel_registry(panels_, "View", "Panels", panel_menu_hooks());
    on_build_status_bar(status_bar_);
    initialized_ = true;
}

PanelRegistry& AppShell::panels()
{
    return panels_;
}

const PanelRegistry& AppShell::panels() const
{
    return panels_;
}

NavRail& AppShell::nav_rail()
{
    return nav_rail_;
}

const NavRail& AppShell::nav_rail() const
{
    return nav_rail_;
}

MenuBar& AppShell::menu_bar()
{
    return menu_bar_;
}

StatusBar& AppShell::status_bar()
{
    return status_bar_;
}

CanvasHost& AppShell::canvas_host()
{
    if (!canvas_host_)
        canvas_host_ = create_canvas_host();
    return *canvas_host_;
}

std::unique_ptr<CanvasHost> AppShell::create_canvas_host()
{
    return std::make_unique<CanvasHost>(layout_manager_);
}

}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
