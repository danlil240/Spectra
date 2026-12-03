#pragma once

// Which numeric field to plot when the user plots a whole topic.
//
// Picking the first numeric leaf plots header ids or the x of a quaternion
// that is all zeros.  This prefers the fields people look at for well-known
// message layouts and otherwise skips bookkeeping leaves.

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::adapters::ros2
{

struct PlotFieldCandidate
{
    std::string path;   // dotted path, e.g. "linear_acceleration.x"
    bool        floating{false};
};

namespace default_plot_field_detail
{

inline bool starts_with(std::string_view s, std::string_view prefix)
{
    return s.substr(0, prefix.size()) == prefix;
}

inline bool is_bookkeeping(std::string_view p)
{
    return starts_with(p, "header.") || p.find(".stamp.") != std::string_view::npos || p == "seq"
           || p.find(".seq") != std::string_view::npos
           || p.find("covariance") != std::string_view::npos;
}

inline bool is_orientation(std::string_view p)
{
    return starts_with(p, "orientation.") || p.find(".orientation.") != std::string_view::npos;
}

}   // namespace default_plot_field_detail

// Returns the chosen path, or an empty string when there is no candidate.
inline std::string pick_default_plot_field(const std::vector<PlotFieldCandidate>& candidates)
{
    using namespace default_plot_field_detail;

    // Fields of well-known types, in order of preference (Imu, Twist,
    // Odometry, PoseStamped, Vector3Stamped, JointState-like and so on).
    static constexpr std::array<std::string_view, 9> PREFERRED = {
        "linear_acceleration.",
        "angular_velocity.",
        "twist.twist.linear.",
        "twist.linear.",
        "pose.pose.position.",
        "pose.position.",
        "vector.",
        "linear.",
        "position.",
    };

    for (const auto prefix : PREFERRED)
    {
        for (const auto& c : candidates)
        {
            if (!is_bookkeeping(c.path) && starts_with(c.path, prefix))
                return c.path;
        }
    }

    const auto first_where = [&](bool want_float, bool allow_orientation) -> const std::string*
    {
        for (const auto& c : candidates)
        {
            if (is_bookkeeping(c.path))
                continue;
            if (!allow_orientation && is_orientation(c.path))
                continue;
            if (want_float && !c.floating)
                continue;
            return &c.path;
        }
        return nullptr;
    };

    if (const auto* p = first_where(true, false))
        return *p;
    if (const auto* p = first_where(false, false))
        return *p;
    if (const auto* p = first_where(false, true))
        return *p;
    return candidates.empty() ? std::string{} : candidates.front().path;
}

}   // namespace spectra::adapters::ros2
