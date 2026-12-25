#pragma once

// The text of a 3D axes, placed in figure pixels for the renderer and the
// vector export: the title, the tick labels and the labels of the axis arrows.
// A label that would cover an earlier one, or leave the subplot's cell, is
// moved or left out.

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <spectra/axes3d.hpp>

#include "core/label_layout.hpp"
#include "draw/axes3d_frame.hpp"
#include "draw/axes_labels.hpp"

namespace spectra
{

struct TextSize
{
    float w = 0.0f, h = 0.0f;
};

// The fonts of the labels, as the caller draws them.
struct Axes3DFonts
{
    std::function<TextSize(const std::string&)>            tick;
    std::function<TextSize(const std::string&)>            arrow;
    std::function<TextSize(const std::string&, LabelFont)> title;
    std::string_view                                       ellipsis = LABEL_ELLIPSIS;
};

struct PlacedText3D : PlacedText
{
    float depth = 0.0f;   // of the point it belongs to (Axes3DView::ScreenPoint)
};

struct Axes3DLabels
{
    FittedLabel title;        // no text without a title
    Rect        title_rect;   // the text fills it

    struct TickLabel : PlacedText3D
    {
        std::optional<Color> color;   // that of its axis; unset: the tick colour
    };
    std::vector<TickLabel> ticks;

    struct ArrowLabel : PlacedText3D
    {
        Color color;
    };
    std::vector<ArrowLabel> arrows;
};

// `cell`: where the axes may draw (axes3d_cell_rect()).
Axes3DLabels axes3d_labels(const Axes3D&      axes,
                           const Axes3DView&  view,
                           const Axes3DTicks& ticks,
                           const Rect&        cell,
                           const Axes3DFonts& fonts);

}   // namespace spectra
