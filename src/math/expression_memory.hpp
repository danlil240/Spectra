#pragma once

// expression_memory.hpp — the functions of ExpressionEngine that look back over
// more than the last sample: delay, the windows (mean, rstd, rmin, rmax,
// median), cummax, cummin, hold, since and bandstop.
//
// They take one sample after the other and use the past only, so that a live
// topic gives what the same samples in a file give.

#include <memory>

namespace spectra
{

enum class MemoryKind
{
    Delay,       // delay(y, s)              y at the time t - s
    Mean,        // mean(y, s)               of the samples in (t - s, t]
    Deviation,   // rstd(y, s)               n - 1
    Min,         // rmin(y, s)
    Max,         // rmax(y, s)
    Median,      // median(y, s)
    CumMax,      // cummax(y)                since the start
    CumMin,      // cummin(y)
    Hold,        // hold(y)                  the last value there was
    Since,       // since(cond)              seconds since it became true
    BandStop,    // bandstop(y, hz, width)
};

// One call of such a function in a formula.
class ExpressionMemory
{
   public:
    // `a` and `b`: the constant arguments after the first, above 0.
    static std::unique_ptr<ExpressionMemory> make(MemoryKind kind, double a, double b);
    virtual ~ExpressionMemory() = default;

    // The next sample, at `t` seconds.  Time that goes backwards starts anew.  A
    // value that is not finite is a missing sample and is not remembered.
    double next(double t, double x);
    void   reset();

   protected:
    // `dt`: seconds since the last one (0 for the first).
    virtual double sample(double t, double dt, double x) = 0;
    virtual double missing(double t, double dt);
    virtual void   forget() = 0;

   private:
    bool   started_ = false;
    double last_    = 0.0;
};

}   // namespace spectra
