#pragma once

// utf8.hpp — UTF-8 validation, the Windows-1252 fallback for text that is
// not UTF-8 (CSV files saved by Excel or older tools: "Temp \xB0C"), and UTF-16.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace spectra
{

// Length of the well-formed UTF-8 sequence starting at s[i] (1..4), 0 when the
// bytes there are not valid UTF-8 (stray continuation byte, truncated or
// overlong sequence, surrogate, or above U+10FFFF).
inline size_t utf8_sequence_length(std::string_view s, size_t i)
{
    const auto          byte = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c    = byte(i);
    if (c < 0x80)
        return 1;
    // Lead byte: sequence length and the range of the first continuation
    // byte (narrower after E0, ED, F0, F4: no overlongs, surrogates or
    // code points above U+10FFFF).
    size_t        len = 0;
    unsigned char lo  = 0x80;
    unsigned char hi  = 0xBF;
    if (c >= 0xC2 && c <= 0xDF)
    {
        len = 2;
    }
    else if (c >= 0xE0 && c <= 0xEF)
    {
        len = 3;
        if (c == 0xE0)
            lo = 0xA0;
        if (c == 0xED)
            hi = 0x9F;
    }
    else if (c >= 0xF0 && c <= 0xF4)
    {
        len = 4;
        if (c == 0xF0)
            lo = 0x90;
        if (c == 0xF4)
            hi = 0x8F;
    }
    else
    {
        return 0;
    }
    if (i + len > s.size())
        return 0;
    if (byte(i + 1) < lo || byte(i + 1) > hi)
        return 0;
    for (size_t k = 2; k < len; ++k)
    {
        if (byte(i + k) < 0x80 || byte(i + k) > 0xBF)
            return 0;
    }
    return len;
}

inline bool utf8_valid(std::string_view s)
{
    for (size_t i = 0; i < s.size();)
    {
        // Eight characters at a time while they are ASCII.
        std::uint64_t bytes = 0;
        if (i + sizeof(bytes) <= s.size())
        {
            std::memcpy(&bytes, s.data() + i, sizeof(bytes));
            if ((bytes & 0x8080808080808080u) == 0)
            {
                i += sizeof(bytes);
                continue;
            }
        }
        const size_t n = utf8_sequence_length(s, i);
        if (n == 0)
            return false;
        i += n;
    }
    return true;
}

inline void utf8_append(std::string& out, uint32_t cp)
{
    if (cp < 0x80)
    {
        out += static_cast<char>(cp);
    }
    else if (cp < 0x800)
    {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// UTF-16 text (without its byte order mark) as UTF-8.  Half a surrogate pair
// maps to U+FFFD, and an odd last byte is left out.
inline std::string utf16_to_utf8(std::string_view s, bool big_endian)
{
    const auto unit = [&](size_t i) -> uint32_t
    {
        const auto a = static_cast<unsigned char>(s[i]);
        const auto b = static_cast<unsigned char>(s[i + 1]);
        return static_cast<uint32_t>(big_endian ? (a << 8) | b : (b << 8) | a);
    };
    std::string out;
    out.reserve(s.size() / 2 + s.size() / 16);
    for (size_t i = 0; i + 1 < s.size(); i += 2)
    {
        uint32_t cp = unit(i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < s.size() && (unit(i + 2) & 0xFC00) == 0xDC00)
        {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (unit(i + 2) - 0xDC00);
            i += 2;
        }
        else if (cp >= 0xD800 && cp < 0xE000)
        {
            cp = 0xFFFD;
        }
        utf8_append(out, cp);
    }
    return out;
}

// Text in Windows-1252 (a superset of ISO-8859-1 for printable text) as
// UTF-8.  The five bytes 1252 leaves undefined map to U+FFFD.
inline std::string cp1252_to_utf8(std::string_view s)
{
    static constexpr uint16_t HIGH[32] = {
        0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
    };
    std::string out;
    out.reserve(s.size() + s.size() / 8);
    for (char ch : s)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80)
            out += ch;
        else if (c < 0xA0)
            utf8_append(out, HIGH[c - 0x80]);
        else
            utf8_append(out, c);
    }
    return out;
}

}   // namespace spectra
