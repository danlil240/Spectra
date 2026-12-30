#pragma once

// The functions a Windows static library (.lib) defines, read from the symbol
// tables of its objects.  Any platform.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

namespace coff
{

inline uint32_t read_le(std::string_view data, size_t at, size_t bytes)
{
    if (at > data.size() || bytes > data.size() - at)
        throw std::runtime_error("the file ends early");
    uint32_t value = 0;
    for (size_t i = 0; i < bytes; ++i)
        value |= static_cast<uint32_t>(static_cast<unsigned char>(data[at + i])) << (8 * i);
    return value;
}

// Adds the external functions that the object file @p object defines.  Other
// members of a library (import entries, resources) have none.
inline void add_defined_functions(std::string_view object, std::set<std::string>& out)
{
    constexpr uint32_t kExternal = 2;      // storage class IMAGE_SYM_CLASS_EXTERNAL
    constexpr uint32_t kFunction = 0x20;   // type IMAGE_SYM_DTYPE_FUNCTION
    if (object.size() < 20)
        return;
    size_t symbols     = 0;
    size_t count       = 0;
    size_t symbol_size = 18;
    if (read_le(object, 0, 2) == 0 && read_le(object, 2, 2) == 0xffff)
    {
        // Version 2 is an object with many sections (/bigobj), the others hold no code.
        if (object.size() < 56 || read_le(object, 4, 2) < 2)
            return;
        symbols     = read_le(object, 48, 4);
        count       = read_le(object, 52, 4);
        symbol_size = 20;
    }
    else
    {
        symbols = read_le(object, 8, 4);
        count   = read_le(object, 12, 4);
    }
    if (symbols == 0)
        return;
    const size_t names         = symbols + count * symbol_size;
    const size_t section_bytes = symbol_size - 16;
    for (size_t i = 0; i < count;)
    {
        const size_t   at      = symbols + i * symbol_size;
        const uint32_t section = read_le(object, at + 12, section_bytes);
        const uint32_t type    = read_le(object, at + 12 + section_bytes, 2);
        const uint32_t storage = read_le(object, at + 14 + section_bytes, 1);
        const uint32_t extra   = read_le(object, at + 15 + section_bytes, 1);
        i += 1 + extra;
        // Section 0 is a symbol of another object, the highest ones are no code.
        const uint32_t special = section_bytes == 2 ? 0xfffeu : 0xfffffffeu;
        if (section == 0 || section >= special || storage != kExternal || type != kFunction)
            continue;
        if (read_le(object, at, 4) != 0)
        {
            const std::string_view name = object.substr(at, 8);
            out.emplace(name.substr(0, name.find('\0')));
            continue;
        }
        const size_t start = names + read_le(object, at + 4, 4);
        const size_t end   = start < object.size() ? object.find('\0', start) : object.npos;
        if (end == object.npos)
            throw std::runtime_error("a symbol has no name");
        out.emplace(object.substr(start, end - start));
    }
}

// The same for every object in the library @p archive.
inline void add_archive_functions(std::string_view archive, std::set<std::string>& out)
{
    if (!archive.starts_with("!<arch>\n"))
        throw std::runtime_error("it is not a library");
    for (size_t at = 8; at + 60 <= archive.size();)
    {
        const std::string_view header = archive.substr(at, 60);
        size_t                 size   = 0;
        for (const char c : header.substr(48, 10))
        {
            if (c < '0' || c > '9')
                break;
            size = size * 10 + static_cast<size_t>(c - '0');
        }
        if (size > archive.size() - at - 60)
            throw std::runtime_error("the file ends early");
        // "/" and "//" are the library's own tables; "/123" is a long file name.
        const bool table = header[0] == '/' && (header[1] == ' ' || header[1] == '/');
        if (!table)
            add_defined_functions(archive.substr(at + 60, size), out);
        at += 60 + size + (size % 2);
    }
}

// True for the functions that native plugins may use.  @p name is the symbol
// and @p qualified what it stands for ("spectra::App::run"): Spectra and Dear
// ImGui, without what compilers add to a class.  Like cmake/spectra_app_exports.map.
inline bool is_for_plugins(std::string_view name, std::string_view qualified)
{
    if (!name.starts_with('?'))
        return name.starts_with("spectra_");
    if (name.starts_with("??_") || qualified.find('`') != qualified.npos
        || qualified.find("<lambda") != qualified.npos)
        return false;
    if (qualified.starts_with("spectra::") || qualified.starts_with("ImGui::"))
        return true;
    return qualified.size() > 2 && qualified.starts_with("Im") && qualified[2] >= 'A'
           && qualified[2] <= 'Z';
}

}   // namespace coff
