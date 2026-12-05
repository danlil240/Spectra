#pragma once

// Keeps the stored floats of a live plot series precise.
//
// A LineSeries stores floats relative to x_offset() / y_offset().  Samples are
// appended as doubles, but the offset chosen for the first sample does not fit
// for ever: after an hour the newest time stamps would be a quarter of a
// millisecond apart at best.  SeriesPrecision moves the offsets along with the
// data, so the newest samples are always stored close to zero.
//
// Time stamps are rounded to TIME_TICK_S and x offsets are multiples of
// X_STEP_S, so x_offset() + x_data()[i] is exact for the recent samples and the
// same for every series of one message.  CSV export relies on that to put them
// in one row.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <vector>

#include <spectra/series.hpp>

namespace spectra::adapters::ros2
{

// Move the stored samples to the offsets x_offset() + dx and y_offset() + dy.
// The logical values stay the same.  UI thread only; samples a producer thread
// appends (as doubles) at the same time are kept.
inline void shift_series_offsets(LineSeries& series, double dx, double dy)
{
    series.commit_pending();
    const auto shifted = [](std::span<const float> values, double by)
    {
        std::vector<float> out(values.size());
        std::transform(values.begin(),
                       values.end(),
                       out.begin(),
                       [by](float v) { return static_cast<float>(static_cast<double>(v) - by); });
        return out;
    };
    // The offset is set before the data: the commit below applies the shifted
    // data first and then converts queued appends with the new offset.
    if (dx != 0.0)
    {
        const std::vector<float> xs = shifted(series.x_data(), dx);
        series.x_offset(series.x_offset() + dx);
        series.set_x(std::span<const float>(xs));
    }
    if (dy != 0.0)
    {
        const std::vector<float> ys = shifted(series.y_data(), dy);
        series.y_offset(series.y_offset() + dy);
        series.set_y(std::span<const float>(ys));
    }
    series.commit_pending();
}

class SeriesPrecision
{
   public:
    // X offsets are multiples of this many seconds.
    static constexpr double X_STEP_S = 64.0;

    // Resolution of live time stamps, 2^-18 s (3.8 us): the spacing of floats
    // just below X_STEP_S.
    static constexpr double TIME_TICK_S = 1.0 / 262144.0;

    // Y needs an offset when its magnitude is more than this many times its
    // spread (the rule of the core's double-precision setters).
    static constexpr double Y_MAGNITUDE_TO_RANGE = 64.0;

    // X value to append for a sample at `seconds` after the time origin.
    static double time_x(double seconds)
    {
        return std::nearbyint(seconds / TIME_TICK_S) * TIME_TICK_S;
    }

    // Tell about a presented Y value before it is appended.  Any thread.
    void note_y(double y)
    {
        if (std::isfinite(y) && static_cast<double>(static_cast<float>(y)) != y)
            y_needs_double_.store(true, std::memory_order_relaxed);
    }

    // Move the offsets if the newest samples need it.  UI thread, once per
    // frame, for series whose X is time.  Returns true if an offset moved.
    bool recenter(LineSeries& series)
    {
        series.commit_pending();
        const auto xs = series.x_data();
        if (xs.empty() || !std::isfinite(xs.back()))
            return false;

        const double stored   = static_cast<double>(xs.back());
        const double newest   = series.x_offset() + stored;
        const bool   off_grid = std::fmod(series.x_offset(), X_STEP_S) != 0.0;
        double       dx       = 0.0;
        if (off_grid || std::abs(stored) >= X_STEP_S)
            dx = std::floor(newest / X_STEP_S) * X_STEP_S - series.x_offset();

        const double dy = y_shift(series, newest);
        if (dx == 0.0 && dy == 0.0)
            return false;
        shift_series_offsets(series, dx, dy);
        return true;
    }

   private:
    // Scans Y at most once per second of data, and only when a value that
    // floats cannot hold exactly was seen.
    double y_shift(const LineSeries& series, double newest_x)
    {
        if (!y_needs_double_.load(std::memory_order_relaxed))
            return 0.0;
        if (std::abs(newest_x - last_y_check_x_) < 1.0)
            return 0.0;
        last_y_check_x_ = newest_x;

        float lo = std::numeric_limits<float>::infinity();
        float hi = -std::numeric_limits<float>::infinity();
        for (float v : series.y_data())
        {
            if (!std::isfinite(v))
                continue;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        if (lo > hi)
            return 0.0;
        const double range = static_cast<double>(hi) - static_cast<double>(lo);
        const double magnitude =
            std::max(std::abs(static_cast<double>(lo)), std::abs(static_cast<double>(hi)));
        if (magnitude <= Y_MAGNITUDE_TO_RANGE * range)
            return 0.0;
        return static_cast<double>(lo) + 0.5 * range;
    }

    std::atomic<bool> y_needs_double_{false};
    double            last_y_check_x_{-std::numeric_limits<double>::infinity()};
};

}   // namespace spectra::adapters::ros2
