#pragma once

// time_axis.hpp — the two ways a time x axis is shown.
//
//  - date/time: x values are Unix epoch seconds and the ticks are calendar
//    labels (Axes::xaxis_datetime(true)).
//  - seconds from start: the same data shifted so the first sample is 0
//    (Axes::xaxis_time_origin() remembers the Unix time of that 0).
//
// CSV datetime columns start in the first view, log files (MCAP, ULog) in the
// second; the "X axis as date/time" command switches an axes between them.

#include <vector>

#include "core/datetime_ticks.hpp"
#include "core/stored_samples.hpp"

namespace spectra
{

class Axes;
class Series;

// The x of a line, a scatter or a strip of states, as stored; empty for other types.
data::SampleView times_of(const Series& series);

// Seconds per unit of the Unix time `t`, told by its size: pandas, ROS and most
// loggers write milli-, micro- or nanoseconds.  1 for seconds and anything smaller.
double epoch_unit(double t);

// Absolute x values read from a file, on the time base of `ax`: Unix times in
// milli-, micro- or nanoseconds become seconds, less the axes' origin when it
// counts from one.  Other axes, and values that are no Unix times, stay.
void to_axis_time(const Axes& ax, std::vector<double>& x);

// Switch `ax` to date/time ticks (`on`) or to seconds from start.  Epoch-scale
// data is shifted so the readout stays meaningful either way, and turned into
// seconds if it is in a smaller unit; data that is already small (boot time,
// plain seconds) only changes its tick labels.
void set_x_axis_datetime(Axes& ax, bool on);
// Same for several axes at once (subplots that share their x axis): they get
// one common origin and their limits move together.
void set_x_axis_datetime(const std::vector<Axes*>& axes, bool on);

// Whether the x of `ax`, on whichever time base, are known to be Unix times: numbers of
// that size, or of a log.  Dates read from texts without a zone are not, and an axis of
// those that was switched to seconds is not either.
bool has_unix_times(const Axes& ax);

// For a log series whose first sample is at Unix/boot time `first_time` and
// that is about to be added to `ax`: the amount to subtract from its
// timestamps so it lands on the axes' time base.  An axes without data showing
// seconds takes `first_time` as its origin when that is epoch-scale; a
// date/time axes keeps absolute times (returns 0).  Of a log in Unix time and one
// in seconds since boot on one axes, the first counts from its start and the second
// stays as it is, in either order.
double log_time_shift(Axes& ax, double first_time);

}   // namespace spectra
