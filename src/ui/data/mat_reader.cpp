// mat_reader.cpp — variables saved by MATLAB and Octave as version 5, 6 or 7:
// matrices of numbers, and those in a struct, by their name.

#include <algorithm>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "ui/data/array_table.hpp"

namespace spectra
{

namespace
{

using Kind  = TableArray::Kind;
using Bytes = std::span<const uint8_t>;

constexpr size_t           FILE_HEADER = 128;
constexpr const char*      DAMAGED     = "It is damaged or not complete";
constexpr std::string_view ARRAYS_ONLY =
    "a table, date or other object: save its columns as arrays";

enum DataType : uint32_t
{
    INT8       = 1,
    UINT8      = 2,
    INT16      = 3,
    UINT16     = 4,
    INT32      = 5,
    UINT32     = 6,
    SINGLE     = 7,
    DOUBLE     = 9,
    INT64      = 12,
    UINT64     = 13,
    MATRIX     = 14,
    COMPRESSED = 15,
};

enum MatrixClass : uint8_t
{
    CELL       = 1,
    STRUCT     = 2,
    OBJECT     = 3,
    CHARACTERS = 4,
    SPARSE     = 5,
    FIRST_REAL = 6,    // double
    LAST_REAL  = 15,   // uint64
};

// A piece of a matrix: its type, and where its bytes are.
struct Element
{
    uint32_t type  = 0;
    size_t   begin = 0;
    size_t   size  = 0;
    size_t   next  = 0;
};

// A cut of a matrix element, whose bytes may not all be there yet: `whole` is how
// long it is in the end.
class Matrix
{
   public:
    Matrix(Bytes bytes, size_t whole, bool big_endian)
        : bytes_(bytes), whole_(whole), big_endian_(big_endian)
    {
    }

    uint32_t u32(size_t at) const
    {
        uint32_t value = 0;
        for (size_t i = 0; i < 4; ++i)
            value |= static_cast<uint32_t>(bytes_[at + i]) << (8 * (big_endian_ ? 3 - i : i));
        return value;
    }
    bool has(size_t at, size_t n) const { return at <= bytes_.size() && n <= bytes_.size() - at; }
    // The element at a place; nothing when it is not one, or its tag is not there.
    std::optional<Element> element(size_t at) const
    {
        if (!has(at, 8))
            return std::nullopt;
        Element out;
        out.type = u32(at);
        // Up to four bytes stand in the tag itself.
        if (const uint32_t small = out.type >> 16; small != 0)
        {
            out.type &= 0xFFFF;
            out.begin = at + 4;
            out.size  = small;
            out.next  = at + 8;
            return small <= 4 ? std::optional(out) : std::nullopt;
        }
        out.begin = at + 8;
        out.size  = u32(at + 4);
        if (out.size > whole_ || out.begin > whole_ - out.size)
            return std::nullopt;
        out.next = std::min(whole_, out.begin + (out.size + 7) / 8 * 8);
        return out;
    }
    std::string text(const Element& e) const
    {
        const auto* chars = reinterpret_cast<const char*>(bytes_.data() + e.begin);
        return has(e.begin, e.size) ? std::string(chars, e.size) : std::string();
    }
    Bytes  bytes() const { return bytes_; }
    size_t whole() const { return whole_; }
    bool   big_endian() const { return big_endian_; }

