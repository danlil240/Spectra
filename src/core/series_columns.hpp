#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <span>
#include <vector>

#include "data/block_bounds.hpp"
#include "data/column.hpp"
#include "data/sample_view.hpp"

namespace spectra
{

class LineSeries;
class ScatterSeries;
class Series;

// True when x is non-decreasing AND contains no NaN.  std::is_sorted alone
// reports NaN-separated traces (e.g. {0, 1, NaN, 0, 1}) as sorted because every
// comparison against NaN is false; render culling would then binary-search an
// unsorted array and drop visible segments.
template <typename It>
bool x_sorted_without_nan(It first, It last)
{
    if (first == last)
        return true;
    if (std::isnan(*first))
        return false;
    It prev = first;
    for (It it = std::next(first); it != last; prev = it, ++it)
    {
        if (std::isnan(*it) || *it < *prev)
            return false;
    }
    return true;
}

namespace detail
{

// The x and y samples of a line or scatter series, relative to its offsets.
//
// What is derived from them (extents, the float copy) catches up when it is
// asked, so an append costs nothing but the append.  That happens in const
// functions, under a mutex: several threads may read at the same time, as long
// as none of them changes the series.
class SeriesColumns
{
   public:
    SeriesColumns() = default;
    SeriesColumns(const SeriesColumns& other);
    SeriesColumns& operator=(const SeriesColumns& other);
    ~SeriesColumns() = default;

    [[nodiscard]] const data::Column& x() const { return x_.column; }
    [[nodiscard]] const data::Column& y() const { return y_.column; }
    // x and y can be replaced one at a time: only this many samples are points.
    [[nodiscard]] std::size_t point_count() const
    {
        return std::min(x_.column.size(), y_.column.size());
    }
    // x ascends and has no NaN.  A late or missing one counts for as long as it
    // is there: once it was trimmed from the front, x is sorted again.
    [[nodiscard]] bool x_sorted() const { return x_.column.first_index() >= x_ascends_from_; }

    void set_x(std::span<const float> x);
    void set_y(std::span<const float> y);
    // The samples are x[i] - origin.
    void set_x(std::span<const double> x, double origin = 0.0);
    void set_y(std::span<const double> y, double origin = 0.0);
    // The x samples of @p from: they are shared until either series changes.
    void share_x(const SeriesColumns& from);
    void append(float x, float y) { push(x, y); }
    void append(double x, double y) { push(x, y); }

    // The third coordinate of the points, for a 3D plot shown flat: absolute, one
    // per point.  Empty when there is none.  Points added or replaced without one
    // take it from all of them; removing and editing points leaves it.
    [[nodiscard]] const data::Column& depth() const { return depth_; }
    // False, and none kept, unless there is one value per point.
    bool set_depth(data::Column depth);
    // Append, with the third coordinate of the point.
    void append(double x, double y, double depth);
    // Append of absolute values.  The first finite one may pick the series' offsets
    // (pick_stream_origins).
    void append_absolute(double x, double y, double& x_offset, double& y_offset);
    // The same with a y that is stored as it is.
    void append_absolute_x(double x, double y, double& x_offset);
    // Before floats replace the samples: they are not relative to an offset that
    // an append picked.  Offsets the program set stay.
    void drop_picked_x(double& x_offset) { drop_picked(x_, x_offset); }
    void drop_picked_y(double& y_offset) { drop_picked(y_, y_offset); }

    // Replace one sample; false if there is none at `index`.
    bool set_x_at(std::size_t index, double value);
    bool set_y_at(std::size_t index, double value);

    // Remove the points with x below (above) a threshold; x must ascend.  Returns
    // how many.  A float threshold is compared with x rounded to float, as the
    // caller sees it in x_floats().
    std::size_t erase_before(float x) { return erase_first(rounded(x, false)); }
    std::size_t erase_before(double x) { return erase_first(points_x().lower_bound(x)); }
    std::size_t erase_after(float x) { return erase_from(rounded(x, true)); }
    std::size_t erase_after(double x) { return erase_from(points_x().upper_bound(x)); }
    std::size_t erase_first(std::size_t count);
    // Remove the oldest points so that at most `max_points` stay.
    std::size_t trim(std::size_t max_points)
    {
        const std::size_t count = point_count();
        return count > max_points ? erase_first(count - max_points) : 0;
    }

