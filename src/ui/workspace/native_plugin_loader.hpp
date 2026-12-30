#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ui/workspace/builtin_native_plugins.hpp"
#include "ui/workspace/native_plugin.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"

namespace spectra
{

struct NativePluginStatus
{
    std::string name;
    std::string path;      // the manifest ("" when built in)
    std::string reason;    // why it is not loaded or not attached ("" when it runs)
    std::string problem;   // NativePlugin::problem() while loaded
    bool        loaded  = false;
    bool        enabled = true;   // the Plugins panel switch
};

// One line per plugin for the Plugins panel: "<name> — loaded",
// "<name> — loaded, but: <problem>" or "<name> — <reason>".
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
    // accepts; the others get their reason in status().  One with the name of
    // a built-in plugin is skipped, unless that one could not start.
    void load_all(const std::vector<std::string>& dirs, const EnvLookup& env);
    void load(const std::vector<NativePluginManifest>& manifests, const EnvLookup& env);
    // Creates the plugins compiled into the program (see
    // builtin_native_plugins.hpp), on every platform.  They are attached like
    // loaded ones.  Only opt-in ones have a status() entry and a Plugins panel
    // switch; another one that refuses to start or throws is logged and left out.
    void load_builtin(const std::vector<BuiltinNativePlugin>& plugins);

    // Plugins switched off in the Plugins panel (by name), and those switched on,
    // which opt-in ones must be: the others are not started.  The plugin that
    // Spectra was started for (NativePluginHost::launch_args) is always on.
    // Call before load() and load_builtin().
    void set_disabled_names(std::vector<std::string> names);
    void set_enabled_names(std::vector<std::string> names);
    // Opt-in plugins are on, whatever their switch says: for a run without a window,
    // which they could add nothing to.  Call before load() and load_builtin().
    void use_all_opt_in() { all_opt_in_ = true; }
    // The Plugins panel switch.  Off: a loaded plugin is detached from every
    // window and not attached to new ones (it stays loaded until the process
    // ends).  On: attached to every window again; a plugin that was not
    // loaded at start loads on the next start.  False for an unknown name.
    bool set_enabled(const std::string& name, bool enabled);
    // The switch as the Plugins panel flips it, inside a frame: detaching
    // there would destroy panels the frame is still drawing, so it is queued
    // and apply_requested_switches() runs it between frames.  False for an
    // unknown name.
    bool request_enabled(const std::string& name, bool enabled);
    bool has_requested_switches() const { return !requested_.empty(); }
    // Runs the queued switches in order (set_enabled); returns those that ran.
    std::vector<std::pair<std::string, bool>> apply_requested_switches();

    void attach_window(WindowHost& window);
    void detach_window(WindowHost& window);
    // NativePlugin::log_fields() of the first plugin that has some, or null.
    std::unique_ptr<UlogBindingProvider> log_fields(const ui::logs::LogBrowserPanel& logs);
    // Detaches every attached window, then calls each plugin's shutdown().
    // Idempotent.
    void shutdown();

    // With each loaded plugin's current problem().
    std::vector<NativePluginStatus> status() const;
    size_t                          loaded_count() const { return plugins_.size(); }

   private:
    struct Loaded
    {
        std::string                   name;
        void*                         handle = nullptr;
        std::unique_ptr<NativePlugin> plugin;
        size_t                        status_index = 0;   // kNoStatus: not listed
        bool                          enabled      = true;
    };

    // Calls @p fn on plugins_[index]; on a throw drops that plugin and
    // returns false.
    static constexpr size_t kNoStatus = static_cast<size_t>(-1);

    // Why plugin @p name is switched off, or "" when it is on.
    std::string switched_off(const std::string& name, bool opt_in) const;
    // The status_ entry of @p name: that of a built-in plugin which could not start,
    // whose place a library takes, else a new one at the end.
    size_t status_slot(const std::string& name) const;
    void   add_status(NativePluginStatus status);

    // Keeps a created plugin and attaches it to the windows attached before
    // it loaded.  Empty, or why it failed (the plugin is dropped then).
    std::string adopt(std::string                   name,
                      void*                         handle,
                      std::unique_ptr<NativePlugin> plugin,
                      size_t                        status_index);
    template <typename Fn>
    bool call_or_drop(size_t index, Fn&& fn);
    void drop(size_t index, const std::string& what);

    NativePluginHost&                         host_;
    std::vector<Loaded>                       plugins_;
    std::vector<WindowHost*>                  attached_;
    std::vector<NativePluginStatus>           status_;
    std::vector<std::string>                  first_reason_;   // per status_ entry, as loaded
    std::vector<std::string>                  disabled_names_;
    std::vector<std::string>                  enabled_names_;
    std::vector<std::string>                  builtin_names_;   // running or switched off
    std::vector<std::pair<std::string, bool>> requested_;
    bool                                      all_opt_in_ = false;
    bool                                      shut_down_  = false;
};

}   // namespace spectra
