#include "plugin_manifest.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <sstream>
#include <string_view>
#include <system_error>

#ifdef __linux__
    #include <link.h>
#endif

#include "core/json_read.hpp"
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
    const JsonValue json = read_json(ss.str());
    if (!json.is_object())
    {
        SPECTRA_LOG_WARN("plugin", "Invalid plugin manifest (expected object): {}", json_path);
        return manifest;
    }

    const auto text = [&json](std::string_view key)
    { return json.member(key).string().value_or(std::string{}); };
    manifest.name                = text("name");
    manifest.version             = text("version");
    manifest.api_version         = text("api_version");
    manifest.author              = text("author");
    manifest.description         = text("description");
    manifest.min_spectra_version = text("min_spectra_version");
    manifest.capabilities        = json.texts("capabilities");
    manifest.dependencies        = json.texts("dependencies");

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