    // The samples rounded to float, as one array: the column's own memory, or a
    // copy that is kept up to date.  Valid until the samples change.
    [[nodiscard]] std::span<const float> x_floats() const { return floats(x_); }
    [[nodiscard]] std::span<const float> y_floats() const { return floats(y_); }

    // Extent of the finite samples; see data::Bounds for the offset.
    [[nodiscard]] data::Bounds x_bounds(double offset) const { return bounds(x_, offset); }
    [[nodiscard]] data::Bounds y_bounds(double offset) const { return bounds(y_, offset); }
    // The same of the points [lo, hi).
    [[nodiscard]] data::Bounds x_bounds(double offset, std::size_t lo, std::size_t hi) const;
    [[nodiscard]] data::Bounds y_bounds(double offset, std::size_t lo, std::size_t hi) const;

    // Changes when samples are replaced, edited or removed from the end, and no
    // two series ever have the same one.  While it stays, the points only got
    // more at the end and fewer at the start: the sample at a stream index
    // (first_index() of the columns + position) is the same.
    [[nodiscard]] std::uint64_t edition() const { return edition_; }

    // Allocated bytes, float copies included.
    [[nodiscard]] std::size_t memory_bytes() const;

   private:
    struct Axis
    {
        data::Column column;
        double       picked = 0.0;   // offset an append picked, 0 = none

        // Derived, guarded by mutex_.
        mutable data::BlockBounds  bounds;
        mutable std::vector<float> copy;   // samples from stream index copy_begin
        mutable std::uint64_t      copy_begin = 0;

        // After samples changed other than at the end.
        void forget_derived();
    };

    // After samples of `axis` changed other than at the end.
    void changed(Axis& axis);

    void x_replaced();
    void y_replaced();
    template <typename T>
    void push(T x, T y);

    static void drop_picked(Axis& axis, double& offset)
    {
        if (axis.picked != 0.0 && offset == axis.picked)
            offset = 0.0;
        axis.picked = 0.0;
    }
    [[nodiscard]] data::SampleView points_x() const
    {
        return data::SampleView(x_.column).first(point_count());
    }
    [[nodiscard]] std::size_t            rounded(float x, bool after) const;
    std::size_t                          erase_from(std::size_t keep);
    [[nodiscard]] std::span<const float> floats(const Axis& axis) const;
    [[nodiscard]] data::Bounds           bounds(const Axis& axis, double offset) const;

    Axis               x_;
    Axis               y_;
    data::Column       depth_;                // empty or point_count() long
    std::uint64_t      x_ascends_from_ = 0;   // stream index: from there on x is sorted
    std::uint64_t      edition_        = new_edition();
    mutable std::mutex mutex_;

    static std::uint64_t new_edition();
};

}   // namespace detail

// The samples of a series in full precision, relative to its offsets.  Borrowed:
// valid until the series changes.
data::SampleView x_samples(const LineSeries& s);
data::SampleView y_samples(const LineSeries& s);
data::SampleView x_samples(const ScatterSeries& s);
data::SampleView y_samples(const ScatterSeries& s);

// The third coordinate of the points of a line or scatter that shows a 3D curve
// flat; empty for any other (SeriesColumns::depth()).
data::SampleView depth_samples(const Series& s);

// Whether both have the same samples; two NaN are the same.
bool same_samples(const data::SampleView& a, const data::SampleView& b);

// Where the points of a series are in the stream of its appends.  Equal editions:
// the points at the same stream index are the same (SeriesColumns::edition()).
struct StreamPosition
{
    std::uint64_t edition = 0;   // 0: not known
    std::uint64_t first   = 0;   // stream index of the first point
};
StreamPosition stream_position(const LineSeries& s);
StreamPosition stream_position(const ScatterSeries& s);

// The axis along which a line has no ends: a reference line (Axes::hline(),
// vline()) crosses the plot wherever the view is, its two points only say where.
enum class Endless : std::uint8_t
{
    No,
    AlongX,
    AlongY,
};
Endless endless_axis(const LineSeries& s);

}   // namespace spectra
