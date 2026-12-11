#pragma once

// tool_hints.hpp — the mouse gestures that have no menu item, in one place:
// the status bar shows the line for the active tool and the shortcut sheet
// (?) lists them all.

#include <array>

#include "ui/input/input.hpp"

namespace spectra::ui
{

// One-line hint for the status bar while `mode` is the active tool.
constexpr const char* tool_status_hint(ToolMode mode)
{
    switch (mode)
    {
        case ToolMode::Pan:
            return "?: shortcuts  \xC2\xB7  Drag: pan  \xC2\xB7  Wheel: zoom (Shift X, Ctrl Y)  "
                   "\xC2\xB7  Ctrl+drag: box zoom"
                   "  \xC2\xB7  Right-drag: zoom  \xC2\xB7  Click: data tip";
        case ToolMode::BoxZoom:
            return "?: shortcuts  \xC2\xB7  Drag a box to zoom to it  \xC2\xB7  Esc: cancel";
        case ToolMode::Select:
            return "?: shortcuts  \xC2\xB7  Drag a box to select points  \xC2\xB7  Esc: cancel";
        case ToolMode::Measure:
            return "?: shortcuts  \xC2\xB7  Drag between two points to measure  \xC2\xB7  Esc: "
                   "cancel";
        case ToolMode::Annotate:
            return "?: shortcuts  \xC2\xB7  Click the plot to place a note";
        case ToolMode::ROI:
            return "?: shortcuts  \xC2\xB7  Drag to draw a region  \xC2\xB7  Esc: cancel";
    }
    return "";
}

struct GestureHint
{
    const char* gesture;
    const char* effect;
};

// Mouse gestures listed in the shortcut sheet under the commands.
inline constexpr std::array<GestureHint, 14> GESTURE_HINTS{{
    {"Drag", "Pan the view (Pan tool)"},
    {"Wheel", "Zoom about the pointer"},
    {"Shift + wheel", "Zoom X only"},
    {"Ctrl + wheel", "Zoom Y only"},
    {"Wheel over an axis", "Zoom that axis only"},
    {"Drag an axis", "Pan that axis only"},
    {"Ctrl + drag", "Zoom to a box"},
    {"Right-drag", "Zoom: right / up in, left / down out"},
    {"Click a curve", "Pin a data tip"},
    {"Shift + click a curve", "Second data tip, with the difference to the first"},
    {"Left / Right", "Step the selected data tip one sample"},
    {"Ctrl + Left / Right", "Jump the data tip to the next peak or trough"},
    {"Double-click a legend entry", "Show only that series"},
    {"Drag a legend entry", "Move the series to another plot"},
}};

}   // namespace spectra::ui
