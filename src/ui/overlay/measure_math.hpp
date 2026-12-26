#pragma once

// Measure tool and data-tip maths, toolkit-free so it can be unit tested:
//   - snapping a screen position to the nearest drawn data sample,
//   - the measurement between two data points (data-space deltas, slope,
//     ratios on log axes, a distance only when both axes share a unit),
//   - formatting those numbers to the precision the view resolves,
//   - stepping / dragging a data tip along its series.
//
// Positions are always kept in data space; screen mapping goes through
// AxisMapping (axis space), so log axes measure and draw correctly.

#include <spectra/axes.hpp>
#include <spectra/series.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "axis_mapping.hpp"

namespace spectra::measure
{

// ─── Series sample access (line / scatter) ──────────────────────────────────

// Samples of a line or scatter series; 0 for other series types.
size_t point_count(const Series& series);

// Absolute (offset-included) data position of sample @p index.
bool point_at(const Series& series, size_t index, double& x, double& y);

// Central-difference dy/dx at sample @p index (one-sided at the ends).
// Line series only, and only where x is monotonic through the sample;
// false for scatter series, x reversals and non-finite results.
// With @p half_window > 0 (data X units) the slope is the least-squares fit
// of the samples within ±half_window of the sample (at least its
// neighbours), so dense noisy data reads the slope of the curve as drawn,
// not of two adjacent noisy samples.  @p reach gets the X distance of the
// farthest sample of that fit, 0 for a slope between the neighbours.
bool point_derivative(const Series& series,
                      size_t        index,
                      float&        dy_dx,
                      double        half_window = 0.0,
                      double*       reach       = nullptr);

// The slope for a readout, with the X range it is fitted over: "50.2 (±0.017 s)".
std::string slope_text(float dy_dx, double reach, const Axes* axes);

// Readout slope window: data X distance of SLOPE_HALF_WINDOW_PX screen pixels
// at @p x on @p axes (0 when unknown, which means adjacent samples).
inline constexpr double SLOPE_HALF_WINDOW_PX = 5.0;
double                  slope_half_window(const Axes* axes, double x);

// True when sample @p index of a line series is a local maximum or minimum
// (higher, or lower, than both neighbours).  Equal samples in a row count as one
// point, their first sample: a step of a rising staircase is no extremum.
// False at the two ends, for other series types and around non-finite values.
bool is_local_extremum(const Series& series, size_t index);

// The next local extremum after @p index in direction @p dir (+1 / -1), or
// nullopt when there is none before the end of the series.
std::optional<size_t> next_local_extremum(const Series& series, size_t index, int dir);

// Hover choice between the nearest sample and a nearer point on the line
// between two samples, both inside the snap radius.  The sample wins when it
// is a peak or trough (reading the exact extreme is the point of hovering
// there) or when samples are far enough apart on screen to be told apart;
// otherwise the line wins only when clearly closer.
inline constexpr float SEGMENT_BIAS_PX        = 3.0f;
inline constexpr float DISTINCT_SAMPLE_GAP_PX = 6.0f;
inline bool            hover_prefers_sample(bool  sample_is_extremum,
                                            float neighbour_gap_px,
                                            float sample_dist_px,
                                            float segment_dist_px)
{
    if (sample_is_extremum || neighbour_gap_px > DISTINCT_SAMPLE_GAP_PX)
        return true;
    return !(segment_dist_px + SEGMENT_BIAS_PX < sample_dist_px);
}

// ─── Snapping ───────────────────────────────────────────────────────────────

struct SnapPoint
{
    bool          found       = false;
    double        x           = 0.0;   // absolute data coordinates
    double        y           = 0.0;
    const Series* series      = nullptr;
    const Axes*   axes        = nullptr;   // that hold the series: @p axes or its twinx() twin
    size_t        index       = 0;
    double        distance_px = 0.0;
};

// Nearest sample of a visible line / scatter series of @p axes (or of its right
// Y axis, twinx) within @p radius_px screen pixels of (sx, sy).  Distances are measured on screen
// through @p map, so a log axis snaps to the point drawn under the cursor.
SnapPoint snap_to_data(const Axes&        axes,
                       const AxisMapping& map,
                       double             sx,
                       double             sy,
                       double             radius_px);

// ─── Measurement ────────────────────────────────────────────────────────────

// Unit written in an axis label: "Time (s)" -> "s", "Voltage [mV]" -> "mV",
// "Speed / m/s" -> "" (only a trailing (...) or [...] counts).
std::string axis_unit(std::string_view label);

struct Measurement
{
    double x0 = 0.0;   // data-space start and end points
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double dx = 0.0;   // data-space deltas (end - start)
    double dy = 0.0;

    bool   slope_valid = false;   // dy/dx (dx != 0)
    double slope       = 0.0;

