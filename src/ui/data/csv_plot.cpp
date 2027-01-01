#include "ui/data/csv_plot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <limits>
#include <list>
#include <optional>
#include <set>
#include <span>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_states.hpp>

#include "core/data_origin.hpp"
#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"
#include "core/mathtext.hpp"
#include "core/time_zone.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/data/xy_plot.hpp"
#include "ui/figures/subplot_ops.hpp"

namespace spectra
{

namespace
{

bool valid_column(const CsvData& data, int column)
{
    return column >= 0 && static_cast<size_t>(column) < data.num_cols
           && static_cast<size_t>(column) < data.columns.size();
}

std::vector<double> row_index(const CsvData& data, size_t n)
{
    std::vector<double> index(n);
    for (size_t i = 0; i < n; ++i)
        index[i] = static_cast<double>(data.rows_before + i);
    return index;
}

// A column's name as an axis label, with its unit: "TIME (s)".  "Price ($), Fee ($)"
// is no math.
std::string axis_label(const CsvData& data, size_t column)
{
    const std::string name = data.header(column);
    const std::string unit = csv_column_unit(data, column);
    return mathtext::literal(unit == csv_header_unit(name) ? name : name + " (" + unit + ")");
}

// The y label for `columns` on one axes: the header of a single column, the
// common unit of several, "" when they do not share one.  Strips of states do
// not use the y axis.
std::string shared_y_label(const CsvData& data, std::vector<int> columns)
{
    std::erase_if(columns, [&](int c) { return data.has_states(static_cast<size_t>(c)); });
    if (columns.empty())
        return {};
    if (columns.size() == 1)
        return axis_label(data, static_cast<size_t>(columns.front()));
    const std::string unit = csv_column_unit(data, static_cast<size_t>(columns.front()));
    if (unit.empty())
        return {};
    for (int c : columns)
    {
        if (csv_column_unit(data, static_cast<size_t>(c)) != unit)
            return {};
    }
    return unit;
}

// "name (logA)": a column name with the stem of the file it comes from, or
// "name (run1/imu.csv)" when another of `sources` has that stem.
std::string label_with_file(const std::string&              name,
                            const std::string&              source,
                            const std::vector<std::string>& sources)
{
    const std::string_view stem = csv_file_stem(source);
    const bool             alone =
        std::none_of(sources.begin(),
                     sources.end(),
                     [&](const std::string& other)
                     { return csv_file_stem(other) == stem && !same_csv_source(other, source); });
    return name + " (" + (alone ? std::string(stem) : csv_short_name(source, sources)) + ")";
}

// True for a label that label_with_file() made, whatever the other files were.
bool is_label_with_file(std::string_view label, std::string_view name, std::string_view source)
{
    if (label.size() < name.size() + 3 || !label.starts_with(name)
        || label.substr(name.size(), 2) != " (" || label.back() != ')')
        return false;
    label.remove_prefix(name.size() + 2);
    label.remove_suffix(1);
    return label == csv_file_stem(source)
           || (source.ends_with(label) && label.ends_with(csv_file_name(source)));
}

// Two files with a column of the same name on one axes: both series are
// named by their file ("alt (logA)", "alt (logB)"), else the legend shows
// "alt" twice.  A series of another file is renamed only while it still
// carries its column name.
void name_by_file_on_clash(Axes& ax, Series& line, const std::string& source)
{
    const std::string        name    = line.label();
    bool                     clashes = false;
    std::vector<Series*>     renamed;
    std::vector<std::string> sources;
    for (const auto& s : ax.series_mut())
    {
        if (!s || s.get() == &line)
            continue;
        const auto binding = parse_data_binding(s->data_binding());
        const bool csv     = binding && binding->scheme == BindingScheme::Csv;
        if (csv && same_csv_source(binding->source, source))
            continue;   // the same column of the same file again
        // A third file's "alt" clashes with "alt (logA)" too.
        const bool named_by_file =
            csv && binding->field == name && is_label_with_file(s->label(), name, binding->source);
        if (s->label() != name && !named_by_file)
            continue;
        clashes = true;
        if (!csv || binding->field != name)
            continue;
        renamed.push_back(s.get());
        sources.push_back(binding->source);
    }
    if (!clashes)
        return;
    sources.push_back(source);
    renamed.push_back(&line);
    for (size_t i = 0; i < renamed.size(); ++i)
        renamed[i]->label(label_with_file(name, sources[i], sources));
}

// Two sheets of one file with a column of the same name: "alt (Run 1)" and
// "alt (Run 2)".
void name_by_table_on_clash(Axes& ax, Series& line, const std::string& source)
{
    const auto table_of = [&](const Series& s) -> std::string
    {
        const auto binding = parse_data_binding(s.data_binding());
        return binding && binding->scheme == BindingScheme::Csv
                       && same_csv_source(binding->source, source)
                   ? csv_options_from_text(binding->read).table
                   : std::string();
    };
    const std::string name    = line.label();
    const std::string table   = table_of(line);
    bool              clashes = false;
    for (const auto& s : ax.series_mut())
    {
        const std::string other = s && s.get() != &line ? table_of(*s) : std::string();
        if (table.empty() || other.empty() || other == table)
            continue;
        const std::string named = name + " (" + other + ")";
        clashes                 = clashes || s->label() == name || s->label() == named;
        if (s->label() == name)
            s->label(named);
    }
    if (clashes)
        line.label(name + " (" + table + ")");
}

}   // namespace

std::string file_label(const std::string&              name,
                       const std::string&              source,
                       const std::vector<std::string>& sources)
{
    return label_with_file(name, source, sources);
}

bool is_file_label(std::string_view label, std::string_view name, std::string_view source)
{
    return is_label_with_file(label, name, source);
}

std::string label_without_file(const std::string& label, std::string_view source)
{
    const std::string name = label.substr(0, label.rfind(" ("));
    return is_label_with_file(label, name, source) ? name : label;
}

std::string csv_short_name(std::string_view source, const std::vector<std::string>& sources)
{
    const auto is_slash = [](char c) { return c == '/' || c == '\\'; };
    size_t     start    = source.size() - csv_file_name(source).size();
    const auto shared   = [&](const std::string& other)
    {
        const std::string_view tail = source.substr(start);
        return other != source && other.ends_with(tail)
               && (other.size() == tail.size() || is_slash(other[other.size() - tail.size() - 1]));
    };
    while (start > 1 && std::any_of(sources.begin(), sources.end(), shared))
    {
        --start;   // take in one folder more
        while (start > 0 && !is_slash(source[start - 1]))
            --start;
    }
    return std::string(source.substr(start));
}

std::string csv_label_of_file(const std::string&              label,
                              const std::string&              column,
                              const std::string&              from,
                              const std::string&              to,
                              const std::vector<std::string>& sources)
{
    return is_label_with_file(label, column, from) ? label_with_file(column, to, sources) : label;
}

// A column against itself is not useful: it is plotted against the row number,
// as is any column when x is the row number or a text column.
static bool plots_against_row(const CsvData& data, int x_col, size_t y_col)
{
    return !valid_column(data, x_col) || static_cast<size_t>(x_col) == y_col
           || !data.plottable(static_cast<size_t>(x_col));
}

std::string csv_column_binding(const CsvData&     data,
                               const std::string& path,
                               int                x_col,
                               size_t             y_col)
{
    if (!data.blocked_reason(y_col).empty() || data.is_computed(y_col))
        return {};
    DataBinding b;
    b.scheme = BindingScheme::Csv;
    b.source = std::filesystem::path(path).generic_string();
    b.field  = data.header(y_col);
    b.read   = csv_options_text(data.options);
    if (!plots_against_row(data, x_col, y_col))
    {
        const size_t x = static_cast<size_t>(x_col);
        if (data.is_computed(x))
            b.x_formula = data.x_formula;
        else
            b.x_field = data.header(x);
        // The file cannot tell the next reader which one it was.
        if (data.ambiguous_date(x))
            b.x_dates = data.date_order(x) == CsvDateOrder::DayFirst ? "dmy" : "mdy";
    }
    return format_data_binding(b);
}

bool same_kind_of_column(const CsvData& first, const CsvData& other, size_t column)
{
    return first.has_states(column) ? other.has_states(column) : other.plottable(column);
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
    if (same(ax.x_limits(), fx) && same(ax.y_limits(), fy))
        return false;
    return !shows_all_to_scale(ax);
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
    const std::string_view unit = header.substr(start + 1, header.size() - start - 2);
    // The place in an array: q[0], pos(:,1).
    return unit.find_first_not_of("0123456789:, ") == std::string_view::npos ? std::string()
                                                                             : std::string(unit);
}

std::string csv_column_unit(const CsvData& data, size_t column)
{
    // "yyyy-mm-dd" above dates is no unit.
    if (column < data.units.size() && !data.units[column].empty() && !data.is_datetime(column))
        return data.units[column];
    return csv_header_unit(data.header(column));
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
    return column >= data.columns.size() || csv_values_increasing(data.columns[column]);
}

bool csv_values_increasing(const std::vector<double>& values)
{
    bool   have = false;
    double prev = 0.0;
    for (double v : values)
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
        if (!valid_column(data, c) || data.has_states(static_cast<size_t>(c))
            || !csv_column_range(data, static_cast<size_t>(c), lo, hi))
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

// Whether the x samples of `line` are `x`, on the time base of another axes maybe.
static bool has_same_x(const LineSeries& line, std::span<const double> x)
{
    const auto first = std::ranges::find_if(x, [](double v) { return std::isfinite(v); });
    if (line.point_count() != x.size() || first == x.end())
        return false;
    const double there =
        detail::stored_x(line)[static_cast<size_t>(first - x.begin())] + line.x_offset();
    return std::abs(there - *first) <= 1e-9 * std::abs(*first);
}

Series* plot_csv_signal(Axes&              ax,
                        const CsvData&     data,
                        const std::string& path,
                        int                x_col,
                        size_t             y_col,
                        std::string*       error,
                        const LineSeries*  same_x)
{
    auto fail = [&](std::string message) -> Series*
    {
        if (error)
            *error = std::move(message);
        return nullptr;
    };
    if (y_col >= data.num_cols || y_col >= data.columns.size())
        return fail("Unknown column");
    if (data.num_rows == 0)
        return fail(std::string(csv_file_name(path)) + " has no rows");
    if (const std::string why = data.blocked_reason(y_col); !why.empty())
        return fail(data.header(y_col) + ": " + why);

    const std::vector<double>& y         = data.columns[y_col];
    const bool                 use_index = plots_against_row(data, x_col, y_col);
    const size_t               x_idx     = use_index ? 0 : static_cast<size_t>(x_col);
    std::vector<double>        index;
    if (use_index)
        index = row_index(data, y.size());
    std::span<const double> x = use_index ? index : data.columns[x_idx];
    const size_t            n = std::min(x.size(), y.size());
    std::vector<double>     on_axis;
    if (!use_index && (ax.xaxis_datetime() || ax.xaxis_time_origin() != 0.0 || ax.is_twin()))
    {
        on_axis.assign(x.begin(), x.end());
        to_axis_time(ax, on_axis);
        x = on_axis;
    }

    const bool first_series = ax.series().empty();
    // A view the user zoomed or panned stays: only an axes still showing its
    // fitted (auto) view is fitted again to take in the new column.
    const bool keep_view = !first_series && view_differs_from_fit(ax);
    Series*    made      = nullptr;
    if (data.has_states(y_col))
    {
        made = &ax.states().set_data(x.first(n), std::span(y).first(n), data.column_words[y_col]);
    }
    else
    {
        LineSeries& line = ax.line();
        if (same_x && has_same_x(*same_x, x.first(n)))
            detail::StoredSamples::share_x(line, *same_x);
        else
            line.set_x(x.first(n));
        line.set_y(std::span(y).first(n));
        made = &line;
    }
    made->label(data.header(y_col));
    // Saved by File > Save Layout.  The Data sidebar finds the column's series
    // by it too, also for columns plotted against the row number.
    made->set_data_binding(csv_column_binding(data, path, x_col, y_col));
    name_by_file_on_clash(ax, *made, std::filesystem::path(path).generic_string());
    name_by_table_on_clash(ax, *made, std::filesystem::path(path).generic_string());
    if (!use_index)
    {
        if (first_series)
        {
            if (ax.xlabel().empty())
                ax.xlabel(axis_label(data, x_idx));
            ax.xaxis_datetime(data.is_datetime(x_idx));
        }
    }
    else if (first_series && ax.xlabel().empty())
    {
        ax.xlabel("row");
    }
    if (!keep_view)
        ax.auto_fit();
    return made;
}

LineSeries* plot_csv_column(Axes&              ax,
                            const CsvData&     data,
                            const std::string& path,
                            int                x_col,
                            size_t             y_col,
                            std::string*       error,
                            const LineSeries*  same_x)
{
    if (data.has_states(y_col))
    {
        if (error)
            *error = data.header(y_col) + " is a text column";
        return nullptr;
    }
    return dynamic_cast<LineSeries*>(plot_csv_signal(ax, data, path, x_col, y_col, error, same_x));
}

std::vector<Axes*> csv_axes_with_columns(Figure&                 fig,
                                         const CsvData&          data,
                                         int                     x_col,
                                         const std::string&      x_formula,
                                         const std::vector<int>& columns)
{
    std::vector<Axes*> out;
    for (const int c : columns)
    {
        Axes* found = nullptr;
        if (valid_column(data, c))
        {
            const size_t      y       = static_cast<size_t>(c);
            const std::string field   = data.header(y);
            const std::string x_field = x_formula.empty() && !plots_against_row(data, x_col, y)
                                            ? data.header(static_cast<size_t>(x_col))
                                            : std::string();
            fig.for_each_axes(
                [&](AxesBase* base)
                {
                    Axes* ax = dynamic_cast<Axes*>(base);
                    if (found || !ax)
                        return;
                    for (const auto& s : ax->series())
                    {
                        const auto has = s ? parse_data_binding(s->data_binding())
                                           : std::optional<DataBinding>{};
                        if (has && has->scheme == BindingScheme::Csv && has->field == field
                            && has->x_field == x_field && has->x_formula == x_formula
                            && has->steps.empty())
                            found = ax;
                    }
                });
        }
        out.push_back(found);
    }
    return out;
}

std::vector<Axes*> csv_axes_with_columns(Figure& fig, const CsvPlotRequest& request)
{
    const CsvData& data = *request.data;
    const bool     computed =
        valid_column(data, request.x_col) && data.is_computed(static_cast<size_t>(request.x_col));
    return csv_axes_with_columns(fig,
                                 data,
                                 request.x_col,
                                 computed ? data.x_formula : std::string(),
                                 request.y_cols);
}

std::vector<Series*> csv_curves_of_file(const Figure& fig, const Series& series, std::string* name)
{
    const auto of = parse_data_binding(series.data_binding());
    if (!of || binding_file(*of).empty())
        return {};
    std::vector<Series*>     out;
    std::vector<std::string> others;
    fig.for_each_axes(
        [&](AxesBase* ax)
        {
            for (auto& s : ax->series_mut())
            {
                const auto binding =
                    s ? parse_data_binding(s->data_binding()) : std::optional<DataBinding>{};
                if (!binding || binding_file(*binding).empty())
                    continue;
                if (reads_file(*binding, binding_file(*of)))
                    out.push_back(s.get());
                else
                    others.push_back(binding_file(*binding));
            }
        });
    if (others.empty())
        return {};
    if (name)
        *name = csv_short_name(binding_file(*of), others);
    return out;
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
// A blocked conversion (too many rows for bars, words) keeps it.  Returns the
// axes the result is on (a histogram may go to a new subplot).
Axes* draw_as(Figure& fig, Axes& ax, Series& line, PlotKind kind, const std::string& values_label)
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
                {
                    if (a->series().size() == 1)
                        a->xlabel(values_label);
                    return a.get();
                }
    return &ax;
}

// Palette slots for `count` files, a slot no curve on any of `axes` has for each.
std::vector<int> free_color_slots(const std::vector<Axes*>& axes, size_t count)
{
    std::set<int> used;
    for (const Axes* ax : axes)
    {
        const Axes* const other = ax->is_twin() ? ax->twin_host() : ax->twin();
        for (const Axes* a : {ax, other})
            if (a)
                for (const auto& s : a->series())
                    if (s)
                        used.insert(s->auto_color_index());
    }
    std::vector<int> out;
    for (int slot = 0; out.size() < count; ++slot)
        if (!used.contains(slot))
            out.push_back(slot);
    return out;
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
    const CsvData&     data = !sorted.columns.empty() ? sorted : *request.data;
    const std::string& file = request.path;

    const bool is_3d =
        valid_column(data, request.z_col) && data.plottable(static_cast<size_t>(request.z_col));
    const bool       takes_words = !is_3d && request.kind != PlotKind::Histogram;
    std::vector<int> y_cols;
    for (int c : request.y_cols)
    {
        if (valid_column(data, c)
            && (data.plottable(static_cast<size_t>(c))
                || (takes_words && data.has_states(static_cast<size_t>(c)))))
            y_cols.push_back(c);
    }
    if (y_cols.empty() || data.num_rows == 0)
        return 0;

    // 3D: (x, y, z) lines or points on a 3D axes.
    if (is_3d)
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
        Axes3D&                   ax    = fig.subplot3d(1, 1, 1);
        size_t                    added = 0;
        const std::vector<double> x     = has_x ? data.columns[static_cast<size_t>(request.x_col)]
                                                : row_index(data, data.num_rows);
        for (int c : y_cols)
        {
            const size_t yc = static_cast<size_t>(c);
            ax.line3d(std::span<const double>(x),
                      std::span<const double>(data.columns[yc]),
                      std::span<const double>(data.columns[z_idx]))
                .label(data.header(yc));
            ++added;
        }
        ax.xlabel(has_x ? axis_label(data, static_cast<size_t>(request.x_col))
                        : std::string("row"));
        ax.ylabel(shared_y_label(data, y_cols));
        ax.zlabel(axis_label(data, z_idx));
        ax.auto_fit();
        return added;
    }

    // The files: this one and those plotted with it.
    struct Run
    {
        const std::string* path;
        const CsvData*     data;
        const LineSeries*  same_x = nullptr;
    };
    std::vector<Run>         runs{{&file, &data}};
    std::list<CsvData>       more_sorted;
    std::vector<std::string> sources{std::filesystem::path(file).generic_string()};
    for (const CsvPlotRun& run : request.more)
    {
        if (!run.data || run.data->num_rows == 0)
            continue;
        const CsvData* rows = run.data.get();
        if (request.sort_by_x && valid_column(*rows, request.x_col))
            rows =
                &more_sorted.emplace_back(csv_sorted_by(*rows, static_cast<size_t>(request.x_col)));
        runs.push_back({&run.path, rows});
        sources.push_back(std::filesystem::path(run.path).generic_string());
    }
    const bool several = runs.size() > 1;

    // The lines share the samples of the x column; x itself is plotted against
    // the row number.
    const auto plot = [&](Axes& ax, int column, size_t r)
    {
        Run&         run  = runs[r];
        const bool   is_x = column == request.x_col;
        const size_t y    = static_cast<size_t>(column);
        if (!same_kind_of_column(data, *run.data, y))
            return static_cast<Series*>(nullptr);
        if (request.x_col >= 0 && run.data->has_zone(static_cast<size_t>(request.x_col)))
            use_default_time_zone(fig);
        Series* line = plot_csv_signal(ax,
                                       *run.data,
                                       *run.path,
                                       request.x_col,
                                       y,
                                       nullptr,
                                       is_x ? nullptr : run.same_x);
        if (const auto* with_x = dynamic_cast<const LineSeries*>(line);
            with_x && !is_x && request.kind == PlotKind::Line)
            run.same_x = with_x;
        // Named after its file from the start: a bar or a histogram does not
        // remember which one it is from, for the next one to rename it.
        if (line && several && line->label() == run.data->header(y))
            line->label(label_with_file(line->label(), sources[r], sources));
        return line;
    };

    size_t added = 0;
    if (request.layout == CsvPlotLayout::MatchByName)
    {
        const std::vector<Axes*> on = csv_axes_with_columns(fig, request);
        if (on.size() != y_cols.size() || std::find(on.begin(), on.end(), nullptr) != on.end())
            return 0;
        const std::vector<int> slots = free_color_slots(on, runs.size());
        // The views that show all of their data go on doing so.  Asked before the
        // first curve: subplots that share x change together.
        std::vector<Axes*> fitted;
        for (Axes* ax : on)
            if (!view_differs_from_fit(*ax))
                fitted.push_back(ax);
        for (size_t k = 0; k < y_cols.size(); ++k)
        {
            for (size_t r = 0; r < runs.size(); ++r)
            {
                if (Series* line = plot(*on[k], y_cols[k], r))
                {
                    line->set_auto_color_index(slots[r]);
                    draw_as(fig,
                            *on[k],
                            *line,
                            request.kind,
                            axis_label(data, static_cast<size_t>(y_cols[k])));
                    ++added;
                }
            }
        }
        for (Axes* ax : fitted)
            ax->auto_fit();
        return added;
    }

    const bool subplots = request.layout == CsvPlotLayout::Subplots
                          || (request.layout == CsvPlotLayout::NewFigure
                              && (several || csv_ranges_differ(data, y_cols)));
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
            Axes&             ax     = fig.subplot(rows, 1, static_cast<int>(used + k + 1));
            const std::string y_name = axis_label(data, static_cast<size_t>(y_cols[k]));
            bool              any    = false;
            for (size_t r = 0; r < runs.size(); ++r)
            {
                Series* line = plot(ax, y_cols[k], r);
                if (!line)
                    continue;
                if (ax.ylabel().empty())
                    ax.ylabel(y_name);
                // A file has the same colour in every subplot, also below one that
                // it has no curve in.
                if (several)
                    line->set_auto_color_index(static_cast<int>(r));
                // Each column's histogram is alone on its subplot: the next
                // palette colour per column, as lines on one axes get.
                else if (request.kind == PlotKind::Histogram && line->has_auto_color())
                    line->set_auto_color_index(static_cast<int>(k));
                draw_as(fig, ax, *line, request.kind, y_name);
                any = true;
                ++added;
            }
            if (!any)
                continue;
            made.push_back(&ax);
            if (several && request.kind == PlotKind::Histogram)
            {
                align_histograms(ax);
                ax.xlabel(y_name);
                ax.auto_fit();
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
        ax = first_plot(fig);
    if (!ax)
        ax = &fig.subplot(1, 1, 1);
    const bool was_empty = ax->series().empty();
    // Histograms of several columns overlay on the axes the first one went to.
    Axes* col_ax = ax;
    for (int c : y_cols)
    {
        for (size_t r = 0; r < runs.size(); ++r)
        {
            if (Series* line = plot(*col_ax, c, r))
            {
                Axes* on = draw_as(fig,
                                   *col_ax,
                                   *line,
                                   request.kind,
                                   axis_label(data, static_cast<size_t>(c)));
                if (request.kind == PlotKind::Histogram)
                    col_ax = on;
                ++added;
            }
        }
    }
    if (request.kind == PlotKind::Histogram && col_ax->series().size() > 1)
    {
        align_histograms(*col_ax);
        if (added == col_ax->series().size())
            col_ax->xlabel(shared_y_label(data, y_cols));
        col_ax->auto_fit();
    }
    if (was_empty && ax->ylabel().empty() && request.kind != PlotKind::Histogram)
        ax->ylabel(shared_y_label(data, y_cols));
    return added;
}

bool figure_has_other_data(const Figure& fig, std::string_view path)
{
    const std::string source = std::filesystem::path(path).generic_string();
    for (const auto& ax : fig.axes())
    {
        if (!ax)
            continue;
        for (const auto& s : ax->series())
        {
            if (!s)
                continue;
            const auto binding = parse_data_binding(s->data_binding());
            if (!binding || binding->scheme != BindingScheme::Csv
                || !same_csv_source(binding->source, source))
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
