#pragma once

// bidi.hpp — display order of text with right-to-left letters (Hebrew,
// Arabic).  Text is stored in reading order; the renderers place glyphs from
// left to right, so right-to-left runs have to be turned round first.
//
// A small part of the Unicode Bidirectional Algorithm (UAX #9): the direction
// of a line is that of its first letter, numbers and Latin words keep their
// order inside right-to-left text, brackets are mirrored.  No explicit
// direction marks and no joining of Arabic letters.

#include <string>
#include <string_view>

namespace spectra
{

// Whether @p text (UTF-8) has right-to-left letters.
bool has_rtl(std::string_view text);

// @p text in the order its glyphs are drawn from left to right, line by line.
// Unchanged without right-to-left letters.
std::string visual_order(std::string_view text);

// The same without a copy when there is nothing to change: @p buffer holds the
// result only when there is.
inline std::string_view visual_order(std::string_view text, std::string& buffer)
{
    if (!has_rtl(text))
        return text;
    buffer = visual_order(text);
    return buffer;
}

}   // namespace spectra
