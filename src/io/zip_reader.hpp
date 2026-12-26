#pragma once

// zip_reader.hpp — reads the files of a ZIP archive (NPZ, XLSX), stored or
// deflated.  Not of archives over 2 GB (ZIP64), and none with a password.

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "io/inflate.hpp"

namespace spectra
{

struct ZipEntry
{
    std::string name;
    uint64_t    packed    = 0;   // bytes in the archive
    uint64_t    size      = 0;   // unpacked
    uint64_t    offset    = 0;   // of its header in the file
    uint32_t    crc       = 0;
    uint16_t    method    = 0;   // 0: stored, 8: deflated
    bool        encrypted = false;
};

class ZipReader
{
   public:
    static constexpr size_t ALL = static_cast<size_t>(-1);

    // Reads the list of files.  False, with an error() for the user, when the
    // file is no archive that can be read.
    bool                         open(const std::string& path);
    const std::vector<ZipEntry>& entries() const { return entries_; }
    const ZipEntry*              find(std::string_view name) const;

    // The first `want` bytes of a file, checked against its CRC when that is all
    // of it.  `go_on` (optional) gets the bytes unpacked so far, and stops the
    // reading with false.
    bool read(const ZipEntry&                    entry,
              ByteBuffer&                        out,
              size_t                             want  = ALL,
              const std::function<bool(size_t)>& go_on = {});

    const std::string& error() const { return error_; }

   private:
    bool fail(std::string error);
    bool read_at(uint64_t offset, uint8_t* to, size_t bytes);

    std::ifstream         file_;
    uint64_t              file_size_ = 0;
    std::vector<ZipEntry> entries_;
    UnpackLimit           limit_;
    std::string           error_;
};

}   // namespace spectra
