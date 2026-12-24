#include "ui/app/window_host.hpp"

#include "ui/app/window_runtime.hpp"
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

    uint64_t add_canvas_drop_target(std::string payload_type, CanvasDropFn fn) override
    {
        return ui_.imgui_ui->add_canvas_drop_target(std::move(payload_type), std::move(fn));
    }
    void remove_canvas_drop_target(uint64_t id) override
    {
        ui_.imgui_ui->remove_canvas_drop_target(id);
    }
    uint64_t add_welcome_drop_target(std::string payload_type, WelcomeDropFn fn) override
    {
        return ui_.imgui_ui->add_welcome_drop_target(std::move(payload_type), std::move(fn));
    }
    void remove_welcome_drop_target(uint64_t id) override
    {
        ui_.imgui_ui->remove_welcome_drop_target(id);
    }
    uint64_t add_frame_update(FrameUpdateFn fn) override
    {
        return ui_.imgui_ui->add_frame_update(std::move(fn));
    }
    void remove_frame_update(uint64_t id) override { ui_.imgui_ui->remove_frame_update(id); }
    void add_file_settings(const std::string&       plugin_name,
                           AddonSettings::SaveFn    save,
                           AddonSettings::RestoreFn restore) override
    {
        ui_.addon_settings.add(plugin_name, std::move(save), std::move(restore));
    }
    void file_settings_changed() override { ui_.document.mark_modified(); }
    void remove_file_settings(const std::string& plugin_name) override
    {
        ui_.addon_settings.remove(plugin_name);
    }
    ui::logs::LogBrowserPanel* log_browser() override { return &ui_.log_browser_panel; }
    bool                       open_path(const std::string& path) override
    {
        return ui_.open_file_fn ? ui_.open_file_fn(path) : false;
    }
    uint64_t add_status_segment(std::function<void()> draw) override
    {
        return ui_.app_shell->status_bar().add_plugin_segment(std::move(draw));
    }
    void remove_status_segment(uint64_t id) override
    {
        ui_.app_shell->status_bar().remove_plugin_segment(id);
    }
    ui::ToastQueue&  toasts() override { return ui_.toasts; }
    UndoManager&     undo() override { return ui_.undo_mgr; }
    AxisLinkManager& axis_links() override { return ui_.axis_link_mgr; }
    void             set_ulog_provider(UlogBindingProvider* provider) override
    {
        ui_.layout_session.set_ulog_provider(provider);
    }
    void set_binding_provider(const std::string& scheme, BindingFn fn) override
    {
        ui_.layout_session.set_binding_provider(scheme, std::move(fn));
    }
    void set_app_identity(std::string name, std::function<std::string()> document) override
    {
        ui_.document.set_ask_untitled(name.empty());
        ui_.title_document = name.empty() ? nullptr : std::move(document);
        ui_.title_app_name = name.empty() ? "Spectra" : std::move(name);
    }
    TimelineEditor*      timeline() override { return &ui_.timeline_editor; }
    std::vector<Figure*> shown_figures() override
    {
        return WindowRuntime::shown_figures(ui_, ui_.fig_mgr->active_figure());
    }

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
