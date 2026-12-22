// RosCsvExport over the plots of a RosPlotManager.

#include "ros_csv_export.hpp"
#include "ros_plot_manager.hpp"

#include <string>
#include <utility>
#include <vector>

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------

RosCsvExport::RosCsvExport(RosPlotManager& mgr) : mgr_(&mgr) {}

// ---------------------------------------------------------------------------
// Export — single plot
// ---------------------------------------------------------------------------

CsvExportResult RosCsvExport::export_plot(int plot_id) const
{
    return export_plots({plot_id}, RangeMode::Full, 0.0, 0.0);
}

CsvExportResult RosCsvExport::export_plot(int plot_id, double x_min, double x_max) const
{
    return export_plots({plot_id}, RangeMode::Visible, x_min, x_max);
}

// ---------------------------------------------------------------------------
// Export — multiple plots
// ---------------------------------------------------------------------------

CsvExportResult RosCsvExport::export_plots(const std::vector<int>& plot_ids) const
{
    return export_plots(plot_ids, RangeMode::Full, 0.0, 0.0);
}

CsvExportResult RosCsvExport::export_plots(const std::vector<int>& plot_ids,
                                           RangeMode               mode,
                                           double                  x_min,
                                           double                  x_max) const
{
    CsvExportResult bad;
    bad.ok = false;

    if (!mgr_)
    {
        bad.error = "No plot manager";
        return bad;
    }
    if (plot_ids.empty())
    {
        bad.error = "No plot IDs provided";
        return bad;
    }

    // Collect data for each requested plot.
    std::vector<SeriesData> series_vec;
    series_vec.reserve(plot_ids.size());

    for (int id : plot_ids)
    {
        PlotHandle h = mgr_->handle(id);
        if (!h.valid())
        {
            bad.error = "Plot id " + std::to_string(id) + " not found";
            return bad;
        }

        SeriesData sd;
        sd.column_name = make_column_name(h.topic, h.field_path);

        // Render-thread safe when called between poll() calls.
        copy_samples(*h.series, sd);

        // ns data is not stored in LineSeries (it's only in the ring buffer
        // before appending).  We leave ns empty; split_timestamp falls back
        // to float decomposition automatically.
        // (A future enhancement could cache ns alongside the series.)

        series_vec.push_back(std::move(sd));
    }

    return build_result(series_vec, mode, x_min, x_max);
}

}   // namespace spectra::adapters::ros2
