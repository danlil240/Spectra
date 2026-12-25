#pragma once

// The ROS segment of the status bar, as text.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace spectra::adapters::ros2
{

struct RosStatus
{
    bool        running{false};   // the node's executor spins
    std::string node;             // "/spectra_ros"
    size_t      domain{0};        // ROS_DOMAIN_ID
    bool        sim_time{false};
    bool        clock_stands{false};   // simulated time that /clock does not move
    bool        clock_unused{false};   // /clock is published, the node uses the time of the PC
    std::string bag;                   // name of the open bag, empty when none
    std::string opening;               // name of a bag that is being opened, and since when
    double      opening_s{0.0};
    bool        bag_playing{false};
    double      playhead_s{0.0};
    double      duration_s{0.0};
    bool        recording{false};
    double      recorded_s{0.0};
    size_t      recorded_messages{0};
    size_t      recording_dropped{0};   // messages missing in the recording
    size_t      waiting{0};             // plots whose topic nobody publishes yet
    // Samples of the live lines that are not shown, see RosLivePlots::Losses.
    uint64_t dropped_samples{0};
    uint64_t late_samples{0};
};

inline std::string ros_status_text(const RosStatus& s)
{
    std::string out = s.running ? "ROS " + s.node + " on domain " + std::to_string(s.domain)
                                : std::string("ROS stopped");
    if (s.sim_time)
        out += s.clock_stands ? "  |  sim time stands still: no /clock" : "  |  sim time";
    else if (s.clock_unused)
        out += "  |  /clock not used";
    if (!s.bag.empty())
    {
        char buf[64];
        std::snprintf(buf,
                      sizeof(buf),
                      " %.1f / %.1f s%s",
                      s.playhead_s,
                      s.duration_s,
                      s.bag_playing ? "" : " (paused)");
        out += "  |  " + s.bag + buf;
    }
    if (!s.opening.empty())
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), " (%.0f s)", s.opening_s);
        out += "  |  opening " + s.opening + buf;
    }
    if (s.recording)
    {
        char buf[64];
        std::snprintf(buf,
                      sizeof(buf),
                      "  |  REC %.0f s, %zu messages",
                      s.recorded_s,
                      s.recorded_messages);
        out += buf;
        if (s.recording_dropped > 0)
            out += ", " + std::to_string(s.recording_dropped) + " dropped";
    }
    if (s.waiting > 0)
        out += "  |  waiting for " + std::to_string(s.waiting)
               + (s.waiting == 1 ? " topic" : " topics");
    if (s.dropped_samples > 0)
        out += "  |  " + std::to_string(s.dropped_samples) + " samples lost";
    if (s.late_samples > 0)
        out += "  |  " + std::to_string(s.late_samples) + " samples out of order";
    return out;
}

// What the warnings in ros_status_text() mean; empty when there are none.
inline std::string ros_losses_text(const RosStatus& s)
{
    std::string out;
    if (s.sim_time && s.clock_stands)
        out += "Simulated time: nothing publishes /clock, or the simulation is paused. "
               "Samples placed by receive time are left out until it goes on.\n";
    else if (s.clock_unused)
        out += "/clock is published, but the plots use the time of this computer. "
               "Start with --sim-time to use simulated time.\n";
    if (s.recording && s.recording_dropped > 0)
        out += "Dropped: the disk is too slow for the recording.\n";
    if (s.dropped_samples > 0)
        out += "Lost: they came while this window was too busy to take them.\n";
    if (s.late_samples > 0)
        out += "Out of order: a line shows no sample that is older than its last one. "
               "With several publishers on a topic, plot by receive time.\n";
    return out;
}

}   // namespace spectra::adapters::ros2
