#pragma once

// shared_file.hpp — reads a file that other programs go on using.
//
// On Windows nobody can rename or delete a file while std::ifstream has it open, so a
// logger that rotates its files would fail now and then because Spectra looks at one.
// A SharedFile is in nobody's way, and is still the same file after that.

#include <cstdint>
#include <optional>
#include <string>

#ifndef _WIN32
    #include <fstream>
#endif

namespace spectra
{

class SharedFile
{
   public:
    explicit SharedFile(const std::string& path);   // UTF-8
    ~SharedFile();
    SharedFile(const SharedFile&)            = delete;
    SharedFile& operator=(const SharedFile&) = delete;

    bool is_open() const;
    // `size` bytes from the byte `from` on: fewer when the file is shorter, nothing when
    // it cannot be read.
    std::optional<std::string> read(std::uintmax_t from, std::size_t size);

   private:
#ifdef _WIN32
    void* file_;   // HANDLE
#else
    std::ifstream file_;
#endif
};

}   // namespace spectra
