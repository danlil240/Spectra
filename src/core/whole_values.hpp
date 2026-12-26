#pragma once

#include <cstdint>
#include <memory>
#include <spectra/series.hpp>
#include <vector>

namespace spectra::detail
{

// How the values of the curves on a y axis ask for whole-number ticks.
enum class WholeValues : std::uint8_t
{
    None,            // a value is not a whole number, or there is none
    BetweenPoints,   // all are, but a line runs through the numbers in between
    Only,            // all are, drawn as steps or points
};

// Of the visible lines and scatters of an axes; None when it shows anything else.
// `read` remembers what has been looked at, so a series that grows is read once.
WholeValues whole_values(const std::vector<std::unique_ptr<Series>>& series,
                         std::vector<std::uint64_t>&                 read);

}   // namespace spectra::detail
