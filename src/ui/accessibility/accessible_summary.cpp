#include "accessible_summary.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <initializer_list>
#include <limits>
#include <memory>
#include <sstream>
#include <utility>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "core/datetime_ticks.hpp"
#include "core/time_zone.hpp"
#include "core/stored_samples.hpp"

namespace spectra
{

namespace
{

// "from A to B" without the words: enough digits to tell the ends apart, times on a
// date axis as dates.
std::string fmt_range(double lo, double hi, bool datetime, const TimeZone* zone = nullptr)
{
    if (datetime)
    {
        const double step = std::abs(hi - lo) / 100.0;
        return format_datetime_readout(lo, step, zone) + " to "
               + format_datetime_readout(hi, step, zone)
               + (zone ? " " + zone->label(std::min(lo, hi), std::max(lo, hi)) : "");
    }
    const double step   = std::abs(hi - lo) / 1000.0;
    int          digits = 4;
    const double most   = std::max(std::abs(lo), std::abs(hi));
    if (step > 0.0 && std::isfinite(step))
        digits = std::clamp(static_cast<int>(std::ceil(std::log10(most / step))), 4, 15);
    return std::format("{:.{}g} to {:.{}g}", lo, digits, hi, digits);
}

// The finite values among the samples; false when there are none.
bool range_of(const data::SampleView& values, double offset, double& lo, double& hi)
{
    lo = std::numeric_limits<double>::infinity();
    hi = -lo;
    values.for_each_run(0,
                        values.size(),
                        [&](auto run, size_t)
                        {
                            for (const double v : run)
                            {
                                if (!std::isfinite(v))
                                    continue;
                                lo = std::min(lo, offset + v);
                                hi = std::max(hi, offset + v);
                            }
                        });
    return lo <= hi;
}

struct SeriesFacts
{
    std::string count;   // "120 points"
    struct Range
    {
        const char* name = "";
        double      lo   = 0.0;
        double      hi   = 0.0;
        bool        y    = false;   // along the y axis
    };
    std::vector<Range>       ranges;
    std::vector<std::string> names;   // of states
};

SeriesFacts series_facts(const Series& s)
{
    SeriesFacts out;
    const auto  count = [&out](size_t n, const char* what)
    {
        if (n > 0)
            out.count = std::to_string(n) + " " + what;
    };
    const auto range =
        [&out](const char* name, const data::SampleView& values, double offset, bool y = false)
    {
        SeriesFacts::Range r{name, 0.0, 0.0, y};
        if (range_of(values, offset, r.lo, r.hi))
            out.ranges.push_back(r);
    };
    const auto points_3d = [&](const auto& points)
    {
        count(points.point_count(), "points");
        range("X range", points.x_samples(), s.x_offset());
        range("Y range", points.y_samples(), s.y_offset());
        range("Z range", points.z_samples(), 0.0);
    };

    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
    {
        count(chunked->point_count(), "points");
        range("Y range", detail::StoredSamples::y(*chunked), s.y_offset(), true);
    }
    else if (dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s))
    {
        count(detail::stored_y(s).size(), "points");
        range("Y range", detail::stored_y(s), s.y_offset(), true);
    }
    else if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        count(states->state_names().size(), states->state_names().size() == 1 ? "state" : "states");
        out.names = states->state_names();
    }
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        count(stem->stem_y().size(), "points");
        range("Y range", stem->stem_y(), s.y_offset(), true);
    }
    else if (const auto* band = dynamic_cast<const BandSeries*>(&s))
    {
        std::vector<float> both(band->lower_values().begin(), band->lower_values().end());
        both.insert(both.end(), band->upper_values().begin(), band->upper_values().end());
        count(band->sample_count(), "points");
        range("Y range", both, s.y_offset(), true);
    }
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        const bool upright = bars->orientation() == BarOrientation::Vertical;
        count(bars->bar_heights().size(), "bars");
        range("Value range", bars->bar_heights(), upright ? s.y_offset() : s.x_offset(), upright);
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        count(hist->bin_counts().size(), "bins");
        range("X range", hist->bin_edges(), s.x_offset());
        range(hist->density() ? "Density range" : "Count range", hist->bin_counts(), 0.0);
    }
    else if (const auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        std::vector<float> ends;
        for (const BoxPlotStats& st : box->stats())
        {
            ends.insert(ends.end(), {st.whisker_low, st.whisker_high});
            ends.insert(ends.end(), st.outliers.begin(), st.outliers.end());
        }
        count(box->stats().size(), "boxes");
        range("Y range", ends, s.y_offset(), true);
    }
    else if (const auto* violin = dynamic_cast<const ViolinSeries*>(&s))
    {
        std::vector<float> values;
        for (const auto& v : violin->violins())
            values.insert(values.end(), v.values.begin(), v.values.end());
        count(violin->violins().size(), "violins");
        range("Y range", values, s.y_offset(), true);
    }
    else if (const auto* image = dynamic_cast<const ImageSeries*>(&s))
    {
        out.count = std::format("{} by {} cells", image->cols(), image->rows());
        if (!image->is_rgba())
            range("Value range", image->data(), 0.0);
    }
    else if (const auto* contour = dynamic_cast<const ContourSeries*>(&s))
    {
        out.count = std::format("{} by {} grid", contour->cols(), contour->rows());
        range("Value range", contour->z_data(), 0.0);
    }
    else if (const auto* line3 = dynamic_cast<const LineSeries3D*>(&s))
        points_3d(*line3);
    else if (const auto* cloud = dynamic_cast<const ScatterSeries3D*>(&s))
        points_3d(*cloud);
    else if (const auto* surface = dynamic_cast<const SurfaceSeries*>(&s))
    {
        out.count = std::format("{} by {} grid", surface->cols(), surface->rows());
        range("X range", surface->x_grid_samples(), s.x_offset());
        range("Y range", surface->y_grid_samples(), s.y_offset());
        range("Z range", surface->z_samples(), 0.0);
    }
    else if (const auto* mesh = dynamic_cast<const MeshSeries*>(&s))
        count(mesh->triangle_count(), "triangles");
    else if (const auto* shapes = dynamic_cast<const ShapeSeries*>(&s))
        count(shapes->shape_count(), "shapes");
    else if (const auto* solids = dynamic_cast<const ShapeSeries3D*>(&s))
        count(solids->shape_count(), "shapes");
    return out;
}

