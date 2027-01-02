#pragma once

// Series probing for cursor readouts (no ImGui):
//   - the value of a series at a given X (compare-at-X readout), interpolated
//     between samples or snapped to the nearest sample;
//   - geometric hit tests used by the hover tooltip and data tips: line
//     segments, bars, histogram bins, image cells and contour levels.
//
// Sorted X data (LineSeries::x_is_sorted(), chunked series) is searched with a
// binary search, so probing stays O(log n) for large series.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <spectra/axes.hpp>
#include <vector>

#include "data/sample_view.hpp"
#include "ui/overlay/sample_blocks.hpp"

namespace spectra
{

class Series;
class BarSeries;
class HistogramSeries;
class ContourSeries;
class ChunkedLineSeries;
class BoxPlotSeries;
class ViolinSeries;
class BandSeries;

namespace probe
{

/// How the compare-at-X readout reads a series between its samples.
enum class ProbeMode : uint8_t
{
    Interpolate,   ///< Linear interpolation between the two samples around X
    Nearest,       ///< The sample whose X is closest
};

/// Row order of the compare-at-X readout.
enum class CompareSort : uint8_t
{
    Legend,            ///< Order the series were added (legend order)
    ValueDescending,   ///< Largest value first (top of the plot first)
};

/// A series value at one X.  x/y are absolute (series offsets included) for
/// the series-level functions and local (as stored) for the raw-array ones.
struct ProbeSample
{
    bool   valid        = false;
    double x            = 0.0;
    double y            = 0.0;
    size_t index        = 0;   // nearest stored sample (or bar / bin index)
    bool   interpolated = false;
};

/// Axis scales and series offsets used to interpolate the way lines are drawn:
/// segments are straight in axis space (core/axis_scale.hpp), so on a log or
/// sqrt axis the value between two samples is interpolated there, on the
/// absolute (offset) coordinates, and mapped back.
struct ProbeScale
{
    ScaleType x    = ScaleType::Linear;
    ScaleType y    = ScaleType::Linear;
    double    xoff = 0.0;   // series offsets added to the stored values
    double    yoff = 0.0;
};

/// Sample (x, y) at @p lx where @p x is sorted ascending (binary search).
/// Invalid outside [x.front(), x.back()] or across a NaN gap (Interpolate);
/// an exact hit on a finite sample is valid even next to a gap.
ProbeSample sample_sorted_at_x(const data::SampleView& x,
                               const data::SampleView& y,
                               double                  lx,
                               ProbeMode               mode,
                               const ProbeScale&       scale = {});

/// Same for x that is not known to be sorted (linear scan).  Interpolate uses
/// the first segment that spans @p lx while the finite x values run one way
/// (NaN gaps, descending x); x that goes back and forth (rows in random order)
/// crosses @p lx on segments between unrelated rows, so it reads the nearest
/// sample instead.  Nearest: the sample with the closest x inside the data's
/// x range.
ProbeSample sample_unsorted_at_x(const data::SampleView& x,
                                 const data::SampleView& y,
                                 double                  lx,
                                 ProbeMode               mode,
                                 const ProbeScale&       scale = {});

/// Chunked series (x sorted ascending, as streaming storage assumes).  @p lx is
/// in stored (un-offset) coordinates.
ProbeSample sample_chunked_at_x(const ChunkedLineSeries& s,
                                double                   lx,
                                ProbeMode                mode,
                                const ProbeScale&        scale = {});

/// What a long series in unsorted order has at which x, kept between frames: the
/// range of x of each block of samples.  Each frame makes a part of it.
class XIndex
{
   public:
    /// Shorter series need none.
    static constexpr size_t MIN_SAMPLES = 32'768;

    struct Block
    {
        // Of the samples with a finite x and y; with the first one of the next
        // block, as the segment to it belongs to this one.
        double lo    = 0.0;
        double hi    = 0.0;
        double first = 0.0;   // finite x
        double last  = 0.0;
        bool   up    = false;   // x goes up (down) somewhere
        bool   down  = false;
        size_t end   = 0;   // made of the block up to here, 0 = not made yet
    };

    /// Makes room for the work of one frame.
    void begin_frame();
    /// True when a value of this frame is not the final one.
    bool incomplete() const { return incomplete_; }

    /// As sample_unsorted_at_x() of the samples of @p series.  Of rows in random
    /// order a sample within @p tolerance of @p lx is near enough, and one out of
    /// many when none is that near.  While the index is not made, only evenly
    /// spaced samples count, and the ones around the nearest of them.
    ProbeSample at(const Series&           series,
                   const data::SampleView& x,
                   const data::SampleView& y,
                   double                  lx,
                   ProbeMode               mode,
                   const ProbeScale&       scale,
                   double                  tolerance);

