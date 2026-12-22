#pragma once

// ros_figure_csv — the ROS lines of a figure as CSV with ROS time columns
// (timestamp_sec, timestamp_nsec, wall_clock), one row per sample time.
// Spectra's own CSV export writes the X of the plot, which starts at zero.

#include <cstdint>
#include <span>
#include <string>

#include "ros_csv_export.hpp"

namespace spectra
{
class LineSeries;
}

namespace spectra::adapters::ros2
{

struct RosCsvLine
{
    const LineSeries* line = nullptr;   // X = seconds since origin_ns
    std::string       name;
    int64_t           origin_ns = 0;
};

// Breaks in the lines (NaN) are left out.
CsvExportResult ros_lines_csv(std::span<const RosCsvLine> lines);

}   // namespace spectra::adapters::ros2
