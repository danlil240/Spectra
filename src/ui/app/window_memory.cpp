#include "ui/app/window_memory.hpp"

#include <filesystem>
#include <imgui.h>
#include <string>
#include <utility>
#include <vector>

#include "render/vulkan/window_context.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/command_registry.hpp"
#include "ui/imgui/imgui_integration.hpp"
#include "ui/layout/layout_manager.hpp"
#include "ui/settings/settings_store.hpp"
#include "ui/shell/docking_text.hpp"
#include "ui/shell/spectra_app_shell.hpp"
#include "ui/theme/theme.hpp"
#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    #include "ui/window/window_manager.hpp"
#endif

namespace spectra
{

namespace
{

// More programs than this open on top of each other.
constexpr int MAX_TURNS = 20;

// Makes the ImGui context of a window the current one for a while.
class ContextScope
{
   public:
    explicit ContextScope(void* context) : before_(ImGui::GetCurrentContext())
    {
        ImGui::SetCurrentContext(static_cast<ImGuiContext*>(context));
    }
    ~ContextScope() { ImGui::SetCurrentContext(before_); }
    ContextScope(const ContextScope&)            = delete;
    ContextScope& operator=(const ContextScope&) = delete;

   private:
    ImGuiContext* before_;
};

// The scale that the sizes of docked panels include, in the window's context.
float interface_scale(const WindowUIContext& ui)
{
    return ui.theme_mgr ? ui.theme_mgr->ui_scale() : 1.0f;
}

}   // namespace

WindowMemory::WindowMemory(ui::settings::SettingsStore& store, std::string addon)
    : store_(store), addon_(std::move(addon))
{
    const std::filesystem::path dir =
        std::filesystem::path(ui::settings::SettingsStore::default_path()).parent_path();
    for (int turn = 0; turn < MAX_TURNS && !turn_; ++turn)
    {
        turn_ = platform::FileLock::take(dir / ("window-" + std::to_string(turn) + ".lock"));
        if (turn_)
            others_ = turn;
    }
}

const WindowPlacement* WindowMemory::left_at() const
{
    const auto& window = ui::settings::remembered_window(store_.data(), addon_);
    return store_.data().remember_window && window ? &window.at : nullptr;
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
void WindowMemory::opened(WindowManager&         windows,
                          WindowContext&         first,
                          const WindowPlacement& placed)
{
    windows.placed_at(first, placed);
    opened_at_ = placed;
}
#endif

void WindowMemory::restore_panels(WindowContext& first) const
{
    WindowUIContext* ui = first.ui_ctx.get();
    if (!left_at() || !ui || !ui->imgui_ui || !ui->app_shell || !first.imgui_context)
        return;
    const auto&        was = ui::settings::remembered_window(store_.data(), addon_);
    const ContextScope scope(first.imgui_context);
    auto&              layout = ui->imgui_ui->get_layout_manager();
    ui->imgui_ui->set_nav_rail_visible(was.nav_rail);
    layout.set_nav_rail_expanded(was.nav_rail_expanded);
    if (was.data_width > 0.0f)
        layout.set_left_panel_width(was.data_width);
    if (was.inspector_width > 0.0f)
        layout.set_inspector_width(was.inspector_width);
    const float scale = interface_scale(*ui);
    ui->app_shell->restore_panels(
        was.panels,
        scale == was.docking_scale
            ? was.docking
            : ui::shell::scaled_docking_text(was.docking, scale / was.docking_scale));
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
void WindowMemory::remember(WindowManager& windows, WindowContext& closing)
{
    WindowUIContext* ui = closing.ui_ctx.get();
    if (!store_.data().remember_window || closing.is_preview || closing.is_panel || !ui
        || !ui->imgui_ui || !ui->app_shell || !closing.imgui_context)
        return;
    const auto at = windows.placement_of(closing);
    if (!at)
        return;   // hidden: its last figure went to another window

    // The fullscreen canvas hides the panels only for a while.
    const Command* fullscreen = ui->cmd_registry.find("view.fullscreen");
    if (fullscreen && fullscreen->checked && fullscreen->checked())
        ui->cmd_registry.execute("view.fullscreen");

    const auto&                    was = ui::settings::remembered_window(store_.data(), addon_);
    ui::settings::RememberedWindow now = was;
    // One that is still where it opened keeps the place it was given that for: on a
    // display that is not there now, or the place of the window before it.
    if (!now || !opened_at_ || at->rect != opened_at_->rect)
        now.at = *at;
    now.at.maximized = at->maximized;

    const auto& layout    = ui->imgui_ui->get_layout_manager();
    now.nav_rail          = ui->imgui_ui->is_nav_rail_visible();
    now.nav_rail_expanded = layout.is_nav_rail_expanded();
    now.data_width        = layout.left_panel_width();
    now.inspector_width   = layout.inspector_width();
    now.panels            = ui->app_shell->open_panels();
    {
        const ContextScope scope(closing.imgui_context);
        now.docking       = ui->app_shell->docking();
        now.docking_scale = interface_scale(*ui);
    }
    if (now == was)
        return;
    ui::settings::remembered_window(store_.data_mut(), addon_) = std::move(now);
    store_.notify_change();
}
#endif

void reset_window_layout(WindowUIContext& ui)
{
    if (!ui.imgui_ui || !ui.app_shell)
        return;
    const ui::settings::SettingsData defaults;
    const auto&                      d = ui.settings_store ? ui.settings_store->data() : defaults;
    std::vector<std::string>         open;
    if (d.inspector_visible)
        open.emplace_back("core.inspector");
    if (d.timeline_visible)
        open.emplace_back("core.timeline");
    auto& layout = ui.imgui_ui->get_layout_manager();
    ui.imgui_ui->set_nav_rail_visible(d.nav_rail_visible);
    layout.set_nav_rail_expanded(false);
    layout.set_left_panel_width(LayoutManager::LEFT_PANEL_DEFAULT_WIDTH);
    layout.reset_inspector_width();
    ui.app_shell->reset_panels(open);
}

}   // namespace spectra
