#pragma once

#include <memory>
#include <spectra/fwd.hpp>
#include <string>

namespace spectra
{

class ExportFormatRegistry;
namespace logs
{
class LogReaderRegistry;
}
class FigureRegistry;
class PluginManager;
class Renderer;
class SessionRuntime;
class VulkanBackend;
class WindowManager;

namespace ui
{
class ThemeManager;
}

namespace ui::settings
{
class SettingsStore;
}

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)

struct WindowManagerBootstrapOptions
{
    VulkanBackend*                 backend                = nullptr;
    FigureRegistry*                registry               = nullptr;
    Renderer*                      renderer               = nullptr;
    ui::ThemeManager*              theme_mgr              = nullptr;
    SessionRuntime*                session                = nullptr;
    ui::settings::SettingsStore*   settings_store         = nullptr;
    PluginManager*                 plugin_manager         = nullptr;
    ExportFormatRegistry*          export_format_registry = nullptr;
    const logs::LogReaderRegistry* log_reader_registry    = nullptr;
    // Undo steps as ops by node ID (WindowManager::set_ops_undo): App sets
    // it; the window agent has its own (agent::WindowUndo).
    bool ops_undo = false;
    // The add-on the app was started for ("" for none), see this_desktop_app_id().
    std::string addon;
};

// Apply shared session/tab/settings wiring used by App and the window agent.
void configure_window_manager(WindowManager& wm, const WindowManagerBootstrapOptions& options);

std::unique_ptr<WindowManager> create_configured_window_manager(
    const WindowManagerBootstrapOptions& options);

#endif

}   // namespace spectra
