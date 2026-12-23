#include "ui/data/csv_plot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <span>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>

#include "core/data_origin.hpp"
#include "ui/workspace/data_binding.hpp"

namespace spectra
{

namespace
{

bool valid_column(const CsvData& data, int column)
{
    return column >= 0 && static_cast<size_t>(column) < data.num_cols
           && static_cast<size_t>(column) < data.columns.size();
}

std::vector<double> row_index(size_t n)
{
    std::vector<double> index(n);
    for (size_t i = 0; i < n; ++i)
        index[i] = static_cast<double>(i);
    return index;
}

// 3D series hold floats and have no origin of their own.  Coordinates that
// floats would round to a coarse grid (GPS positions, UTM northings, epoch
// times) are plotted from a round origin, which the axis label names.
constexpr std::string_view ORIGIN_MARK = " \xE2\x88\x92 ";   // " - " with a minus sign

// The origin an axis of an existing 3D plot has, from its label.
double origin_in_label(const std::string& label)
{
    const size_t mark = label.rfind(ORIGIN_MARK);
    if (mark == std::string::npos)
        return 0.0;
    const char*  text  = label.c_str() + mark + ORIGIN_MARK.size();
    char*        end   = nullptr;
    const double value = std::strtod(text, &end);
    return end != text && *end == '\0' ? value : 0.0;
}

// The origin for these columns on one axis; 0 when floats hold them well.
double plot3d_origin(const CsvData& data, const std::vector<int>& columns)
{
    double lo       = std::numeric_limits<double>::infinity();
    double hi       = -lo;
    bool   too_wide = false;
    for (int c : columns)
    {
        double cl = 0.0;
        double ch = 0.0;
        if (!valid_column(data, c) || !csv_column_range(data, static_cast<size_t>(c), cl, ch))
            continue;
        const double ends[] = {cl, ch};
        too_wide            = too_wide || detail::choose_data_origin(ends) != 0.0;
        lo                  = std::min(lo, cl);
        hi                  = std::max(hi, ch);
    }
    if (!too_wide || !(hi > lo))
        return 0.0;
    // Round at the decade above the range: 47.3977..47.3981 -> 47.39.
    const double step = std::pow(10.0, std::floor(std::log10(hi - lo)) + 1.0);
    return std::floor(lo / step + 1e-6) * step;
}

// "lat (deg) - 47.39": what the axis of a plot with that origin shows.
std::string label_from_origin(const std::string& label, double origin)
{
    if (origin == 0.0)
        return label;
    return label + std::string(ORIGIN_MARK) + std::format("{:.12g}", origin);
}

// The y label for `columns` on one axes: the header of a single column, the
// common unit of several, "" when they do not share one.
std::string shared_y_label(const CsvData& data, const std::vector<int>& columns)
{
    if (columns.empty())
        return {};
    if (columns.size() == 1)
        return data.header(static_cast<size_t>(columns.front()));
    const std::string unit = csv_header_unit(data.header(static_cast<size_t>(columns.front())));
    if (unit.empty())
        return {};
    for (int c : columns)
    {
        if (csv_header_unit(data.header(static_cast<size_t>(c))) != unit)
            return {};
    }
    return unit;
}

// "name (logA)": a column name with the stem of the file it comes from.
std::string label_with_file(const std::string& name, std::string_view file_name)
{
    std::string_view stem = file_name;
    const size_t     dot  = stem.find_last_of('.');
    if (dot != std::string_view::npos && dot > 0)
        stem = stem.substr(0, dot);
    return name + " (" + std::string(stem) + ")";
}

// Two files with a column of the same name on one axes: both series are
// named by their file ("alt (logA)", "alt (logB)"), else the legend shows
// "alt" twice.  A series of another file is renamed only while it still
// carries its column name.
void name_by_file_on_clash(Axes& ax, LineSeries& line, const std::string& file_name)
{
    const std::string name    = line.label();
    bool              clashes = false;
    for (const auto& s : ax.series())
    {
        if (!s || s.get() == &line)
            continue;
        const auto binding = parse_data_binding(s->data_binding());
        const bool csv     = binding && binding->scheme == BindingScheme::Csv;
        if (csv && binding->source == file_name)
            continue;   // the same column of the same file again
        // A third file's "alt" clashes with "alt (logA)" too.
        const bool named_by_file =
            csv && binding->field == name && s->label() == label_with_file(name, binding->source);
        if (s->label() != name && !named_by_file)
            continue;
        clashes = true;
        if (csv && binding->field == name)
            s->label(label_with_file(name, binding->source));
    }
    if (clashes)
        line.label(label_with_file(name, file_name));
}

}   // namespace

// A column against itself is not useful: it is plotted against the row number,
// as is any column when x is the row number or a text column.
static bool plots_against_row(const CsvData& data, int x_col, size_t y_col)
{
    return !valid_column(data, x_col) || static_cast<size_t>(x_col) == y_col
           || !data.plottable(static_cast<size_t>(x_col));
}

std::string csv_column_binding(const CsvData&     data,
                               const std::string& file_name,
                               int                x_col,
                               size_t             y_col)
{
    if (!data.plottable(y_col))
        return {};
    DataBinding b;
    b.scheme = BindingScheme::Csv;
    b.source = file_name;
    b.field  = data.header(y_col);
    if (!plots_against_row(data, x_col, y_col))
    {
        const size_t x = static_cast<size_t>(x_col);
        b.x_field      = data.header(x);
        // The file cannot tell the next reader which one it was.
        if (data.ambiguous_date(x))
            b.x_dates = data.date_order(x) == CsvDateOrder::DayFirst ? "dmy" : "mdy";
    }
    return format_data_binding(b);
}

bool view_differs_from_fit(const Axes& ax)
{
    AxisLimits fx;
    AxisLimits fy;
    ax.fitted_limits(fx, fy);
    auto same = [](const AxisLimits& a, const AxisLimits& b)
    {
        const double tol = 1e-9 * std::max({std::abs(b.max - b.min), std::abs(b.min), 1e-300});
        return std::abs(a.min - b.min) <= tol && std::abs(a.max - b.max) <= tol;
    };
    return !same(ax.x_limits(), fx) || !same(ax.y_limits(), fy);
}

std::string csv_header_unit(std::string_view header)
{
    while (!header.empty() && header.back() == ' ')
        header.remove_suffix(1);
    if (header.size() < 3)
        return {};
    const char close = header.back();
    const char open  = close == ')' ? '(' : close == ']' ? '[' : '\0';
    if (open == '\0')
        return {};
    const size_t start = header.rfind(open);
    if (start == std::string_view::npos || start == 0 || start + 2 > header.size() - 1)
        return {};
    return std::string(header.substr(start + 1, header.size() - start - 2));
}

bool csv_column_range(const CsvData& data, size_t column, double& lo, double& hi)
{
    if (column >= data.columns.size())
        return false;
    bool have = false;
    for (double v : data.columns[column])
    {
        if (!std::isfinite(v))
            continue;
        if (!have)
        {
            lo = hi = v;
            have    = true;
            continue;
        }
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    return have;
}

bool csv_column_increasing(const CsvData& data, size_t column)
{
    if (column >= data.columns.size())
        return true;
    bool   have = false;
    double prev = 0.0;
    for (double v : data.columns[column])
    {
        if (!std::isfinite(v))
            continue;
        if (have && v < prev)
            return false;
        prev = v;
        have = true;
    }
    return true;
}

CsvData csv_sorted_by(const CsvData& data, size_t column)
{
    CsvData out = data;
    if (column >= data.columns.size())
        return out;
    const std::vector<double>& key = data.columns[column];
    std::vector<size_t>        order(key.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(),
                     order.end(),
                     [&](size_t a, size_t b)
                     {
                         const bool fa = std::isfinite(key[a]);
                         const bool fb = std::isfinite(key[b]);
                         if (fa != fb)
                             return fa;   // empty cells last
                         return fa && key[a] < key[b];
                     });
    for (size_t c = 0; c < out.columns.size(); ++c)
    {
        const std::vector<double>& src = data.columns[c];
        std::vector<double>&       dst = out.columns[c];
        for (size_t i = 0; i < order.size() && i < dst.size(); ++i)
            dst[i] = order[i] < src.size() ? src[order[i]] : std::nan("");
    }
    return out;
}

bool csv_ranges_differ(const CsvData& data, const std::vector<int>& columns)
{
    double union_lo = 0.0;
    double union_hi = 0.0;
    double min_span = 0.0;
    size_t counted  = 0;
    for (int c : columns)
    {
        double lo = 0.0;
        double hi = 0.0;
        if (!valid_column(data, c) || !csv_column_range(data, static_cast<size_t>(c), lo, hi))
            continue;
        // A constant column still needs some room: use its magnitude.
        double span = hi - lo;
        if (!(span > 0.0))
            span = std::max(std::abs(hi), 1e-12);
        if (counted == 0)
        {
            union_lo = lo;
            union_hi = hi;
            min_span = span;
        }
        else
        {
            union_lo = std::min(union_lo, lo);
            union_hi = std::max(union_hi, hi);
            min_span = std::min(min_span, span);
        }
        ++counted;
    }
    if (counted < 2)
        return false;
    // On shared axes each column gets (its span / the union span) of the
    // height: under a tenth reads as a flat line.
    return (union_hi - union_lo) > 10.0 * min_span;
}

LineSeries* plot_csv_column(Axes&              ax,
                            const CsvData&     data,
                            const std::string& file_name,
                            int                x_col,
                            size_t             y_col,
                            std::string*       error)
{
    auto fail = [&](std::string message) -> LineSeries*
    {
        if (error)
            *error = std::move(message);
        return nullptr;
    };
    if (y_col >= data.num_cols || y_col >= data.columns.size())
        return fail("Unknown column");
    if (data.num_rows == 0)
        return fail(file_name + " has no rows");
    if (!data.plottable(y_col))
        return fail(data.header(y_col) + " is a text column and cannot be plotted");

    const std::vector<double>& y         = data.columns[y_col];
    const bool                 use_index = plots_against_row(data, x_col, y_col);
    const size_t               x_idx     = use_index ? 0 : static_cast<size_t>(x_col);
    std::vector<double>        index;
    if (use_index)
        index = row_index(y.size());
    const std::vector<double>& x = use_index ? index : data.columns[x_idx];
    const size_t               n = std::min(x.size(), y.size());

    const bool first_series = ax.series().empty();
    // A view the user zoomed or panned stays: only an axes still showing its
    // fitted (auto) view is fitted again to take in the new column.
    const bool  keep_view = !first_series && view_differs_from_fit(ax);
    LineSeries& line =
        ax.line(std::span<const double>(x.data(), n), std::span<const double>(y.data(), n));
    line.label(data.header(y_col));
    // Saved by File > Save Layout: the file by name, so a teammate's copy
    // elsewhere still matches.  The Data sidebar finds the column's series by
    // it too, also for columns plotted against the row number.
    line.set_data_binding(csv_column_binding(data, file_name, x_col, y_col));
    name_by_file_on_clash(ax, line, file_name);
    if (!use_index)
    {
        if (first_series)
        {
            if (ax.xlabel().empty())
                ax.xlabel(data.header(x_idx));
            ax.xaxis_datetime(data.is_datetime(x_idx));
        }
    }
    else if (first_series && ax.xlabel().empty())
    {
        ax.xlabel("row");
    }
    if (!keep_view)
        ax.auto_fit();
    return &line;
}

Axes* csv_axes_at(Figure& fig, float x, float y)
{
    for (const auto& ax : fig.axes())
    {
        if (!ax)
            continue;
        const Rect& vp = ax->viewport();
        if (x >= vp.x && x < vp.x + vp.w && y >= vp.y && y < vp.y + vp.h)
            return ax.get();
    }
    return nullptr;
}

namespace
{

// The picker's "Plot as" choice for a column just plotted as `line` on `ax`.
// A blocked conversion (too many rows for bars) keeps the line.  Returns the
// axes the result is on (a histogram may go to a new subplot).
Axes* draw_as(Figure& fig, Axes& ax, LineSeries& line, PlotKind kind)
{
    if (kind != PlotKind::Histogram)
    {
        if (kind != PlotKind::Line)
            convert_series_now(ax, line, kind);
        return &ax;
    }
    const Series* made = histogram_now(fig, ax, line);
    for (auto& a : fig.axes_mut())
        if (a && made)
            for (const auto& sp : a->series())
                if (sp.get() == made)
                    return a.get();
    return &ax;
}

}   // namespace

size_t plot_csv_selection(Figure& fig, Axes* target, const CsvPlotRequest& request)
{
    if (!request.data)
        return 0;
    // Rows sorted by x, when asked for: a copy, the picker's data stays as read.
    CsvData sorted;
    if (request.sort_by_x && valid_column(*request.data, request.x_col))
        sorted = csv_sorted_by(*request.data, static_cast<size_t>(request.x_col));
    const CsvData&    data = !sorted.columns.empty() ? sorted : *request.data;
    const std::string file = [&]
    {
        const size_t slash = request.path.find_last_of("/\\");
        return slash == std::string::npos ? request.path : request.path.substr(slash + 1);
    }();

    std::vector<int> y_cols;
    for (int c : request.y_cols)
    {
        if (valid_column(data, c) && data.plottable(static_cast<size_t>(c)))
            y_cols.push_back(c);
    }
    if (y_cols.empty() || data.num_rows == 0)
        return 0;

    // 3D: (x, y, z) lines or points on a 3D axes.
    if (valid_column(data, request.z_col) && data.plottable(static_cast<size_t>(request.z_col)))
    {
        const size_t z_idx = static_cast<size_t>(request.z_col);
        const bool   has_x = valid_column(data, request.x_col);
        // A new figure's empty 2D placeholder axes would stay under the 3D
        // one, drawing its 0..1 ticks and "No data yet" hint over it.  The
        // window hands 3D plots only to such a fresh figure or to one
        // without 2D axes, so nothing else refers to them yet.
        const bool no_2d_data =
            std::all_of(fig.axes().begin(),
                        fig.axes().end(),
                        [](const std::unique_ptr<Axes>& a) { return !a || a->series().empty(); });
        if (no_2d_data)
            fig.axes_mut().clear();
        Axes3D& ax    = fig.subplot3d(1, 1, 1);
        size_t  added = 0;
        // New data goes where the plot already has its origin.
        const bool   empty = ax.series().empty();
        const double x0    = !empty  ? origin_in_label(ax.xlabel())
                             : has_x ? plot3d_origin(data, {request.x_col})
                                     : 0.0;
        const double y0    = empty ? plot3d_origin(data, y_cols) : origin_in_label(ax.ylabel());
        const double z0 =
            empty ? plot3d_origin(data, {request.z_col}) : origin_in_label(ax.zlabel());
        const std::vector<float> x = detail::to_float_offsets(
            has_x ? data.columns[static_cast<size_t>(request.x_col)] : row_index(data.num_rows),
            x0);
        const std::vector<float> z = detail::to_float_offsets(data.columns[z_idx], z0);
        for (int c : y_cols)
        {
            const size_t             yc = static_cast<size_t>(c);
            const std::vector<float> y  = detail::to_float_offsets(data.columns[yc], y0);
            ax.line3d(x, y, z).label(data.header(yc));
            ++added;
        }
        ax.xlabel(label_from_origin(
            has_x ? data.header(static_cast<size_t>(request.x_col)) : std::string("row"),
            x0));
        ax.ylabel(label_from_origin(shared_y_label(data, y_cols), y0));
        ax.zlabel(label_from_origin(data.header(z_idx), z0));
        ax.auto_fit();
        return added;
    }

    size_t     added = 0;
    const bool subplots =
        request.layout == CsvPlotLayout::Subplots
        || (request.layout == CsvPlotLayout::NewFigure && csv_ranges_differ(data, y_cols));
    if (subplots && y_cols.size() >= 2 && fig.grid_cols() <= 1)
    {
        // Subplots that already hold data stay; the new ones go below them.
        size_t used = 0;
        for (size_t i = 0; i < fig.axes().size(); ++i)
        {
            if (fig.axes()[i] && !fig.axes()[i]->series().empty())
                used = i + 1;
        }
        const int          rows = static_cast<int>(used + y_cols.size());
        std::vector<Axes*> made;
        for (size_t k = 0; k < y_cols.size(); ++k)
        {
            Axes& ax = fig.subplot(rows, 1, static_cast<int>(used + k + 1));
            if (LineSeries* line =
                    plot_csv_column(ax, data, file, request.x_col, static_cast<size_t>(y_cols[k])))
            {
                if (ax.ylabel().empty())
                    ax.ylabel(data.header(static_cast<size_t>(y_cols[k])));
                // Each column's histogram is alone on its subplot: the next
                // palette colour per column, as lines on one axes get.
                if (request.kind == PlotKind::Histogram && line->has_auto_color())
                    line->set_auto_color_index(static_cast<int>(k));
                draw_as(fig, ax, *line, request.kind);
                made.push_back(&ax);
                ++added;
            }
        }
        // Histograms: each subplot keeps its own values axis.
        if (request.kind == PlotKind::Histogram)
            return added;
        // One x axis for the column: zoom and pan move every subplot, and only
        // the bottom one carries the x label.
        fig.share_x(ShareAxes::All);
        for (size_t k = 0; k + 1 < made.size(); ++k)
            made[k]->xlabel("");
        for (Axes* ax : made)
            ax->auto_fit();
        return added;
    }

    Axes* ax = target;
    if (!ax)
        ax = (!fig.axes().empty() && fig.axes().front()) ? fig.axes().front().get()
                                                         : &fig.subplot(1, 1, 1);
    const bool was_empty = ax->series().empty();
    // Histograms of several columns overlay on the axes the first one went to.
    Axes* col_ax = ax;
    for (int c : y_cols)
    {
        if (LineSeries* line =
                plot_csv_column(*col_ax, data, file, request.x_col, static_cast<size_t>(c)))
        {
            Axes* on = draw_as(fig, *col_ax, *line, request.kind);
            if (request.kind == PlotKind::Histogram)
                col_ax = on;
            ++added;
        }
    }
    if (was_empty && ax->ylabel().empty() && request.kind != PlotKind::Histogram)
        ax->ylabel(shared_y_label(data, y_cols));
    return added;
}

bool figure_has_other_data(const Figure& fig, std::string_view file_name)
{
    for (const auto& ax : fig.axes())
    {
        if (!ax)
            continue;
        for (const auto& s : ax->series())
        {
            if (!s)
                continue;
            const auto binding = parse_data_binding(s->data_binding());
            if (!binding || binding->scheme != BindingScheme::Csv || binding->source != file_name)
                return true;
        }
    }
    for (const auto& ax : fig.all_axes())
    {
        if (ax && !ax->series().empty())
            return true;
    }
    return false;
}

}   // namespace spectra
