#pragma once

// x_unit.hpp — the unit of an x axis, read from its label, and a time shift
// (Series::time_shift()) as text in that unit.

#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <string_view>

namespace spectra
{

/// "s" of "Time (s)" and "m/s" of "Speed [m/s]"; "" without a unit in brackets at the end.
std::string bracket_unit(std::string_view label);

/// How many seconds a unit of time is ("ms" -> 0.001); nothing for another unit.
std::optional<double> seconds_per(std::string_view unit);

/// The label of an x axis, taken apart.
struct XLabel
{
    std::string name;   // in lower case, without spaces: "Time (s)" -> "time"
    std::string unit;   // also of a time as a column of a file writes it: "time_ms" -> "ms"
};
XLabel x_label(const Axes& axes);

/// The unit in which the x of @p axes is moved: "s" for dates.  A plot without a label
/// (often only the lowest of a column has one) has that of the plots it shares its x with.
std::string shift_unit(const Axes& axes);

/// "+1.70 s", "-0.0125 s": all digits that matter, at least two decimals.
std::string time_shift_text(double shift, std::string_view unit);

}   // namespace spectra