    // Euclidean length, only meaningful when both axes are linear and carry
    // the same, known unit; otherwise X and Y units must not be mixed.
    bool   distance_valid = false;
    double distance       = 0.0;

    // Log axes: the ratio end/start (both > 0) and the decades it spans.
    bool   x_ratio_valid = false;
    double x_ratio       = 1.0;
    bool   y_ratio_valid = false;
    double y_ratio       = 1.0;
};

Measurement compute_measurement(double           x0,
                                double           y0,
                                double           x1,
                                double           y1,
                                ScaleType        xscale,
                                ScaleType        yscale,
                                std::string_view x_unit,
                                std::string_view y_unit);

// Data distance one screen pixel spans at data value @p v of an axis
// (`limits` in data space, `pixels` the viewport extent).  On a log axis it
// grows with v; 0 when unknown.
double pixel_resolution(ScaleType scale, AxisLimits limits, double pixels, double v);

// A data value / delta with as many digits as @p resolution resolves (0: six
// significant digits), never fixed "{:.4f}": 0.000123 -> "0.000123",
// 1234567 -> "1234567", 3.3677 at 0.01/px -> "3.37".
std::string format_value(double v, double resolution);

struct MeasureFormat
{
    std::string     x_unit{};
    std::string     y_unit{};
    ScaleType       xscale       = ScaleType::Linear;
    ScaleType       yscale       = ScaleType::Linear;
    double          x_resolution = 0.0;   // data per pixel (0 = full precision)
    double          y_resolution = 0.0;
    bool            x_datetime   = false;   // endpoints print as date-times
    bool            y_datetime   = false;
    const TimeZone* zone         = nullptr;   // of the date-times
    // Lead with the start / end values and, on a time axis, add 1/Δx in Hz
    // (the Measure tool; tip-to-tip labels sit next to tips showing them).
    bool endpoints = false;
    // "right axis": written after the values, in a plot with two Y axes.
    std::string y_axis{};
};

// Units (from the axis labels; seconds on a date-time axis), scales and the
// per-pixel resolution of @p axes at data point (x_at, y_at).
MeasureFormat measure_format(const Axes& axes, double x_at, double y_at);

// Label lines for a measurement, e.g.
//   "Δx  3.37 s", "Δy  -203 V", "slope  -60.4 V/s", "dist  5.2 m"
// with "(×12.5)" appended to a log axis delta; with fmt.endpoints first
// "start  1, 10" and "end  4.37, -193", and "1/Δx  0.297 Hz" after Δx when X
// is in seconds.
std::vector<std::string> measurement_lines(const Measurement& m, const MeasureFormat& fmt);

// "Δx  3.37 s", with the ratio on a log axis.
std::string x_difference_line(const Axes& axes, double from, double to, std::string_view unit);
// "3.37 s", in the unit of the x axis.
std::string x_difference_text(const Axes& axes, double from, double to, std::string_view unit);

// One end of the Measure tool's line: a data point on @p axes, which is the
// plot or its right Y axis (twinx).
struct MeasureEnd
{
    const Axes* axes    = nullptr;
    double      x       = 0.0;
    double      y       = 0.0;
    bool        snapped = false;   // an exact sample: shown in full precision
};

// Label lines of the Measure tool.  In a plot with two Y axes they name the
// axis; between ends on different axes there is no Δy, nor a slope.
std::vector<std::string> measure_tool_lines(const MeasureEnd& a, const MeasureEnd& b);

// ─── Screen geometry ────────────────────────────────────────────────────────

// Clip segment (x0, y0)-(x1, y1) to @p rect (Liang-Barsky), in place.  Returns
// false when no part of it is inside (or a coordinate is not finite).  Overlay
// lines between far-apart data points are clipped before drawing, so a deep
// zoom never feeds off-screen coordinates (or millions of dashes) to ImGui.
bool clip_segment(const Rect& rect, double& x0, double& y0, double& x1, double& y1);

// Dashes of @p dash_px for a line @p length_px long, at least 1 and at most
// MAX_DASHES.
constexpr int MAX_DASHES = 1024;
int           dash_count(double length_px, double dash_px);

// ─── Data tip navigation ────────────────────────────────────────────────────

// Index @p delta samples from @p index, clamped to the series; nullopt when
// the tip cannot move (already at that end, or no samples).
std::optional<size_t> step_index(const Series& series, size_t index, int delta);

// Sample a data tip dragged to screen position (sx, sy) snaps to: on x-sorted
// data the sample nearest in x (a tip slides along the curve as the mouse
// moves sideways), otherwise the sample nearest on screen.
// True when a tip on @p series slides sideways (x-sorted data).
bool                  slides_along_x(const Series& series);
std::optional<size_t> drag_index(const Series&      series,
                                 const AxisMapping& map,
                                 double             sx,
                                 double             sy);

}   // namespace spectra::measure
