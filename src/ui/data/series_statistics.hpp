#pragma once

// series_statistics.hpp — descriptive statistics of a series' samples, shared
// by the Inspector (one series) and the Statistics table (every series of a
// figure).  No ImGui.

#include <cstddef>
#include <cstdint>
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

// One column of a series' samples.
struct SampleColumn
{
    std::string         name;      // "X Axis", "Z Axis", "Lower Edge", "At x = 2", "Values"
    data::SampleView    samples;   // raw, without the offset
    double              offset = 0.0;
    char                axis   = 0;       // 'x', 'y' or 'z': the axis it lies along; 0: none
    bool                values = true;    // what was measured; false: where, or how often
    bool                sorted = false;   // ascending, without NaN
    std::vector<double> own;              // the samples, if the series has no array of them

    SampleColumn()                                   = default;
    SampleColumn(SampleColumn&&) noexcept            = default;
    SampleColumn& operator=(SampleColumn&&) noexcept = default;
};

// The samples of any series type but the box plot, which keeps statistics only:
// what it was made from, not the points of its drawing.  A violin has a column of
// values for each of its shapes, a band one for each edge.
std::vector<SampleColumn> sample_columns(const Series& s);

struct XRange
{
    double lo = 0.0;
    double hi = 0.0;
};

// The range between the cursors A and B, and the plots (hosts, not twins) whose x
// it is of.
struct CursorRange
{
    XRange                   x;
    std::vector<const Axes*> axes;
};

struct SeriesStatistics
{
    size_t count       = 0;   // samples looked at (those inside the x range, if any)
    size_t x_finite    = 0;
    size_t y_finite    = 0;
    size_t y_nonfinite = 0;   // NaN / Inf y, skipped
    size_t read        = 0;   // samples read to find them
    double xmin        = 0.0;
    double xmax        = 0.0;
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

// Statistics of the (first) values of `s`, called y here, with the offsets
// applied.  With `x_range`, only the samples whose x lies in [lo, hi] count
// (series without x samples ignore it).
SeriesStatistics compute_series_statistics(const Series&         s,
                                           std::optional<XRange> x_range = std::nullopt);

// ─── All that the Inspector lists of a series ───────────────────────────────

struct StatValue
{
    enum class Kind : uint8_t
    {
        Value,        // a value on the axis: a date on a date axis
        Difference,   // of two values, in the unit of the axis
        Count,        // of samples
    };
    const char* label = "";
    double      value = 0.0;
    Kind        kind  = Kind::Value;
};

struct StatSection
{
    std::string            title;
    char                   axis = 0;   // SampleColumn::axis
    XRange                 range;      // of its samples, for statistics_text()
    std::vector<StatValue> values;
};

struct SeriesDescription
{
    size_t                   points    = 0;
    size_t                   nonfinite = 0;   // NaN / Inf values, skipped
    std::vector<StatSection> sections;        // none is empty
    std::vector<float>       preview;         // at most ~200 values for a small line; empty: none
};

SeriesDescription describe_series(const Series& s);

// ─── Numbers as text ────────────────────────────────────────────────────────

// A value on an axis ('x' or 'y') of `axes`, with the digits that tell values in
// `range` apart: 2700754, not 2.70075e+06.  A date on a date axis.
std::string statistics_text(const Axes* axes, char axis, double v, const XRange& range);

// The same to copy: it reads back as the value.
std::string exact_text(const Axes* axes, char axis, double v);

std::string stat_value_text(const Axes*        axes,
                            const StatSection& section,
                            const StatValue&   v,
                            bool               exact = false);

// ─── Extent of an axes' data ────────────────────────────────────────────────

struct AxesExtent
{
    size_t points = 0;   // of every series, hidden ones too
    // Ranges with the x/y offsets applied; lo > hi when there is no sample.
    XRange x;
    XRange y;
};

AxesExtent compute_axes_extent(const Axes& ax);

// compute_axes_extent() of the axes asked for last.  It reads every sample, so
// it runs again only when a series, its data or its offset changed.
class AxesExtentCache
{
   public:
    const AxesExtent& get(const Axes& ax);
    uint64_t          computed() const { return computed_; }   // times it ran

   private:
    struct Key
    {
        uint64_t series                       = 0;
        uint64_t generation                   = 0;
        double   x_offset                     = 0.0;
        double   y_offset                     = 0.0;
        bool     operator==(const Key&) const = default;
    };
    std::vector<Key> key_;
    AxesExtent       extent_;
    uint64_t         computed_ = 0;
};

// ─── Statistics table ───────────────────────────────────────────────────────

struct StatisticsRow
{
    const Series*    series = nullptr;
    const Axes*      axes   = nullptr;     // the axes that holds it (a twin for right-Y series)
    std::string      name;                 // legend label, else "Series N"; "(lower edge)"
    bool             right_axis = false;   // plotted on the right Y axis (twinx)
    SeriesStatistics stats;
};

// One row per visible series of the figure's 2D axes and their right-Y twins (one
// for each edge of a band, for each box and each violin), in plot order; only the series in `only`
// when it is not empty.  With `visible_range`, each row covers the x range its axes shows;
// with `between`, that range, and there are rows for its axes only.
std::vector<StatisticsRow> statistics_rows(const Figure&                  fig,
                                           std::span<const Series* const> only,
                                           bool                           visible_range,
                                           const CursorRange*             between = nullptr);

// The rows as tab-separated text with a header line, for the clipboard.
std::string statistics_tsv(const std::vector<StatisticsRow>& rows);

}   // namespace spectra
