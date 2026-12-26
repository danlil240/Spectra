#include "adapters/px4/logs/xz_decoder.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <utility>

// Formats: https://tukaani.org/xz/xz-file-format.txt and the LZMA specification
// (7-zip.org/sdk.html).

namespace spectra::px4
{

namespace
{

// ─── Checksums ───────────────────────────────────────────────────────────

template <typename T>
constexpr std::array<T, 256> crc_table(T polynomial)
{
    std::array<T, 256> table{};
    for (size_t i = 0; i < table.size(); ++i)
    {
        T c = static_cast<T>(i);
        for (int bit = 0; bit < 8; ++bit)
            c = (c & 1u) != 0 ? static_cast<T>((c >> 1) ^ polynomial) : static_cast<T>(c >> 1);
        table[i] = c;
    }
    return table;
}

template <typename T>
T crc(const std::array<T, 256>& table, std::span<const uint8_t> data)
{
    T c = static_cast<T>(~T{0});
    for (const uint8_t b : data)
        c = static_cast<T>(table[static_cast<uint8_t>(c) ^ b] ^ (c >> 8));
    return static_cast<T>(~c);
}

uint32_t crc32(std::span<const uint8_t> data)
{
    static constexpr auto TABLE = crc_table<uint32_t>(0xEDB88320u);
    return crc(TABLE, data);
}

uint64_t crc64(std::span<const uint8_t> data)
{
    static constexpr auto TABLE = crc_table<uint64_t>(0xC96C5795D7870F42ull);
    return crc(TABLE, data);
}

template <typename T>
T little_endian(std::span<const uint8_t> bytes)
{
    T v = 0;
    for (size_t i = 0; i < sizeof(T); ++i)
        v = static_cast<T>(v | (static_cast<T>(bytes[i]) << (8 * i)));
    return v;
}

// ─── LZMA ────────────────────────────────────────────────────────────────

using Prob = uint16_t;

constexpr uint32_t kProbBits = 11;
constexpr Prob     kProbInit = 1u << (kProbBits - 1);
constexpr uint32_t kTop      = 1u << 24;
constexpr size_t   kStates   = 12;
constexpr size_t   kMinMatch = 2;

// Reads bits off one LZMA chunk.  Past its end it gives zeros and remembers that.
class RangeDecoder
{
   public:
    explicit RangeDecoder(std::span<const uint8_t> in) : in_(in)
    {
        ok_ = in_.size() >= 5 && in_[0] == 0;
        if (!ok_)
            return;
        for (size_t i = 1; i < 5; ++i)
            code_ = (code_ << 8) | in_[i];
        pos_ = 5;
    }

    bool ok() const { return ok_; }

    uint32_t bit(Prob& p)
    {
        normalize();
        const uint32_t bound = (range_ >> kProbBits) * p;
        if (code_ < bound)
        {
            range_ = bound;
            p      = static_cast<Prob>(p + (((1u << kProbBits) - p) >> 5));
            return 0;
        }
        range_ -= bound;
        code_ -= bound;
        p = static_cast<Prob>(p - (p >> 5));
        return 1;
    }

    // `count` bits of even probability.
    uint32_t direct(uint32_t count)
    {
        uint32_t v = 0;
        for (; count > 0; --count)
        {
            normalize();
            range_ >>= 1;
            const uint32_t one = code_ >= range_ ? 1 : 0;
            if (one != 0)
                code_ -= range_;
            v = (v << 1) | one;
        }
        return v;
    }

    uint32_t tree(Prob* probs, uint32_t bits)
    {
        uint32_t m = 1;
        for (uint32_t i = 0; i < bits; ++i)
            m = (m << 1) | bit(probs[m]);
        return m - (1u << bits);
    }

    uint32_t reverse_tree(Prob* probs, uint32_t bits)
    {
        uint32_t m = 1;
        uint32_t v = 0;
        for (uint32_t i = 0; i < bits; ++i)
        {
            const uint32_t b = bit(probs[m]);
            m                = (m << 1) | b;
            v |= b << i;
        }
        return v;
    }

    // All of the chunk was read, and it ended where the encoder ended it.
    bool finished()
    {
        normalize();
        return ok_ && pos_ == in_.size() && code_ == 0;
    }

   private:
    void normalize()
    {
        if (range_ >= kTop)
            return;
        range_ <<= 8;
        code_ <<= 8;
        if (pos_ < in_.size())
            code_ |= in_[pos_++];
        else
            ok_ = false;
    }

