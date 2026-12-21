#pragma once

// Look up an axes or series of a figure by its instance_id().  nullptr when
// it is not (or no longer) in the figure.  Linear scans.

#include <cstdint>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>

namespace spectra
{

AxesBase* find_axes(const Figure& fig, std::uint64_t axes_instance);
Axes*     find_axes2d(const Figure& fig, std::uint64_t axes_instance);
Axes3D*   find_axes3d(const Figure& fig, std::uint64_t axes_instance);
Series*   find_series(const Figure& fig, std::uint64_t series_instance);
/// The axes that holds the series, or nullptr.
AxesBase* find_series_owner(const Figure& fig, std::uint64_t series_instance);

}   // namespace spectra