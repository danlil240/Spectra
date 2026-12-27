#pragma once

// launch_files.hpp — routing of files the user hands to Spectra: OS
// drag-and-drop, `spectra file.csv ...` on the command line, File > Open File...
// and the start page's recent list all go through classify_open_file().

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/settings/export_settings.hpp"

namespace spectra
{

struct NativePluginManifest;

// How a file is opened.
enum class OpenFileKind
{
    Csv,           // a table: .csv, .npz, .xlsx... or text with columns -> CSV column picker
    Log,           // .ulg / .mcap (whatever the log reader registry opens) -> log browser
    Layout,        // .spectra / .json -> File > Open Layout
    Unsupported,   // anything else
};

// Lower-case extension without the dot ("" when there is none).
std::string open_file_extension(std::string_view path);

// Classifies @p path by its first bytes, then by its extension, and a file with
// another name by whether there is a table in it.  @p is_log, when set, decides
// whether a file that is neither CSV nor a layout is a log the log browser can open
// (the log reader registry); without it, .ulg and .mcap count as logs.
OpenFileKind classify_open_file(std::string_view                               path,
                                const std::function<bool(const std::string&)>& is_log = {});

// Why a file is Unsupported, for the user: "It is a PNG image. Spectra opens ...".
std::string why_not_opened(const std::string& path);

// File types that loadable native plugins open (from their manifests; no
// library is opened to find out).
struct NativeFileTypes
{
    std::vector<std::string> extensions;             // lower case, without the dot
    bool                     directories  = false;   // some plugin opens folders
    bool                     any_loadable = false;   // at least one plugin will load
};

// Collects the file types of @p loadable, the manifests that passed
// native_plugin_rejection().
NativeFileTypes native_file_types(const std::vector<NativePluginManifest>& loadable);

// True when @p path can be opened from the command line: an existing regular
// file of a kind Spectra opens itself (classify_open_file()) or of an
// extension in @p types, or an existing directory when a plugin opens
// directories.
bool accept_launch_path(const std::string& path, const NativeFileTypes& types);

// What the add-on for @p path adds, for the file types that Spectra opens less
// of, or not at all, without it: ULog flight logs and ROS 2 .db3 bags (a file,
// or a folder holding metadata.yaml or .db3 files).  "" for everything else.
// Shown when such a file is opened and no add-on handles it (not installed, or
// switched off).
std::string_view addon_hint(const std::string& path);

// Paths from the command line: every one is opened (handed to the window,
// which opens the good ones and says in a toast why a missing or unsupported
// one cannot be), and each such bad path also gets a warning line for stderr
// ("file not found: P", "unsupported file type: P (...)").  One bad path never
// stops the others from opening.  A path named twice opens once.
struct LaunchFileRouting
{
    std::vector<std::string> open;       // all paths, in order
    std::vector<std::string> warnings;   // one line per missing / unsupported path
};
LaunchFileRouting route_launch_files(const std::vector<std::string>& files,
                                     const NativeFileTypes&          types);

// Short tag for the start page's recent list ("CSV", "TSV", "ULog", "MCAP",
// "Excel", "Layout"); the upper-case extension otherwise.
std::string open_file_kind_label(std::string_view path);

// The command line's name for standard input.
inline constexpr std::string_view STDIN_ARGUMENT = "-";

// ─── Command line ────────────────────────────────────────────────────────────

struct LaunchArgs
{
    std::string              layout;   // --layout FILE
    std::vector<std::string> files;    // positional paths, in order
    // --addon NAME ARGS...: the add-on to start for, and its own arguments.
    std::string              addon;
    std::vector<std::string> addon_args;
    // --export FILE (more than once), --size, --dpi and --theme: write the
    // figures of the layout to files and open no window (export_layout()).
    std::vector<std::string>           exports;
    ui::settings::ExportDialogSettings export_size;   // unit, size, dpi and scale
    std::string                        export_theme = "light";
    std::vector<std::string>           warnings;   // printed one line each
    std::string                        error;      // non-empty: print it and exit with code 2
    bool                               show_help    = false;
    bool                               show_version = false;
    bool                               no_plugins   = false;   // --no-plugins
};

// Parses `spectra [OPTIONS] [FILE...]`.  Recognized options: --layout FILE
// (also --layout=FILE), --export FILE, --size WxH, --dpi N, --theme NAME, --no-plugins,
// --version/-v, --help/-h and
// --no-native-dialogs (read by init_native_dialog_policy(), accepted here) and
// --addon NAME, which takes the rest of the line.  Everything after "--" is a
// file, and so is "-" (STDIN_ARGUMENT).  An unknown option is an error.
// Positional paths are kept as given; the caller checks they exist and routes
// them with classify_open_file().
LaunchArgs parse_launch_args(int argc, const char* const* argv);

// True when @p a and @p b name the same add-on (case does not matter: "px4").
bool same_addon_name(std::string_view a, std::string_view b);

// Why the add-on @p addon cannot start: the @p rejection of the one of that name in
// @p installed, or that there is none.
std::string addon_unavailable_text(
    std::string_view                                               addon,
    const std::vector<NativePluginManifest>&                       installed,
    const std::function<std::string(const NativePluginManifest&)>& rejection);

// Usage text printed by --help.
std::string launch_usage();

}   // namespace spectra
