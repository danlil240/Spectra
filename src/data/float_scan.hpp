#pragma once

// Whole-array scans of float data that the renderer and the autoscale run on
// every data change (so on every frame of a live plot): SIMD on x86-64 and
// arm64, plain loops elsewhere.  All of them give up on the first NaN or
// +/-inf: the caller then takes its own per-value path, which is the only
// place that has to know what a non-finite value means.

#include <cstddef>
#include <span>

namespace spectra::data
{

// Lowest and highest value of `v` (not empty).  False when any value is NaN
// or +/-inf; `mn` and `mx` then mean nothing.
bool finite_min_max(std::span<const float> v, float& mn, float& mx);

// First index in `v` of the value `a` and of the value `b`.  Both must occur.
void first_index_of(std::span<const float> v, float a, float b, size_t& at_a, size_t& at_b);

struct FiniteRange
{
    float min       = 0.0f;
    float max       = 0.0f;
    float min_above = 0.0f;    // lowest value greater than `above`
    bool  has_above = false;   // some value is greater than `above`
    bool  finite    = true;    // false: a NaN or +/-inf was found, nothing else is set
};

// Lowest and highest value of `v` (not empty) and its lowest value greater
// than `above`.
FiniteRange finite_range(std::span<const float> v, float above);

}   // namespace spectra::data
