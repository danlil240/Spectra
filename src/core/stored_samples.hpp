#pragma once

#include <cstddef>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>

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

    // Append points.  x and y must be of the same length.
    static void append(LineSeries& s, const Values& x, const Values& y);
    static void append(ScatterSeries& s, const Values& x, const Values& y);
    static void append(ChunkedLineSeries& s, const Values& x, const Values& y);

    // Replace point `index`; false if there is none.
    static bool set_point(LineSeries& s, std::size_t index, double x, double y);
    static bool set_point(ScatterSeries& s, std::size_t index, double x, double y);

    static data::SampleView x(const ChunkedLineSeries& s);
    static data::SampleView y(const ChunkedLineSeries& s);

   private:
    template <typename S>
    static void set_columns(S& s, const Values& x, const Values& y);
    template <typename S>
    static void append_columns(S& s, const Values& x, const Values& y);
    template <typename S>
    static bool set_columns_point(S& s, std::size_t index, double x, double y);
};

inline std::size_t size_of(const StoredSamples::Values& v)
{
    return v.floats.size() + v.doubles.size();
}

inline double value_at(const StoredSamples::Values& v, std::size_t i)
{
    return v.doubles.empty() ? static_cast<double>(v.floats[i]) : v.doubles[i];
}

}   // namespace spectra::detail
