// launch_files.cpp — classify files handed to Spectra and parse the command line.

#include "launch_files.hpp"

#include "io/file_type.hpp"
#include "ui/data/table_file.hpp"
#include "ui/workspace/native_plugin_manifest.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <locale>
#include <sstream>

namespace spectra
{

std::string open_file_extension(std::string_view path)
{
    std::string ext = std::filesystem::path(std::string(path)).extension().string();
    if (!ext.empty() && ext.front() == '.')
        ext.erase(ext.begin());
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

OpenFileKind classify_open_file(std::string_view                               path,
                                const std::function<bool(const std::string&)>& is_log)
{
    const std::string ext = open_file_extension(path);
    const std::string file(path);
    // The first bytes tell, whatever the name is.
    switch (look_at_file(file).type)
    {
        case FileType::Ulog:
        case FileType::Mcap:
            return !is_log || is_log(file) ? OpenFileKind::Log : OpenFileKind::Unsupported;
        case FileType::Spectra:
            return OpenFileKind::Layout;
        case FileType::Npy:
        case FileType::Mat:
            return OpenFileKind::Csv;
        default:
            break;
    }
    if (is_table_extension(ext))
        return OpenFileKind::Csv;
    if (ext == "spectra" || ext == "json")
        return OpenFileKind::Layout;
    if (is_log ? is_log(file) : ext == "ulg" || ext == "mcap")
        return OpenFileKind::Log;
    return why_no_table(file).empty() ? OpenFileKind::Csv : OpenFileKind::Unsupported;
}

std::string why_not_opened(const std::string& path)
{
    return why_no_table(path)
           + " Spectra opens tables (CSV and other text, NumPy, Excel, MATLAB), ULog and MCAP logs "
             "and .spectra files.";
}

NativeFileTypes native_file_types(const std::vector<NativePluginManifest>& loadable)
{
    NativeFileTypes out;
    out.any_loadable = !loadable.empty();
    for (const NativePluginManifest& m : loadable)
    {
        out.directories = out.directories || m.opens_directories;
        for (std::string ext : m.file_extensions)
        {
            if (!ext.empty() && ext.front() == '.')
                ext.erase(ext.begin());
            std::transform(ext.begin(),
                           ext.end(),
                           ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!ext.empty()
                && std::find(out.extensions.begin(), out.extensions.end(), ext)
                       == out.extensions.end())
                out.extensions.push_back(std::move(ext));
        }
    }
    return out;
}

bool accept_launch_path(const std::string& path, const NativeFileTypes& types)
{
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec))
        return types.directories;
    if (!std::filesystem::is_regular_file(path, ec))
        return false;
    if (classify_open_file(path) != OpenFileKind::Unsupported)
        return true;
    const std::string ext = open_file_extension(path);
    return std::find(types.extensions.begin(), types.extensions.end(), ext)
           != types.extensions.end();
}

namespace
{
// rosbag2's SQLite storage: a .db3 file, or the bag folder.
bool is_ros2_sqlite_bag(const std::string& path)
{
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec))
        return open_file_extension(path) == "db3";
    if (!std::filesystem::is_directory(path, ec))
        return false;
    if (std::filesystem::is_regular_file(std::filesystem::path(path) / "metadata.yaml", ec))
        return true;
    for (const auto& entry : std::filesystem::directory_iterator(path, ec))
    {
        if (entry.is_regular_file(ec) && open_file_extension(entry.path().string()) == "db3")
            return true;
    }
    return false;
}
}   // namespace

std::string_view addon_hint(const std::string& path)
{
    if (is_ros2_sqlite_bag(path))
        return "It is a ROS 2 bag (.db3): open it with the spectra-ros add-on (with spectra-ros, "
               "or "
               "here with ROS 2 checked in the Plugins panel), or convert it to MCAP (ros2 bag "
               "convert)";
    if (open_file_extension(path) == "ulg")
        return "The spectra-px4 add-on also shows its flight modes, events and presets";
    return {};
}

