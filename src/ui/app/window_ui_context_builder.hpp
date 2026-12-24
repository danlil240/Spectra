#pragma once

#include <functional>
#include <memory>
#include <spectra/fwd.hpp>

namespace spectra
{

class FigureRegistry;
class SessionRuntime;
class ExportFormatRegistry;
namespace logs
{
class LogReaderRegistry;
}
class OverlayRegistry;
class PluginManager;
class SeriesClipboard;
class VulkanBackend;
enum class ToolMode;

struct WindowContext;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
class WindowManager;
#endif

#ifdef SPECTRA_USE_IMGUI
class ImGuiIntegration;
#endif

namespace ui::settings
{
class SettingsStore;
}

enum class WindowUIContextBuildMode
{
    Full,        // FigureManager, commands, shortcuts, optional ImGuiIntegration object
    Headless,    // FigureManager + ThemeManager only (golden tests, rapid teardown)
    ImGuiOnly,   // ThemeManager + ImGuiIntegration object only (panel/preview windows)
};

struct WindowUIContextBuildOptions
{
    FigureRegistry*   registry          = nullptr;
    ui::ThemeManager* theme_mgr         = nullptr;
    VulkanBackend*    backend           = nullptr;   // exports draw on its device
    FigureId          initial_figure_id = INVALID_FIGURE_ID;

    Figure**  active_figure    = nullptr;
    FigureId* active_figure_id = nullptr;

    SessionRuntime* session = nullptr;

    PluginManager*        plugin_manager         = nullptr;
    ExportFormatRegistry* export_format_registry = nullptr;
    // Readers for the log browser (nullptr: the panel's built-in set).
    const logs::LogReaderRegistry* log_reader_registry = nullptr;
    OverlayRegistry*               overlay_registry    = nullptr;
    SeriesClipboard*               series_clipboard    = nullptr;

    ui::settings::SettingsStore* settings_store = nullptr;

#if defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3)
    WindowManager* window_manager = nullptr;
    uint32_t       window_id      = 0;
#endif

    std::function<void()>                  on_window_close_request;
    std::function<void(FigureId, Figure*)> on_figure_closed;

    WindowUIContextBuildMode mode = WindowUIContextBuildMode::Full;

    bool create_imgui_integration = false;
    // Tool (Pan, Select, ...) shared by the windows of one app; null: the
    // window keeps its own.
    std::shared_ptr<ToolMode> shared_tool_mode;

    // Deprecated: prefer `mode = WindowUIContextBuildMode::Headless`.
    bool headless = false;
    // Write crash-recovery autosaves (DocumentSession) for this window and
    // offer to restore those of a crashed session.  Real app windows only.
    bool enable_autosave = false;
    // Property edits' undo steps as ops by node ID (ui/commands/ops_undo.hpp):
    // the in-process app's windows.  A window process sets its own edit and
    // push hooks (agent::WindowUndo) and leaves this off.
    bool ops_undo = false;
};

std::unique_ptr<WindowUIContext> build_window_ui_context(
    const WindowUIContextBuildOptions& options);

// Bind ImGuiIntegration to a native window, saving/restoring the backend's
// active window and the thread-local ImGui context.
bool init_window_imgui_integration(VulkanBackend&    backend,
                                   WindowContext&    wctx,
                                   ImGuiIntegration& imgui,
                                   bool              install_callbacks = false);

}   // namespace spectra
