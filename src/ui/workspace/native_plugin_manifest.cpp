#include "ui/workspace/native_plugin_manifest.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <system_error>

#include "core/config_paths.hpp"
#include "core/utf8_path.hpp"
#include "platform/running_program.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

namespace fs = std::filesystem;

namespace spectra
{

namespace
{
constexpr std::string_view kManifestSuffix = ".plugin.json";

std::string lower_extension(std::string ext)
{
    if (!ext.empty() && ext.front() == '.')
        ext.erase(ext.begin());
    std::transform(ext.begin(),
                   ext.end(),
                   ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::string string_field(const nlohmann::json& j, const char* key)
{
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::vector<std::pair<std::string, std::string>> string_map_field(const nlohmann::json& j,
                                                                  const char*           key)
{
    std::vector<std::pair<std::string, std::string>> out;
    if (const auto it = j.find(key); it != j.end() && it->is_object())
    {
        for (const auto& [name, value] : it->items())
        {
            if (value.is_string())
                out.emplace_back(name, value.get<std::string>());
        }
    }
    return out;
}

// Like PATH.  What the system's loader searches for the libraries of a library.
#ifdef _WIN32
constexpr char        kListSeparator = ';';
constexpr const char* kLibraryPath   = "PATH";
#elif defined(__APPLE__)
constexpr char        kListSeparator = ':';
constexpr const char* kLibraryPath   = "DYLD_LIBRARY_PATH";
#else
constexpr char        kListSeparator = ':';
constexpr const char* kLibraryPath   = "LD_LIBRARY_PATH";
#endif

#ifdef _WIN32
// Folders that installers of add-ons registered: for all users, then this one.
// The installers are 32-bit programs, which have a registry view of their own.
void add_registered_dirs(std::vector<std::string>& dirs)
{
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER})
    {
        HKEY key = nullptr;
        if (::RegOpenKeyExW(root,
                            L"Software\\spectra-plot\\Plugins",
                            0,
                            KEY_READ | KEY_WOW64_32KEY,
                            &key)
            != ERROR_SUCCESS)
            continue;
        for (DWORD i = 0;; ++i)
        {
            wchar_t       name[256];
            wchar_t       value[4096];
            DWORD         name_size  = 256;
            DWORD         value_size = sizeof(value) - sizeof(wchar_t);
            DWORD         type       = 0;
            const LSTATUS status     = ::RegEnumValueW(key,
                                                   i,
                                                   name,
                                                   &name_size,
                                                   nullptr,
                                                   &type,
                                                   reinterpret_cast<BYTE*>(value),
                                                   &value_size);
            if (status == ERROR_MORE_DATA)
                continue;
            if (status != ERROR_SUCCESS)
                break;
            value[value_size / sizeof(wchar_t)] = L'\0';
            if (type == REG_SZ && value[0] != L'\0')
                dirs.push_back(path_to_utf8(fs::path(value)));
        }
        ::RegCloseKey(key);
    }
}
#endif

// The parts of a list like PATH that are not empty.
std::vector<std::string> split_path_list(const char* list)
{
    std::vector<std::string> parts;
    std::string_view         rest(list ? list : "");
    while (!rest.empty())
    {
        const auto end = rest.find(kListSeparator);
        if (const auto part = rest.substr(0, end); !part.empty())
            parts.emplace_back(part);
        if (end == std::string_view::npos)
            break;
        rest.remove_prefix(end + 1);
    }
    return parts;
}
}   // namespace

std::string NativePluginManifest::library_path() const
{
    return (fs::path(manifest_path).parent_path() / library).string();
}

std::optional<NativePluginManifest> load_native_plugin_manifest(const std::string& path)
{
    std::ifstream in(path);
    if (!in)
        return std::nullopt;
    const nlohmann::json j = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || string_field(j, "kind") != "native")
        return std::nullopt;

    NativePluginManifest m;
    m.name          = string_field(j, "name");
    m.library       = string_field(j, "library");
    m.version       = string_field(j, "version");
    m.build_id      = string_field(j, "build_id");
    m.description   = string_field(j, "description");
    m.requires_hint = string_field(j, "requires_hint");
    m.manifest_path = path;
    if (m.name.empty() || m.library.empty() || m.build_id.empty())
        return std::nullopt;

