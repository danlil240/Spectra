#pragma once

// limit_monitor.hpp — which series went beyond their limits (Series::value_limits()),
// when, how far and for how long.  Samples are read once: of a live signal only the new
// ones, of a long recording a part per call.  No UI here.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "core/value_limits.hpp"

namespace spectra::limits
{

/// One time that a series was beyond a limit: from the first sample out there to the
/// first one back.
struct Violation
{
    LimitLevel  level   = LimitLevel::Warning;   // the worst it reached
    bool        high    = true;                  // above the limits, not below
    bool        active  = false;                 // it has not come back yet
    double      start   = 0.0;                   // x
    double      end     = 0.0;                   // x; active: of the last sample
    double      peak    = 0.0;                   // the value farthest out
    double      peak_x  = 0.0;
    std::size_t samples = 0;

    [[nodiscard]] double duration() const { return end > start ? end - start : start - end; }
};

/// What is known of one series.
struct SeriesLog
{
    // More would only be noise around a limit: the oldest ones go.
    static constexpr std::size_t KEPT = 1000;

    std::uint64_t         series = 0;   // Series::instance_id()
    std::deque<Violation> violations;   // the oldest first
    std::size_t           warnings = 0;
    std::size_t           alarms   = 0;                    // with those not kept
    LimitLevel            now      = LimitLevel::Normal;   // of the last sample
    LimitLevel            worst    = LimitLevel::Normal;
    bool                  complete = false;   // all samples are read

    // Where to go on.
    ValueLimits   limits;
    double        x_offset = 0.0;
    double        y_offset = 0.0;
    std::uint64_t edition  = 0;
    std::uint64_t next     = 0;
    bool          used     = false;
    std::string   binding;   // Series::data_binding()
};

class Monitor
{
   public:
    /// Samples to read in one frame, a few milliseconds of work.
    static constexpr std::size_t FRAME_SAMPLES = 4'000'000;

    /// Reads what came since the last call, @p budget samples at most.  Series of other
    /// figures, or without limits, are forgotten.
    void update(const std::vector<const Figure*>& figures, std::size_t budget = FRAME_SAMPLES);

    /// Samples are left for the next call.
    [[nodiscard]] bool behind() const { return behind_; }

    /// Null when the series has no limits.
    [[nodiscard]] const SeriesLog* of(const Series& series) const;

    /// The worst level that the series of live topic @p name have now.
    [[nodiscard]] LimitLevel topic_level(std::string_view name) const;

   private:
    std::size_t read(const Series& series, SeriesLog& log, std::size_t budget);

    std::vector<SeriesLog> logs_;
    bool                   behind_ = false;
};

/// "Warning" or "Alarm".
const char* level_name(LimitLevel level);

/// "2 alarms, 1 warning"; empty when there are none.
std::string counts_text(const SeriesLog& log);

/// What is wrong with @p limits, for the user; empty when nothing is.
std::string problem(const ValueLimits& limits);

}   // namespace spectra::limits
