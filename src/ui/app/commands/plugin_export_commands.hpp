// plugin_export_commands.hpp — Mirrors plugin export formats as File commands.
//
// Every format in an ExportFormatRegistry gets a "file.export_plugin.<name>"
// command (the id both File menus execute).  The command serializes the active
// figure to the JSON documented on ExportContext::figure_json, asks for an
// output path and calls ExportFormatRegistry::export_figure().  Commands follow
// the registry: they appear when a format is registered and disappear when it
// is unregistered (for example when its plugin unloads).

#pragma once

#include <spectra/fwd.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "io/export_registry.hpp"

namespace spectra
{

class CommandRegistry;

namespace ui
{
class ToastQueue;
}

// Command id for the plugin export format called format_name.
std::string plugin_export_command_id(std::string_view format_name);

// Figure data handed to plugin exporters:
//   {"axes":[{"index":0,"title":"...","xlabel":"...","ylabel":"...",
//             "series":[{"label":"...","type":"line","x":[...],"y":[...]}]}]}
// Covers 2D line and scatter series; x/y include the series' x/y offsets and
// non-finite values are written as null.  A right y axis follows as another
// entry with the index of its subplot and "right_axis":true.  The names of the
// series without x/y data (bars, 3D, ...) go into @p left_out.
std::string figure_to_export_json(const Figure&             figure,
                                  std::vector<std::string>* left_out = nullptr);

// Returns the destination path for an export, or nullopt to cancel.
using PluginExportPathProvider =
    std::function<std::optional<std::string>(const ExportFormatInfo& format)>;

class PluginExportCommands
{
   public:
    struct Options
    {
        ExportFormatRegistry* formats       = nullptr;
        CommandRegistry*      commands      = nullptr;
        Figure**              active_figure = nullptr;   // read when a command runs
        // Says whether the file was written (may be null).
        ui::ToastQueue* toasts = nullptr;
        // The save dialog's folder and file name (no extension); may be unset.
        std::function<std::string()> start_dir;
        std::function<std::string()> default_stem;
        // Called with the written path (remember the folder).
        std::function<void(const std::string&)> on_exported;
        // True for a CSV file that is plotted: it is not written over.
        std::function<bool(const std::string&)> is_plotted_file;
        // Overrides the native save dialog (tests, automation).  When empty the
        // native dialog is used; it returns nothing when dialogs are disabled,
        // in which case the export is skipped.
        PluginExportPathProvider ask_path;
    };

    PluginExportCommands() = default;
    ~PluginExportCommands();

    PluginExportCommands(const PluginExportCommands&)            = delete;
    PluginExportCommands& operator=(const PluginExportCommands&) = delete;

    // Registers a command for every current format and follows later changes.
    // Re-attaching first detaches from the previous registries.
    void attach(Options options);

    // Stops following the registry and removes the commands this object added.
    void detach();

    bool attached() const { return options_.formats != nullptr; }

   private:
    void add_command(const ExportFormatInfo& format);
    void remove_command(const std::string& format_name);

    Options                          options_;
    ExportFormatRegistry::ListenerId listener_id_ = 0;
    std::vector<std::string>         registered_ids_;
};

}   // namespace spectra
