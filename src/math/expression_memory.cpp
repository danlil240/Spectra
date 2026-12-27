#include "math/expression_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <limits>

#include "data/filters.hpp"
#include "data/running_window.hpp"

namespace spectra
{

namespace
{

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Times are not exact: a sample this part of a step off the edge is on it.
constexpr double kEdge = 0.01;

// The usual distance between the samples so far: the median of the last ones.
class UsualStep
{
   public:
    void add(double dt)
    {
        if (!(dt > 0.0))
            return;
        steps_.push(dt);
        if (steps_.size() > 101)
            steps_.pop();
    }
    [[nodiscard]] double value() const { return steps_.size() > 0 ? steps_.value() : 0.0; }
    // Samples so far apart are not neighbours: the rule for the series that a formula reads.
    [[nodiscard]] bool is_hole(double dt) const
    {
        return steps_.size() >= 3 && dt > 10.0 * steps_.value();
    }

   private:
    data::RunningMedian steps_;
};

template <typename Statistic>
class InWindow final : public ExpressionMemory
{
   public:
    explicit InWindow(double seconds) : seconds_(seconds) {}

   protected:
    double sample(double t, double dt, double x) override
    {
        times_.push_back(t);
        values_.push(x);
        while (times_.size() > 1 && times_.front() <= t - seconds_ + kEdge * dt)
        {
            times_.pop_front();
            values_.pop();
        }
        return values_.value();
    }
    void forget() override
    {
        times_.clear();
        values_ = {};
    }

   private:
    double             seconds_;
    std::deque<double> times_;
    Statistic          values_;
};

class Delay final : public ExpressionMemory
{
   public:
    explicit Delay(double seconds) : seconds_(seconds) {}

   protected:
    double sample(double t, double dt, double x) override
    {
        past_.push_back({t, x, gap_ || steps_.is_hole(dt)});
        gap_ = false;
        steps_.add(dt);
        return at(t - seconds_, kEdge * dt);
    }
    // The value of then is known, whether there is one now or not.
    double missing(double t, double dt) override
    {
        gap_ = true;
        steps_.add(dt);
        return at(t - seconds_, kEdge * dt);
    }
    void forget() override
    {
        past_.clear();
        steps_ = {};
        gap_   = false;
    }

   private:
    struct Sample
    {
        double t;
        double y;
        bool   after_gap;   // samples are missing before it
    };

    double at(double t, double near)
    {
        while (past_.size() > 1 && past_[1].t <= t + near)
            past_.pop_front();
        if (past_.empty() || past_.front().t > t + near)
            return kNaN;   // before the first one
        const Sample& a = past_.front();
        if (t <= a.t + near)
            return a.y;
        if (past_.size() == 1 || past_[1].after_gap)
            return kNaN;
        const Sample& b = past_[1];
        return a.y + (b.y - a.y) * ((t - a.t) / (b.t - a.t));
    }

    double             seconds_;
    std::deque<Sample> past_;   // from the one before t - seconds_
    UsualStep          steps_;
    bool               gap_ = false;
};

class Extreme final : public ExpressionMemory
{
   public:
    explicit Extreme(bool highest) : highest_(highest) {}

   protected:
    double sample(double, double, double x) override
    {
        if (std::isnan(value_) || (highest_ ? x > value_ : x < value_))
            value_ = x;
        return value_;
    }
    void forget() override { value_ = kNaN; }

   private:
    bool   highest_;
    double value_ = kNaN;
};

class Hold final : public ExpressionMemory
{
   protected:
    double sample(double, double, double x) override { return value_ = x; }
    double missing(double, double) override { return value_; }
    void   forget() override { value_ = kNaN; }

   private:
    double value_ = kNaN;
};

class Since final : public ExpressionMemory
{
   protected:
    double sample(double t, double, double x) override
    {
        const bool now = x != 0.0;
        if (now && !true_)
            start_ = t;
        true_ = now;
        return t - start_;
    }
    void forget() override
    {
        true_  = false;
        start_ = kNaN;
    }

   private:
    bool   true_  = false;
    double start_ = kNaN;
};

class BandStop final : public ExpressionMemory
{
   public:
    BandStop(double frequency, double width)
        : frequency_(frequency), filter_(data::FilterKind::BandStop, frequency, width, false)
    {
    }

   protected:
    double sample(double, double dt, double x) override
    {
        dt += missing_;
        missing_         = 0.0;
        const bool start = !started_ || steps_.is_hole(dt);
        started_         = true;
        steps_.add(dt);
        const double usual = steps_.value();
        // Of so few samples a period nothing can be told.
        const bool   too_fast = frequency_ * usual > data::MOST_PER_STEP;
        const double out      = start ? filter_.start(x) : filter_.next(dt, x, usual);
        return too_fast ? kNaN : out;
    }
    double missing(double, double dt) override
    {
        missing_ += dt;
        return kNaN;
    }
    void forget() override
    {
        started_ = false;
        missing_ = 0.0;
        steps_   = {};
    }

   private:
    double                  frequency_;
    data::SecondOrderFilter filter_;
    UsualStep               steps_;
    bool                    started_ = false;
    double                  missing_ = 0.0;   // seconds since the last value
};

}   // namespace

double ExpressionMemory::next(double t, double x)
{
    if (!std::isfinite(t))
        return kNaN;
    if (started_ && t < last_)
        reset();
    const double dt = started_ ? t - last_ : 0.0;
    started_        = true;
    last_           = t;
    return std::isfinite(x) ? sample(t, dt, x) : missing(t, dt);
}

void ExpressionMemory::reset()
{
    started_ = false;
    forget();
}

double ExpressionMemory::missing(double, double)
{
    return kNaN;
}

std::unique_ptr<ExpressionMemory> ExpressionMemory::make(MemoryKind kind, double a, double b)
{
    switch (kind)
    {
        case MemoryKind::Delay:
            return std::make_unique<Delay>(a);
        case MemoryKind::Mean:
            return std::make_unique<InWindow<data::RunningWindow<data::WindowMean>>>(a);
        case MemoryKind::Deviation:
            return std::make_unique<InWindow<data::RunningWindow<data::WindowDeviation>>>(a);
        case MemoryKind::Min:
            return std::make_unique<InWindow<data::RunningWindow<data::WindowMin>>>(a);
        case MemoryKind::Max:
            return std::make_unique<InWindow<data::RunningWindow<data::WindowMax>>>(a);
        case MemoryKind::Median:
            return std::make_unique<InWindow<data::RunningMedian>>(a);
        case MemoryKind::CumMax:
            return std::make_unique<Extreme>(true);
        case MemoryKind::CumMin:
            return std::make_unique<Extreme>(false);
        case MemoryKind::Hold:
            return std::make_unique<Hold>();
        case MemoryKind::Since:
            return std::make_unique<Since>();
        case MemoryKind::BandStop:
            return std::make_unique<BandStop>(a, b);
    }
    return nullptr;
}

}   // namespace spectra
