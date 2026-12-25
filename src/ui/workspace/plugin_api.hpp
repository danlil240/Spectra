#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// By its path: a plugin that includes this file may have only src/ on its
// include path.
#include "../../../include/spectra/plugin_api.hpp"

#include "core/plugin_guard.hpp"
#include "plugin_manifest.hpp"

namespace spectra
{

class CommandRegistry;
class ShortcutManager;
class UndoManager;
class OverlayRegistry;
class ExportFormatRegistry;
class DataSourceRegistry;
class PluginUiRegistry;
class SeriesTypeRegistry;
struct SeriesTypeEntry;
class Backend;

// ─── C++ Plugin Manager ──────────────────────────────────────────────────────

// Represents a loaded plugin.
struct PluginEntry
{
    std::string       name;
    std::string       version;
    std::string       author;
    std::string       description;
    std::string       path;   // Path to the shared library
    bool              loaded  = false;
    bool              enabled = true;
    PluginDiagnostics diagnostics;             ///< Lifecycle diagnostics.
    uint32_t          api_version_minor = 0;   // API minor version the plugin was built against
    void*             handle            = nullptr;   // dlopen/LoadLibrary handle
    // Ownership token of the plugin's module.  Every registration made through
    // the C ABI records the module holding its callback; the manager uses this
    // token to remove (unload) or gate (enable/disable) all of them.
    const void*              owner       = nullptr;
    SpectraPluginShutdownFn  shutdown_fn = nullptr;
    std::vector<std::string> registered_series_types;   // Custom series types from init
    // The exact registry entries behind registered_series_types: unloading only
    // removes these, never a same-named type registered later by another plugin.
    std::vector<std::weak_ptr<SeriesTypeEntry>> registered_series_type_entries;
    PluginManifest manifest;   // Parsed plugin.json manifest (may be empty if no manifest)
};

// Manages plugin lifecycle: discovery, loading, unloading.
// Thread-safe.
class PluginManager
{
   public:
    PluginManager();
    ~PluginManager();

    PluginManager(const PluginManager&)            = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    // Set the host services that plugins can access.
    void set_command_registry(CommandRegistry* reg);
    void set_shortcut_manager(ShortcutManager* mgr);
    void set_undo_manager(UndoManager* undo);
    void set_transform_registry(class TransformRegistry* reg) { transform_reg_ = reg; }
    void set_overlay_registry(OverlayRegistry* reg) { overlay_reg_ = reg; }
    void set_export_format_registry(ExportFormatRegistry* reg) { export_format_reg_ = reg; }
    void set_data_source_registry(DataSourceRegistry* reg) { data_source_reg_ = reg; }
    // Panels and menu items of v2.3 plugins (the host window's).
    void set_plugin_ui_registry(PluginUiRegistry* reg) { ui_reg_ = reg; }
    void set_series_type_registry(SeriesTypeRegistry* reg) { series_type_reg_ = reg; }
    void set_backend(Backend* backend) { backend_ = backend; }

    // The window whose services plugins use is about to close: moves the plugins to another
    // one's.  They stay loaded and keep their state; their commands (enabled or not) and
    // shortcuts are registered there, and the handles they were given at init go there from
    // now on.  Their undo steps end with the old window.  Move their panels and menu items
    // afterwards, with PluginUiRegistry::set_host().  All three non-null, UI thread.
    void move_to_window(CommandRegistry* reg, ShortcutManager* shortcuts, UndoManager* undo);

    // Forget every host service set above.  Call after unload_all() when a
    // host registry, command registry, undo stack or backend is about to be
    // destroyed while the manager lives on: later unloads (including the one
    // in ~PluginManager) then skip the dead host objects instead of walking
    // freed memory.
    void detach_host();

    // Load a plugin from a shared library path.
    // Returns true on success; otherwise @p error says why not.
    bool load_plugin(const std::string& path, std::string* error = nullptr);

