#pragma once

#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace spectra
{

// Plain-data snapshot of all overlay state for serialization.
// No ImGui or raw-pointer dependencies — uses indices and labels
// so it can be produced/consumed by both the binary figure serializer
// and the workspace JSON serializer without pulling in UI headers.
struct OverlaySnapshot
{
    bool crosshair_enabled = false;
    bool tooltip_enabled   = true;
    bool spikes3d_enabled  = true;   // 3D hover spike lines

    struct MarkerEntry
    {
        // Absolute data coordinates; double so epoch timestamps and
        // 1e7 + small data survive a save/load round trip.
        double      data_x = 0.0;
        double      data_y = 0.0;
        std::string series_label;
        size_t      point_index  = 0;
        size_t      axes_index   = 0;
        double      data_z       = 0.0;
        bool        is_3d        = false;
        int         series_index = -1;   // -1 = fall back to series_label match
        std::string readout{};           // what the tip shows below the name; not saved
    };
    std::vector<MarkerEntry> markers;

    struct AnnotationEntry
    {
        double      data_x = 0.0;
        double      data_y = 0.0;
        std::string text;
        Color       color      = {1.0f, 1.0f, 1.0f, 1.0f};
        float       offset_x   = 0.0f;
        float       offset_y   = -40.0f;
        size_t      axes_index = 0;
        Color       text_color = {0.0f, 0.0f, 0.0f, 0.0f};
    };
    std::vector<AnnotationEntry> annotations;

    // Where the legend of one axes sits, beyond LegendConfig::position: the
    // offset the user dragged it by, and whether an automatic (Best) legend
    // was shown in the strip right of the plot.  That choice depends on the
    // data in view when the plot was first laid out, so it is saved to keep a
    // reopened figure looking the same.  Entries exist only for legends that
    // differ from the default (no offset, inside).
    struct LegendEntry
    {
        size_t axes_index = 0;   // 2D axes first, then Figure::all_axes()
        bool   outside    = false;
        float  dx         = 0.0f;
        float  dy         = 0.0f;
    };
    std::vector<LegendEntry> legends;

    // The corner an automatic legend is in, per axes (indexed as above); None:
    // not drawn yet, or placed by the figure.  For an export; not saved.
    std::vector<LegendPosition> legend_corners;

    // Plots (indices in Figure::axes()) whose x axes the window moves together.  For
    // an export; not saved here.
    std::vector<std::vector<size_t>> linked_x{};

    // The x of the cursors A and B, and the plot they were set in.  For a figure
    // that moves to another window or is opened again; not saved.
    std::optional<double> cursor_a{};
    std::optional<double> cursor_b{};
    size_t                cursor_axes = 0;
};

}   // namespace spectra