    std::span<const uint8_t> in_;
    size_t                   pos_{0};
    uint32_t                 range_{0xFFFFFFFFu};
    uint32_t                 code_{0};
    bool                     ok_{false};
};

// The decoder of the LZMA2 data of one block.
class Lzma2Decoder
{
   public:
    Lzma2Decoder(uint64_t dictionary, size_t max_output, std::vector<uint8_t>& out)
        : dictionary_(dictionary), max_output_(max_output), out_(out), start_(out.size())
    {
    }

    // Decodes chunks from `in` until the end marker.  `used` is how many bytes they took.
    bool run(std::span<const uint8_t> in, size_t& used, std::string& error)
    {
        size_t pos = 0;
        while (true)
        {
            if (pos >= in.size())
                return fail(error, "the data ends too early");
            const uint8_t control = in[pos++];
            if (control == 0)
            {
                used = pos;
                return true;
            }
            const bool lzma = control >= 0x80;
            // Bits 5 and 6: 0 goes on, 1 resets the state, 2 has new properties too, and 3
            // starts with an empty dictionary as well.
            const uint32_t reset = lzma ? (control >> 5) & 3u : 0u;
            if (!lzma && control > 2)
                return fail(error, "a damaged chunk");
            if (control == 1 || reset == 3)
            {
                start_           = out_.size();
                have_dictionary_ = true;
                have_properties_ = false;   // they must follow
            }
            if (!have_dictionary_)
                return fail(error, "a damaged chunk");

            const size_t header = lzma ? (reset >= 2 ? 5 : 4) : 2;
            if (in.size() - pos < header)
                return fail(error, "the data ends too early");
            size_t unpacked = (static_cast<size_t>(in[pos]) << 8 | in[pos + 1]) + 1;
            if (lzma)
                unpacked += static_cast<size_t>(control & 0x1Fu) << 16;
            const size_t packed =
                lzma ? (static_cast<size_t>(in[pos + 2]) << 8 | in[pos + 3]) + 1 : unpacked;
            if (reset >= 2 && !set_properties(in[pos + 4]))
                return fail(error, "a damaged chunk");
            pos += header;
            if (in.size() - pos < packed)
                return fail(error, "the data ends too early");
            if (unpacked > max_output_ - out_.size())
                return fail(error, "more data than expected");

            const auto chunk = in.subspan(pos, packed);
            if (!lzma)
                out_.insert(out_.end(), chunk.begin(), chunk.end());
            else
            {
                if (!have_properties_)
                    return fail(error, "a damaged chunk");
                if (reset >= 1)
                    reset_state();
                if (!decode_chunk(chunk, unpacked))
                    return fail(error, "damaged data");
            }
            pos += packed;
        }
    }

   private:
    struct LengthDecoder
    {
        Prob                                choice{kProbInit};
        Prob                                choice2{kProbInit};
        std::array<std::array<Prob, 8>, 16> low{};
        std::array<std::array<Prob, 8>, 16> mid{};
        std::array<Prob, 256>               high{};

        void reset()
        {
            choice = choice2 = kProbInit;
            for (auto& t : low)
                t.fill(kProbInit);
            for (auto& t : mid)
                t.fill(kProbInit);
            high.fill(kProbInit);
        }
        // The length above the shortest one.
        uint32_t decode(RangeDecoder& rc, size_t pos_state)
        {
            if (rc.bit(choice) == 0)
                return rc.tree(low[pos_state].data(), 3);
            if (rc.bit(choice2) == 0)
                return 8 + rc.tree(mid[pos_state].data(), 3);
            return 16 + rc.tree(high.data(), 8);
        }
    };

    static bool fail(std::string& error, const char* why)
    {
        error = why;
        return false;
    }

    bool set_properties(uint8_t props)
    {
        if (props >= 9 * 5 * 5)
            return false;
        lc_ = props % 9u;
        lp_ = props / 9u % 5u;
        pb_ = props / 45u;
        if (lc_ + lp_ > 4)
            return false;
        literal_.resize(size_t{0x300} << (lc_ + lp_));
        have_properties_ = true;
        return true;
    }

