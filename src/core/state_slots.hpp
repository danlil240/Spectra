#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "data/sample_view.hpp"

namespace spectra::detail
{

// Palette slot of the state called `name` (StateSeries), the same for every series of
// the program.  A new name gets the first slot that no other has.
std::uint32_t state_slot(std::string_view name);

// The same for a name that comes with a slot, from a file or another process: a new
// name keeps it unless another one has it here.
std::uint32_t claim_state_slot(std::string_view name, std::uint32_t slot);

// What a number is called as a state: "3", "-1", "2.5"; "" for one that is not finite.
std::string number_state_name(double value);
// The number that number_state_name() called `name`; nullopt for a word.
std::optional<double> state_number(std::string_view name);

// Numbers as states: the different ones in ascending order, and for each value the
// index of its name, NaN for one that is not finite.
struct NumberStates
{
    std::vector<double>      indices;
    std::vector<std::string> names;
};
// nullopt when there are more than `limit` different ones.
std::optional<NumberStates> number_states(const data::SampleView& values,
                                          double                  offset,
                                          std::size_t             limit);
// Whether there are at most `limit` different finite values, and at least one.
bool has_few_values(const data::SampleView& values, std::size_t limit);

}   // namespace spectra::detail
