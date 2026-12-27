#pragma once

// inflate.hpp — DEFLATE (RFC 1951) and zlib (RFC 1950) decoder for data files:
// the entries of a ZIP archive (NPZ, XLSX) and the elements of a MAT file.  The
// decoder of stb_image takes no more than 2 GB, cannot stop after the first
// bytes and does not tell a cut stream from a whole one.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace spectra
{

// Bytes of a file; not set to zero first, as a vector's are.
struct ByteBuffer
{
    std::unique_ptr<uint8_t[]> data;
    size_t                     size = 0;

    ByteBuffer() = default;
    explicit ByteBuffer(size_t n) : data(new uint8_t[n]), size(n) {}
    std::span<const uint8_t> bytes() const { return {data.get(), size}; }
};

struct InflateResult
{
    enum class End : uint8_t
    {
        Complete,   // of the stream
        Full,       // `out` is full, and the stream goes on
        Damaged,    // no valid stream, or it is cut off
        Stopped,    // `go_on` said so
    };
    End    end     = End::Damaged;
    size_t written = 0;
    size_t read    = 0;   // bytes of `in` that a Complete stream took
};

// Decodes `in` into `out`, and no more than fits there.  `go_on` (optional) is
// called now and then with the bytes written so far.
InflateResult inflate(std::span<const uint8_t>           in,
                      std::span<uint8_t>                 out,
                      const std::function<bool(size_t)>& go_on = {});

// The same for a zlib stream.  A Complete one has the right checksum.
InflateResult zlib_inflate(std::span<const uint8_t>           in,
                           std::span<uint8_t>                 out,
                           const std::function<bool(size_t)>& go_on = {});

// CRC-32 as ZIP files have it.
uint32_t crc32(std::span<const uint8_t> bytes);

// Counts what is unpacked of one file.  A small file can hold data that unpacks
// to more than the memory of the PC (a "zip bomb").
class UnpackLimit
{
   public:
    static constexpr uint64_t FREE      = 256u * 1024u * 1024u;   // always allowed
    static constexpr uint64_t MAX       = 32 * FREE;              // 8 GB
    static constexpr uint64_t MAX_RATIO = 200;

    explicit UnpackLimit(uint64_t file_size = 0) : file_size_(file_size) {}

    // False, with an `error` for the user, when `bytes` more are too many.
    bool take(uint64_t bytes, std::string& error);

   private:
    uint64_t file_size_;
    uint64_t unpacked_ = 0;
};

}   // namespace spectra