   private:
    Bytes  bytes_;
    size_t whole_;
    bool   big_endian_;
};

// How numbers are stored, which may be shorter than their class: 1, 2, 3 of a
// double array as bytes.
bool set_storage(TableArray& a, uint32_t type)
{
    switch (type)
    {
        case INT8:
        case INT16:
        case INT32:
        case INT64:
            a.kind = Kind::Integer;
            break;
        case UINT8:
        case UINT16:
        case UINT32:
        case UINT64:
            a.kind = Kind::Unsigned;
            break;
        case SINGLE:
        case DOUBLE:
            a.kind = Kind::Real;
            break;
        default:
            return false;
    }
    a.bytes = type == INT8 || type == UINT8                                              ? 1
              : type == INT16 || type == UINT16                                          ? 2
              : type == INT32 || type == UINT32 || type == static_cast<uint32_t>(SINGLE) ? 4
                                                                                         : 8;
    return true;
}

struct Found
{
    std::vector<TableArray>  arrays;
    std::vector<std::string> left_out;
};

enum class Read : uint8_t
{
    Done,
    NeedsAll,   // a struct, whose fields lie one after another
    Damaged,
};

// Adds the arrays of the matrix whose content is `at`..`end` in `m`.  A field of
// a struct has its name in `field` ("run.imu.gyro"), and is so many structs deep.
Read add_matrix(const Matrix&      m,
                size_t             at,
                size_t             end,
                const std::string* field,
                size_t             source,
                Found&             out,
                int                depth = 0)
{
    const auto flags = m.element(at);
    if (!flags || flags->type != UINT32 || flags->size != 8 || !m.has(flags->begin, 8))
        return Read::Damaged;
    const uint32_t bits       = m.u32(flags->begin);
    const auto     kind       = static_cast<uint8_t>(bits & 0xFF);
    const bool     is_complex = (bits & 0x800) != 0;

    const auto shape = m.element(flags->next);
    if (!shape)
        return Read::Damaged;
    if (kind == 0 || kind > LAST_REAL)
    {
        // Objects of newer classes: their name comes at once.
        const std::string name = field ? *field : m.text(*shape);
        if (!name.empty())
            out.left_out.push_back(name + " (" + std::string(ARRAYS_ONLY) + ")");
        return Read::Done;
    }
    static constexpr size_t MOST_DIMENSIONS = 32;
    if (shape->type != INT32 || shape->size < 8 || shape->size > MOST_DIMENSIONS * 4
        || !m.has(shape->begin, shape->size))
        return Read::Damaged;
    std::vector<size_t> dims;
    size_t              count = 1;
    for (size_t i = 0; i + 4 <= shape->size; i += 4)
    {
        dims.push_back(m.u32(shape->begin + i));
        if (!multiply(count, dims.back(), count))
            return Read::Damaged;
    }
    const auto called = m.element(shape->next);
    if (!called || !m.has(called->begin, called->size))
        return Read::Damaged;
    const std::string name = field ? *field : m.text(*called);
    // Without a name: what MATLAB keeps about the objects in the file.
    if (name.empty())
        return Read::Done;
    const auto leave = [&](const std::string& what)
    {
        out.left_out.push_back(name + " (" + what + ")");
        return Read::Done;
    };

    if (kind == STRUCT)
    {
        static constexpr int DEEPEST = 8;
        if (depth == DEEPEST)
            return leave("a struct in too many others");
        if (count != 1)
            return leave("an array of structs");
        if (m.bytes().size() < m.whole())
            return Read::NeedsAll;
        const auto length = m.element(called->next);
        if (!length || length->type != INT32 || length->size != 4 || !m.has(length->begin, 4))
            return Read::Damaged;
        const auto names = m.element(length->next);
        const auto each  = static_cast<size_t>(m.u32(length->begin));
        if (!names || each == 0 || each > 4096 || !m.has(names->begin, names->size))
            return Read::Damaged;
        const std::string all = m.text(*names);
        size_t            pos = names->next;
        for (size_t i = 0; i + each <= all.size(); i += each)
        {
            const std::string inner =
                name + "." + all.substr(i, std::min(all.substr(i, each).find('\0'), each));
            const auto value = m.element(pos);
            if (!value || value->type != MATRIX || value->begin + value->size > end)
                return Read::Damaged;
            if (value->size == 0)
                out.left_out.push_back(inner + " (empty)");
            else if (add_matrix(m,
                                value->begin,
                                value->begin + value->size,
                                &inner,
                                source,
                                out,
                                depth + 1)
                     == Read::Damaged)
                return Read::Damaged;
            pos = value->next;
        }
        return Read::Done;
    }
    if (kind == CHARACTERS)
        return leave("text");
    if (kind == CELL)
        return leave("a cell array");
    if (kind == SPARSE)
        return leave("a sparse matrix");
    if (kind < FIRST_REAL)
        return leave(std::string(ARRAYS_ONLY));
    if (count == 0)
        return leave("empty");
    std::erase(dims, size_t{1});
    if (dims.size() > 2)
        return leave(std::to_string(dims.size()) + " dimensions");

    size_t pos = called->next;
    for (int part = 0; part < (is_complex ? 2 : 1); ++part)
    {
        const auto data = m.element(pos);
        TableArray a{.name       = name,
                     .suffix     = !is_complex ? ""
                                   : part == 0 ? ".real"
                                               : ".imag",
                     .big_endian = m.big_endian(),
                     .source     = source};
        size_t     bytes = 0;
        // The imaginary numbers may be behind the bytes that were read.
        if (!data && part == 1 && m.bytes().size() < m.whole())
            return Read::NeedsAll;
        if (!data || !set_storage(a, data->type) || !multiply(count, a.bytes, bytes)
            || bytes > data->size || data->begin + data->size > end)
            return Read::Damaged;
        a.offset   = data->begin;
        a.row_step = a.bytes;
        if (!dims.empty())
            a.rows = dims[0];
        if (dims.size() == 2)
        {
            a.cols     = dims[1];
            a.col_step = a.rows * a.bytes;
            a.vector   = false;
        }
        out.arrays.push_back(std::move(a));
        pos = data->next;
    }
    return Read::Done;
}

// One variable of the file.
struct Variable
{
    uint64_t offset     = 0;   // of its tag, or its compressed bytes, in the file
    uint64_t size       = 0;   // in the file
    size_t   whole      = 0;   // of the tag and what follows it
    bool     compressed = false;
};

class MatFile
{
   public:
    MatFile(const std::string& path, const TableRead& how)
        : file_(path, std::ios::binary), how_(how)
    {
        std::error_code ec;
        size_  = std::filesystem::file_size(path, ec);
        limit_ = UnpackLimit(size_);
    }