    void reset_state()
    {
        state_ = 0;
        reps_.fill(0);
        for (auto* table : {&is_match_, &is_rep0_long_})
            for (auto& t : *table)
                t.fill(kProbInit);
        for (auto* table : {&is_rep_, &is_rep_g0_, &is_rep_g1_, &is_rep_g2_})
            table->fill(kProbInit);
        for (auto& t : distance_slot_)
            t.fill(kProbInit);
        distance_special_.fill(kProbInit);
        distance_align_.fill(kProbInit);
        match_length_.reset();
        rep_length_.reset();
        std::fill(literal_.begin(), literal_.end(), kProbInit);
    }

    // Whether the output holds a byte this far back (0: the last one).
    bool reachable(uint32_t distance) const
    {
        return distance < out_.size() - start_ && distance < dictionary_;
    }

    void decode_literal(RangeDecoder& rc)
    {
        const size_t  done     = out_.size() - start_;
        const uint8_t previous = done > 0 ? out_.back() : uint8_t{0};
        const size_t  context  = ((done & ((size_t{1} << lp_) - 1)) << lc_)
                               + (static_cast<size_t>(previous) >> (8 - lc_));
        Prob*    probs  = literal_.data() + size_t{0x300} * context;
        uint32_t symbol = 1;
        if (state_ >= 7)
        {
            // After a match: the byte the match would go on with is a hint.
            uint32_t hint = out_[out_.size() - reps_[0] - 1];
            while (symbol < 0x100)
            {
                const uint32_t expected = (hint >> 7) & 1u;
                hint <<= 1;
                const uint32_t b = rc.bit(probs[((1 + expected) << 8) + symbol]);
                symbol           = (symbol << 1) | b;
                if (b != expected)
                    break;
            }
        }
        while (symbol < 0x100)
            symbol = (symbol << 1) | rc.bit(probs[symbol]);
        out_.push_back(static_cast<uint8_t>(symbol));
        state_ = state_ < 4 ? 0 : (state_ < 10 ? state_ - 3 : state_ - 6);
    }

    uint32_t decode_distance(RangeDecoder& rc, uint32_t length)
    {
        const uint32_t slot = rc.tree(distance_slot_[std::min<uint32_t>(length, 3)].data(), 6);
        if (slot < 4)
            return slot;
        const uint32_t bits = (slot >> 1) - 1;
        const uint32_t base = (2u | (slot & 1u)) << bits;
        if (slot < 14)
            return base + rc.reverse_tree(distance_special_.data() + base - slot, bits);
        const uint32_t high = rc.direct(bits - 4) << 4;
        return base + high + rc.reverse_tree(distance_align_.data(), 4);
    }

    // One chunk of exactly `unpacked` bytes.  No match goes beyond it.
    bool decode_chunk(std::span<const uint8_t> chunk, size_t unpacked)
    {
        RangeDecoder rc(chunk);
        const size_t end = out_.size() + unpacked;
        while (rc.ok() && out_.size() < end)
        {
            const size_t pos_state = (out_.size() - start_) & ((size_t{1} << pb_) - 1);
            if (rc.bit(is_match_[state_][pos_state]) == 0)
            {
                if (state_ >= 7 && !reachable(reps_[0]))
                    return false;
                decode_literal(rc);
                continue;
            }
            uint32_t length = 0;
            if (rc.bit(is_rep_[state_]) == 0)
            {
                std::shift_right(reps_.begin(), reps_.end(), 1);
                length   = match_length_.decode(rc, pos_state);
                reps_[0] = decode_distance(rc, length);
                state_   = state_ < 7 ? 7 : 10;
            }
            else
            {
                if (rc.bit(is_rep_g0_[state_]) == 0)
                {
                    if (rc.bit(is_rep0_long_[state_][pos_state]) == 0)
                    {
                        if (!reachable(reps_[0]))
                            return false;
                        state_ = state_ < 7 ? 9 : 11;
                        out_.push_back(out_[out_.size() - reps_[0] - 1]);
                        continue;
                    }
                }
                else
                {
                    // One of the older distances, which becomes the newest.
                    size_t which = 1;
                    if (rc.bit(is_rep_g1_[state_]) != 0)
                        which = 2 + rc.bit(is_rep_g2_[state_]);
                    std::rotate(reps_.begin(),
                                reps_.begin() + static_cast<std::ptrdiff_t>(which),
                                reps_.begin() + static_cast<std::ptrdiff_t>(which) + 1);
                }
                length = rep_length_.decode(rc, pos_state);
                state_ = state_ < 7 ? 8 : 11;
            }
            const size_t count = length + kMinMatch;
            if (!rc.ok() || !reachable(reps_[0]) || count > end - out_.size())
                return false;
            for (size_t i = 0; i < count; ++i)   // may overlap what it writes
                out_.push_back(out_[out_.size() - reps_[0] - 1]);
        }
        return out_.size() == end && rc.finished();
    }

