#pragma once

// Native plugins: shared libraries built in the same tree as the spectra
// executable, which use Spectra's C++ code directly (the executable exports
// it, see cmake/spectra_app_exports.map).  They load only into the build they
// were compiled with (SPECTRA_BUILD_ID), stay loaded until the process exits,
// and are attached to every window.  The interfaces below are not a stable
// ABI: they change with Spectra, and so does every native plugin.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/workspace/addon_settings.hpp"
#include "ui/workspace/binding_resolver.hpp"
#include "ui/workspace/plugin_api.hpp"   // SPECTRA_PLUGIN_API

namespace spectra
{
class Axes;
class AxisLinkManager;
class Backend;
class Figure;
class CommandRegistry;
class DataSourceRegistry;
class FigureManager;
class FileOpenHandlers;
class Renderer;
class ShortcutManager;
class TimelineEditor;
class UndoManager;
namespace logs
{
class LogReaderRegistry;
}
namespace ui
{
class ToastQueue;
}
namespace ui::shell
{
class MenuBar;
class NavRail;
class PanelRegistry;
}   // namespace ui::shell
namespace ui::data_sidebar
{
class DataSidebarModel;
}
namespace ui::logs
{
class LogBrowserPanel;
}

// One window, valid between NativePlugin::attach_window and detach_window.
// Everything a plugin adds through it, it removes again in detach_window.
class WindowHost
{
   public:
    using SceneRenderFn    = std::function<void(Renderer&)>;
    using BackgroundTickFn = std::function<bool()>;
    // An ImGui drag-drop payload released over a figure: its bytes and the
    // axes under the mouse (the figure's first axes when not over one).
    using CanvasDropFn = std::function<void(const void* data, size_t size, Axes* axes)>;
    // The same released over the empty window (no figure yet).
    using WelcomeDropFn = std::function<void(const void* data, size_t size)>;
    using FrameUpdateFn = std::function<void(Figure&)>;

    virtual ~WindowHost() = default;

    virtual uint32_t                            window_id() const = 0;
    virtual ui::shell::PanelRegistry&           panels()          = 0;
    virtual ui::shell::MenuBar&                 menu_bar()        = 0;
    virtual ui::shell::NavRail&                 nav_rail()        = 0;
    virtual CommandRegistry&                    commands()        = 0;
    virtual ShortcutManager&                    shortcuts()       = 0;
    virtual ui::data_sidebar::DataSidebarModel& data_sidebar()    = 0;
    virtual FigureManager&                      figures()         = 0;
    virtual Backend&                            backend()         = 0;

    // Drawn inside the window's render pass, after the figures.
    virtual uint64_t add_scene_render_callback(SceneRenderFn fn) = 0;
    virtual void     remove_scene_render_callback(uint64_t id)   = 0;
    // Run on every main-loop pass, idle or not; true asks for a redraw.
    virtual uint64_t add_background_tick(BackgroundTickFn fn) = 0;
    virtual void     remove_background_tick(uint64_t id)      = 0;
    // Drops of ImGui payloads of `payload_type` on the window's figures.
    virtual uint64_t add_canvas_drop_target(std::string payload_type, CanvasDropFn fn) = 0;
    virtual void     remove_canvas_drop_target(uint64_t id)                            = 0;
    // Drops of `payload_type` on the empty window, which has no figure yet.
    virtual uint64_t add_welcome_drop_target(std::string /*payload_type*/, WelcomeDropFn)
    {
        return 0;
    }
    virtual void remove_welcome_drop_target(uint64_t /*id*/) {}
    // Run once per drawn frame with the figure on screen, before it is drawn
    // (live series, overlays that follow the plot).
    virtual uint64_t add_frame_update(FrameUpdateFn) { return 0; }
    virtual void     remove_frame_update(uint64_t /*id*/) {}
    // The window's Log Browser (file views: LogBrowserPanel::add_file_view);
    // null when the window has none.
    virtual ui::logs::LogBrowserPanel* log_browser() { return nullptr; }

    // Stores text under the plugin's name in the window's file (File > Save,
    // layouts, autosave).  `save` returns it; `restore` gets it back when a
    // file is opened into the window, before its data bindings are resolved,
    // or at once when settings are waiting for this plugin.  Without the
    // plugin the file keeps them.  For what belongs to the file only: the
    // user's own settings go in NativePluginHost::config_dir().
    virtual void add_file_settings(const std::string& /*plugin_name*/,
                                   AddonSettings::SaveFn /*save*/,
                                   AddonSettings::RestoreFn /*restore*/)
    {
    }
    // The user changed something `save` returns: the file has unsaved changes.
    virtual void file_settings_changed() {}
    virtual void remove_file_settings(const std::string& /*plugin_name*/) {}

