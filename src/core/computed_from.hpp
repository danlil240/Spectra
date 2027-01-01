#pragma once

// computed_from.hpp — how a curve was computed from other curves (Series::computed_from()),
// as text: what Transforms > Custom Formula and Transforms > Combine need to compute it
// again when those curves get other data.
//
//   formula=setpoint_C - temp_C&seconds=1&of=12&s0=12:setpoint_C&s3=15:temp_C
//   formula=y * 2&to=x&seconds=0.001&of=12
//   combine=mean&seconds=1&of=12&s0=12:a&s1=15:b
//
// Curves are named by Series::node_id(), in the figure of the curve itself or in the one
// that "in" names, with the label they had: the name that the formula uses.  Components are
// percent-encoded as those of a data binding.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

struct ComputedFrom
{
    struct Input
    {
        std::size_t   place = 0;   // k of the formula's s<k>_y
        std::uint64_t node  = 0;   // Series::node_id()
        std::string   name{};      // its label then

        bool operator==(const Input&) const = default;
    };

    std::string        formula{};
    std::string        combine{};   // instead of a formula: an operation of Combine
    bool               to_x          = false;
    double             seconds_per_x = 1.0;
    std::uint64_t      target        = 0;   // node of the curve that is y and gives the times
    std::vector<Input> inputs{};            // the curves that the formula names
    // Where the curves are when not in the figure of this one: Figure::instance_id() in the
    // process with session().  0: in the same figure.
    std::uint64_t figure  = 0;
    std::uint64_t process = 0;

    bool operator==(const ComputedFrom&) const = default;

    // A number of this process that no other has.
    static std::uint64_t session();
};

std::string computed_from_text(const ComputedFrom& from);
// Nothing for an empty or malformed text, or one of a later version.
std::optional<ComputedFrom> parse_computed_from(std::string_view text);

// @p text once the x of the curves was multiplied by @p factor.
std::string computed_from_scaled(const std::string& text, double factor);

}   // namespace spectra
