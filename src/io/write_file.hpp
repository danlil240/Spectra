#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>

#include "core/utf8_path.hpp"

namespace spectra::io
{

namespace detail
{

// True once all of @p bytes is in @p file: a full disk shows only at the flush.
inline bool write_and_close(const std::filesystem::path& file, std::string_view bytes)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out.is_open())
        return false;
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return !out.fail();
}

}   // namespace detail

/// Writes @p bytes to the file @p path (UTF-8).  An existing file is replaced
/// only when the new one is complete, so a failure leaves it as it was.
inline bool write_file(const std::string& path, std::string_view bytes)
{
    namespace fs         = std::filesystem;
    const fs::path  dest = path_from_utf8(path);
    std::error_code ec;
    const auto      found = fs::symlink_status(dest, ec);
    // A pipe, a device or a link is written through, and a new file has
    // nothing to lose.
    if (found.type() != fs::file_type::regular)
    {
        if (detail::write_and_close(dest, bytes))
            return true;
        if (found.type() == fs::file_type::not_found)
            fs::remove(dest, ec);
        return false;
    }

    fs::path part = dest;
    part += ".part";
    // The folder may be closed to new files while this one can be written.
    const bool replace = !fs::exists(part, ec) && std::ofstream(part, std::ios::binary).is_open();
    if (!replace)
        return detail::write_and_close(dest, bytes);
    const bool complete = detail::write_and_close(part, bytes);
    if (complete)
    {
        fs::permissions(part, found.permissions(), ec);
        fs::rename(part, dest, ec);
        if (!ec)
            return true;
    }
    fs::remove(part, ec);
    // Windows does not replace a file that another program has open.
    return complete && detail::write_and_close(dest, bytes);
}

/// Why write_file() of @p size bytes to @p path failed, for a message.
inline std::string write_error(const std::string& path, std::size_t size)
{
    std::error_code ec;
    const auto      folder = std::filesystem::absolute(path_from_utf8(path), ec).parent_path();
    const auto      room   = std::filesystem::space(folder, ec);
    const bool      full   = !ec && room.available < size;
    return "Cannot write " + path + (full ? ": the disk is full" : "");
}

}   // namespace spectra::io
