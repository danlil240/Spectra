#pragma once

// TimeSource — which clock supplies the X value of a plotted sample.
//
//   Receive      node-clock time at which the message arrived (default).  It is in
//                the same time domain as the scrolling right edge ("now"), so the
//                data is always visible, whatever the publisher's clock says.
//   HeaderStamp  header.stamp when the message has a non-zero one, otherwise the
//                receive time.
//   Auto         header.stamp when it is non-zero and within 5 s of the node
//                clock, otherwise the receive time.
//
// Header-only and free of rclcpp so it can be used from session code and tests.

#include <cstdint>
#include <string_view>

namespace spectra::adapters::ros2
{

enum class TimeSource : uint8_t
{
    Receive     = 0,
    HeaderStamp = 1,
    Auto        = 2,
};

// Auto accepts a header stamp that is at most this far from the node clock.
inline constexpr int64_t AUTO_STAMP_WINDOW_NS = 5'000'000'000LL;

// A plot shows "stamp skew" once its newest header stamp is further than this
// from the node clock.
inline constexpr double STAMP_SKEW_WARN_S = 1.0;

// Pure selection rule.  stamp_ns == 0 means "no header stamp" (absent or zero).
inline int64_t choose_sample_time_ns(TimeSource source, int64_t stamp_ns, int64_t node_now_ns)
{
    switch (source)
    {
        case TimeSource::Receive:
            return node_now_ns;
        case TimeSource::HeaderStamp:
            return stamp_ns != 0 ? stamp_ns : node_now_ns;
        case TimeSource::Auto:
        {
            if (stamp_ns == 0)
                return node_now_ns;
            const int64_t diff = stamp_ns - node_now_ns;
            const int64_t dist = diff < 0 ? -diff : diff;
            return dist <= AUTO_STAMP_WINDOW_NS ? stamp_ns : node_now_ns;
        }
    }
    return node_now_ns;
}

inline const char* time_source_name(TimeSource source)
{
    switch (source)
    {
        case TimeSource::Receive:
            return "receive";
        case TimeSource::HeaderStamp:
            return "header-stamp";
        case TimeSource::Auto:
            return "auto";
    }
    return "receive";
}

// Unknown or empty names load as Receive.
inline TimeSource time_source_from_name(std::string_view name)
{
    if (name == "header-stamp")
        return TimeSource::HeaderStamp;
    if (name == "auto")
        return TimeSource::Auto;
    return TimeSource::Receive;
}

}   // namespace spectra::adapters::ros2
