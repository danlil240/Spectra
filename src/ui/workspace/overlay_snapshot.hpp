#pragma once

#include <spectra/color.hpp>
#include <cstddef>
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
        float       data_z       = 0.0f;
        bool        is_3d        = false;
        int         series_index = -1;   // -1 = fall back to series_label match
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
};

}   // namespace spectra
