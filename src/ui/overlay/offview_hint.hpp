#pragma once

// "Where did the data go?" for a 2D plot area whose view holds no sample.
//
// When the view of an axes (and its twin) shows no sample and no line piece
// of any visible line / scatter series, the overlay draws an arrow at the
// plot border per series, pointing toward the nearest part of that series,
// and a one-line hint to press A.  The search runs only when the view or the
// data changes (OffViewTracker caches it): on sorted X it binary-searches the
// visible X range and stops at the first sample inside the view; on unsorted
// X it compares the series' data bounds with the view.

#include <cstdint>
#include <vector>

#include <spectra/color.hpp>
#include <spectra/series.hpp>

#include "core/live_objects.hpp"

namespace spectra
{
class Axes;

namespace offview
{

// One series that has data outside the view: where to point.  fx / fy are the
// target as fractions of the plot area (0..1 inside it, x right, y up); they
// are outside [0, 1] on at least one axis.
struct Target
{
    LivePtr<const Series> series = nullptr;   // Weak: null once the series is gone
    Color                 color{};
    double                fx = 0.0;
    double                fy = 0.0;
};

struct Result
{
    bool                any_series  = false;   // a visible line / scatter series with data
    bool                any_in_view = false;   // some sample or line piece is drawn in the view
    std::vector<Target> targets;               // filled only when nothing is in view

    // The hint applies: there is data, and none of it is in the view.
    bool show() const { return any_series && !any_in_view && !targets.empty(); }
};

// Searches the series of @p axes and of its twin (they share the plot area).
// @p samples_examined, when given, receives the number of samples looked at.
Result find(const Axes& axes, std::uint64_t* samples_examined = nullptr);

// Caches find() per axes: recomputes only when the limits, scales or any
// series (identity, change_generation(), visibility) changed.
class OffViewTracker
{
   public:
    const Result& get(const Axes& axes);
    // How many times find() ran (for tests: a repeated frame costs nothing).
    std::uint64_t recomputes() const { return recomputes_; }
    std::uint64_t last_samples_examined() const { return last_samples_; }
    void          clear() { entries_.clear(); }

   private:
    struct Entry
    {
        std::uint64_t              axes_id = 0;   // Instance ID (0: none); never reused
        std::vector<std::uint64_t> key;
        Result                     result;
        std::uint64_t              last_used = 0;
    };
    std::vector<Entry> entries_;
    std::uint64_t      recomputes_   = 0;
    std::uint64_t      last_samples_ = 0;
    std::uint64_t      use_counter_  = 0;
};

}   // namespace offview
}   // namespace spectra
