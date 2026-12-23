#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace spectra
{

// File names are UTF-8 strings everywhere in Spectra.  std::filesystem and
// fopen() read a char string in the process's code page, which is UTF-8 on
// Linux and macOS and in Spectra's own Windows programs (their manifest asks for
// it), but not in python.exe or another host of the library.  These two convert
// explicitly.

/// The path that @p name (UTF-8) stands for.  On Windows a name that is not
/// UTF-8 is read in the code page.
inline std::filesystem::path path_from_utf8(std::string_view name)
{
#ifdef _WIN32
    try
    {
        return std::filesystem::path(std::u8string(name.begin(), name.end()));
    }
    catch (const std::system_error&)   // not UTF-8
    {
    }
#endif
    return std::filesystem::path(name);
}

/// @p path as a UTF-8 string.
inline std::string path_to_utf8(const std::filesystem::path& path)
{
#ifdef _WIN32
    const std::u8string name = path.u8string();
    return std::string(name.begin(), name.end());
#else
    return path.string();
#endif
}

}   // namespace spectra