    const uint64_t        dictionary_;
    const size_t          max_output_;
    std::vector<uint8_t>& out_;
    size_t                start_;   // of what matches may refer to
    bool                  have_dictionary_{false};
    bool                  have_properties_{false};

    uint32_t                                  lc_{0}, lp_{0}, pb_{0};
    size_t                                    state_{0};
    std::array<uint32_t, 4>                   reps_{};
    std::array<std::array<Prob, 16>, kStates> is_match_{};
    std::array<std::array<Prob, 16>, kStates> is_rep0_long_{};
    std::array<Prob, kStates>                 is_rep_{};
    std::array<Prob, kStates>                 is_rep_g0_{};
    std::array<Prob, kStates>                 is_rep_g1_{};
    std::array<Prob, kStates>                 is_rep_g2_{};
    std::array<std::array<Prob, 64>, 4>       distance_slot_{};
    std::array<Prob, 128>                     distance_special_{};
    std::array<Prob, 16>                      distance_align_{};
    LengthDecoder                             match_length_;
    LengthDecoder                             rep_length_;
    std::vector<Prob>                         literal_;
};

// ─── The container ───────────────────────────────────────────────────────

constexpr std::array<uint8_t, 6> kMagic{0xFD, '7', 'z', 'X', 'Z', 0x00};
constexpr size_t                 kStreamHeader = 12;
constexpr size_t                 kStreamFooter = 12;

class XzReader
{
   public:
    XzReader(std::span<const uint8_t> in, size_t max_output, std::vector<uint8_t>& out)
        : in_(in), max_output_(max_output), out_(out)
    {
    }

    bool run()
    {
        if (!read_header())
            return false;
        while (true)
        {
            if (pos_ >= in_.size())
                return fail("the data ends too early");
            if (in_[pos_] == 0)
                return read_index_and_footer();
            if (!read_block())
                return false;
        }
    }

    const char* error() const { return error_.c_str(); }

   private:
    struct Record
    {
        uint64_t unpadded{0};
        uint64_t unpacked{0};
    };

    bool fail(const char* why)
    {
        error_ = why;
        return false;
    }

    size_t left() const { return in_.size() - pos_; }

    // A number of up to 63 bits, 7 in each byte, before `end`.
    bool read_number(uint64_t& value, size_t end)
    {
        value = 0;
        for (uint32_t i = 0; i < 9 && pos_ < end; ++i)
        {
            const uint8_t b = in_[pos_++];
            value |= static_cast<uint64_t>(b & 0x7Fu) << (7 * i);
            if ((b & 0x80u) == 0)
                return i == 0 || b != 0;
        }
        return false;
    }

    // Zeros up to a multiple of four after `start`.
    bool read_padding(size_t start)
    {
        while ((pos_ - start) % 4 != 0)
            if (pos_ >= in_.size() || in_[pos_++] != 0)
                return false;
        return true;
    }

    bool read_header()
    {
        if (left() < kStreamHeader || !std::equal(kMagic.begin(), kMagic.end(), in_.begin()))
            return fail("not xz data");
        flags_ = in_.subspan(6, 2);
        if (crc32(flags_) != little_endian<uint32_t>(in_.subspan(8, 4)))
            return fail("a damaged header");
        switch (flags_[1])
        {
            case 0:
                check_size_ = 0;
                break;
            case 1:
                check_size_ = 4;
                break;
            case 4:
                check_size_ = 8;
                break;
            default:
                return fail("an unsupported checksum");
        }
        if (flags_[0] != 0)
            return fail("an unsupported format");
        pos_ = kStreamHeader;
        return true;
    }

