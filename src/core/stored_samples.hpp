#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/series_columns.hpp"
#include "data/block_bounds.hpp"
#include "data/column.hpp"
#include "data/sample_view.hpp"

namespace spectra::detail
{

// The samples of a series as it stores them, relative to its offsets.  For code
// that moves samples between figures, files and processes together with the
// offsets: the double setters of the public API take absolute values instead,
// and may pick an offset.
//
// Each axis comes as floats or as doubles (Column::ChunkSpan).
struct StoredSamples
{
    using Values = data::Column::ChunkSpan;

    // Replace the samples; the offsets stay as they are.
    static void set(LineSeries& s, const Values& x, const Values& y);
    static void set(ScatterSeries& s, const Values& x, const Values& y);

    // The same for states: y holds an index into `names` for each sample, NaN for none.
    // `slots` are the palette slots the names have where they come from.
    static void set(StateSeries&                   s,
                    const Values&                  x,
                    const Values&                  y,
                    std::vector<std::string>       names,
                    std::span<const std::uint32_t> slots);

    // Give `s` the x samples and x offset of `from`.  They take memory once until
    // one of the two series changes them.
    static void share_x(LineSeries& s, const LineSeries& from);

    // Series::x_offset() without the time shift, which this leaves as it is.
    static double source_x_offset(const Series& s) { return s.x_offset_; }
    static void   source_x_offset(Series& s, double offset);

    // The axes it is on; nullptr when on none.
    static const AxesBase* axes(const Series& s) { return s.owning_axes_; }

    // Give the points of `s` a third coordinate (SeriesColumns::depth()); none when
    // there is not one per point.
    static void set_depth(LineSeries& s, data::Column depth);
    static void set_depth(ScatterSeries& s, data::Column depth);
    // The same for a line or a scatter; nothing for another type or an empty column.
    static void set_depth(Series& s, data::Column depth);

    // Append points.  x and y must be of the same length.
    static void append(LineSeries& s, const Values& x, const Values& y);
    static void append(ScatterSeries& s, const Values& x, const Values& y);
    static void append(ChunkedLineSeries& s, const Values& x, const Values& y);
    // The same with the third coordinate of each.
    static void append(LineSeries& s, const Values& x, const Values& y, const Values& depth);
    static void append(ScatterSeries& s, const Values& x, const Values& y, const Values& depth);
    // Append states: absolute x, and for each an index into `names`, NaN for none.
    static void append(StateSeries&                    s,
                       std::span<const double>         x,
                       std::span<const double>         states,
                       const std::vector<std::string>& names);

    // Replace point `index`; false if there is none.
    static bool set_point(LineSeries& s, std::size_t index, double x, double y);
    static bool set_point(ScatterSeries& s, std::size_t index, double x, double y);

    // Copies of the x and y columns.  They share the samples until the series
    // changes: see data::Column for who may read and destroy them.
    using Columns = std::pair<data::Column, data::Column>;
    static Columns columns(const LineSeries& s);
    static Columns columns(const ScatterSeries& s);
    static Columns columns(const ChunkedLineSeries& s);
    static Columns columns(const StateSeries& s);

    // The values of an image or contour, the points of a 3D series (x, y, z) and
    // the data of a mesh as they are now: see SharedValues.
    template <class T>
    using Lent   = std::shared_ptr<const std::vector<T>>;
    using Lent3D = std::array<Coordinates::Shared, 3>;
    static Lent<float>         values(const ImageSeries& s);
    static Lent<float>         values(const ContourSeries& s);
    static Lent3D              points(const LineSeries3D& s);
    static Lent3D              points(const ScatterSeries3D& s);
    static Lent3D              points(const SurfaceSeries& s);
    static Coordinates::Shared vertices(const MeshSeries& s);
    static Lent<std::uint32_t> indices(const MeshSeries& s);

    // All of a series that is not kept in columns (3D series, stems, the lines of
    // a contour) as it is now: its spans stay valid while this lives.  The rules
    // of SharedValues.  Null for another type.
    static std::shared_ptr<const void> share(const Series& s);

    // Where the samples are in the stream of appends (StreamPosition).  Types
    // that are only set as a whole get a new edition with every change.
    static StreamPosition position(const Series& s);
    static StreamPosition position(const ChunkedLineSeries& s);

    static data::SampleView x(const ChunkedLineSeries& s);
    static data::SampleView y(const ChunkedLineSeries& s);
    // Extent of the finite x (y) of the points [lo, hi); see data::Bounds.
    static data::Bounds x_bounds(const ChunkedLineSeries& s, std::size_t lo, std::size_t hi);
    static data::Bounds y_bounds(const ChunkedLineSeries& s, std::size_t lo, std::size_t hi);

   private:
    template <typename S>
    static void set_columns(S& s, const Values& x, const Values& y);
    template <typename S>
    static void append_columns(S& s, const Values& x, const Values& y);
    template <typename S>
    static void append_columns(S& s, const Values& x, const Values& y, const Values& depth);
    template <typename S>
    static bool set_columns_point(S& s, std::size_t index, double x, double y);
};

// A copy of an axis: as floats when these hold every sample exactly.
struct SampleCopy
{
    std::vector<float>  floats;
    std::vector<double> doubles;   // instead of floats

    SampleCopy() = default;
    explicit SampleCopy(std::vector<float> values) : floats(std::move(values)) {}
    explicit SampleCopy(std::vector<double> values);
    explicit SampleCopy(const data::SampleView& v);

    [[nodiscard]] std::size_t           size() const { return floats.size() + doubles.size(); }
    [[nodiscard]] StoredSamples::Values values() const
    {
        return {.floats = floats, .doubles = doubles};
    }
};

// The same as a column, `offset` added to every sample.
data::Column column_of(const data::SampleView& v, double offset = 0.0);
data::Column column_of(const StoredSamples::Values& v);

// The x and y of a line or scatter; empty for another type.
data::SampleView stored_x(const Series& s);
data::SampleView stored_y(const Series& s);

inline std::size_t size_of(const StoredSamples::Values& v)
{
    return v.floats.size() + v.doubles.size();
}

inline double value_at(const StoredSamples::Values& v, std::size_t i)
{
    return v.doubles.empty() ? static_cast<double>(v.floats[i]) : v.doubles[i];
}

}   // namespace spectra::detail
