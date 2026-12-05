#pragma once

// Native plugins: shared libraries built in the same tree as the spectra
// executable, which use Spectra's C++ code directly (the executable exports
// it, see cmake/spectra_app_exports.map).  They load only into the build they
// were compiled with (SPECTRA_BUILD_ID), stay loaded until the process exits,
// and are attached to every window.  The interfaces below are not a stable
// ABI: they change with Spectra, and so does every native plugin.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "ui/workspace/plugin_api.hpp"   // SPECTRA_PLUGIN_API

namespace spectra
{
class Backend;
class CommandRegistry;
class DataSourceRegistry;
class FigureManager;
class FileOpenHandlers;
class Renderer;
class ShortcutManager;
namespace logs
{
class LogReaderRegistry;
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

// One window, valid between NativePlugin::attach_window and detach_window.
// Everything a plugin adds through it, it removes again in detach_window.
class WindowHost
{
   public:
    using SceneRenderFn    = std::function<void(Renderer&)>;
    using BackgroundTickFn = std::function<bool()>;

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
};

// The process: lives as long as the plugin loader.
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