    m.requires_env  = string_map_field(j, "requires_env");
    m.env_libraries = string_map_field(j, "env_libraries");
    if (const auto exts = j.find("file_extensions"); exts != j.end() && exts->is_array())
    {
        for (const auto& e : *exts)
        {
            if (e.is_string())
                m.file_extensions.push_back(lower_extension(e.get<std::string>()));
        }
    }
    if (const auto dirs = j.find("opens_directories"); dirs != j.end() && dirs->is_boolean())
        m.opens_directories = dirs->get<bool>();
    if (const auto agent = j.find("window_agent"); agent != j.end() && agent->is_boolean())
        m.window_agent = agent->get<bool>();
    if (const auto fields = j.find("log_fields"); fields != j.end() && fields->is_boolean())
        m.log_fields = fields->get<bool>();
    if (const auto opt_in = j.find("opt_in"); opt_in != j.end() && opt_in->is_boolean())
        m.opt_in = opt_in->get<bool>();
    return m;
}

std::vector<std::string> native_plugin_search_dirs(std::string_view exe_dir,
                                                   const char*      env_plugin_path,
                                                   std::string_view config_dir)
{
    std::vector<std::string> dirs = split_path_list(env_plugin_path);
    const fs::path           exe(exe_dir);
    dirs.push_back((exe.parent_path() / "lib" / "spectra" / "plugins").lexically_normal().string());
    dirs.push_back((exe / "plugins").lexically_normal().string());
    if (!config_dir.empty())
        dirs.push_back((fs::path(config_dir) / "addons").string());
    return dirs;
}

std::vector<std::string> native_plugin_search_dirs()
{
    const fs::path program = platform::running_program();
    if (program.empty())
        return {};
    std::vector<std::string> dirs = native_plugin_search_dirs(path_to_utf8(program.parent_path()),
                                                              std::getenv("SPECTRA_PLUGIN_PATH"),
                                                              path_to_utf8(user_config_dir()));
#ifdef _WIN32
    std::vector<std::string> registered;
    add_registered_dirs(registered);
    dirs.insert(dirs.end() - (user_config_dir().empty() ? 0 : 1),
                registered.begin(),
                registered.end());
#endif
    return dirs;
}

std::vector<NativePluginManifest> discover_native_plugins(const std::vector<std::string>& dirs)
{
    std::vector<NativePluginManifest> found;
    std::set<std::string>             names;
    for (const auto& dir : dirs)
    {
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            continue;
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            const std::string file = entry.path().filename().string();
            if (file.size() > kManifestSuffix.size()
                && file.compare(file.size() - kManifestSuffix.size(),
                                kManifestSuffix.size(),
                                kManifestSuffix)
                       == 0)
                files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files)
        {
            auto m = load_native_plugin_manifest(file.string());
            if (m && names.insert(m->name).second)
                found.push_back(std::move(*m));
        }
    }
    return found;
}

std::string native_plugin_switched_off(const std::string&              name,
                                       bool                            opt_in,
                                       const std::vector<std::string>& disabled,
                                       const std::vector<std::string>& enabled)
{
    if (std::ranges::find(disabled, name) != disabled.end())
        return kNativePluginDisabled;
    if (opt_in && std::ranges::find(enabled, name) == enabled.end())
        return kNativePluginNotAdded;
    return {};
}

std::string native_plugin_rejection(const NativePluginManifest& m,
                                    std::string_view            host_build_id,
                                    const EnvLookup&            env)
{
    if (m.build_id != host_build_id)
        return "built for another Spectra build";
    for (const auto& [var, value] : m.requires_env)
    {
        const char* have = env ? env(var.c_str()) : nullptr;
        if (have && value == have)
            continue;
        return "needs " + (m.requires_hint.empty() ? var + "=" + value : m.requires_hint);
    }
    std::error_code ec;
    for (const auto& [var, pattern] : m.env_libraries)
    {
        const char* value = env ? env(var.c_str()) : nullptr;
        if (!value || !*value)
            continue;
        std::string file = pattern;
        if (const auto star = file.find('*'); star != std::string::npos)
            file.replace(star, 1, value);
        const auto dirs = split_path_list(env(kLibraryPath));
        if (std::none_of(dirs.begin(),
                         dirs.end(),
                         [&](const std::string& dir)
                         { return fs::is_regular_file(fs::path(dir) / file, ec); }))
            return var + "=" + value + ", but " + file + " is not installed";
    }
    if (!fs::is_regular_file(m.library_path(), ec))
        return "could not load: " + m.library_path() + " not found";
    return {};
}

}   // namespace spectra