LaunchFileRouting route_launch_files(const std::vector<std::string>& files,
                                     const NativeFileTypes&          types)
{
    LaunchFileRouting                  out;
    std::vector<std::filesystem::path> seen;
    for (const std::string& f : files)
    {
        if (f == STDIN_ARGUMENT)
        {
            if (std::ranges::find(out.open, f) == out.open.end())
                out.open.push_back(f);
            continue;
        }
        std::error_code ec;
        // The same file named twice ("spectra a.csv a.csv", or ./a.csv and
        // a.csv) opens once: a second Column Picker would plot every column
        // again under the same names.
        std::filesystem::path key = std::filesystem::weakly_canonical(f, ec);
        if (ec)
            key = std::filesystem::path(f).lexically_normal();
        if (std::find(seen.begin(), seen.end(), key) != seen.end())
            continue;
        seen.push_back(std::move(key));
        if (!std::filesystem::exists(f, ec))
            out.warnings.push_back("file not found: " + f);
        else if (!accept_launch_path(f, types))
        {
            std::string warning =
                "unsupported file type: " + f + " (a table, ULog, MCAP, .spectra layout"
                + (types.any_loadable ? " or a type a plugin opens" : "") + " expected)";
            if (const auto hint = addon_hint(f); !hint.empty())
                warning.append(". ").append(hint);
            else if (std::filesystem::is_regular_file(f, ec))
                warning.append(". ").append(why_no_table(f));
            out.warnings.push_back(std::move(warning));
        }
        out.open.push_back(f);
    }
    return out;
}

