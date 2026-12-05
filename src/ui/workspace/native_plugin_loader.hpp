#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ui/workspace/native_plugin.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"

namespace spectra
{

struct NativePluginStatus
{
    std::string name;
    std::string path;     // the manifest
    std::string reason;   // why it is not loaded ("" when loaded)
    bool        loaded = false;
};

// One line per plugin for the Plugins panel: "<name> — loaded" or
// "<name> — <reason>".
std::vector<std::string> plugins_panel_native_rows(const std::vector<NativePluginStatus>& status);

// Loads native plugins and attaches them to windows.  A loaded library is
// never closed (RTLD_NODELETE, no dlclose): some (rclcpp) cannot be unloaded
// and initialised again.  A plugin that throws is dropped (detached from every
// window and shut down, further throws ignored) and its status says why, where
// the C++ runtime is shared (see NativePlugin).  Main thread only.
class NativePluginLoader
{
   public:
    explicit NativePluginLoader(NativePluginHost& host);
    ~NativePluginLoader();   // shutdown()
    NativePluginLoader(const NativePluginLoader&)            = delete;
    NativePluginLoader& operator=(const NativePluginLoader&) = delete;

    // Discovers manifests in @p dirs and loads those native_plugin_rejection()
    // accepts; the others get their reason in status().
    void load_all(const std::vector<std::string>& dirs, const EnvLookup& env);
    void load(const std::vector<NativePluginManifest>& manifests, const EnvLookup& env);

    void attach_window(WindowHost& window);
    void detach_window(WindowHost& window);
    // Detaches every attached window, then calls each plugin's shutdown().
    // Idempotent.
    void shutdown();

    std::vector<NativePluginStatus> status() const { return status_; }
    size_t                          loaded_count() const { return plugins_.size(); }

   private:
    struct Loaded
    {
        std::string                   name;
        void*                         handle = nullptr;
        std::unique_ptr<NativePlugin> plugin;
        size_t                        status_index = 0;
    };

    // Calls @p fn on plugins_[index]; on a throw drops that plugin and
    // returns false.
    template <typename Fn>
    bool call_or_drop(size_t index, Fn&& fn);
    void drop(size_t index, const std::string& what);

    NativePluginHost&               host_;
    std::vector<Loaded>             plugins_;
    std::vector<WindowHost*>        attached_;
    std::vector<NativePluginStatus> status_;
    bool                            shut_down_ = false;
};

}   // namespace spectra
