#pragma once

// time_cursors.hpp — the two cursors A and B of the Cursors tool, without ImGui:
// where they are, which plots of a figure they cross, and what the visible
// series read at them and between them.
//
// A cursor is a place on the x axis, not a point: it crosses every plot whose x
// axis means the same as that of the plot it was set in.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/live_objects.hpp"
#include "ui/data/series_statistics.hpp"
#include "ui/overlay/series_probe.hpp"

namespace spectra
{

class AxisLinkManager;
class Figure;

enum class CursorId : uint8_t
{
    A,
    B,
};

struct TimeCursor
{
    double                  x = 0.0;   // absolute data coordinate
    SeriesRef<const Series> series;    // the curve it was put on, if any
};

struct CursorPair
{
    std::optional<TimeCursor> a;
    std::optional<TimeCursor> b;
    CursorId                  active = CursorId::A;   // the one that keys and clicks move
    AxesRef<const Axes>       home;                   // the plot they were set in

    bool any() const { return a || b; }
    bool both() const { return a && b; }

    std::optional<TimeCursor>&       at(CursorId id) { return id == CursorId::A ? a : b; }
    const std::optional<TimeCursor>& at(CursorId id) const { return id == CursorId::A ? a : b; }

    // From the left one to the right one; only with both().
    XRange range() const { return {std::min(a->x, b->x), std::max(a->x, b->x)}; }
};

namespace cursors
{

bool linked_x(const Axes& a, const Axes& b, const AxisLinkManager* links);

// Whether an x value of @p a names the same place on @p b: they are linked, or have
// the same kind of x (dates or not, and the same name or unit in the label; a plot
// without a label goes with the others, as only the lowest of a column often has
// one).  Not what they show now: a cursor stays when one of them is zoomed.
bool same_x(const Axes& a, const Axes& b, const AxisLinkManager* links);

// The plot the cursors of @p figure were set in; when it is gone, or in a linked
// figure, the first one they cross.  nullptr: they cross none.
const Axes* reference_axes(const Figure&          figure,
                           const CursorPair&      pair,
                           const AxisLinkManager* links);

// The 2D plots of @p figure (not the right Y axes) that the cursors cross, in plot order.
std::vector<const Axes*> crossed_axes(const Figure&          figure,
                                      const CursorPair&      pair,
                                      const AxisLinkManager* links);

// The range between the cursors and the plots it holds for; nothing without both.
std::optional<CursorRange> between(const Figure&          figure,
                                   const CursorPair&      pair,
                                   const AxisLinkManager* links);

// The unit of the x axis: "Time (s)" -> "s", and of a time also as a column of a file
// writes it, "time_ms" -> "ms".  "" for dates.
std::string x_unit(const Axes& axes);
// Of a length on it: dates are seconds apart.
std::string length_unit(const Axes& axes);

// "Δx  3.37 m"; over time "Δt  3.37 s" and "1/Δt  0.297 Hz".
std::vector<std::string> difference_lines(const Axes& axes, double from, double to);

// The sample @p steps away from @p x on @p series (which need not be on one: the
// next one counts as a step), or its next peak or trough.  Nothing at the end.
std::optional<double> step(const Series& series, double x, int steps, bool to_extremum);

// The curve that the keys follow: that of the cursor, else the first visible one
// of @p home with samples in order of x.
const Series* followed_series(const TimeCursor& cursor, const Axes& home);

// ─── The table of the Cursors window ────────────────────────────────────────

struct Row
{
    const Series*         series = nullptr;   // valid until the figure changes
    const Axes*           axes   = nullptr;   // that hold it (a twin for the right Y axis)
    std::string           name;
    bool                  right_axis = false;
    std::optional<double> at_a;   // nothing: the series has no value there
    std::optional<double> at_b;
    // A strip of states has names there instead.
    std::string state_a;
    std::string state_b;
    // Of the samples from the left cursor to the right one.
    size_t samples = 0;
    double min     = 0.0;
    double max     = 0.0;
    double mean    = 0.0;
    double std     = 0.0;   // as SeriesStatistics::y_std
    double rms     = 0.0;

    std::optional<double> change() const
    {
        return at_a && at_b ? std::optional(*at_b - *at_a) : std::nullopt;
    }
};

// The rows for one figure at a time, computed again when the cursors, the data or
// the visible series change.  The values at the cursors always are; the summary of
// many samples follows once the cursors rest.
class Table
{
   public:
    using Clock = std::chrono::steady_clock;

    // True when anything was computed.
    bool refresh(const Figure&          figure,
                 const CursorPair&      pair,
                 const AxisLinkManager* links,
                 probe::ProbeMode       mode,
                 Clock::time_point      now = Clock::now());

    const std::vector<Row>& rows() const { return rows_; }
    // min, max and mean are not those of the cursors yet: refresh() again soon.
    bool waiting() const { return waiting_; }
    // As above, or a value of a long series in random order is not the final one.
    bool wants_frame() const { return waiting_ || index_.incomplete(); }

    // The rows as tab-separated text with a header line; the numbers read back as
    // the values.  Above them the cursors and the difference.
    std::string tsv(const Axes* reference, const CursorPair& pair) const;

   private:
    std::vector<uint64_t> asked_;      // figure, plots, series, mode
    std::vector<uint64_t> places_;     // of the cursors
    std::vector<uint64_t> data_;       // generations
    std::vector<uint64_t> summed_;     // places_ and data_ the summary is of
    std::vector<uint64_t> seen_;       // of the last call
    Clock::time_point     moved_at_;   // when they changed
    Clock::time_point     summed_at_;
    size_t                read_    = 0;   // samples read for the summary
    bool                  waiting_ = false;
    probe::XIndex         index_;
    std::vector<Row>      rows_;
};

}   // namespace cursors
}   // namespace spectra
