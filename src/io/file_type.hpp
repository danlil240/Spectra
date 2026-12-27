#pragma once

// file_type.hpp — what a file is, by its first bytes, whatever its name says.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace spectra
{

enum class FileType : uint8_t
{
    Unreadable,   // missing, a folder, a pipe, or no permission
    Empty,
    Text,
    Ulog,
    Mcap,
    Spectra,   // workspace, figure or layout
    Npy,
    Zip,   // NPZ, XLSX and others
    Mat,   // MATLAB version 5 to 7
    Other,
};

struct FileLook
{
    FileType         type = FileType::Unreadable;
    std::string_view name{};     // "a PNG image", "" when it is not known
    std::string_view advice{};   // what to do with it: "Unpack it first"
};

// Enough of a file for look_at().
inline constexpr size_t FILE_LOOK_BYTES = 1024;

// `head`: the first bytes of the file, FILE_LOOK_BYTES if it has as many.
FileLook look_at(std::string_view head);

// The first bytes of a regular file.  False when they cannot be read.
bool     read_file_head(const std::string& path, std::string& head, size_t bytes);
FileLook look_at_file(const std::string& path);

}   // namespace spectra
