#include "clipboard_export.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra
{

namespace
{

// Significant digits that show an absolute value (offset + stored float) to
// the precision the float offsets actually carry: `max_abs_stored` is the
// largest stored magnitude of the column, and float spacing there bounds the
// resolution of every value in it.  0 means "shortest round-trip form" (all
// stored values are 0, so each value is exactly the offset).
int digits_for_offset_column(double offset, float max_abs_stored)
{
    if (max_abs_stored == 0.0f)
        return 0;
    const double res =
        static_cast<double>(std::nextafter(max_abs_stored, std::numeric_limits<float>::max()))
        - static_cast<double>(max_abs_stored);
    const double mag    = std::abs(offset) + static_cast<double>(max_abs_stored);
    const int    digits = static_cast<int>(std::floor(std::log10(mag / res))) + 1;
    return std::clamp(digits, 6, 17);
}

float max_abs_finite(std::span<const float> v)
{
    float m = 0.0f;
    for (float f : v)
        if (std::isfinite(f))
            m = std::max(m, std::abs(f));
    return m;
}

// Shortest text that reads back to exactly `v` (102.9989 stays 102.9989, not
// 102.999), in plain notation from 1e-5 up to 1e17 so integers never turn
// into "1e+05"; scientific notation outside that range.
void append_float(std::string& out, float v)
{
    char       buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::scientific);
    const std::string_view sci(buf, static_cast<size_t>(r.ptr - buf));
    const size_t           epos = sci.find('e');
    int                    exp  = 0;
    if (epos != std::string_view::npos)
        std::from_chars(sci.data() + epos + (sci[epos + 1] == '+' ? 2 : 1),
                        sci.data() + sci.size(),
                        exp);
    if (!std::isfinite(v) || epos == std::string_view::npos || exp < -5 || exp >= 17)
    {
        out += sci;   // also nan, inf
        return;
    }
    // Move the decimal point of the shortest digits ("-1.029989e+02").
    std::string digits;
    for (char c : sci.substr(0, epos))
        if (c >= '0' && c <= '9')
            digits += c;
    if (v < 0.0f || (v == 0.0f && std::signbit(v)))
        out += '-';
    if (exp < 0)
    {
        out += "0.";
        out.append(static_cast<size_t>(-exp - 1), '0');
        out += digits;
        return;
    }
    const auto int_digits = static_cast<size_t>(exp) + 1;
    if (digits.size() <= int_digits)
    {
        out += digits;
        out.append(int_digits - digits.size(), '0');
        return;
    }
    out.append(digits, 0, int_digits);
    out += '.';
    out.append(digits, int_digits);
}

// Plain float columns are written in their shortest round-trip form; columns
// with a double origin print offset + value in double with enough digits that
// e.g. 1e7 + 0.123 or a Unix timestamp is not rounded away.
void append_value(std::string& out, float stored, double offset, int digits)
{
    if (offset == 0.0)
        append_float(out, stored);
    else if (digits == 0)
        out += std::format("{}", offset + static_cast<double>(stored));
    else
        out += std::format("{:.{}g}", offset + static_cast<double>(stored), digits);
}

}   // namespace

int export_digits_for_column(double offset, std::span<const float> stored)
{
    return offset == 0.0 ? 0 : digits_for_offset_column(offset, max_abs_finite(stored));
}

std::string format_export_value(float stored, double offset, int digits)
{
    std::string out;
    append_value(out, stored, offset, digits);
    return out;
}

std::string series_to_tsv(const std::vector<const Series*>& series)
{
    return series_to_delimited(series, '\t');
}

namespace
{
// RFC 4180 quoting for a CSV header cell.
std::string header_cell(const std::string& text, char sep)
{
    if (sep == '\t' || text.find_first_of(std::string(1, sep) + "\"\r\n") == std::string::npos)
        return text;
    std::string q = "\"";
    for (char c : text)
    {
        if (c == '"')
            q += '"';
        q += c;
    }
    q += '"';
    return q;
}
}   // namespace

std::string series_to_delimited(const std::vector<const Series*>& series, char sep)
{
    SeriesTableOptions options;
    options.sep = sep;
    return series_to_table(series, options);
}