    // Finds the variables.  "" or what is wrong.
    std::string open(Found& found)
    {
        uint8_t header[FILE_HEADER];
        if (!read_at(0, header, sizeof(header)))
            return DAMAGED;
        big_endian_ = header[126] == 'M';
        for (uint64_t at = FILE_HEADER; size_ - at >= 8;)
        {
            if (how_.stopped())
                return "Cancelled";
            uint8_t tag[8];
            if (!read_at(at, tag, sizeof(tag)))
                return DAMAGED;
            const Matrix   m(tag, sizeof(tag), big_endian_);
            const uint32_t type = m.u32(0);
            const uint64_t size = m.u32(4);
            if ((type != MATRIX && type != COMPRESSED) || size > size_ - at - 8)
                return DAMAGED;
            Variable v{.offset = at, .size = size + 8, .whole = static_cast<size_t>(size + 8)};
            if (type == COMPRESSED)
                v = {.offset = at + 8, .size = size, .compressed = true};
            if (std::string why = add_variable(v, found); !why.empty())
                return why;
            at += 8 + size;
        }
        return "";
    }

    bool read(size_t                             source,
              size_t                             want,
              const std::function<bool(size_t)>& go_on,
              ByteBuffer&                        out,
              std::string&                       error)
    {
        const Variable& v = variables_[source];
        want              = std::min(want, v.whole);
        // The numbers of a struct were already unpacked to find them.
        if (kept_source_ == source && want < kept_.size / 2)
        {
            out = ByteBuffer(want);
            std::memcpy(out.data.get(), kept_.data.get(), want);
            return true;
        }
        if (kept_source_ == source && kept_.size >= want)
        {
            out          = std::move(kept_);
            kept_source_ = NONE;
            return true;
        }
        if (!v.compressed)
        {
            ByteBuffer bytes(want);
            if (!read_at(v.offset, bytes.data.get(), want, go_on))
            {
                error = DAMAGED;
                return false;
            }
            out = std::move(bytes);
            return true;
        }
        if (!limit_.take(want, error))
            return false;
        // The first bytes need no more than the first packed ones.
        const auto packed_size =
            static_cast<size_t>(std::min<uint64_t>(v.size, uint64_t{want} * 2 + 4096));
        ByteBuffer packed(want == v.whole ? static_cast<size_t>(v.size) : packed_size);
        ByteBuffer bytes(want);
        if (!read_at(v.offset, packed.data.get(), packed.size))
        {
            error = DAMAGED;
            return false;
        }
        const InflateResult result =
            zlib_inflate(packed.bytes(), std::span(bytes.data.get(), bytes.size), go_on);
        if (result.written != want
            || (want == v.whole && result.end != InflateResult::End::Complete))
        {
            error = DAMAGED;
            return false;
        }
        out = std::move(bytes);
        return true;
    }