    // Draws a segment of the status bar, left of the frame rate, every frame.
    virtual uint64_t add_status_segment(std::function<void()> draw) = 0;
    virtual void     remove_status_segment(uint64_t id)             = 0;
    // The window's notifications, undo history and linked axes.
    virtual ui::ToastQueue&  toasts()     = 0;
    virtual UndoManager&     undo()       = 0;
    virtual AxisLinkManager& axis_links() = 0;
    // The window's Timeline (panel "core.timeline") and playback clock; null when it has none.
    virtual TimelineEditor* timeline() { return nullptr; }
    // Resolves the ulog:// bindings of layouts opened in this window; not
    // owned, null to take it back.
    virtual void set_ulog_provider(UlogBindingProvider* provider) = 0;
    // Names the window after the add-on it was started for: "flight.ulg —
    // Spectra PX4".  `document` says what is open ("" = nothing); a window
    // with a file of its own shows that file.  Closing it does not ask to save
    // a window that never had a file.  An empty name gives all of it back.
    virtual void set_app_identity(std::string name, std::function<std::string()> document) = 0;

    // Resolves the data bindings of series of layouts opened in this window
    // whose URI has the plugin's own scheme ("ros" for "ros://..."); the
    // series carries the URI in Series::data_binding().  Empty takes it back.
    virtual void set_binding_provider(const std::string& /*scheme*/, BindingFn /*fn*/) {}

    // Opens `path` as File > Open would (plugins' file handlers first, then
    // the built-in types).  False when nothing opened it.
    virtual bool open_path(const std::string& path) = 0;
    // The figures on screen: the active one, then the other split panes.
    virtual std::vector<Figure*> shown_figures() = 0;
};

// The process: lives as long as the plugin loader.  request_redraw() may be
// called from any thread; everything else on the main thread.
class NativePluginHost
{
   public:
    virtual ~NativePluginHost() = default;

    virtual logs::LogReaderRegistry& log_readers()                      = 0;
    virtual DataSourceRegistry&      data_sources()                     = 0;
    virtual FileOpenHandlers&        file_open_handlers()               = 0;
    virtual std::string              config_dir() const                 = 0;
    virtual std::string_view         build_id() const                   = 0;
    virtual void                     request_redraw(const char* reason) = 0;
    // The command line after `spectra --addon NAME`, when NAME is this plugin;
    // nullopt when the program was not started for it.
    virtual std::optional<std::vector<std::string>> launch_args(
        std::string_view /*plugin_name*/) const
    {
        return std::nullopt;
    }
};

// Implemented by the plugin.  All calls come on the main thread.
// A plugin must not let exceptions escape create() or these methods.  Where
// the C++ runtime is shared, the host catches one and drops the plugin; a
// release build that links libstdc++ statically cannot catch it (the plugin
// throws through its own runtime), and the app aborts.
class NativePlugin
{
   public:
    virtual ~NativePlugin() = default;

    virtual void attach_window(WindowHost& window) = 0;
    // Remove everything added through @p window.  The GPU is idle and the
    // window's figures still exist.
    virtual void detach_window(WindowHost& window) = 0;
    // After every window is detached; the library stays loaded afterwards.
    virtual void shutdown() = 0;
    // Reads the ulog:// curves of a layout from the open logs @p logs, which outlive it, with
    // the fields that the plugin computes; null when it has none.  For `--export`, where no
    // window is attached: the manifest says "log_fields", or the plugin is not loaded there.
    virtual std::unique_ptr<UlogBindingProvider> log_fields(
        const ui::logs::LogBrowserPanel& /*logs*/)
    {
        return nullptr;
    }
    // What went wrong while loaded (an error the plugin caught), shown in the
    // Plugins panel; "" when all is well.
    virtual std::string problem() const { return {}; }
};

struct NativePluginCreateResult
{
    std::unique_ptr<NativePlugin> plugin;
    std::string                   error;   // why it refused, when plugin is null
};

struct SpectraNativePluginEntry
{
    const char* build_id;   // SPECTRA_BUILD_ID the plugin was compiled with
    NativePluginCreateResult (*create)(NativePluginHost& host);
};

// The plugin defines:
//   extern "C" SPECTRA_PLUGIN_API const SpectraNativePluginEntry* spectra_native_plugin_entry();
using SpectraNativePluginEntryFn                      = const SpectraNativePluginEntry* (*)();
inline constexpr const char* kNativePluginEntrySymbol = "spectra_native_plugin_entry";

}   // namespace spectra