std::string series_to_table(const std::vector<const Series*>& series,
                            const SeriesTableOptions&         options,
                            SeriesTableStats*                 stats)
{
    if (stats)
        *stats = {};
    if (series.empty())
        return {};
    const char sep = options.sep;

    std::string result;
    result.reserve(4096);

    // Collect typed data and the rows each series contributes.
    struct Col
    {
        std::span<const float> xs;
        std::span<const float> ys;
        std::string            label;
        size_t                 first = 0;   // first row kept
        size_t                 count = 0;   // rows kept
        std::vector<uint32_t>  rows;        // kept rows when not one contiguous run
        double                 x_off    = 0.0;
        double                 y_off    = 0.0;
        int                    x_digits = 6;
        int                    y_digits = 6;

        size_t index(size_t row) const { return rows.empty() ? first + row : rows[row]; }
    };
    std::vector<Col> cols;
    size_t           max_rows = 0;

    for (const auto* s : series)
    {
        if (!s)
            continue;
        Col    c;
        size_t n = 0;
        c.label  = s->label().empty() ? "series" : s->label();
        if (auto* ls = dynamic_cast<const LineSeries*>(s))
        {
            n    = ls->point_count();
            c.xs = ls->x_data();
            c.ys = ls->y_data();
        }
        else if (auto* ss = dynamic_cast<const ScatterSeries*>(s))
        {
            n    = ss->point_count();
            c.xs = ss->x_data();
            c.ys = ss->y_data();
        }
        else
        {
            continue;   // 3D series not supported in TSV export yet
        }
        n       = std::min({n, c.xs.size(), c.ys.size()});
        c.xs    = c.xs.first(n);
        c.ys    = c.ys.first(n);
        c.x_off = s->x_offset();
        c.y_off = s->y_offset();
        c.count = n;

        double lo = 0.0;
        double hi = 0.0;
        if (options.x_range && options.x_range(*s, lo, hi))
        {
            if (hi < lo)
                std::swap(lo, hi);
            // Sorted x (the usual case) gives one contiguous run; otherwise
            // the kept rows are listed.
            std::vector<uint32_t> kept;
            bool                  contiguous = true;
            for (size_t i = 0; i < n; ++i)
            {
                const double x = c.x_off + static_cast<double>(c.xs[i]);
                if (!(x >= lo && x <= hi))
                    continue;
                if (!kept.empty() && kept.back() + 1 != i)
                    contiguous = false;
                kept.push_back(static_cast<uint32_t>(i));
            }
            c.count = kept.size();
            c.first = kept.empty() ? 0 : kept.front();
            if (!contiguous)
                c.rows = std::move(kept);
        }

        if (c.x_off != 0.0)
            c.x_digits = digits_for_offset_column(c.x_off, max_abs_finite(c.xs));
        if (c.y_off != 0.0)
            c.y_digits = digits_for_offset_column(c.y_off, max_abs_finite(c.ys));
        max_rows = std::max(max_rows, c.count);
        cols.push_back(std::move(c));
    }

    if (cols.empty())
        return {};

    // A single x column when every series has the same x values.
    bool shared = options.shared_x && cols.size() >= 1;
    for (size_t ci = 1; shared && ci < cols.size(); ++ci)
    {
        const Col& a = cols.front();
        const Col& b = cols[ci];
        if (a.count != b.count)
        {
            shared = false;
            break;
        }
        for (size_t row = 0; row < a.count; ++row)
        {
            if (a.x_off + static_cast<double>(a.xs[a.index(row)])
                != b.x_off + static_cast<double>(b.xs[b.index(row)]))
            {
                shared = false;
                break;
            }
        }
    }

    // Header row
    if (shared)
    {
        result += header_cell(options.x_header.empty() ? std::string("x") : options.x_header, sep);
        for (const Col& c : cols)
        {
            result += sep;
            result += header_cell(c.label, sep);
        }
    }
    else
    {
        for (size_t ci = 0; ci < cols.size(); ++ci)
        {
            if (ci > 0)
                result += sep;
            result += header_cell(cols[ci].label + "_x", sep);
            result += sep;
            result += header_cell(cols[ci].label + "_y", sep);
        }
    }
    result += '\n';

    // Data rows
    for (size_t row = 0; row < max_rows; ++row)
    {
        if (shared)
        {
            const Col& x = cols.front();
            append_value(result, x.xs[x.index(row)], x.x_off, x.x_digits);
            for (const Col& c : cols)
            {
                result += sep;
                append_value(result, c.ys[c.index(row)], c.y_off, c.y_digits);
            }
            result += '\n';
            continue;
        }
        for (size_t ci = 0; ci < cols.size(); ++ci)
        {
            if (ci > 0)
                result += sep;

            const auto& col = cols[ci];
            if (row < col.count)
            {
                const size_t i = col.index(row);
                append_value(result, col.xs[i], col.x_off, col.x_digits);
                result += sep;
                append_value(result, col.ys[i], col.y_off, col.y_digits);
            }
            else
            {
                result += sep;   // empty cells for shorter series
            }
        }
        result += '\n';
    }

    if (stats)
    {
        stats->series   = cols.size();
        stats->rows     = max_rows;
        stats->shared_x = shared;
    }
    return result;
}

namespace
{

bool is_table_series(const Series* s)
{
    return dynamic_cast<const LineSeries*>(s) || dynamic_cast<const ScatterSeries*>(s);
}

// x extent (absolute) of a line / scatter series; false when it has no finite x.
bool series_x_extent(const Series& s, double& lo, double& hi)
{
    std::span<const float> xs;
    if (auto* ls = dynamic_cast<const LineSeries*>(&s))
        xs = ls->x_data();
    else if (auto* ss = dynamic_cast<const ScatterSeries*>(&s))
        xs = ss->x_data();
    bool any = false;
    for (float x : xs)
    {
        if (!std::isfinite(x))
            continue;
        const double v = s.x_offset() + static_cast<double>(x);
        lo             = any ? std::min(lo, v) : v;
        hi             = any ? std::max(hi, v) : v;
        any            = true;
    }
    return any;
}

}   // namespace

