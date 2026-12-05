#pragma once

// The ROS plugin's exception boundary.  No exception may leave the plugin into
// the host (a release build that links libstdc++ statically cannot catch it),
// so every function the plugin hands to the host runs through guarded(): an
// exception is logged, kept for the Plugins panel, and the call returns a
// fallback value.

#include <cstdint>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>

#include <spectra/logger.hpp>

namespace spectra::adapters::ros2
{

// The errors the plugin caught.  Any thread.
class PluginErrors
{
   public:
    // Logs the error and keeps it (the first one, and a count).  Never throws.
    void report(std::string_view where, std::string_view what) noexcept
    {
        try
        {
            SPECTRA_LOG_ERROR("ros", "{}: {}", where, what);
            std::lock_guard<std::mutex> lock(mutex_);
            if (count_++ == 0)
            {
                first_ = std::string(where);
                first_ += ": ";
                first_ += what;
            }
        }
        catch (...)
        {
        }
    }

    std::string first() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return first_;
    }
    uint64_t count() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

   private:
    mutable std::mutex mutex_;
    std::string        first_;
    uint64_t           count_{0};
};

// Runs fn(); an exception it throws is reported to `errors`.  False if it threw.
template <class Fn>
bool guarded(PluginErrors& errors, const char* where, Fn&& fn) noexcept
{
    try
    {
        fn();
        return true;
    }
    catch (const std::exception& e)
    {
        errors.report(where, e.what());
    }
    catch (...)
    {
        errors.report(where, "unknown exception");
    }
    return false;
}

// Returns fn(), or `fallback` when it throws (the exception is reported).
template <class R, class Fn>
R guarded_value(PluginErrors& errors, const char* where, R fallback, Fn&& fn) noexcept
{
    try
    {
        return fn();
    }
    catch (const std::exception& e)
    {
        errors.report(where, e.what());
    }
    catch (...)
    {
        errors.report(where, "unknown exception");
    }
    return fallback;
}

}   // namespace spectra::adapters::ros2
