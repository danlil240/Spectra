#pragma once

// The tick labels of a 2D axes and the offsets the labels share ("x10^-6"),
// placed in figure pixels for the renderer and the vector export.  The axis
// labels and the title are fitted by core/label_layout.hpp.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "draw/axes_frame.hpp"
#include "draw/data_map.hpp"

namespace spectra
{

enum class HAlign : uint8_t
{
    Left,
    Center,
    Right,
};

enum class VAlign : uint8_t
{
    Top,
    Middle,
    Bottom,
};

struct PlacedText
{
    std::string text;
    float       x = 0.0f, y = 0.0f;
    HAlign      halign = HAlign::Left;
    VAlign      valign = VAlign::Top;
};

// The tick label font as the caller draws it.
struct TextMeasure
{
    std::function<float(const std::string&)> width;
    float                                    line_height = 0.0f;
};

struct TickLabels
{
    std::vector<PlacedText> texts;   // all in the tick label font

    // For the axis labels and the title around them: the top of the x label's
    // row, the widest y tick label, and the width the offsets take from the
    // rows of the x label and the title.
    float x_label_row      = 0.0f;
    float y_labels_width   = 0.0f;
    float x_offset_reserve = 0.0f;
    float y_offset_reserve = 0.0f;
};

// Labels that would overlap the previous one are left out.
TickLabels tick_labels(const Axes&        axes,
                       const DataMap2D&   map,
                       const AxesTicks&   axes_ticks,
                       const TextMeasure& font);

}   // namespace spectra
