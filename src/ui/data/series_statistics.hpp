#pragma once

// series_statistics.hpp — descriptive statistics of a series' samples, shared
// by the Inspector (one series) and the Statistics table (every series of a
// figure).  No ImGui.

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "data/sample_view.hpp"

namespace spectra
{

class Axes;
class Figure;
class Series;

// The x and y samples of any series type (raw, without x/y offsets): line,
// scatter, bar, stem and 3D lines/scatters have both; histograms, surfaces,
// images and contours only values (y).
void series_xy_data(const Series&     s,
                    data::SampleView& x_data,
                    data::SampleView& y_data,
                    size_t&           count);

// Linear-interpolated percentile (p in 0..1) of ascending `sorted`.
double sorted_percentile(const std::vector<double>& sorted, double p);

struct XRange
{
    double lo = 0.0;
    double hi = 0.0;
};

struct SeriesStatistics
{
    size_t count       = 0;   // samples looked at (those inside the x range, if any)
    size_t x_finite    = 0;
    size_t y_finite    = 0;
    size_t y_nonfinite = 0;   // NaN / Inf y, skipped
    double xmin        = 0.0;
    double xmax        = 0.0;
    double x_mean      = 0.0;
    double ymin        = 0.0;
    double ymax        = 0.0;
    double y_mean      = 0.0;
    double y_median    = 0.0;
    double y_std       = 0.0;   // sample standard deviation (n - 1)
    double y_rms       = 0.0;
    double p05         = 0.0;   // percentiles: only when y_finite >= 4
    double p25         = 0.0;
    double p75         = 0.0;
    double p95         = 0.0;
};

// Statistics of `s` with its x/y offsets applied.  With `x_range`, only the
// samples whose x lies in [lo, hi] count (series without x samples ignore it).
SeriesStatistics compute_series_statistics(const Series&         s,
                                           std::optional<XRange> x_range = std::nullopt);

// ─── Statistics table ───────────────────────────────────────────────────────

struct StatisticsRow
{
    const Series*    series = nullptr;
    const Axes*      axes   = nullptr;     // the axes that holds it (a twin for right-Y series)
    std::string      name;                 // legend label, else "Series N"
    bool             right_axis = false;   // plotted on the right Y axis (twinx)
    SeriesStatistics stats;
};

// One row per visible series of the figure's 2D axes and their right-Y twins,
// in plot order; only the series in `only` when it is not empty.  With
// `visible_range`, each row covers the x range its axes shows.
std::vector<StatisticsRow> statistics_rows(const Figure&                  fig,
                                           std::span<const Series* const> only,
                                           bool                           visible_range);

// The rows as tab-separated text with a header line, for the clipboard.
std::string statistics_tsv(const std::vector<StatisticsRow>& rows);

}   // namespace spectra
