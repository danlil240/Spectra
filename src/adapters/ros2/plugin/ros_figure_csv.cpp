#include "ros_figure_csv.hpp"

#include <cmath>
#include <utility>
#include <vector>

namespace spectra::adapters::ros2
{

CsvExportResult ros_lines_csv(std::span<const RosCsvLine> lines)
{
    if (lines.empty())
    {
        CsvExportResult none;
        none.error = "There are no ROS lines over time in this figure";
        return none;
    }
    const int64_t origin = lines.front().origin_ns;

    std::vector<RosCsvExport::SeriesData> columns;
    for (const RosCsvLine& in : lines)
    {
        RosCsvExport::SeriesData all;
        RosCsvExport::copy_samples(*in.line, all);
        RosCsvExport::SeriesData& out   = columns.emplace_back();
        const double              shift = static_cast<double>(in.origin_ns - origin) * 1e-9;
        out.column_name                 = in.name;
        for (size_t i = 0; i < all.x.size(); ++i)
        {
            if (std::isnan(all.x[i]) || std::isnan(all.y[i]))
                continue;
            out.x.push_back(all.x[i] + shift);
            out.y.push_back(all.y[i]);
        }
    }
    RosCsvExport exporter;
    exporter.config().time_origin_ns = origin;
    exporter.config().time_origin_s  = static_cast<double>(origin) * 1e-9;
    return exporter.export_series(columns);
}

}   // namespace spectra::adapters::ros2