std::string open_file_kind_label(std::string_view path)
{
    const std::string ext = open_file_extension(path);
    if (ext == "ulg")
        return "ULog";
    if (ext == "spectra" || ext == "json")
        return "Layout";
    if (ext == "npy" || ext == "npz")
        return "NumPy";
    if (ext == "xlsx" || ext == "xlsm")
        return "Excel";
    if (ext == "mat")
        return "MATLAB";
    if (ext.empty())
        return "File";
    std::string label = ext;
    std::transform(label.begin(),
                   label.end(),
                   label.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return label;
}

namespace
{
// Reads "--name VALUE" or "--name=VALUE" at argv[i].  False when it is another
// argument; @p value is empty when there is none.
bool option_value(int                argc,
                  const char* const* argv,
                  int&               i,
                  std::string_view   name,
                  std::string&       value)
{
    const std::string_view arg = argv[i];
    value.clear();
    if (arg.size() > name.size() && arg.starts_with(name) && arg[name.size()] == '=')
    {
        value = arg.substr(name.size() + 1);
        return true;
    }
    if (arg != name)
        return false;
    if (i + 1 < argc && argv[i + 1])
        value = argv[++i];
    return true;
}

// A plain decimal number ("3.5"), whatever the locale.
bool read_number(std::string_view text, float& out)
{
    if (text.empty() || text.find_first_not_of("0123456789.") != std::string_view::npos)
        return false;
    std::istringstream in{std::string(text)};
    in.imbue(std::locale::classic());
    return (in >> out) && in.peek() == std::istringstream::traits_type::eof();
}

// "3.5x2.5in", "90x60mm", "1200x800px" (px may be left out).
bool read_export_size(std::string_view text, ui::settings::ExportDialogSettings& out)
{
    const size_t end   = text.find_last_of("0123456789.") + 1;
    const size_t cross = text.find('x');
    if (end == 0 || cross == std::string_view::npos || cross > end)
        return false;
    const std::string_view unit = text.substr(end);
    float                  w    = 0.0f;
    float                  h    = 0.0f;
    if (!read_number(text.substr(0, cross), w)
        || !read_number(text.substr(cross + 1, end - cross - 1), h))
        return false;
    if (unit.empty() || unit == "px")
    {
        const auto most = static_cast<float>(ui::settings::MAX_EXPORT_PIXELS);
        out.unit        = ui::settings::ExportSizeUnit::Pixels;
        out.width_px    = static_cast<uint32_t>(std::min(w, most));
        out.height_px   = static_cast<uint32_t>(std::min(h, most));
        return w >= 16.0f && h >= 16.0f && w <= most && h <= most;
    }
    const float per_inch = unit == "in" ? 1.0f : unit == "cm" ? 2.54f : unit == "mm" ? 25.4f : 0.0f;
    if (per_inch == 0.0f)
        return false;
    out.unit      = ui::settings::ExportSizeUnit::Inches;
    out.width_in  = w / per_inch;
    out.height_in = h / per_inch;
    return ui::settings::sanitized(out) == out;
}

// Reads --export, --size, --dpi or --theme at argv[i]; false for another argument.
bool read_export_option(int argc, const char* const* argv, int& i, LaunchArgs& out, float& dpi)
{
    std::string value;
    if (option_value(argc, argv, i, "--export", value))
    {
        const std::string ext = open_file_extension(value);
        if (value.empty())
            out.error = "--export needs a file name";
        else if (ext != "png" && ext != "svg" && ext != "pdf" && ext != "html" && ext != "htm")
            out.error = "cannot export to '" + value
                        + "': the name has to end in .png, .svg, .pdf or .html";
        else
            out.exports.push_back(value);
        return true;
    }
    if (option_value(argc, argv, i, "--size", value))
    {
        if (!read_export_size(value, out.export_size))
            out.error = "--size needs a width and a height with px, in, cm or mm, like 3.5x2.5in "
                        "or 1200x800px (16 to 16384 px, 0.5 to 100 in), not '"
                        + value + "'";
        return true;
    }
    if (option_value(argc, argv, i, "--dpi", value))
    {
        if (!read_number(value, dpi) || dpi < 36.0f || dpi > 1200.0f)
            out.error = "--dpi needs a number from 36 to 1200, not '" + value + "'";
        return true;
    }
    if (option_value(argc, argv, i, "--theme", value))
    {
        if (value.empty())
            out.error = "--theme needs the name of a theme";
        out.export_theme = value;
        return true;
    }
    return false;
}

// What does not go together, once the whole line is read.
void check_export_options(LaunchArgs& out, bool any, float dpi)
{
    if (out.exports.empty())
    {
        if (any)
            out.error = "--size, --dpi and --theme go with --export";
        return;
    }
    if (out.layout.empty())
        out.error = "--export needs a layout: spectra --layout dash.spectra --export "
                    + out.exports.front();
    // A size on paper is for print.  One in pixels is that of the PNG at 96 dpi.
    out.export_size.dpi   = dpi > 0.0f ? dpi : 300.0f;
    out.export_size.scale = dpi > 0.0f ? dpi / ui::settings::LAYOUT_PX_PER_INCH : 1.0f;
}
}   // namespace

LaunchArgs parse_launch_args(int argc, const char* const* argv)
{
    LaunchArgs out;
    bool       only_files     = false;
    bool       export_options = false;
    float      export_dpi     = 0.0f;
    for (int i = 1; i < argc; ++i)
    {
        const char* arg = argv[i];
        if (!arg || arg[0] == '\0')
            continue;
        if (only_files || arg[0] != '-' || arg == STDIN_ARGUMENT)
        {
            out.files.emplace_back(arg);
            continue;
        }
        if (std::strcmp(arg, "--") == 0)
        {
            only_files = true;
            continue;
        }
        if (std::strcmp(arg, "--layout") == 0)
        {
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0')
            {
                out.error = "--layout needs a file name";
                return out;
            }
            out.layout = argv[++i];
            continue;
        }
        if (std::strncmp(arg, "--layout=", 9) == 0)
        {
            out.layout = arg + 9;
            if (out.layout.empty())
            {
                out.error = "--layout needs a file name";
                return out;
            }
            continue;
        }
        if (read_export_option(argc, argv, i, out, export_dpi))
        {
            if (!out.error.empty())
                return out;
            export_options = true;
            continue;
        }
        if (std::strcmp(arg, "--addon") == 0)
        {
            if (export_options)
            {
                out.error = "--export does not go with --addon";
                return out;
            }
            if (i + 1 >= argc || !argv[i + 1] || argv[i + 1][0] == '\0' || argv[i + 1][0] == '-')
            {
                out.error = "--addon needs the name of an add-on";
                return out;
            }
            out.addon = argv[++i];
            // All that follows is the add-on's, an empty argument included.
            for (++i; i < argc; ++i)
                out.addon_args.emplace_back(argv[i] ? argv[i] : "");
            return out;
        }
        if (std::strcmp(arg, "--version") == 0 || std::strcmp(arg, "-v") == 0)
        {
            out.show_version = true;
            continue;
        }
        if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0)
        {
            out.show_help = true;
            continue;
        }
        if (std::strcmp(arg, "--no-plugins") == 0)
        {
            out.no_plugins = true;
            continue;
        }
        if (std::strcmp(arg, "--no-native-dialogs") == 0)
            continue;
        out.error = std::string("unknown option '") + arg + "' (see spectra --help)";
        return out;
    }
    check_export_options(out, export_options, export_dpi);
    return out;
}

bool same_addon_name(std::string_view a, std::string_view b)
{
    return std::equal(a.begin(),
                      a.end(),
                      b.begin(),
                      b.end(),
                      [](unsigned char x, unsigned char y)
                      { return std::tolower(x) == std::tolower(y); });
}

