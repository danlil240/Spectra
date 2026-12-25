#include "plugin_manifest.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <sstream>
#include <system_error>

#ifdef __linux__
    #include <link.h>
#endif

#include "spectra/logger.hpp"

namespace spectra
{

// ─── PluginManifest ──────────────────────────────────────────────────────────

bool PluginManifest::is_valid() const
{
    return !name.empty() && !version.empty() && !api_version.empty();
}

std::pair<uint32_t, uint32_t> PluginManifest::parsed_api_version() const
{
    auto dot = api_version.find('.');
    if (dot == std::string::npos)
        return {0, 0};
    try
    {
        uint32_t major = static_cast<uint32_t>(std::stoul(api_version.substr(0, dot)));
        uint32_t minor = static_cast<uint32_t>(std::stoul(api_version.substr(dot + 1)));
        return {major, minor};
    }
    catch (...)
    {
        return {0, 0};
    }
}

bool PluginManifest::is_api_compatible(uint32_t host_major, uint32_t host_minor) const
{
    auto [plugin_major, plugin_minor] = parsed_api_version();
    if (plugin_major != host_major)
        return false;
    return plugin_minor <= host_minor;
}

bool PluginManifest::needs_newer_spectra(const std::string& host_version) const
{
    const auto numbers = [](const std::string& text)
    {
        std::array<unsigned, 3> v{};
        std::istringstream      in(text);
        in.imbue(std::locale::classic());
        for (unsigned& n : v)
        {
            if (!(in >> n) || in.get() != '.')
                break;
        }
        return v;
    };
    return numbers(min_spectra_version) > numbers(host_version);
}

// ─── Minimal JSON parser helpers ─────────────────────────────────────────────
// Parse simple flat JSON objects (no nesting beyond string arrays).

namespace
{

void skip_ws(const std::string& s, size_t& pos)
{
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r'))
        ++pos;
}

// Parse a quoted JSON string. pos should be AT the opening '"'.
// Returns the string value. pos is advanced past the closing '"'.
std::string parse_json_string(const std::string& s, size_t& pos)
{
    if (pos >= s.size() || s[pos] != '"')
        return {};
    ++pos;
    std::string result;
    while (pos < s.size() && s[pos] != '"')
    {
        if (s[pos] == '\\' && pos + 1 < s.size())
        {
            ++pos;
            switch (s[pos])
            {
                case '"':
                    result += '"';
                    break;
                case '\\':
                    result += '\\';
                    break;
                case '/':
                    result += '/';
                    break;
                case 'n':
                    result += '\n';
                    break;
                case 't':
                    result += '\t';
                    break;
                case 'r':
                    result += '\r';
                    break;
                default:
                    result += s[pos];
                    break;
            }
        }
        else
        {
            result += s[pos];
        }
        ++pos;
    }
    if (pos < s.size())
        ++pos;
    return result;
}

// Parse a JSON array of strings ["a", "b", ...]. pos should be AT '['.
std::vector<std::string> parse_json_string_array(const std::string& s, size_t& pos)
{
    std::vector<std::string> result;
    if (pos >= s.size() || s[pos] != '[')
        return result;
    ++pos;
    skip_ws(s, pos);
    while (pos < s.size() && s[pos] != ']')
    {
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == '"')
            result.push_back(parse_json_string(s, pos));
        skip_ws(s, pos);
        if (pos < s.size() && s[pos] == ',')
            ++pos;
        skip_ws(s, pos);
    }
    if (pos < s.size())
        ++pos;
    return result;
}

}   // namespace

// ─── load_plugin_manifest ────────────────────────────────────────────────────

PluginManifest load_plugin_manifest(const std::string& json_path)
{
    PluginManifest manifest;

    std::ifstream file(json_path);
    if (!file.is_open())
    {
        SPECTRA_LOG_WARN("plugin", "Could not open plugin manifest: {}", json_path);
        return manifest;
    }

    std::ostringstream ss;
    ss << file.rdbuf();
    const std::string json = ss.str();

    size_t pos = 0;
    skip_ws(json, pos);
    if (pos >= json.size() || json[pos] != '{')
    {
        SPECTRA_LOG_WARN("plugin", "Invalid plugin manifest (expected object): {}", json_path);
        return manifest;
    }
    ++pos;

    while (pos < json.size())
    {
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] == '}')
            break;

        if (json[pos] != '"')
        {
            ++pos;
            continue;
        }

        std::string key = parse_json_string(json, pos);
        skip_ws(json, pos);
        if (pos >= json.size() || json[pos] != ':')
            continue;
        ++pos;
        skip_ws(json, pos);

        if (key == "capabilities" || key == "dependencies")
        {
            auto arr = parse_json_string_array(json, pos);
            if (key == "capabilities")
                manifest.capabilities = std::move(arr);
            else
                manifest.dependencies = std::move(arr);
        }
        else if (json[pos] == '"')
        {
            std::string val = parse_json_string(json, pos);
            if (key == "name")
                manifest.name = val;
            else if (key == "version")
                manifest.version = val;
            else if (key == "api_version")
                manifest.api_version = val;
            else if (key == "author")
                manifest.author = val;
            else if (key == "description")
                manifest.description = val;
            else if (key == "min_spectra_version")
                manifest.min_spectra_version = val;
        }
        else
        {
            // Skip unknown value (number, bool, null, nested object)
            while (pos < json.size() && json[pos] != ',' && json[pos] != '}')
                ++pos;
        }

        skip_ws(json, pos);
        if (pos < json.size() && json[pos] == ',')
            ++pos;
    }

    if (!manifest.is_valid())
    {
        SPECTRA_LOG_WARN("plugin",
                         "Plugin manifest missing required fields (name/version/api_version): {}",
                         json_path);
    }

    return manifest;
}

std::string find_plugin_manifest_path(const std::string& library_path)
{
    std::filesystem::path lib_path(library_path);
    std::string           name = lib_path.stem().string();
    if (name.starts_with("lib"))
        name.erase(0, 3);
    for (const std::string& file : {name + ".plugin.json", std::string("plugin.json")})
    {
        const std::filesystem::path manifest_path = lib_path.parent_path() / file;
        if (std::filesystem::exists(manifest_path))
            return manifest_path.string();
    }
    return {};
}

std::string incomplete_library_reason(const std::string& path)
{
#ifdef __linux__
    std::error_code ec;
    const auto      size = static_cast<std::uint64_t>(std::filesystem::file_size(path, ec));
    std::ifstream   file(path, std::ios::binary);
    ElfW(Ehdr) head{};
    if (ec || !file.read(reinterpret_cast<char*>(&head), sizeof(head))
        || std::memcmp(head.e_ident, ELFMAG, SELFMAG) != 0
        || head.e_ident[EI_CLASS] != (sizeof(void*) == 8 ? ELFCLASS64 : ELFCLASS32)
        || head.e_phentsize != sizeof(ElfW(Phdr)))
        return {};   // dlopen() says what is wrong with it
    const std::string why = "the file is incomplete: it is " + std::to_string(size)
                            + " bytes long and should be longer";
    file.seekg(static_cast<std::streamoff>(head.e_phoff));
    for (unsigned i = 0; i < head.e_phnum; ++i)
    {
        ElfW(Phdr) part{};
        if (!file.read(reinterpret_cast<char*>(&part), sizeof(part)))
            return why;
        if (part.p_type == PT_LOAD
            && (part.p_offset > size || part.p_filesz > size - part.p_offset))
            return why;
    }
#else
    (void)path;
#endif
    return {};
}

}   // namespace spectra
