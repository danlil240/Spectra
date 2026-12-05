#pragma once

// Exceptions on ROS threads (the executor, the topic hub, discovery) are
// caught where they happen, logged, and passed to an error handler instead of
// ending the process.

#include <exception>
#include <functional>
#include <mutex>
#include <string_view>

#include <spectra/logger.hpp>

namespace spectra::adapters::ros2
{

// `where` names the thread or the topic, `what` is the exception text.  Called
// on the thread that caught the exception.
using RosErrorFn = std::function<void(std::string_view where, std::string_view what)>;

// One handler, settable from any thread while ROS threads report to it.
class RosErrorSink
{
   public:
    void set(RosErrorFn fn)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fn_ = std::move(fn);
    }

    // Logs the error and passes it to the handler.  Never throws.
    void report(std::string_view where, std::string_view what) const noexcept
    {
        try
        {
            SPECTRA_LOG_ERROR("ros", "{}: {}", where, what);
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
    mutable std::mutex mutex_;
    RosErrorFn         fn_;
};

}   // namespace spectra::adapters::ros2
