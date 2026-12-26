#include "io/inflate.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace spectra
{

namespace
{

// The bits of the stream, first the lowest of each byte.
class BitReader
{
   public:
    explicit BitReader(std::span<const uint8_t> in) : next_(in.data()), end_(in.data() + in.size())
    {
    }

    // At least 56 bits are there after it; zeros follow the last byte.
    void fill()
    {
        if (end_ - next_ >= 8)
        {
            uint64_t word = 0;
            if constexpr (std::endian::native == std::endian::little)
                std::memcpy(&word, next_, sizeof(word));
            else
                for (int i = 0; i < 8; ++i)
                    word |= static_cast<uint64_t>(next_[i]) << (8 * i);
            bits_ |= word << count_;
            next_ += (63 - count_) >> 3;
            count_ |= 56;
            return;
        }
        while (count_ <= 56)
        {
            if (next_ < end_)
                bits_ |= static_cast<uint64_t>(*next_++) << count_;
            else
                ++missing_;
            count_ += 8;
        }
    }
    uint32_t peek(int n) const { return static_cast<uint32_t>(bits_ & ((uint64_t{1} << n) - 1)); }
    void     skip(int n)
    {
        bits_ >>= n;
        count_ -= n;
    }
    uint32_t take(int n)
    {
        const uint32_t value = peek(n);
        skip(n);
        return value;
    }
    // True when bits after the last byte were used.
    bool past_end() const { return missing_ > 0 && static_cast<size_t>(count_) < missing_ * 8; }

    // Drops the rest of the byte that is being read, and gives the bytes after it.
    std::span<const uint8_t> whole_bytes()
    {
        const size_t unread = static_cast<size_t>(count_ / 8);
        const size_t real   = unread - std::min(unread, missing_);
        next_ -= real;
        bits_    = 0;
        count_   = 0;
        missing_ = 0;
        return {next_, end_};
    }
    void skip_bytes(size_t n) { next_ += n; }

   private:
    const uint8_t* next_;
    const uint8_t* end_;
    uint64_t       bits_    = 0;
    int            count_   = 0;
    size_t         missing_ = 0;   // zero bytes that were added behind the end
};

class Huffman
{
   public:
    // False when the lengths make no code.  One code alone may leave others out.
    bool build(std::span<const uint8_t> lengths)
    {
        count_.fill(0);
        for (const uint8_t n : lengths)
            ++count_[n];
        const size_t used = lengths.size() - count_[0];
        count_[0]         = 0;
        int left          = 1;
        for (int n = 1; n <= MAX_BITS; ++n)
        {
            left = left * 2 - count_[static_cast<size_t>(n)];
            if (left < 0)
                return false;
        }
        if (left > 0 && (used > 1 || (used == 1 && count_[1] != 1)))
            return false;

        std::array<uint16_t, MAX_BITS + 2> offset{};
        std::array<uint32_t, MAX_BITS + 2> code{};
        for (size_t n = 1; n <= MAX_BITS; ++n)
        {
            offset[n + 1] = static_cast<uint16_t>(offset[n] + count_[n]);
            code[n + 1]   = (code[n] + count_[n]) << 1;
        }
        fast_.fill(0);
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol)
        {
            const size_t n = lengths[symbol];
            if (n == 0)
                continue;
            symbols_[offset[n]++] = static_cast<uint16_t>(symbol);
            const uint32_t c      = code[n]++;
            if (n > FAST_BITS)
                continue;
            uint32_t reversed = 0;
            for (size_t i = 0; i < n; ++i)
                reversed |= ((c >> i) & 1u) << (n - 1 - i);
            for (uint32_t i = reversed; i < fast_.size(); i += 1u << n)
                fast_[i] = static_cast<uint16_t>(symbol << 4 | n);
        }
        return true;
    }

    // The next symbol, or -1.  Takes up to 15 bits.
    int decode(BitReader& in) const
    {
        if (const uint16_t entry = fast_[in.peek(FAST_BITS)]; entry != 0)
        {
            in.skip(entry & 15);
            return entry >> 4;
        }
        const uint32_t bits  = in.peek(MAX_BITS);
        int            code  = 0;
        int            first = 0;
        int            index = 0;
        for (int n = 1; n <= MAX_BITS; ++n)
        {
            const int count = count_[static_cast<size_t>(n)];
            code |= static_cast<int>((bits >> (n - 1)) & 1u);
            if (code - count < first)
            {
                in.skip(n);
                return symbols_[static_cast<size_t>(index + code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

   private:
    static constexpr int MAX_BITS  = 15;
    static constexpr int FAST_BITS = 10;

    std::array<uint16_t, MAX_BITS + 1>   count_{};     // codes of each length
    std::array<uint16_t, 288>            symbols_{};   // in the order of their codes
    std::array<uint16_t, 1 << FAST_BITS> fast_{};      // symbol and length of short codes
};

constexpr std::array<uint16_t, 29> LENGTHS     = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                                  15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                                  67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<uint8_t, 29>  LENGTH_BITS = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                  2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<uint16_t, 30> DISTANCES   = {
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<uint8_t, 30> DISTANCE_BITS = {0, 0, 0,  0,  1,  1,  2,  2,  3,  3,
                                                   4, 4, 5,  5,  6,  6,  7,  7,  8,  8,
                                                   9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// The codes of a block that brings its own.
bool read_codes(BitReader& in, Huffman& literals, Huffman& distances)
{
    in.fill();
    const size_t n_literals  = in.take(5) + 257;
    const size_t n_distances = in.take(5) + 1;
    const size_t n_lengths   = in.take(4) + 4;
    if (n_literals > 286 || n_distances > 30)
        return false;
    static constexpr std::array<uint8_t, 19> ORDER =
        {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::array<uint8_t, 320> lengths{};
    for (size_t i = 0; i < n_lengths; ++i)
    {
        in.fill();
        lengths[ORDER[i]] = static_cast<uint8_t>(in.take(3));
    }
    Huffman of_lengths;
    if (!of_lengths.build(std::span(lengths).first(19)))
        return false;
    lengths.fill(0);
    for (size_t i = 0; i < n_literals + n_distances;)
    {
        in.fill();
        const int symbol = of_lengths.decode(in);
        if (symbol < 0 || in.past_end())
            return false;
        if (symbol < 16)
        {
            lengths[i++] = static_cast<uint8_t>(symbol);
            continue;
        }
        if (symbol == 16 && i == 0)
            return false;
        const uint8_t value  = symbol == 16 ? lengths[i - 1] : uint8_t{0};
        const size_t  repeat = symbol == 16   ? 3 + in.take(2)
                               : symbol == 17 ? 3 + in.take(3)
                                              : 11 + in.take(7);
        if (i + repeat > n_literals + n_distances)
            return false;
        std::fill_n(lengths.begin() + static_cast<std::ptrdiff_t>(i), repeat, value);
        i += repeat;
    }
    return lengths[256] != 0 && literals.build(std::span(lengths).first(n_literals))
           && distances.build(std::span(lengths).subspan(n_literals, n_distances));
}

void copy_match(uint8_t* to, size_t distance, size_t length)
{
    const uint8_t* from = to - distance;
    if (distance >= length)
        std::memcpy(to, from, length);
    else if (distance == 1)
        std::memset(to, *from, length);
    else
        for (size_t i = 0; i < length; ++i)
            to[i] = from[i];
}

constexpr std::array<std::array<uint32_t, 256>, 8> make_crc_tables()
{
    std::array<std::array<uint32_t, 256>, 8> tables{};
    for (uint32_t i = 0; i < 256; ++i)
    {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k)
            c = (c & 1u) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        tables[0][i] = c;
    }
    for (size_t t = 1; t < 8; ++t)
        for (size_t i = 0; i < 256; ++i)
            tables[t][i] = tables[0][tables[t - 1][i] & 0xFFu] ^ (tables[t - 1][i] >> 8);
    return tables;
}

uint32_t adler32(std::span<const uint8_t> bytes)
{
    uint32_t a = 1;
    uint32_t b = 0;
    while (!bytes.empty())
    {
        // As many as fit in 32 bits before the remainder is taken.
        const auto part = bytes.first(std::min<size_t>(bytes.size(), 5552));
        for (const uint8_t byte : part)
        {
            a += byte;
            b += a;
        }
        a %= 65521;
        b %= 65521;
        bytes = bytes.subspan(part.size());
    }
    return (b << 16) | a;
}

std::string size_text(uint64_t bytes)
{
    static constexpr uint64_t MB = 1024 * 1024;
    return bytes >= 1024 * MB ? std::to_string(bytes / (1024 * MB)) + " GB"
           : bytes >= MB      ? std::to_string(bytes / MB) + " MB"
                              : std::to_string(bytes / 1024) + " KB";
}

}   // namespace

InflateResult inflate(std::span<const uint8_t>           in,
                      std::span<uint8_t>                 out,
                      const std::function<bool(size_t)>& go_on)
{
    using End                            = InflateResult::End;
    static constexpr size_t REPORT_EVERY = 1024 * 1024;
    BitReader               bits(in);
    Huffman                 literals;
    Huffman                 distances;
    size_t                  written  = 0;
    size_t                  reported = 0;
    for (bool last = false; !last;)
    {
        if (go_on && written - reported >= REPORT_EVERY)
        {
            reported = written;
            if (!go_on(written))
                return {End::Stopped, written, 0};
        }
        bits.fill();
        last                = bits.take(1) != 0;
        const uint32_t type = bits.take(2);
        if (type == 0)
        {
            const auto rest = bits.whole_bytes();
            if (rest.size() < 4)
                return {End::Damaged, written, 0};
            const size_t length = static_cast<size_t>(rest[0] | (rest[1] << 8));
            const size_t check  = static_cast<size_t>(rest[2] | (rest[3] << 8));
            if ((length ^ check) != 0xFFFF)
                return {End::Damaged, written, 0};
            const size_t there = std::min(length, rest.size() - 4);
            const size_t fits  = std::min(there, out.size() - written);
            if (fits > 0)
                std::memcpy(out.data() + written, rest.data() + 4, fits);
            written += fits;
            if (fits < there)
                return {End::Full, written, 0};
            if (there < length)
                return {End::Damaged, written, 0};
            bits.skip_bytes(4 + length);
            continue;
        }
        if (type == 1)
        {
            std::array<uint8_t, 288> lengths{};
            std::fill_n(lengths.begin(), 144, uint8_t{8});
            std::fill_n(lengths.begin() + 144, 112, uint8_t{9});
            std::fill_n(lengths.begin() + 256, 24, uint8_t{7});
            std::fill_n(lengths.begin() + 280, 8, uint8_t{8});
            std::array<uint8_t, 32> of_distances{};
            of_distances.fill(5);
            literals.build(lengths);
            distances.build(of_distances);
        }
        else if (type != 2 || !read_codes(bits, literals, distances))
        {
            return {End::Damaged, written, 0};
        }
        while (true)
        {
            bits.fill();
            const int symbol = literals.decode(bits);
            if (symbol < 0 || symbol > 285 || bits.past_end())
                return {End::Damaged, written, 0};
            if (symbol == 256)
                break;
            if (symbol < 256)
            {
                if (written == out.size())
                    return {End::Full, written, 0};
                out[written++] = static_cast<uint8_t>(symbol);
                continue;
            }
            const auto   l        = static_cast<size_t>(symbol - 257);
            const size_t length   = LENGTHS[l] + bits.take(LENGTH_BITS[l]);
            const int    d        = distances.decode(bits);
            const size_t distance = d < 0 || d > 29
                                        ? 0
                                        : DISTANCES[static_cast<size_t>(d)]
                                              + bits.take(DISTANCE_BITS[static_cast<size_t>(d)]);
            if (distance == 0 || distance > written || bits.past_end())
                return {End::Damaged, written, 0};
            const size_t fits = std::min(length, out.size() - written);
            if (fits > 0)
                copy_match(out.data() + written, distance, fits);
            written += fits;
            if (fits < length)
                return {End::Full, written, 0};
        }
    }
    return {End::Complete, written, in.size() - bits.whole_bytes().size()};
}

InflateResult zlib_inflate(std::span<const uint8_t>           in,
                           std::span<uint8_t>                 out,
                           const std::function<bool(size_t)>& go_on)
{
    // Method 8, a checked header, and no dictionary.
    if (in.size() < 2 || (in[0] & 15) != 8 || (in[0] * 256 + in[1]) % 31 != 0
        || (in[1] & 0x20) != 0)
        return {};
    InflateResult result = inflate(in.subspan(2), out, go_on);
    if (result.end != InflateResult::End::Complete)
        return result;
    const auto after = in.subspan(2 + result.read);
    uint32_t   sum   = 0;
    for (size_t i = 0; i < 4 && i < after.size(); ++i)
        sum = (sum << 8) | after[i];
    if (after.size() < 4 || sum != adler32(out.first(result.written)))
        result.end = InflateResult::End::Damaged;
    result.read += 6;
    return result;
}

uint32_t crc32(std::span<const uint8_t> bytes)
{
    static constexpr auto TABLES = make_crc_tables();
    uint32_t              crc    = 0xFFFFFFFFu;
    const uint8_t*        p      = bytes.data();
    size_t                left   = bytes.size();
    for (; left >= 8; left -= 8, p += 8)
    {
        crc ^= static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8
               | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
        crc = TABLES[7][crc & 0xFFu] ^ TABLES[6][(crc >> 8) & 0xFFu]
              ^ TABLES[5][(crc >> 16) & 0xFFu] ^ TABLES[4][crc >> 24] ^ TABLES[3][p[4]]
              ^ TABLES[2][p[5]] ^ TABLES[1][p[6]] ^ TABLES[0][p[7]];
    }
    for (; left > 0; --left, ++p)
        crc = TABLES[0][(crc ^ *p) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

bool UnpackLimit::take(uint64_t bytes, std::string& error)
{
    unpacked_ += bytes;
    if (unpacked_ <= FREE || (unpacked_ / MAX_RATIO <= file_size_ && unpacked_ <= MAX))
        return true;
    error = "It is too large, or made to fill the memory: its " + size_text(file_size_)
            + " unpack to " + size_text(unpacked_) + " or more";
    return false;
}

}   // namespace spectra
