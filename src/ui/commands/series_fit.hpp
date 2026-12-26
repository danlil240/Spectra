#pragma once

// series_fit.hpp — the curve of a fit (math/curve_fit.hpp) as a series of a plot, and
// what is said about it.

#include <memory>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>

#include "core/stored_samples.hpp"
#include "math/curve_fit.hpp"
#include "ui/data/series_statistics.hpp"

namespace spectra
{

class TimeZone;
class UndoManager;

// The samples of a series as they are now, for another thread: it may read them while
// the series changes.  To be destroyed on the thread of the series.
struct FitSource
{
    detail::StoredSamples::Columns samples;
    double                         x_offset = 0.0;
    double                         y_offset = 0.0;
};

// Null for a series that has no samples to fit: not a 2D line or scatter, or a
// reference line.
std::unique_ptr<FitSource> fit_source(const Series& series);

// Its samples in `range` (absolute x), or all.
FitData fit_data(const FitSource& source, bool dates, const std::optional<XRange>& range);

// The x at which the curve is drawn, relative to the x offset of the data: as many as
// its bends need.
std::vector<double> fit_curve_x(const FitResult& fit, bool log_x);

// "speed · fit: y = 2.5·x - 1.2"
std::string fit_series_name(const Series&      source,
                            const FitResult&   fit,
                            const FitSettings& settings);

// "t = seconds since 2027-01-15 10:00:00 UTC+2", "t counted from 1800000000"; empty when
// the equation is of the x of the plot.  Without a zone (Axes::date_zone()) the time is as
// it is in the data.
std::string fit_origin_text(const FitResult& fit, bool dates, const TimeZone* zone = nullptr);

// Everything about the fit with all digits, to copy.
std::string fit_text(const Series&      source,
                     const FitResult&   fit,
                     const FitSettings& settings,
                     bool               dates,
                     const TimeZone*    zone = nullptr);

struct AddedFit
{
    Series* curve     = nullptr;
    Axes*   residuals = nullptr;   // the new subplot
};

// Adds the curve next to `source`, which `axes` of `figure` owns, and when `residuals` is
// set a subplot with what the samples in `range` are above it.  One undo step.
AddedFit add_fit(UndoManager*                 undo,
                 Figure&                      figure,
                 Axes&                        axes,
                 const Series&                source,
                 const FitResult&             fit,
                 const FitSettings&           settings,
                 const std::optional<XRange>& range,
                 bool                         residuals);

}   // namespace spectra
