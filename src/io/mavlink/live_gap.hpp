#pragma once

// LiveGapDetector — where a live line must break.
//
// A live series gets one sample per received message.  When the samples stop
// for a while (the link was lost, the vehicle stopped sending that message, the
// link was reopened) a line drawn through them would cross the gap as if there
// had been data.  The plot inserts a NaN point there instead, which the line
// renderer draws as a break.
//
// A gap is an interval longer than kGapFactor times the message's usual
// interval and at least kMinGapS.  The usual interval is learnt from the
// samples, so a 1 Hz message and a 250 Hz one both work; after a gap, or when
// the rate drops for good, it follows the new rate within a few samples.

#include <algorithm>
#include <cmath>
#include <limits>

namespace spectra::px4
{

class LiveGapDetector
{
   public:
    static constexpr double kGapFactor = 5.0;
    static constexpr double kMinGapS   = 0.5;

    // Feeds the next sample time (seconds, non-decreasing); true when a gap lies
    // between the previous sample and this one.
    bool gap_before(double t)
    {
        if (!std::isfinite(t))
            return false;
        if (!std::isfinite(last_))
        {
            last_ = t;
            return false;
        }
        const double dt = t - last_;
        last_           = t;
        if (!(dt > 0.0))
            return false;
        if (interval_ <= 0.0)   // the first interval: nothing to compare with
        {
            interval_ = dt;
            return false;
        }
        const bool gap = dt > std::max(kMinGapS, kGapFactor * interval_);
        // A gap counts weakly, so a lasting lower rate is learnt but one outage
        // does not hide the next.
        interval_ = gap ? std::max(interval_, dt / kGapFactor) : 0.8 * interval_ + 0.2 * dt;
        return gap;
    }

    // Forget the history (a new series).
    void reset()
    {
        last_     = std::numeric_limits<double>::quiet_NaN();
        interval_ = 0.0;
    }

    double interval() const { return interval_; }

   private:
    double last_{std::numeric_limits<double>::quiet_NaN()};
    double interval_{0.0};
};

}   // namespace spectra::px4
