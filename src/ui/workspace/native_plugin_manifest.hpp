#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

// Manifest of a native plugin: <name>.plugin.json next to its shared library.
// A native plugin is built in the same tree as the spectra executable and uses
// Spectra's C++ code directly, so it loads only into that exact build
// (build_id).  C ABI plugins keep plugin.json (PluginManifest).
//
// {
//   "name": "ROS 2", "kind": "native", "library": "libspectra_ros.so",
//   "version": "0.5.0", "build_id": "<SPECTRA_BUILD_ID>", "opt_in": true,
//   "requires_env": { "ROS_DISTRO": "jazzy" },
//   "env_libraries": { "RMW_IMPLEMENTATION": "lib*.so" },
//   "file_extensions": ["db3"], "opens_directories": true,
//   "description": "..."
// }
struct NativePluginManifest
{
    std::string                                      name;
    std::string                                      library;   // file name, next to the manifest
    std::string                                      version;
    std::string                                      build_id;
    std::string                                      description;
    std::string                                      manifest_path;
    std::vector<std::pair<std::string, std::string>> requires_env;
    std::string                                      requires_hint;   // how to set requires_env
    // Variables that name a library the plugin's own libraries load (* is the
    // value).  It must be on the library path (LD_LIBRARY_PATH on Linux) when the variable is set:
    // a missing one may end the process while the plugin is opened.
    std::vector<std::pair<std::string, std::string>> env_libraries;
    std::vector<std::string>                         file_extensions;   // lower case, no dot
    bool                                             opens_directories = false;
    // spectra-window (the windows of Python and Rust programs) loads it too;
    // others make spectra run in-process.
    bool window_agent = false;
    // NativePlugin::log_fields() has something to give: `spectra --export` loads it.
    bool log_fields = false;
    // For a few users only: installed, it stays off until it is switched on in the
    // Plugins panel, or Spectra is started for it (spectra --addon NAME).
    bool opt_in = false;

    // The library's full path (the manifest's directory + library).
    std::string library_path() const;
};

// nullopt when the file is missing or not JSON, "kind" is not "native", or
// name, library or build_id is missing.
std::optional<NativePluginManifest> load_native_plugin_manifest(const std::string& path);

// Where native plugins are looked for, in order: each entry of
// SPECTRA_PLUGIN_PATH (@p env_plugin_path, separated like PATH), then the
// install tree (<exe dir>/../lib/spectra/plugins), then the build tree
// (<exe dir>/plugins), then the user's own folder (@p config_dir/addons, for an
// AppImage or an unpacked archive).  The user's folder comes last: a copy left
// there from an older version must not hide the installed one.
std::vector<std::string> native_plugin_search_dirs(std::string_view exe_dir,
                                                   const char*      env_plugin_path,
                                                   std::string_view config_dir);

// The same for this process: its executable, environment and config directory.
// On Windows, before the user's folder, also the folders that the installers of
// add-ons wrote to the registry (Software\\spectra-plot\\Plugins).  Empty where
// native plugins do not load.
std::vector<std::string> native_plugin_search_dirs();

// Every *.plugin.json in @p dirs, in order; the first manifest of a name wins.
// Directories that do not exist are skipped silently.
std::vector<NativePluginManifest> discover_native_plugins(const std::vector<std::string>& dirs);

// Why the Plugins panel's switches keep the plugin @p name off, as a short
// user-facing text, or "" when it is on.  @p disabled and @p enabled are the
// names switched off and on; an opt-in plugin is on only when it is in the latter.
inline constexpr const char* kNativePluginDisabled = "disabled in the Plugins panel";
inline constexpr const char* kNativePluginNotAdded = "off: check to add it to Spectra";
std::string                  native_plugin_switched_off(const std::string&              name,
                                                        bool                            opt_in,
                                                        const std::vector<std::string>& disabled,
                                                        const std::vector<std::string>& enabled);

// Reads an environment variable (std::getenv in the app, a map in tests).
using EnvLookup = std::function<const char*(const char*)>;

// Why @p m cannot be loaded into the host with @p host_build_id, as a short
// user-facing text, or "" when it can.  Checked without loading anything.
std::string native_plugin_rejection(const NativePluginManifest& m,
                                    std::string_view            host_build_id,
                                    const EnvLookup&            env);

}   // namespace spectra
