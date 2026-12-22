#pragma once

// launch_files.hpp — routing of files the user hands to Spectra: OS
// drag-and-drop, `spectra file.csv ...` on the command line, File > Open File...
// and the start page's recent list all go through classify_open_file().

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

struct NativePluginManifest;

// How a file is opened.
enum class OpenFileKind
{
    Csv,           // .csv / .tsv / .txt -> CSV column picker
    Log,           // .ulg / .mcap (whatever the log reader registry opens) -> log browser
    Layout,        // .spectra / .json -> File > Open Layout
    Unsupported,   // anything else
};

// Lower-case extension without the dot ("" when there is none).
std::string open_file_extension(std::string_view path);

// Classifies @p path by its extension.  @p is_log, when set, decides whether a
// file that is neither CSV nor a layout is a log the log browser can open (the
// log reader registry); without it, .ulg and .mcap count as logs.
OpenFileKind classify_open_file(std::string_view                               path,
                                const std::function<bool(const std::string&)>& is_log = {});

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

// True for a ROS 2 bag this window cannot open itself: a .db3 file, or a
// folder holding metadata.yaml or .db3 files (rosbag2's SQLite storage).
bool is_ros2_sqlite_bag(const std::string& path);
// What to do with such a bag, for toasts and warnings.
inline constexpr const char* ROS2_BAG_HINT =
    "Open ROS 2 .db3 bags with spectra-ros, or convert the bag to MCAP "
    "(ros2 bag convert) to open it here";

// What the add-on for files of @p path's type adds ("" for other types): said
// when such a file opens without it (not installed, or switched off).
std::string_view addon_hint(std::string_view path);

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
// "Layout"); the upper-case extension otherwise.
std::string open_file_kind_label(std::string_view path);

// ─── Command line ────────────────────────────────────────────────────────────

struct LaunchArgs
{
    std::string              layout;     // --layout FILE
    std::vector<std::string> files;      // positional paths, in order
    std::vector<std::string> warnings;   // unknown options, one line each
    std::string              error;      // non-empty: print it and exit with code 2
    bool                     show_help    = false;
    bool                     show_version = false;
};

// Parses `spectra [OPTIONS] [FILE...]`.  Recognized options: --layout FILE
// (also --layout=FILE), --version/-v, --help/-h and --no-native-dialogs (read
// by init_native_dialog_policy(), accepted here).  Everything after "--" is a
// file.  Unknown options produce a warning and are otherwise ignored.
// Positional paths are kept as given; the caller checks they exist and routes
// them with classify_open_file().
LaunchArgs parse_launch_args(int argc, const char* const* argv);

// Usage text printed by --help.
std::string launch_usage();

}   // namespace spectra