   private:
    static constexpr size_t NONE = static_cast<size_t>(-1);

    bool read_at(uint64_t                           offset,
                 uint8_t*                           to,
                 size_t                             bytes,
                 const std::function<bool(size_t)>& go_on = {})
    {
        static constexpr size_t PIECE = 16 * 1024 * 1024;
        if (offset > size_ || bytes > size_ - offset)
            return false;
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset));
        for (size_t done = 0; done < bytes;)
        {
            const size_t n = std::min(PIECE, bytes - done);
            if (!file_.read(reinterpret_cast<char*>(to) + done, static_cast<std::streamsize>(n)))
                return false;
            done += n;
            if (go_on && !go_on(done))
                return false;
        }
        return true;
    }

    std::string add_variable(Variable v, Found& found)
    {
        static constexpr size_t HEAD = 4096;   // the names and sizes of an array
        if (v.compressed)
        {
            uint8_t              tag[8];
            std::vector<uint8_t> packed(static_cast<size_t>(std::min<uint64_t>(v.size, HEAD)));
            if (!read_at(v.offset, packed.data(), packed.size())
                || zlib_inflate(packed, tag).written != sizeof(tag))
                return DAMAGED;
            const Matrix m(tag, sizeof(tag), big_endian_);
            if (m.u32(0) != MATRIX)
                return DAMAGED;
            if constexpr (sizeof(size_t) == 4)
                if (m.u32(4) > std::numeric_limits<uint32_t>::max() - 8)
                    return DAMAGED;
            v.whole = static_cast<size_t>(m.u32(4)) + 8;
        }
        const size_t source = variables_.size();
        variables_.push_back(v);
        for (size_t want = std::min(HEAD, v.whole);; want = v.whole)
        {
            ByteBuffer  bytes;
            std::string error;
            if (!read(source, want, [&](size_t) { return !how_.stopped(); }, bytes, error))
                return how_.stopped() ? "Cancelled" : error;
            const Matrix m(bytes.bytes(), v.whole, big_endian_);
            Found        here;
            const Read   result = add_matrix(m, 8, v.whole, nullptr, source, here);
            if (result == Read::Damaged || (result == Read::NeedsAll && want == v.whole))
                return DAMAGED;
            if (result == Read::NeedsAll)
                continue;
            std::ranges::move(here.arrays, std::back_inserter(found.arrays));
            std::ranges::move(here.left_out, std::back_inserter(found.left_out));
            if (want == v.whole && v.whole > HEAD)
            {
                kept_        = std::move(bytes);
                kept_source_ = source;
            }
            return "";
        }
    }

    std::ifstream         file_;
    const TableRead&      how_;
    uint64_t              size_       = 0;
    bool                  big_endian_ = false;
    std::vector<Variable> variables_;
    UnpackLimit           limit_;
    ByteBuffer            kept_;
    size_t                kept_source_ = NONE;
};

}   // namespace

CsvData read_mat(const std::string& path, const TableRead& how)
{
    MatFile     file(path, how);
    Found       found;
    std::string error = file.open(found);
    if (!error.empty())
        return table_error(std::move(error));
    return table_of_arrays(
        std::move(found.arrays),
        std::move(found.left_out),
        ArrayNames::Matlab,
        [&](size_t                             source,
            size_t                             want,
            const std::function<bool(size_t)>& go_on,
            ByteBuffer&                        out,
            std::string& why) { return file.read(source, want, go_on, out, why); },
        how);
}

}   // namespace spectra
