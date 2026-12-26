#pragma once

// What a legend shows for a series, for the window's legend
// (ui/overlay/legend_interaction.cpp), the renderer's (PNG, video) and the
// vector export's; and the layout of the last two, which cannot scroll.

#include <cstdint>
#include <optional>
#include <span>
#include <spectra/plot_style.hpp>
#include <string>
#include <vector>

#include "core/legend_layout.hpp"
#include "draw/axes_labels.hpp"

namespace spectra
{

class Series;

enum class SwatchKind : uint8_t
{
    Line,     // short line in the series' line style (+ marker if it has one)
    Marker,   // a single marker
    Fill,     // filled square (bars, histograms, bands, box / violin, shapes)
    Stem,     // vertical line with a head
    States,   // a piece of a strip: state_sample()
};

// The colour is legend_layout::swatch_color(), adapted to the background.
struct LegendSwatch
{
    SwatchKind  kind        = SwatchKind::Fill;
    LineStyle   line_style  = LineStyle::Solid;
    float       line_width  = 2.0f;
    MarkerStyle marker      = MarkerStyle::None;   // on the line, alone, or the head of a stem
    float       marker_size = 6.0f;
};

LegendSwatch legend_swatch(const Series& s);

// The dashes of a line sample @p length long, whatever the width of its line:
// they fill it from end to end and show every part of the pattern.
DashPattern legend_dash_pattern(LineStyle style, float length);

// Width of the line in a swatch: dashes can only be told in a thin one.
float legend_line_width(const LegendSwatch& swatch);

// Text of the series in a static legend, which reads "$...$" as math: the name of
// a file's column is none.
std::string legend_text(const AxesBase& axes, const Series& s);

// Swatch sizes of the static legends (pixels).  The swatch column is wide
// enough to show a line's dash pattern; the other kinds are centred in it.
namespace legend_swatch_size
{
inline constexpr float WIDTH        = 22.0f;
inline constexpr float GAP          = 6.0f;   // to the label
inline constexpr float FILL         = 10.0f;
inline constexpr float FILL_RADIUS  = 2.0f;
inline constexpr float STEM_BELOW   = 6.0f;   // from the row centre
inline constexpr float STEM_ABOVE   = 3.0f;
inline constexpr float STEM_WIDTH   = 1.5f;
inline constexpr float STEM_HEAD    = 6.0f;   // marker size of a FilledCircle
inline constexpr float STATES_WIDTH = 18.0f;
}   // namespace legend_swatch_size

struct StaticLegend
{
    size_t                    font = 0;   // index into the fonts given
    legend_layout::GridLayout grid;       // `shown` entries, then "+N more" if overflow > 0
    LegendPosition            corner = LegendPosition::None;
    Rect                      box;
    float                     column_step = 0.0f;
    float                     label_width = 0.0f;   // longer labels are ellipsized
    float                     pad_x = 0.0f, pad_y = 0.0f;

    struct Cell
    {
        float x;    // left edge of the swatch
        float cy;   // centre of the row
    };
    // Column by column.
    [[nodiscard]] Cell cell(int index) const;
};

// Places a legend with one label per entry.  The first font is used unless it
// has to summarise entries that a later one can show.  `previous` is the
// corner a Best legend had last time (None: the one a window shows, if any:
// AxesBase::shown_legend()).  Nothing if not even one row fits.
std::optional<StaticLegend> layout_static_legend(const AxesBase&              axes,
                                                 const LegendConfig&          config,
                                                 std::span<const std::string> labels,
                                                 std::span<const TextMeasure> fonts,
                                                 LegendPosition               previous);

}   // namespace spectra