    // Unload a plugin by name.  Before shutdown and before the library is
    // closed, removes everything registered with the plugin's callbacks
    // (commands, custom series types, transforms, overlays, export formats,
    // data sources and undo/redo actions), whether registered during init or
    // later, so no registry keeps a callback into unmapped code.  Running data
    // sources are stopped.  Custom series of a removed type stay in their
    // figures with their plugin GPU state released, drawing nothing until a
    // type with that name is registered again (e.g. by reloading the plugin).
    bool unload_plugin(const std::string& name);

    // Unload all plugins.  Hosts must call this while every service set above
    // is still alive (the destructor calls it too, as a last resort).
    void unload_all();

    // Get list of loaded plugins.
    std::vector<PluginEntry> plugins() const;

    // Get a plugin by name.
    [[nodiscard]] const PluginEntry* find_plugin(const std::string& name) const;

    // Get diagnostics for a plugin by name. Returns nullptr if not found.
    [[nodiscard]] const PluginDiagnostics* diagnostics(const std::string& name) const;

    // Number of loaded plugins.
    size_t plugin_count() const;

    // Enable/disable a plugin.  A disabled plugin stays loaded but none of its
    // extensions is active: its commands are disabled, its overlays are not
    // drawn, its transforms and export formats are neither listed nor callable,
    // its data sources are stopped, hidden and not polled, and series of its
    // custom types are neither uploaded nor drawn (they stay in their figures).
    // Enabling restores all of them (data sources must be restarted).  Undo
    // actions the plugin pushed stay on the undo stack.
    void set_plugin_enabled(const std::string& name, bool enabled);

    // Discover plugins in a directory (scans for .so/.dll/.dylib files).
    std::vector<std::string> discover(const std::string& directory) const;

    // Loads the plugins in @p dirs by file name, except those that are loaded
    // already and the files in @p skip.
    struct ScanResult
    {
        size_t                   loaded = 0;
        std::vector<std::string> failures;   // "path: why", a line each
    };
    ScanResult load_from(const std::vector<std::string>& dirs,
                         const std::vector<std::string>& skip = {});

    // Default plugin directory (<config dir>/plugins/, see core/config_paths.hpp).
    static std::string default_plugin_dir();

    // What a loaded plugin added and where to find it, for the Plugins panel:
    // "Adds 1 transform (Transforms menu, Plugins), 2 commands (command
    // palette)".  "Adds nothing yet" when its registrations are none.
    std::string contributions(const PluginEntry& plugin) const;

    // What the user should know about a loaded plugin, a line each: it wants a
    // newer Spectra, or a shortcut it asks for belongs to something else.
    std::vector<std::string> notices(const PluginEntry& plugin) const;

    // Serialize plugin state (enabled/disabled) to JSON.
    std::string serialize_state() const;

    // Deserialize plugin state from JSON.
    bool deserialize_state(const std::string& json);

   private:
    CommandRegistry*      registry_          = nullptr;
    ShortcutManager*      shortcut_mgr_      = nullptr;
    UndoManager*          undo_mgr_          = nullptr;
    TransformRegistry*    transform_reg_     = nullptr;
    OverlayRegistry*      overlay_reg_       = nullptr;
    ExportFormatRegistry* export_format_reg_ = nullptr;
    DataSourceRegistry*   data_source_reg_   = nullptr;
    PluginUiRegistry*     ui_reg_            = nullptr;
    SeriesTypeRegistry*   series_type_reg_   = nullptr;
    Backend*              backend_           = nullptr;
    // What plugins hold: stand-ins that forward to the first three services above.
    struct HostHandles;
    std::unique_ptr<HostHandles> handles_;

    mutable std::mutex       mutex_;
    std::vector<PluginEntry> plugins_;

    // Remove every registration owned by `owner` from all registries.  Caller
    // holds mutex_.
    void release_registrations(const void* owner);

    // Remove the plugin's registrations, call its shutdown and close its
    // library.  Caller holds mutex_.
    void close_plugin(PluginEntry& p);

    // Build a plugin context gated to the given minor version.
    // Fields added after that version are set to nullptr.
    SpectraPluginContext make_context(uint32_t minor_version) const;
};

}   // namespace spectra
