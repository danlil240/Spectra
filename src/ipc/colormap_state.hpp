#pragma once

// Series colour values over IPC: the bounds on what a peer may send and the
// per-point colormap values of a scatter (SET_SERIES_COLOR_VALUES).  Header-only
// so the daemon, the window agent and the unit tests share one interpretation.

#include <spectra/color.hpp>
#include <spectra/colormap.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "message.hpp"

namespace spectra::ipc
{

// Upper bound on the user colours of a Custom colormap accepted from IPC
// (Colormap::from_colors resamples them to Colormap::LUT_SIZE entries).
inline constexpr size_t MAX_COLORMAP_COLORS = Colormap::LUT_SIZE;

// Upper bound on the per-point colormap values accepted from IPC.
inline constexpr size_t MAX_COLOR_VALUES = size_t(1) << 26;

// ─── SET_SERIES_COLOR_VALUES op ─────────────────────────────────────────────

// Replace the per-point values of a live 2D / 3D scatter; empty clears them.
// Other series types and oversized lists are left alone.
inline void apply_series_color_values(Series& s, std::span<const float> values)
{
    if (values.size() > MAX_COLOR_VALUES)
        return;
    if (auto* sc = dynamic_cast<ScatterSeries*>(&s))
        sc->color_values(values);
    else if (auto* s3 = dynamic_cast<ScatterSeries3D*>(&s))
        s3->color_values(values);
}

}   // namespace spectra::ipc
