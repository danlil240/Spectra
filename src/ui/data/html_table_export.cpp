#include "html_table_export.hpp"

#include "clipboard_export.hpp"
#include "core/datetime_ticks.hpp"
#include "core/time_zone.hpp"
#include "core/stored_samples.hpp"
#include "io/write_file.hpp"
#include "ui/accessibility/accessible_summary.hpp"
#include "core/mathtext.hpp"
#include "core/series_columns.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <span>
#include <sstream>
#include <utility>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

namespace spectra
{

namespace
{

// Escape text for safe HTML embedding.
static std::string html_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s)
    {
        switch (c)
        {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&#39;";
                break;
            default:
                out += static_cast<char>(c);
                break;
        }
    }
    return out;
}

struct Column
{
    std::string                        head;
    std::function<std::string(size_t)> cell;
};

struct Table
{
    size_t              rows = 0;
    std::vector<Column> columns;
};

// How the coordinates along one axis of a plot are named and written.
struct AxisText
{
    std::string     name;
    bool            datetime = false;
    double          offset   = 0.0;       // of the series
    const TimeZone* zone     = nullptr;   // of the times
};

// Values as loaded: the series offset put back, every digit kept, times on a
// date axis as dates.
Column value_column(const AxisText& axis, const data::SampleView& values)
{
    if (!axis.datetime)
        return {axis.name,
                [values, format = export_format_for_column(axis.offset, values)](size_t i)
                { return format_export_value(values[i], format); }};
    // As many digits of the second as the times need.
    int    digits = 0;
    double first  = std::numeric_limits<double>::infinity();
    double last   = -first;
    for (size_t i = 0; i < values.size(); ++i)
    {
        const double t = axis.offset + values[i];
        if (std::isfinite(t))
        {
            first = std::min(first, t);
            last  = std::max(last, t);
        }
        while (std::isfinite(t) && digits < 6)
        {
            const double scaled = t * std::pow(10.0, digits);
            if (std::abs(scaled - std::round(scaled)) < 5e-7 * std::pow(10.0, digits))
                break;
            ++digits;
        }
    }
    std::string head = axis.name;
    if (axis.zone && first <= last && !is_time_of_day(first))
        head += " (" + axis.zone->label(first, last) + ")";
    return {std::move(head),
            [values, offset = axis.offset, step = std::pow(10.0, -digits), zone = axis.zone](
                size_t i) { return format_datetime_readout(offset + values[i], step, zone); }};
}

Column text_column(std::string head, const std::vector<std::string>& texts)
{
    return {std::move(head),
            [&texts](size_t i) { return i < texts.size() ? texts[i] : std::string(); }};
}

// One value of each record in @p items, for example the median of every box.
template <typename T, typename Value>
Column field_column(const AxisText& axis, const std::vector<T>& items, Value value)
{
    return {axis.name, [&items, value, offset = axis.offset](size_t i) {
                return format_export_value(static_cast<double>(value(items[i])),
                                           {.offset = offset});
            }};
}

// The five numbers of each box.
template <typename T, typename Stats>
void add_box_columns(Table& table, const AxisText& y, const std::vector<T>& items, Stats stats_of)
{
    const auto add = [&](const char* head, float BoxPlotStats::*field)
    {
        table.columns.push_back(field_column({head, false, y.offset},
                                             items,
                                             [stats_of, field](const T& item)
                                             { return stats_of(item).*field; }));
    };
    add("Lower whisker", &BoxPlotStats::whisker_low);
    add("First quartile", &BoxPlotStats::q1);
    add("Median", &BoxPlotStats::median);
    add("Third quartile", &BoxPlotStats::q3);
    add("Upper whisker", &BoxPlotStats::whisker_high);
}

