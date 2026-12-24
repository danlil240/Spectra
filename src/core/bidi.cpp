#include "core/bidi.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/utf8.hpp"

namespace spectra
{

namespace
{

enum class Dir : std::uint8_t
{
    Left,
    Right,
    Number,
    Neutral,
    Mark,   // drawn on the letter before it
};

struct Glyph
{
    std::size_t   at;   // bytes [at, at + size) of the text
    std::size_t   size;
    std::uint32_t cp;
    Dir           dir;
    int           level = 0;
};

bool in(std::uint32_t cp, std::uint32_t first, std::uint32_t last)
{
    return cp >= first && cp <= last;
}

Dir direction(std::uint32_t cp)
{
    if (in(cp, '0', '9') || in(cp, 0x0660, 0x0669) || in(cp, 0x06F0, 0x06F9))
        return Dir::Number;
    if (cp < 0x80)
        return in(cp | 0x20U, 'a', 'z') ? Dir::Left : Dir::Neutral;
    if (in(cp, 0x0300, 0x036F) || in(cp, 0x0591, 0x05BD) || cp == 0x05BF || in(cp, 0x05C1, 0x05C2)
        || in(cp, 0x05C4, 0x05C5) || cp == 0x05C7 || in(cp, 0x0610, 0x061A)
        || in(cp, 0x064B, 0x065F) || cp == 0x0670 || in(cp, 0x06D6, 0x06DC)
        || in(cp, 0x06DF, 0x06E4) || in(cp, 0x06E7, 0x06E8) || in(cp, 0x06EA, 0x06ED)
        || in(cp, 0xFE00, 0xFE0F) || cp == 0x200D)
        return Dir::Mark;
    if (in(cp, 0x0590, 0x08FF) || in(cp, 0xFB1D, 0xFDFF) || in(cp, 0xFE70, 0xFEFE)
        || in(cp, 0x10800, 0x10FFF) || in(cp, 0x1E800, 0x1EFFF) || cp == 0x200F)
        return Dir::Right;
    // Latin-1 signs, general punctuation, arrows, mathematics, shapes.
    if ((in(cp, 0x00A0, 0x00BF) && cp != 0x00AA && cp != 0x00B5 && cp != 0x00BA) || cp == 0x00D7
        || cp == 0x00F7 || (in(cp, 0x2000, 0x206F) && cp != 0x200E) || in(cp, 0x20A0, 0x20CF)
        || in(cp, 0x2190, 0x2BFF) || in(cp, 0x3000, 0x3004) || in(cp, 0x3008, 0x3020))
        return Dir::Neutral;
    return Dir::Left;
}

std::uint32_t mirrored(std::uint32_t cp)
{
    static constexpr std::uint32_t PAIRS[][2] = {{'(', ')'},
                                                 {'[', ']'},
                                                 {'{', '}'},
                                                 {'<', '>'},
                                                 {0x00AB, 0x00BB},
                                                 {0x2039, 0x203A},
                                                 {0x2264, 0x2265}};
    for (const auto& [open, close] : PAIRS)
    {
        if (cp == open)
            return close;
        if (cp == close)
            return open;
    }
    return cp;
}

std::vector<Glyph> decode(std::string_view line)
{
    std::vector<Glyph> out;
    out.reserve(line.size());
    for (std::size_t i = 0; i < line.size();)
    {
        const std::size_t n  = std::max<std::size_t>(1, utf8_sequence_length(line, i));
        std::uint32_t     cp = static_cast<unsigned char>(line[i]);
        if (n > 1)
        {
            cp &= 0x7FU >> n;
            for (std::size_t k = 1; k < n; ++k)
                cp = (cp << 6U) | (static_cast<unsigned char>(line[i + k]) & 0x3FU);
        }
        out.push_back({i, n, cp, cp >= 0x80 && n == 1 ? Dir::Neutral : direction(cp)});
        i += n;
    }
    return out;
}

void append_visual(std::string& out, std::string_view line)
{
    std::vector<Glyph> g = decode(line);
    const std::size_t  n = g.size();

    const auto first =
        std::find_if(g.begin(),
                     g.end(),
                     [](const Glyph& c) { return c.dir == Dir::Left || c.dir == Dir::Right; });
    if (first == g.end())
    {
        out += line;
        return;
    }
    const Dir base = first->dir;

    // Signs that belong to a number: the separators inside it, a sign before
    // it, a unit sign after it.
    for (std::size_t i = 0; i < n; ++i)
    {
        if (g[i].dir != Dir::Neutral)
            continue;
        const std::uint32_t cp     = g[i].cp;
        const bool          before = i > 0 && g[i - 1].dir == Dir::Number;
        const bool          after  = i + 1 < n && g[i + 1].dir == Dir::Number;
        const bool separator       = cp == '.' || cp == ',' || cp == ':' || cp == '/' || cp == '-'
                               || cp == '+' || cp == 0x2212;
        const bool sign   = cp == '-' || cp == '+' || cp == 0x2212 || cp == 0x00B1;
        const bool unit   = cp == '%' || cp == 0x00B0 || cp == '$' || in(cp, 0x20A0, 0x20CF);
        const bool starts = i == 0 || g[i - 1].dir == Dir::Neutral;
        if ((separator && before && after) || (sign && after && starts)
            || (unit && (before || after)))
            g[i].dir = Dir::Number;
    }

    // Numbers after Latin letters are part of that text ("run 12").
    Dir strong = base;
    for (Glyph& c : g)
    {
        if (c.dir == Dir::Left || c.dir == Dir::Right)
            strong = c.dir;
        else if (c.dir == Dir::Number && strong == Dir::Left)
            c.dir = Dir::Left;
    }

    // Neutral characters between two runs of one direction belong to them, the
    // others to the line.
    const auto side = [](Dir d) { return d == Dir::Left ? Dir::Left : Dir::Right; };
    Dir        last = base;
    for (std::size_t i = 0; i < n;)
    {
        if (g[i].dir != Dir::Neutral)
        {
            if (g[i].dir != Dir::Mark)
                last = side(g[i].dir);
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < n && (g[end].dir == Dir::Neutral || g[end].dir == Dir::Mark))
            ++end;
        const Dir next = end < n ? side(g[end].dir) : base;
        for (; i < end; ++i)
            g[i].dir = last == next ? last : base;
    }

    int highest = 0;
    int level   = 0;
    for (Glyph& c : g)
    {
        if (c.dir == Dir::Right)
            level = 1;
        else if (c.dir == Dir::Number)
            level = 2;
        else if (c.dir == Dir::Left)
            level = base == Dir::Left ? 0 : 2;
        c.level = level;   // a mark: that of its letter
        highest = std::max(highest, level);
    }

    for (int l = highest; l >= 1; --l)
    {
        for (auto it = g.begin(); it != g.end();)
        {
            it = std::find_if(it, g.end(), [l](const Glyph& c) { return c.level >= l; });
            const auto end = std::find_if(it, g.end(), [l](const Glyph& c) { return c.level < l; });
            std::reverse(it, end);
            it = end;
        }
    }

    for (std::size_t i = 0; i < n; ++i)
    {
        // Marks come before their letter now: draw the letter first.
        std::size_t letter = i;
        while (g[letter].level % 2 == 1 && g[letter].dir == Dir::Mark && letter + 1 < n
               && g[letter + 1].level == g[letter].level)
            ++letter;
        for (std::size_t k = letter + 1; k-- > i;)
        {
            const std::uint32_t cp = g[k].level % 2 == 1 ? mirrored(g[k].cp) : g[k].cp;
            if (cp != g[k].cp)
                utf8_append(out, cp);
            else
                out += line.substr(g[k].at, g[k].size);
        }
        i = letter;
    }
}

}   // namespace

bool has_rtl(std::string_view text)
{
    // Every right-to-left letter starts with one of these bytes.
    if (std::none_of(text.begin(),
                     text.end(),
                     [](char c)
                     {
                         const auto b = static_cast<unsigned char>(c);
                         return (b >= 0xD6 && b <= 0xE0) || b == 0xEF || b == 0xF0;
                     }))
        return false;
    const std::vector<Glyph> g = decode(text);
    return std::any_of(g.begin(), g.end(), [](const Glyph& c) { return c.dir == Dir::Right; });
}

std::string visual_order(std::string_view text)
{
    if (!has_rtl(text))
        return std::string(text);
    std::string out;
    out.reserve(text.size());
    while (true)
    {
        const std::size_t end = text.find('\n');
        append_visual(out, text.substr(0, end));
        if (end == std::string_view::npos)
            return out;
        out += '\n';
        text.remove_prefix(end + 1);
    }
}

}   // namespace spectra
