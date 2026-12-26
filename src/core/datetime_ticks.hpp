#pragma once

// Date-time axis ticks: values are Unix epoch seconds (UTC), written as the wall
// clock of a time zone shows them (UTC without one).  Ticks land on
// calendar-aligned instants (whole seconds, minutes, hours, days, months,
// years) and labels show only what changes between ticks ("14:30", "Mar 05",
// "2024").  The coarser context (date of an intraday axis, year of a day or
// month axis) goes into TickResult::offset_label, drawn in the axis corner.
//
// Used by Axes::compute_x_ticks()/compute_y_ticks() when the axis is in
// date-time mode (Axes::xaxis_datetime(true)), so the renderer and the SVG
// exporter label date-time axes the same way.

#include <cstdint>
#include <spectra/axes.hpp>
#include <string>
#include <vector>

#include "core/axis_ticks.hpp"

namespace spectra
{

class TimeZone;

/// A UTC calendar date-time.
struct CivilTime
{
    int64_t year   = 1970;
    int     month  = 1;   // 1..12
    int     day    = 1;   // 1..31
    int     hour   = 0;
    int     minute = 0;
    double  second = 0.0;   // [0, 60), with fraction
};

/// Days since 1970-01-01 of a proleptic Gregorian date.
int64_t days_from_civil(int64_t year, int month, int day);

/// UTC calendar fields of epoch seconds @p t.
CivilTime civil_from_epoch(double t);

/// Values from here on are taken for Unix epoch seconds (year 2001+).
inline constexpr double EPOCH_SECONDS_MIN = 1.0e9;

/// Whether epoch seconds @p t are a time of day without a date: the days around 1970-01-01
/// (24:10:00 is ten past midnight).  Labels and readouts then show no date.
constexpr bool is_time_of_day(double t)
{
    return t >= -86400.0 && t < 2.0 * 86400.0;
}

/// Date-time ticks for epoch-second limits [@p lo, @p hi].  Uses axis_px,
/// target_px and labels_side_by_side from @p opt.  @p lo > @p hi is a reversed
/// axis: offset_label (the date) is that of the tick at its end.
///
/// With a @p zone the ticks are on whole hours and days of its clock and
/// offset_label ends with it ("2026-10-25 UTC+1").  Where the clock changes the
/// first tick after it says so ("02:00 UTC+1"), so that no two ticks read the
/// same.  Times of day without a date have no zone.
TickResult generate_datetime_ticks(double                   lo,
                                   double                   hi,
                                   const LinearTickOptions& opt  = {},
                                   const TimeZone*          zone = nullptr);

/// Labels for ticks at given times, written as generate_datetime_ticks() does:
/// with the coarsest unit that shows every time exactly.
TickResult label_datetime_ticks(std::vector<double> positions,
                                bool                reversed = false,
                                const TimeZone*     zone     = nullptr);

/// One epoch-second value as a date-time of @p zone for cursor readouts (tooltips,
/// data tips, crosshair labels, status bar): "2024-03-05 14:30:12".
/// @p resolution is the smallest time step that matters (e.g. what one screen
/// pixel spans): >= 1 day prints the date only, >= 1 minute drops the seconds,
/// below 1 s adds as many fractional digits as it needs (up to 6).  0 means
/// unknown: whole seconds, plus milliseconds when the value has a fraction.
/// A time the clock shows twice, before and after it is put back, has its
/// offset: "2026-10-25 02:30:00 UTC+1".
std::string format_datetime_readout(double          t,
                                    double          resolution = 0.0,
                                    const TimeZone* zone       = nullptr);

}   // namespace spectra