// The data of a series, borrowed from it.  No columns for a kind that has no table.
Table series_table(const Series& s, const AxisText& x, const AxisText& y, const AxisText& z)
{
    Table      table;
    const auto points = [&table](std::initializer_list<Column> columns, size_t rows)
    {
        table.columns = columns;
        table.rows    = rows;
    };
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        points({value_column(x, detail::StoredSamples::x(*chunked)),
                value_column(y, detail::StoredSamples::y(*chunked))},
               chunked->point_count());
    else if (dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s))
        points({value_column(x, detail::stored_x(s)), value_column(y, detail::stored_y(s))},
               std::min(detail::stored_x(s).size(), detail::stored_y(s).size()));
    else if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        points({value_column(x, data::SampleView(states->columns().x())),
                {"State", [states](size_t i) { return states->name_at(i); }}},
               states->point_count());
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
        points({value_column(x, stem->stem_x()), value_column(y, stem->stem_y())},
               std::min(stem->stem_x().size(), stem->stem_y().size()));
    else if (const auto* band = dynamic_cast<const BandSeries*>(&s))
        points({value_column(x, band->x_values()),
                value_column({y.name + " (lower)", y.datetime, y.offset, y.zone},
                             band->lower_values()),
                value_column({y.name + " (upper)", y.datetime, y.offset, y.zone},
                             band->upper_values())},
               band->sample_count());
    else if (const auto* bars = dynamic_cast<const BarSeries*>(&s))
    {
        const bool      upright  = bars->orientation() == BarOrientation::Vertical;
        const AxisText& category = upright ? x : y;
        points({bars->categories().empty() ? value_column(category, bars->bar_positions())
                                           : text_column(category.name, bars->categories()),
                value_column(upright ? y : x, bars->bar_heights())},
               std::min(bars->bar_positions().size(), bars->bar_heights().size()));
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        const std::span<const float> edges = hist->bin_edges();
        const size_t                 bins =
            std::min(edges.empty() ? 0 : edges.size() - 1, hist->bin_counts().size());
        points({value_column({x.name + " (from)", x.datetime, x.offset, x.zone}, edges.first(bins)),
                value_column({x.name + " (to)", x.datetime, x.offset, x.zone}, edges.last(bins)),
                value_column({hist->density() ? "Density" : "Count"}, hist->bin_counts())},
               bins);
    }
    else if (const auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        points({value_column(x, box->positions())}, box->stats().size());
        add_box_columns(table, y, box->stats(), [](const BoxPlotStats& st) { return st; });
        table.columns.push_back({"Outliers",
                                 [box, format = ExportColumnFormat{.offset = y.offset}](size_t i)
                                 {
                                     std::string out;
                                     for (const float v : box->stats()[i].outliers)
                                         out += (out.empty() ? "" : ", ")
                                                + format_export_value(v, format);
                                     return out;
                                 }});
    }
    else if (const auto* violin = dynamic_cast<const ViolinSeries*>(&s))
    {
        using Data = ViolinSeries::ViolinData;
        points(
            {field_column(x, violin->violins(), [](const Data& v) { return v.x_position; }),
             {"Samples",
              [violin](size_t i) { return std::to_string(violin->violins()[i].values.size()); }}},
            violin->violins().size());
        add_box_columns(table,
                        y,
                        violin->violins(),
                        [](const Data& v) { return BoxPlotSeries::compute_stats(v.values); });
    }
    else if (const auto* image = dynamic_cast<const ImageSeries*>(&s); image && !image->is_rgba())
    {
        const auto center = [image](size_t i, bool of_x)
        {
            double cx = 0.0;
            double cy = 0.0;
            image->cell_center(i % image->cols(), i / image->cols(), cx, cy);
            return format_export_value(of_x ? cx : cy, {.doubles = true});
        };
        const auto name =
            [center](const std::vector<std::string>& names, size_t at, size_t i, bool of_x)
        { return at < names.size() ? names[at] : center(i, of_x); };
        points({{x.name,
                 [image, name](size_t i)
                 { return name(image->x_categories(), i % image->cols(), i, true); }},
                {y.name,
                 [image, name](size_t i)
                 { return name(image->y_categories(), i / image->cols(), i, false); }},
                value_column({"Value"}, image->data())},
               image->data().size());
    }
    else if (const auto* contour = dynamic_cast<const ContourSeries*>(&s))
    {
        const auto node = [](std::span<const float> coords, double offset, size_t at)
        {
            return at < coords.size() ? format_export_value(coords[at], {.offset = offset})
                                      : std::string();
        };
        points({{x.name,
                 [contour, node, offset = x.offset](size_t i)
                 { return node(contour->x_coords(), offset, i % contour->cols()); }},
                {y.name,
                 [contour, node, offset = y.offset](size_t i)
                 { return node(contour->y_coords(), offset, i / contour->cols()); }},
                value_column({"Value"}, contour->z_data())},
               contour->z_data().size());
    }
    else if (const auto* line3 = dynamic_cast<const LineSeries3D*>(&s))
        points({value_column(x, line3->x_samples()),
                value_column(y, line3->y_samples()),
                value_column(z, line3->z_samples())},
               line3->point_count());
    else if (const auto* cloud = dynamic_cast<const ScatterSeries3D*>(&s))
        points({value_column(x, cloud->x_samples()),
                value_column(y, cloud->y_samples()),
                value_column(z, cloud->z_samples())},
               cloud->point_count());
    else if (const auto* surface = dynamic_cast<const SurfaceSeries*>(&s))
    {
        const auto cols = static_cast<size_t>(std::max(surface->cols(), 1));
        const auto rows = static_cast<size_t>(std::max(surface->rows(), 0));
        // The grid has one x per column and one y per row.
        Column grid_x = value_column(x, surface->x_grid_samples());
        Column grid_y = value_column(y, surface->y_grid_samples());
        grid_x.cell   = [cell = grid_x.cell, cols](size_t i) { return cell(i % cols); };
        grid_y.cell   = [cell = grid_y.cell, cols](size_t i) { return cell(i / cols); };
        points({grid_x, grid_y, value_column(z, surface->z_samples())},
               std::min(surface->z_samples().size(), cols * rows));
    }
    return table;
}

std::string axis_name(const std::string& label, const char* fallback)
{
    return label.empty() ? std::string(fallback) : label;
}