std::string series_summary(const Series&         series,
                           size_t                series_index,
                           const SummaryOptions& options,
                           bool                  y_datetime,
                           const TimeZone*       zone = nullptr)
{
    std::ostringstream ss;

    std::string name = series.label();
    if (name.empty())
        name = "series " + std::to_string(series_index + 1);

    ss << series_kind_name(series) << " '" << name << "'";

    const SeriesFacts facts = series_facts(series);
    if (options.include_point_count && !facts.count.empty())
        ss << " (" << facts.count << ")";
    if (options.include_series_ranges)
        for (const auto& r : facts.ranges)
            ss << ", " << r.name << ": " << fmt_range(r.lo, r.hi, y_datetime && r.y, zone);
    static constexpr size_t NAMED = 8;
    for (size_t i = 0; i < facts.names.size() && i < NAMED; ++i)
        ss << (i == 0 ? ": " : ", ") << facts.names[i];
    if (facts.names.size() > NAMED)
        ss << ", and " << facts.names.size() - NAMED << " more";

    if (options.include_lod_info)
    {
        if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
        {
            auto stats = chunked->last_query_stats();
            ss << ", LoD level: " << stats.lod_level_used;
        }
    }

    if (!series.visible())
        ss << " (hidden)";

    return ss.str();
}

// ": 2 series — line 'a' (3 points) — ..."
void add_series(std::ostringstream&                         ss,
                const std::vector<std::unique_ptr<Series>>& series,
                const SummaryOptions&                       options,
                bool                                        y_datetime,
                const TimeZone*                             zone = nullptr)
{
    ss << ": " << series.size() << " series";
    const size_t limit =
        std::min(series.size(), static_cast<size_t>(std::max(options.max_series_in_summary, 0)));
    for (size_t i = 0; i < limit; ++i)
        ss << " — " << series_summary(*series[i], i, options, y_datetime, zone);
    if (series.size() > limit)
        ss << " — (and " << (series.size() - limit) << " more)";
}

// " [X: time, Y: speed]", names without a label left out.
void add_labels(std::ostringstream&                                               ss,
                std::initializer_list<std::pair<const char*, const std::string&>> labels)
{
    const char* before = " [";
    for (const auto& [axis, label] : labels)
    {
        if (label.empty())
            continue;
        ss << before << axis << ": " << label;
        before = ", ";
    }
    if (*before == ',')
        ss << "]";
}

}   // namespace

