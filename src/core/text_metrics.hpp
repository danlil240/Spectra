#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "core/mathtext.hpp"

namespace spectra
{

// Text measurement with the real metrics of the embedded Inter font (the face
// the renderer draws plot text with).  Headless and GPU-free: the font is parsed
// with stb_truetype on first use.  `bold` picks Inter Bold: the same glyphs (and glyph
// ids), ascent and descent, with wider advances.

// The embedded Inter-Regular.ttf / Inter-Bold.ttf bytes (empty when the build has no
// embedded font).
std::span<const uint8_t> embedded_inter_font(bool bold = false);

// True when Inter metrics are available (the font is embedded and parses).
bool inter_metrics_available();

// Advance width in pixels of UTF-8 `text` set in Inter at a CSS font size
// (em size) of `font_px` — what an SVG viewer lays out for font-size="font_px".
// Glyphs Inter lacks (e.g. CJK) use a per-script estimate, as does the whole
// string when the font is unavailable.  No kerning: kerning only tightens text,
// so the result is a safe upper bound for fitting boxes around the text.
float inter_text_width(std::string_view text, float font_px, bool bold = false);

// Mathtext ($...$, see core/mathtext.hpp) runs of `text` laid out with Inter at
// `font_px` (each run's x set); returns the total advance width.
float inter_mathtext_layout(std::string_view            text,
                            float                       font_px,
                            std::vector<mathtext::Run>& runs,
                            bool                        bold = false);

// inter_text_width() with mathtext applied: Greek / symbols replaced and scripts set
// smaller.  Equal to inter_text_width() for text without a '$'.
float inter_mathtext_width(std::string_view text, float font_px, bool bold = false);

// True when Inter has a glyph for every codepoint of UTF-8 `text`, i.e. when
// inter_text_width() is an exact advance sum rather than an estimate.
bool inter_covers(std::string_view text, bool bold = false);

// The embedded Inter font reduced to the glyphs of `codepoints` (plus .notdef and
// the components of composite glyphs), as a standalone TrueType file for an SVG
// @font-face.  Layout tables (GSUB/GPOS/GDEF) are dropped, so viewers set the text
// without kerning, exactly as inter_text_width() measures it.  Empty when the font
// is unavailable or cannot be subset.
std::vector<uint8_t> inter_font_subset(std::span<const uint32_t> codepoints, bool bold = false);

// Glyph id the embedded Inter maps `cp` to; 0 (.notdef) when Inter lacks it or
// is unavailable.  inter_font_subset() keeps glyph ids, so they index its output too.
uint16_t inter_glyph_index(uint32_t cp);

// Advance width of Inter glyph `glyph` in em (0 when unavailable).
float inter_glyph_advance_em(uint16_t glyph, bool bold = false);

// Font-wide Inter metrics in em (all zero when unavailable).
struct InterFontMetrics
{
    bool  ok      = false;
    float ascent  = 0.0f;   // hhea ascender (positive)
    float descent = 0.0f;   // hhea descender (negative)
    float bbox[4] = {};     // xMin, yMin, xMax, yMax
};
InterFontMetrics inter_font_metrics(bool bold = false);

// The CSS font size (em size) of Inter text drawn at a font size of `pixel_height`.
// A font size of the renderer and of the window (stb_truetype) is the height from
// ascender to descender, 1.21 em for Inter.
float inter_em_px(float pixel_height);

// Codepoints of UTF-8 `text`, in order (malformed bytes decode as themselves).
std::vector<uint32_t> utf8_codepoints(std::string_view text);

}   // namespace spectra