    bool read_block()
    {
        const size_t start  = pos_;
        const size_t header = (static_cast<size_t>(in_[pos_]) + 1) * 4;
        if (left() < header)
            return fail("the data ends too early");
        const size_t header_end = start + header - 4;
        if (crc32(in_.subspan(start, header - 4))
            != little_endian<uint32_t>(in_.subspan(header_end, 4)))
            return fail("a damaged header");
        const uint8_t flags = in_[start + 1];
        pos_                = start + 2;
        uint64_t   packed   = 0;
        uint64_t   unpacked = 0;
        uint64_t   filter   = 0;
        uint64_t   props    = 0;
        const bool lzma2    = (flags & 0x3Fu) == 0
                           && ((flags & 0x40u) == 0 || read_number(packed, header_end))
                           && ((flags & 0x80u) == 0 || read_number(unpacked, header_end))
                           && read_number(filter, header_end) && filter == 0x21
                           && read_number(props, header_end) && props == 1 && pos_ < header_end;
        if (!lzma2)
            return fail("an unsupported compression");
        const uint8_t dictionary_bits = in_[pos_++];
        if (dictionary_bits > 40
            || std::any_of(in_.begin() + static_cast<std::ptrdiff_t>(pos_),
                           in_.begin() + static_cast<std::ptrdiff_t>(header_end),
                           [](uint8_t b) { return b != 0; }))
            return fail("a damaged header");
        const uint64_t dictionary = dictionary_bits == 40
                                        ? std::numeric_limits<uint32_t>::max()
                                        : static_cast<uint64_t>(2u | (dictionary_bits & 1u))
                                              << (dictionary_bits / 2 + 11);
        pos_                      = start + header;

        const size_t data_start = pos_;
        const size_t out_start  = out_.size();
        size_t       used       = 0;
        if (!Lzma2Decoder(dictionary, max_output_, out_).run(in_.subspan(pos_), used, error_))
            return false;
        pos_ += used;
        const size_t produced = out_.size() - out_start;
        if (((flags & 0x40u) != 0 && packed != used)
            || ((flags & 0x80u) != 0 && unpacked != produced))
            return fail("a block of another length than its header says");
        if (!read_padding(data_start))
            return fail("a damaged block");
        if (left() < check_size_)
            return fail("the data ends too early");
        const auto data  = std::span<const uint8_t>(out_).subspan(out_start);
        const auto check = in_.subspan(pos_, check_size_);
        if ((check_size_ == 4 && crc32(data) != little_endian<uint32_t>(check))
            || (check_size_ == 8 && crc64(data) != little_endian<uint64_t>(check)))
            return fail("a wrong checksum");
        pos_ += check_size_;
        blocks_.push_back({header + used + check_size_, produced});
        return true;
    }

    bool read_index_and_footer()
    {
        const size_t start = pos_++;
        uint64_t     count = 0;
        if (!read_number(count, in_.size()) || count != blocks_.size())
            return fail("a damaged index");
        for (const Record& block : blocks_)
        {
            Record r;
            if (!read_number(r.unpadded, in_.size()) || !read_number(r.unpacked, in_.size())
                || r.unpadded != block.unpadded || r.unpacked != block.unpacked)
                return fail("a damaged index");
        }
        if (!read_padding(start) || left() < 4 + kStreamFooter)
            return fail("a damaged index");
        const size_t size = pos_ - start;
        if (crc32(in_.subspan(start, size)) != little_endian<uint32_t>(in_.subspan(pos_, 4)))
            return fail("a damaged index");
        pos_ += 4;

        const auto footer = in_.subspan(pos_, kStreamFooter);
        if (crc32(footer.subspan(4, 6)) != little_endian<uint32_t>(footer)
            || (uint64_t{little_endian<uint32_t>(footer.subspan(4, 4))} + 1) * 4 != size + 4
            || !std::equal(flags_.begin(), flags_.end(), footer.begin() + 8) || footer[10] != 'Y'
            || footer[11] != 'Z')
            return fail("a damaged end");
        pos_ += kStreamFooter;
        // A second stream would be left out without a word.
        if (std::any_of(in_.begin() + static_cast<std::ptrdiff_t>(pos_),
                        in_.end(),
                        [](uint8_t b) { return b != 0; }))
            return fail("more than one stream");
        return true;
    }

    std::span<const uint8_t> in_;
    const size_t             max_output_;
    std::vector<uint8_t>&    out_;
    size_t                   pos_{0};
    std::span<const uint8_t> flags_;
    size_t                   check_size_{0};
    std::vector<Record>      blocks_;
    std::string              error_;
};

}   // namespace

bool xz_decompress(std::span<const uint8_t> in,
                   size_t                   max_output,
                   std::vector<uint8_t>&    out,
                   std::string&             error)
{
    out.clear();
    error.clear();
    std::vector<uint8_t> decoded;
    XzReader             reader(in, max_output, decoded);
    if (!reader.run())
    {
        error = reader.error();
        return false;
    }
    out = std::move(decoded);
    return true;
}

}   // namespace spectra::px4