std::string series_kind_name(const Series& s)
{
    if (dynamic_cast<const ChunkedLineSeries*>(&s))
        return "chunked line";
    if (dynamic_cast<const LineSeries*>(&s))
        return "line";
    if (dynamic_cast<const ScatterSeries*>(&s))
        return "scatter";
    if (dynamic_cast<const StateSeries*>(&s))
        return "states";
    if (dynamic_cast<const BarSeries*>(&s))
        return "bar chart";
    if (dynamic_cast<const HistogramSeries*>(&s))
        return "histogram";
    if (dynamic_cast<const BoxPlotSeries*>(&s))
        return "box plot";
    if (dynamic_cast<const ViolinSeries*>(&s))
        return "violin plot";
    if (dynamic_cast<const BandSeries*>(&s))
        return "band";
    if (dynamic_cast<const StemSeries*>(&s))
        return "stem plot";
    if (dynamic_cast<const ImageSeries*>(&s))
        return "image";
    if (dynamic_cast<const ContourSeries*>(&s))
        return "contour plot";
    if (dynamic_cast<const LineSeries3D*>(&s))
        return "3D line";
    if (dynamic_cast<const ScatterSeries3D*>(&s))
        return "3D scatter";
    if (dynamic_cast<const SurfaceSeries*>(&s))
        return "surface";
    if (dynamic_cast<const MeshSeries*>(&s))
        return "mesh";
    if (dynamic_cast<const ShapeSeries*>(&s))
        return "shapes";
    if (dynamic_cast<const ShapeSeries3D*>(&s))
        return "3D shapes";
    if (const auto* custom = dynamic_cast<const CustomSeries*>(&s))
        return custom->type_name();
    return "series";
}

// ─────────────────────────────────────────────────────────────────────────────

std::string accessible_series_summary(const Series&         series,
                                      size_t                series_index,
                                      const SummaryOptions& options)
{
    return series_summary(series, series_index, options, false);
}

// ─────────────────────────────────────────────────────────────────────────────

std::string accessible_axes_summary(const Axes&           axes,
                                    size_t                axes_index,
                                    const SummaryOptions& options)
{
    std::ostringstream ss;

    ss << "Axes " << (axes_index + 1);

    const std::string& t = axes.title();
    if (!t.empty())
        ss << " ('" << t << "')";
    add_labels(ss, {{"X", axes.xlabel()}, {"Y", axes.ylabel()}});

    const auto add_view = [&](const char* axis, const AxisLimits& limits, bool datetime)
    {
        ss << ", " << axis
           << " view: " << fmt_range(limits.min, limits.max, datetime, axes.date_zone());
    };
    if (options.include_axis_ranges)
    {
        add_view("X", axes.x_limits(), axes.xaxis_datetime());
        add_view("Y", axes.y_limits(), axes.yaxis_datetime());
    }
    add_series(ss, axes.series(), options, axes.yaxis_datetime(), axes.date_zone());

    if (const Axes* right = axes.twin())
    {
        ss << " — Right axis";
        add_labels(ss, {{"Y", right->ylabel()}});
        if (options.include_axis_ranges)
            add_view("Y", right->y_limits(), right->yaxis_datetime());
        add_series(ss, right->series(), options, right->yaxis_datetime(), axes.date_zone());
    }

    return ss.str();
}

namespace
{
std::string axes3d_summary(const Axes3D& axes, size_t axes_index, const SummaryOptions& options)
{
    std::ostringstream ss;
    ss << "3D Axes " << (axes_index + 1);
    if (!axes.title().empty())
        ss << " ('" << axes.title() << "')";
    add_labels(ss, {{"X", axes.xlabel()}, {"Y", axes.ylabel()}, {"Z", axes.zlabel()}});
    if (options.include_axis_ranges)
    {
        const std::pair<const char*, AxisLimits> views[] = {{"X", axes.x_limits()},
                                                            {"Y", axes.y_limits()},
                                                            {"Z", axes.z_limits()}};
        for (const auto& [axis, limits] : views)
            ss << ", " << axis << " view: " << fmt_range(limits.min, limits.max, false);
    }
    add_series(ss, axes.series(), options, false);
    return ss.str();
}
}   // namespace

// ─────────────────────────────────────────────────────────────────────────────

std::string accessible_figure_summary(const Figure& figure, const SummaryOptions& options)
{
    std::vector<std::string> axes;
    for (const auto& ax : figure.axes())
        if (ax)
            axes.push_back(accessible_axes_summary(*ax, axes.size(), options));
    for (const auto& ax : figure.all_axes())
        if (const auto* ax3d = dynamic_cast<const Axes3D*>(ax.get()))
            axes.push_back(axes3d_summary(*ax3d, axes.size(), options));

    std::ostringstream ss;
    ss << "Figure with " << axes.size() << (axes.size() == 1 ? " axis" : " axes");

    int rows = figure.grid_rows();
    int cols = figure.grid_cols();
    if (rows > 1 || cols > 1)
        ss << " (" << rows << "\xc3\x97" << cols << " grid)";

    ss << ".";

    const size_t limit =
        std::min(axes.size(), static_cast<size_t>(std::max(options.max_axes_in_summary, 0)));
    for (size_t i = 0; i < limit; ++i)
        ss << " " << axes[i] << ".";
    if (axes.size() > limit)
        ss << " (and " << (axes.size() - limit) << " more axes).";

    return ss.str();
}

}   // namespace spectra
