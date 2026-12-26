#pragma once

#include <cstdint>
#include <optional>
#include <spectra/color.hpp>
#include <string>

namespace spectra
{

/// @brief A named stretch of the x axis of a 2D axes, drawn as a band behind the data:
/// an event such as "Take-off" or "Motor 3 failed".
/// @code
/// MarkedRange failure;
/// failure.start = 12.5;
/// failure.end   = 14.0;
/// failure.name  = "Motor 3 failed";
/// ax.marked_ranges({failure});
/// @endcode
struct MarkedRange
{
    double               start = 0.0;   ///< x where it begins, in data coordinates
    double               end   = 0.0;   ///< x where it ends; the same as start marks one moment
    std::string          name;          ///< Shown at the top of the band
    std::string          note;          ///< Longer text, shown in the list of events only
    std::optional<Color> color;         ///< Unset: the theme's accent colour
    /// The same in several axes of a figure: one event shown in each of them.  0 = none.
    std::uint32_t id = 0;

    double duration() const { return end - start; }
};

}   // namespace spectra