   private:
    BlockCache<Block> blocks_;
    size_t            left_       = 0;   // samples this frame may still look at
    bool              incomplete_ = false;
};

/// Value of a 2D series at absolute @p abs_x for the compare readout:
/// lines (interpolated or nearest), scatter sorted by x and stems (nearest
/// sample; an unsorted scatter cloud has no value at X), chunked
/// lines, vertical bars (the bar under X) and histograms (the bin under X).
/// Other series types return an invalid sample.  @p xscale / @p yscale are the
/// axes' scales (interpolation happens in axis space).  With an @p index, long
/// series in unsorted order are read through it (XIndex::at()).
ProbeSample sample_series_at_x(const Series& s,
                               double        abs_x,
                               ProbeMode     mode,
                               ScaleType     xscale    = ScaleType::Linear,
                               ScaleType     yscale    = ScaleType::Linear,
                               XIndex*       index     = nullptr,
                               double        tolerance = 0.0);

/// One row of the compare-at-X readout.
struct CompareRow
{
    const Series* series       = nullptr;
    int           series_index = -1;    // position in Axes::series()
    ProbeSample   sample;               // absolute coordinates
    bool          right_axis = false;   // on the axes' twinx() twin (right Y axis)
};

/// Every visible, non-reference series of @p axes that has a value at
/// @p abs_x, in the requested order.  One with a gap there has the value of the
/// gap (NaN, +inf or -inf); these are last when sorted by value.
std::vector<CompareRow> compare_at_x(const Axes& axes,
                                     double      abs_x,
                                     ProbeMode   mode,
                                     CompareSort sort,
                                     XIndex*     index = nullptr);

/// compare_at_x() of @p axes followed by that of its twinx() twin (the right
/// Y axis, rows marked right_axis), each side in the requested order: values
/// in different units are not sorted against each other.
std::vector<CompareRow> compare_at_x_both_axes(const Axes& axes,
                                               double      abs_x,
                                               ProbeMode   mode,
                                               CompareSort sort,
                                               XIndex*     index = nullptr);

/// Order @p rows in place (exposed for tests).
void sort_compare_rows(std::vector<CompareRow>& rows, CompareSort sort);

// ─── Hit tests ───────────────────────────────────────────────────────────────

/// Closest point of segment (ax, ay)-(bx, by) to (px, py): parameter t in
/// [0, 1] along the segment and the squared distance.
struct SegmentClosest
{
    double t     = 0.0;
    double dist2 = 0.0;
};
SegmentClosest closest_on_segment(double ax, double ay, double bx, double by, double px, double py);

/// Index range [begin, end) of samples of sorted @p x within
/// [@p lo, @p hi], widened by one sample on each side so segments that cross
/// the window are included.
struct IndexRange
{
    size_t begin = 0;
    size_t end   = 0;
};
IndexRange sorted_window(const data::SampleView& x, double lo, double hi);

/// Bar of @p bars under absolute data point (x, y) (inside its rectangle,
/// either orientation); the last drawn bar wins where bars overlap.
std::optional<size_t> bar_at(const BarSeries& bars, double x, double y);

/// Histogram bin under absolute data point (x, y): x inside [edge_i, edge_i+1)
/// (the last bin includes its right edge) and y between 0 and the bin height.
std::optional<size_t> histogram_bin_at(const HistogramSeries& hist, double x, double y);

/// Histogram bin whose x range contains @p x (ignoring y).
std::optional<size_t> histogram_bin_at_x(const HistogramSeries& hist, double x);

/// Box plot under stored data point (x, y): its box, or a whisker as wide as its cap.
std::optional<size_t> box_at(const BoxPlotSeries& boxes, double x, double y);

/// Violin whose outline holds stored data point (x, y).
std::optional<size_t> violin_at(const ViolinSeries& violins, double x, double y);

/// Edges of a band at stored @p x: true when y lies between them.  @p index is the
/// sample left of x.
bool band_at(const BandSeries& band,
             double            x,
             double            y,
             size_t&           index,
             double&           lower,
             double&           upper);

/// Call @p fn(index, x, y) for the samples of @p s around x in [@p lo, @p hi],
/// in absolute coordinates, until it returns false: the samples of lines and
/// scatter plots, the heads of stems, the value of each bar and of each
/// histogram bin (at its centre).  Sorted x is searched, not scanned; the
/// neighbours just outside come too, and values may be NaN (a gap).
using SampleFn = std::function<bool(size_t, double, double)>;
void visit_samples(const Series& s, double lo, double hi, const SampleFn& fn);

/// Whether a stem, bar or histogram bin of @p s (from its base to its value), a
/// box plot, a violin or a band reaches into the box, in absolute coordinates.
bool area_in_box(const Series& s, double x_lo, double x_hi, double y_lo, double y_hi);

/// Contour level of the geometry point @p point_index (x_data()/y_data()).
std::optional<float> contour_level_for_point(const ContourSeries& contour, size_t point_index);

}   // namespace probe
}   // namespace spectra