bool figure_is_x_zoomed(const Figure& figure)
{
    for (const auto& ax : figure.axes())
    {
        if (!ax)
            continue;
        const auto lim = ax->x_limits();
        for (const auto& sp : ax->series())
        {
            double lo = 0.0;
            double hi = 0.0;
            if (!sp || !sp->visible() || !is_table_series(sp.get())
                || !series_x_extent(*sp, lo, hi))
                continue;
            // A tolerance of 0.1% of the span: autoscale padding never counts.
            const double tol = (hi - lo) * 1e-3;
            if (lim.min > lo + tol || lim.max < hi - tol)
                return true;
        }
    }
    return false;
}

std::string figure_series_table(const Figure&           figure,
                                const CsvExportOptions& options,
                                char                    sep,
                                SeriesTableStats*       stats)
{
    if (stats)
        *stats = {};
    std::vector<const Series*> series;
    // Series -> the axes showing it (visible range) and the x column's name.
    std::vector<std::pair<const Series*, const Axes*>> owners;
    std::string                                        x_header;
    for (const auto& ax : figure.axes())
    {
        if (!ax || (options.only_axes && ax.get() != options.only_axes))
            continue;
        for (const auto& sp : ax->series())
        {
            const Series* s = sp.get();
            if (!is_table_series(s))
                continue;
            if (!options.only_series.empty()
                && std::find(options.only_series.begin(), options.only_series.end(), s)
                       == options.only_series.end())
                continue;
            if (std::find(series.begin(), series.end(), s) != series.end())
                continue;
            series.push_back(s);
            owners.emplace_back(s, ax.get());
            if (x_header.empty())
                x_header = ax->xlabel();
        }
    }
    if (series.empty())
        return {};

    SeriesTableOptions table;
    table.sep      = sep;
    table.shared_x = options.shared_x;
    table.x_header = x_header;
    if (options.x_range_set)
    {
        table.x_range = [&options](const Series&, double& lo, double& hi)
        {
            lo = std::min(options.x_min, options.x_max);
            hi = std::max(options.x_min, options.x_max);
            return true;
        };
    }
    else if (options.visible_range_only)
    {
        table.x_range = [&owners](const Series& s, double& lo, double& hi)
        {
            for (const auto& [series_ptr, axes] : owners)
            {
                if (series_ptr != &s)
                    continue;
                const auto lim = axes->x_limits();
                lo             = lim.min;
                hi             = lim.max;
                return true;
            }
            return false;
        };
    }
    return series_to_table(series, table, stats);
}

std::string describe_table(const SeriesTableStats& stats)
{
    // Thousands separators: 8300 -> "8,300".
    std::string rows = std::to_string(stats.rows);
    for (int i = static_cast<int>(rows.size()) - 3; i > 0; i -= 3)
        rows.insert(static_cast<size_t>(i), ",");
    return std::to_string(stats.series) + " series \xc3\x97 " + rows
           + (stats.rows == 1 ? " row" : " rows");
}

bool export_figure_csv(const Figure&           figure,
                       const std::string&      path,
                       const CsvExportOptions& options,
                       SeriesTableStats*       stats,
                       std::string*            error)
{
    auto fail = [error](std::string why)
    {
        if (error)
            *error = std::move(why);
        return false;
    };
    SeriesTableStats  local;
    const std::string csv = figure_series_table(figure, options, ',', &local);
    if (stats)
        *stats = local;
    if (csv.empty() || local.series == 0)
        return fail(options.only_series.empty()
                        ? "This figure has no 2D line or scatter series to export"
                        : "The selection has no 2D line or scatter series to export");
    if (local.rows == 0)
        return fail(options.x_range_set ? "No data points in the selected x-range"
                                        : "No data points in the visible x-range");
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open())
        return fail("Cannot write " + path);
    f << csv;
    f.flush();
    if (!f.good())
        return fail("Write error on " + path);
    return true;
}

bool export_figure_csv(const Figure& figure, const std::string& path, std::string* error)
{
    auto fail = [error](std::string why)
    {
        if (error)
            *error = std::move(why);
        return false;
    };
    std::vector<const Series*> series;
    figure.for_each_axes(
        [&series](const AxesBase* ax)
        {
            for (const auto& s : ax->series())
            {
                if (dynamic_cast<const LineSeries*>(s.get())
                    || dynamic_cast<const ScatterSeries*>(s.get()))
                {
                    if (std::find(series.begin(), series.end(), s.get()) == series.end())
                        series.push_back(s.get());
                }
            }
        });
    if (series.empty())
        return fail("This figure has no 2D line or scatter series to export");

    const std::string csv = series_to_delimited(series, ',');
    std::ofstream     f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open())
        return fail("Cannot write " + path);
    f << csv;
    f.flush();
    if (!f.good())
        return fail("Write error on " + path);
    return true;
}

}   // namespace spectra