std::string addon_unavailable_text(
    std::string_view                                               addon,
    const std::vector<NativePluginManifest>&                       installed,
    const std::function<std::string(const NativePluginManifest&)>& rejection)
{
    for (const NativePluginManifest& m : installed)
    {
        if (same_addon_name(m.name, addon))
            return "the add-on " + m.name + " cannot start: " + rejection(m);
    }
    return "the add-on " + std::string(addon) + " is not installed";
}

std::string launch_usage()
{
    return "Usage: spectra [OPTIONS] [FILE...]\n"
           "\n"
           "GPU-accelerated scientific plotting application.\n"
           "\n"
           "Files are opened as if dropped on the window: CSV and other text with\n"
           "columns, NumPy (.npy, .npz), Excel (.xlsx) and MATLAB (.mat) files open the\n"
           "column picker (one for all files with the same columns, to compare them),\n"
           "ULog (.ulg) and MCAP (.mcap) logs open in the Data panel,\n"
           "and .spectra layouts open like File > Open Layout.  Native plugins add\n"
           "file types and folders (see SPECTRA_PLUGIN_PATH).\n"
           "The file - is standard input: CSV that is plotted while it is written,\n"
           "e.g. tail -f -n +1 log.csv | spectra -\n"
           "\n"
           "Options:\n"
           "  --layout FILE    Open a layout file (saved with File > Export >\n"
           "                   Shareable Layout) and re-resolve its data\n"
           "                   bindings (topics, tables, logs).  CSV, Excel, NumPy or\n"
           "                   MATLAB files, ULogs or recordings given with it take the\n"
           "                   place of the layout's own:\n"
           "                   spectra --layout dash.spectra today.csv\n"
           "                   spectra --layout flight.spectra today.ulg\n"
           "  --export FILE    Write the figures of the layout to FILE and exit, without\n"
           "                   a window: .png, .svg, .pdf or .html (interactive page).\n"
           "                   May be given more than once:\n"
           "                   spectra --layout dash.spectra --export report.pdf today.csv\n"
           "                   A layout with several figures makes report-1.pdf,\n"
           "                   report-2.pdf and so on.\n"
           "  --size WxH       With --export: the size of the figure, in px, in, cm or\n"
           "                   mm (3.5x2.5in, 1200x800px).  Default: as in the layout.\n"
           "  --dpi N          With --export: pixels per inch of a PNG.  Default: 300 for\n"
           "                   a size in in, cm or mm, else 96.\n"
           "  --theme NAME     With --export: light (default), dark or another theme.\n"
           "  --addon NAME [ARG...]\n"
           "                   Start for an installed add-on, e.g. PX4; everything\n"
           "                   after its name is the add-on's own command line.\n"
           "  --no-plugins     Start without the plugins of the plugins folders\n"
           "                   (the View > Plugins panel still loads them).\n"
           "  --no-native-dialogs\n"
           "                   Suppress native OS file dialogs (automation / fuzz).\n"
           "  --version, -v    Print version and exit\n"
           "  --help, -h       Show this help\n"
           "  --               Treat every following argument as a file\n"
           "\n"
           "Environment:\n"
           "  SPECTRA_SOCKET                  Unix socket path of a running\n"
           "                                  spectra-backend daemon to attach to.\n"
           "  SPECTRA_NO_DAEMON_DISCOVERY=1   Stay in-process even if a\n"
           "                                  Spectra daemon is running.\n"
           "  SPECTRA_NO_NATIVE_DIALOGS=1     Suppress native file dialogs.\n"
           "  SPECTRA_PLUGIN_PATH=DIR[:DIR]   More directories to load native\n"
           "                                  plugins (*.plugin.json) from (with ;\n"
           "                                  between them on Windows).\n"
           "  SPECTRA_AUTOMATION=1            Enable the local HTTP MCP automation\n"
           "                                  server (default 127.0.0.1:8765) and\n"
           "                                  suppress native file dialogs (not on\n"
           "                                  Windows).\n"
           "  SPECTRA_MCP_BIND=HOST           MCP bind address (default 127.0.0.1).\n"
           "  SPECTRA_MCP_PORT=PORT           MCP listen port (default 8765).\n"
           "  SPECTRA_MCP_TOKEN=TOKEN         Bearer token required by MCP clients.\n"
           "  SPECTRA_AUTO_SOCKET=PATH        Enable Unix-socket automation server.\n";
}

}   // namespace spectra
