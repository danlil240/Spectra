#pragma once

// Exceptions on ROS threads (the executor, the topic hub, discovery) are
// caught where they happen, logged, and passed to an error handler instead of
// ending the process.

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#include <spectra/logger.hpp>

namespace spectra::adapters::ros2
{

// `where` names the thread or the topic, `what` is the exception text.  Called
// on the thread that caught the exception.
using RosErrorFn = std::function<void(std::string_view where, std::string_view what)>;

// Keeps a repeating error from flooding the log: per `where`, the first error
// is logged, then at most one every `period`, saying how many were left out.
// Any thread.
class ErrorLogThrottle
{
   public:
    using Clock = std::chrono::steady_clock;

    explicit ErrorLogThrottle(Clock::duration period = std::chrono::seconds(10)) : period_(period)
    {
    }

    // True when an error at `where` is to be logged now; `skipped` is how
    // many at `where` were not logged since the last one that was.
    bool should_log(std::string_view where, uint64_t& skipped, Clock::time_point now = Clock::now())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto [it, first] = entries_.try_emplace(std::string(where));
        Entry& e         = it->second;
        if (!first && now - e.last_logged < period_)
        {
            ++e.skipped;
            return false;
        }
        skipped       = e.skipped;
        e.skipped     = 0;
        e.last_logged = now;
        return true;
    }

   private:
    struct Entry
    {
        Clock::time_point last_logged{};
        uint64_t          skipped{0};
    };
    Clock::duration              period_;
    std::mutex                   mutex_;
    std::map<std::string, Entry> entries_;
};

// Logs `where: what` through `throttle`.  Never throws.
inline void log_ros_error(ErrorLogThrottle& throttle,
                          std::string_view  where,
                          std::string_view  what) noexcept
{
    try
    {
        uint64_t skipped = 0;
        if (!throttle.should_log(where, skipped))
            return;
        if (skipped > 0)
            SPECTRA_LOG_ERROR("ros", "{}: {} ({} more not logged)", where, what, skipped);
        else
            SPECTRA_LOG_ERROR("ros", "{}: {}", where, what);
    }
    catch (...)
    {
    }
}

// One handler, settable from any thread while ROS threads report to it.
class RosErrorSink
{
   public:
    void set(RosErrorFn fn)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fn_ = std::move(fn);
    }

    // Logs the error (throttled) and passes it to the handler.  Never throws.
    void report(std::string_view where, std::string_view what) const noexcept
    {
        try
        {
            log_ros_error(throttle_, where, what);
            RosErrorFn fn;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                fn = fn_;
            }
            if (fn)
                fn(where, what);
        }
        catch (...)
        {
        }
    }

    // Runs fn; an exception it throws is reported.  False if it threw.
    template <typename Fn>
    bool guard(std::string_view where, Fn&& fn) const noexcept
    {
        try
        {
            fn();
            return true;
        }
        catch (const std::exception& e)
        {
            report(where, e.what());
        }
        catch (...)
        {
            report(where, "unknown exception");
        }
        return false;
    }

   private:
    mutable std::mutex       mutex_;
    RosErrorFn               fn_;
    mutable ErrorLogThrottle throttle_;
};

}   // namespace spectra::adapters::ros2
