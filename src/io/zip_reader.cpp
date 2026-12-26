#include "io/zip_reader.hpp"

#include <algorithm>
#include <utility>

namespace spectra
{

namespace
{

constexpr uint32_t ENTRY_IN_LIST   = 0x02014b50;
constexpr uint32_t ENTRY_HEADER    = 0x04034b50;
constexpr uint32_t END_OF_LIST     = 0x06054b50;
constexpr size_t   LIST_BYTES      = 46;   // of an entry in the list, without its texts
constexpr size_t   HEADER_BYTES    = 30;
constexpr size_t   END_BYTES       = 22;
constexpr uint32_t IN_ZIP64_FIELDS = 0xFFFFFFFFu;

uint16_t u16(const uint8_t* p)
{
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t u32(const uint8_t* p)
{
    return static_cast<uint32_t>(u16(p)) | static_cast<uint32_t>(u16(p + 2)) << 16;
}

}   // namespace

bool ZipReader::fail(std::string error)
{
    error_ = std::move(error);
    return false;
}

bool ZipReader::read_at(uint64_t offset, uint8_t* to, size_t bytes)
{
    if (offset > file_size_ || bytes > file_size_ - offset)
        return false;
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    return bytes == 0
           || static_cast<bool>(
               file_.read(reinterpret_cast<char*>(to), static_cast<std::streamsize>(bytes)));
}

bool ZipReader::open(const std::string& path)
{
    static constexpr const char* DAMAGED = "The archive is damaged or not complete";
    entries_.clear();
    file_.open(path, std::ios::binary);
    if (!file_.is_open())
        return fail("Cannot open file: " + path);
    file_.seekg(0, std::ios::end);
    file_size_ = static_cast<uint64_t>(std::max<std::streamoff>(0, file_.tellg()));
    limit_     = UnpackLimit(file_size_);

    // The list of files is at the end, before a comment of up to 64 KB.
    const auto tail_size = static_cast<size_t>(std::min<uint64_t>(file_size_, END_BYTES + 0xFFFFu));
    ByteBuffer tail(tail_size);
    if (tail_size < END_BYTES || !read_at(file_size_ - tail_size, tail.data.get(), tail_size))
        return fail(DAMAGED);
    size_t end = tail_size - END_BYTES + 1;
    while (end > 0 && u32(tail.data.get() + end - 1) != END_OF_LIST)
        --end;
    if (end == 0)
        return fail(DAMAGED);
    const uint8_t* const tail_end    = tail.data.get() + end - 1;
    const uint16_t       count       = u16(tail_end + 10);
    const uint32_t       list_size   = u32(tail_end + 12);
    const uint32_t       list_offset = u32(tail_end + 16);
    if (count == 0xFFFF || list_size == IN_ZIP64_FIELDS || list_offset == IN_ZIP64_FIELDS)
        return fail("It is an archive over 2 GB (ZIP64), which Spectra does not read");
    ByteBuffer list(static_cast<size_t>(std::min<uint64_t>(list_size, file_size_)));
    if (!read_at(list_offset, list.data.get(), list_size))
        return fail(DAMAGED);

    size_t pos = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* const p = list.data.get() + pos;
        if (list.size - pos < LIST_BYTES || u32(p) != ENTRY_IN_LIST)
            return fail(DAMAGED);
        const size_t name_size = u16(p + 28);
        const size_t all       = LIST_BYTES + name_size + u16(p + 30) + u16(p + 32);
        if (list.size - pos < all)
            return fail(DAMAGED);
        ZipEntry entry;
        entry.name.assign(reinterpret_cast<const char*>(p + LIST_BYTES), name_size);
        entry.encrypted = (u16(p + 8) & 1u) != 0;
        entry.method    = u16(p + 10);
        entry.crc       = u32(p + 16);
        entry.packed    = u32(p + 20);
        entry.size      = u32(p + 24);
        entry.offset    = u32(p + 42);
        entries_.push_back(std::move(entry));
        pos += all;
    }
    return true;
}

const ZipEntry* ZipReader::find(std::string_view name) const
{
    const auto it = std::ranges::find(entries_, name, &ZipEntry::name);
    return it == entries_.end() ? nullptr : &*it;
}

bool ZipReader::read(const ZipEntry&                    entry,
                     ByteBuffer&                        out,
                     size_t                             want,
                     const std::function<bool(size_t)>& go_on)
{
    const std::string damaged = entry.name + " in it is damaged";
    if (entry.encrypted)
        return fail("It is protected with a password");
    if (entry.method != 0 && entry.method != 8)
        return fail(entry.name + " in it is compressed in a way that Spectra does not read (method "
                    + std::to_string(entry.method) + ")");
    if (entry.size == IN_ZIP64_FIELDS || entry.packed == IN_ZIP64_FIELDS
        || entry.offset == IN_ZIP64_FIELDS)
        return fail(entry.name + " in it is over 2 GB (ZIP64), which Spectra does not read");
    uint8_t header[HEADER_BYTES];
    if (!read_at(entry.offset, header, sizeof(header)) || u32(header) != ENTRY_HEADER)
        return fail(damaged);
    const uint64_t data = entry.offset + HEADER_BYTES + u16(header + 26) + u16(header + 28);
    if (data > file_size_ || entry.packed > file_size_ - data
        || (entry.method == 0 && entry.packed != entry.size))
        return fail(damaged);

    const auto size  = static_cast<size_t>(std::min<uint64_t>(entry.size, want));
    const bool whole = size == entry.size;
    if (std::string why; !limit_.take(size, why))
        return fail(why);
    ByteBuffer unpacked(size);
    if (entry.method == 0)
    {
        // In pieces, so that a cancel does not wait for a slow disk.
        static constexpr size_t PIECE = 16 * 1024 * 1024;
        for (size_t done = 0; done < size;)
        {
            const size_t n = std::min(PIECE, size - done);
            if (!read_at(data + done, unpacked.data.get() + done, n))
                return fail(damaged);
            done += n;
            if (go_on && !go_on(done))
                return fail("Cancelled");
        }
    }
    else
    {
        // The first bytes need no more than the first packed ones: a byte takes up
        // to 15 bits, and the codes of a block come before it.
        const auto packed_size = static_cast<size_t>(
            whole ? entry.packed : std::min<uint64_t>(entry.packed, uint64_t{size} * 2 + 4096));
        ByteBuffer packed(packed_size);
        if (!read_at(data, packed.data.get(), packed_size))
            return fail(damaged);
        using End = InflateResult::End;
        const InflateResult result =
            inflate(packed.bytes(), std::span(unpacked.data.get(), size), go_on);
        if (result.end == End::Stopped)
            return fail("Cancelled");
        if (result.written != size || (whole && result.end != End::Complete))
            return fail(damaged);
    }
    if (whole && crc32(unpacked.bytes()) != entry.crc)
        return fail(damaged);
    out = std::move(unpacked);
    return true;
}

}   // namespace spectra
