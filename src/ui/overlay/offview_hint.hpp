#pragma once

// "Where did the data go?" for a 2D plot area whose view holds no sample.
//
// When the view of an axes (and its twin) shows no sample and no line piece
// of any visible line / scatter series, the overlay draws an arrow at the
// plot border per series, pointing toward the nearest part of that series,
// and a one-line hint to press A.  The search runs only when the view or the
// data changes (OffViewTracker caches it).  It reads only the blocks of
// samples whose extents, which the series keeps, leave the answer open; when
// these are many, it goes on in the next frames.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <spectra/color.hpp>
#include <spectra/series.hpp>
#include <vector>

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
    double                fx   = 0.0;
    double                fy   = 0.0;
    double                x    = 0.0;   // The same place in data coordinates
    double                y    = 0.0;
    bool                  twin = false;   // of the twin's axes
};

struct Result
{
    bool                any_series  = false;   // a visible line / scatter with data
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
    // How many samples the searches of one frame look at: about 1 ms.
    static constexpr std::size_t FRAME_SAMPLES = 160 * 1024;

    OffViewTracker();
    ~OffViewTracker();

    // Limits the work until the next call.  Without it get() has no limit.
    void begin_frame();
    // As long as the search is not at its end: the targets found so far when it
    // is certain that nothing is in view, else the last known ones.
    const Result& get(const Axes& axes);
    // True when get() would get further in another frame.
    bool wants_frame() const { return unfinished_; }

    // How many searches began (for tests: a repeated frame costs nothing).
    std::uint64_t recomputes() const { return recomputes_; }
    std::uint64_t last_samples_examined() const { return last_samples_; }
    void          clear();

   private:
    struct Entry;
    std::vector<Entry> entries_;
    std::size_t        left_         = std::numeric_limits<std::size_t>::max();
    bool               unfinished_   = false;
    std::uint64_t      recomputes_   = 0;
    std::uint64_t      last_samples_ = 0;
    std::uint64_t      use_counter_  = 0;
};

}   // namespace offview
}   // namespace spectra
