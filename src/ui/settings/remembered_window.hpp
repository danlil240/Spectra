#pragma once

#include <string>
#include <vector>

#include "ui/window/window_placement.hpp"

namespace spectra::ui::settings
{

// The window of the Spectra app and its panels, as they were left.
struct RememberedWindow
{
    WindowPlacement at;   // width 0: no window was closed yet

    bool                     nav_rail          = true;
    bool                     nav_rail_expanded = false;
    std::vector<std::string> panels;                   // the open ones, oldest first
    float                    data_width      = 0.0f;   // at 100 %; 0 is the usual one
    float                    inspector_width = 0.0f;
    // The sides, sizes and tabs of the panels that can be moved, at `docking_scale`
    // (ui/shell/docking_text.hpp).
    std::string docking;
    float       docking_scale = 1.0f;

    explicit operator bool() const { return at.rect.w > 0 && at.rect.h > 0; }
    bool     operator==(const RememberedWindow&) const = default;
};

}   // namespace spectra::ui::settings
