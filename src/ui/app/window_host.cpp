#include "ui/app/window_host.hpp"

#include "ui/app/window_ui_context.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/shell/spectra_app_shell.hpp"

namespace spectra
{

namespace
{
class WindowHostImpl final : public WindowHost
{
   public:
    WindowHostImpl(uint32_t id, WindowUIContext& ui, Backend& backend)
        : id_(id), ui_(ui), backend_(backend)
    {
    }

    uint32_t                            window_id() const override { return id_; }
    ui::shell::PanelRegistry&           panels() override { return ui_.app_shell->panels(); }
    ui::shell::MenuBar&                 menu_bar() override { return ui_.app_shell->menu_bar(); }
    ui::shell::NavRail&                 nav_rail() override { return ui_.app_shell->nav_rail(); }
    CommandRegistry&                    commands() override { return ui_.cmd_registry; }
    ShortcutManager&                    shortcuts() override { return ui_.shortcut_mgr; }
    ui::data_sidebar::DataSidebarModel& data_sidebar() override { return ui_.data_sidebar.model(); }
    FigureManager&                      figures() override { return *ui_.fig_mgr; }
    Backend&                            backend() override { return backend_; }

    uint64_t add_scene_render_callback(SceneRenderFn fn) override
    {
        return ui_.imgui_ui->add_scene_render_callback(std::move(fn));
    }
    void remove_scene_render_callback(uint64_t id) override
    {
        ui_.imgui_ui->remove_scene_render_callback(id);
    }
    uint64_t add_background_tick(BackgroundTickFn fn) override
    {
        return ui_.add_background_tick(std::move(fn));
    }
    void remove_background_tick(uint64_t id) override { ui_.remove_background_tick(id); }

   private:
    uint32_t         id_;
    WindowUIContext& ui_;
    Backend&         backend_;
};
}   // namespace

std::unique_ptr<WindowHost> make_window_host(uint32_t         window_id,
                                             WindowUIContext& ui,
                                             Backend&         backend)
{
    if (!ui.app_shell || !ui.imgui_ui || !ui.fig_mgr)
        return nullptr;
    // Core menus and panels first, so a plugin's menus come after them.
    ui.app_shell->ensure_initialized();
    return std::make_unique<WindowHostImpl>(window_id, ui, backend);
}

}   // namespace spectra