// The table of one series, or a sentence for a kind that has none, whose name
// goes into @p left_out.
void write_series(std::ostringstream&       o,
                  const Series&             s,
                  int                       series_idx,
                  AxisText                  x,
                  AxisText                  y,
                  const AxisText&           z,
                  std::vector<std::string>& left_out)
{
    x.offset = s.x_offset();
    y.offset = s.y_offset();
    const std::string lbl =
        s.label().empty() ? ("Series " + std::to_string(series_idx + 1)) : s.label();

    const Table table = series_table(s, x, y, z);
    if (table.columns.empty())
    {
        left_out.push_back(lbl);
        o << "<p>" << html_escape(lbl) << " (" << html_escape(series_kind_name(s))
          << ") has no table.</p>\n";
        return;
    }

    o << "<table>\n"
      << "  <caption>" << html_escape(lbl) << "</caption>\n"
      << "  <thead><tr><th scope=\"col\">Index</th>";
    for (const Column& column : table.columns)
        o << "<th scope=\"col\">" << html_escape(column.head) << "</th>";
    o << "</tr></thead>\n"
      << "  <tbody>\n";
    for (size_t i = 0; i < table.rows; ++i)
    {
        o << "    <tr><td>" << i << "</td>";
        for (const Column& column : table.columns)
            o << "<td>" << html_escape(column.cell(i)) << "</td>";
        o << "</tr>\n";
    }
    o << "  </tbody>\n</table>\n";
}

}   // anonymous namespace

std::string figure_to_html_table(const Figure& fig, std::vector<std::string>* left_out)
{
    std::ostringstream       o;
    std::vector<std::string> skipped;

    o << "<!DOCTYPE html>\n"
      << "<html lang=\"en\">\n"
      << "<head><meta charset=\"UTF-8\">" << "<title>Spectra Figure Data</title></head>\n"
      << "<body>\n"
      << "<h1>Figure Data</h1>\n";

    // 2D axes
    int ax_idx = 0;
    for (const auto& ax_ptr : fig.axes())
    {
        if (!ax_ptr)
            continue;
        ++ax_idx;

        const std::string ax_title = ax_ptr->title();
        const std::string xlabel   = mathtext::to_plain_text(ax_ptr->xlabel());
        const std::string ylabel   = mathtext::to_plain_text(ax_ptr->ylabel());

        o << "<section aria-label=\"Axes " << ax_idx << "\">\n";
        if (!ax_title.empty())
            o << "  <h2>" << html_escape(ax_title) << "</h2>\n";
        if (!xlabel.empty() || !ylabel.empty())
        {
            o << "  <p>";
            if (!xlabel.empty())
                o << "X: " << html_escape(xlabel);
            if (!xlabel.empty() && !ylabel.empty())
                o << " — ";
            if (!ylabel.empty())
                o << "Y: " << html_escape(ylabel);
            o << "</p>\n";
        }

        int s_idx = 0;
        for (const Axes* ax : {ax_ptr.get(), ax_ptr->twin()})
        {
            if (!ax)
                continue;
            if (ax->is_twin())
                o << "  <h3>Right y axis"
                  << (ax->ylabel().empty() ? "" : ": " + html_escape(ax->ylabel())) << "</h3>\n";
            for (const auto& sp : ax->series())
            {
                if (!sp)
                    continue;
                write_series(
                    o,
                    *sp,
                    s_idx,
                    {axis_name(xlabel, "X"), ax_ptr->xaxis_datetime(), 0.0, ax_ptr->date_zone()},
                    {axis_name(ax->ylabel(), "Y"), ax->yaxis_datetime(), 0.0, ax->date_zone()},
                    {},
                    skipped);
                ++s_idx;
            }
        }
        o << "</section>\n";
    }

    // 3D axes
    for (const auto& ax_base_ptr : fig.all_axes())
    {
        if (!ax_base_ptr)
            continue;
        const auto* ax3d = dynamic_cast<const Axes3D*>(ax_base_ptr.get());
        if (!ax3d)
            continue;
        ++ax_idx;

        const std::string ax_title = ax3d->title();
        o << "<section aria-label=\"3D Axes " << ax_idx << "\">\n";
        if (!ax_title.empty())
            o << "  <h2>" << html_escape(ax_title) << "</h2>\n";

        int s_idx = 0;
        for (const auto& sp : ax3d->series())
        {
            if (!sp)
                continue;
            write_series(o,
                         *sp,
                         s_idx,
                         {axis_name(ax3d->xlabel(), "X")},
                         {axis_name(ax3d->ylabel(), "Y")},
                         {axis_name(ax3d->zlabel(), "Z")},
                         skipped);
            ++s_idx;
        }
        o << "</section>\n";
    }

    o << "</body>\n</html>\n";
    if (left_out)
        *left_out = std::move(skipped);
    return o.str();
}

bool figure_to_html_table_file(const Figure&             fig,
                               const std::string&        path,
                               std::vector<std::string>* left_out)
{
    return io::write_file(path, figure_to_html_table(fig, left_out));
}

}   // namespace spectra
