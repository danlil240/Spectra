#include "measure_math.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

#include "core/axis_scale.hpp"
#include "core/datetime_ticks.hpp"
#include "core/series_columns.hpp"
#include "data/sorted_x_query.hpp"

namespace spectra::measure
{

namespace
{

struct SeriesSamples
{
    data::SampleView x;
    data::SampleView y;
    size_t           count  = 0;
    bool             sorted = false;
};

SeriesSamples samples_of(const Series& series)
{
    SeriesSamples s;
    if (auto* ls = dynamic_cast<const LineSeries*>(&series))
    {
        s.x      = x_samples(*ls);
        s.y      = y_samples(*ls);
        s.count  = ls->point_count();
        s.sorted = ls->x_is_sorted();
    }
    else if (auto* sc = dynamic_cast<const ScatterSeries*>(&series))
    {
        s.x      = x_samples(*sc);
        s.y      = y_samples(*sc);
        s.count  = sc->point_count();
        s.sorted = sc->x_is_sorted();
    }
    return s;
}

std::string trim(std::string_view s)
{
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string_view::npos)
        return {};
    const auto e = s.find_last_not_of(" \t");
    return std::string(s.substr(b, e - b + 1));
}

}   // namespace

// ─── Series sample access ───────────────────────────────────────────────────

size_t point_count(const Series& series)
{
    return samples_of(series).count;
}

bool point_at(const Series& series, size_t index, double& x, double& y)
{
    const SeriesSamples s = samples_of(series);
    if (index >= s.count)
        return false;
    x = s.x[index] + series.x_offset();
    y = s.y[index] + series.y_offset();
    return true;
}

bool point_derivative(const Series& series,
                      size_t        index,
                      float&        dy_dx,
                      double        half_window,
                      double*       reach)
{
    if (reach)
        *reach = 0.0;
    // A slope only means something along a drawn curve: scatter points are
    // unordered samples, so their neighbours in memory are arbitrary.
    if (dynamic_cast<const LineSeries*>(&series) == nullptr)
        return false;
    const SeriesSamples s = samples_of(series);
    if (s.count < 2 || index >= s.count)
        return false;
    const size_t lo = index > 0 ? index - 1 : 0;
    const size_t hi = index + 1 < s.count ? index + 1 : s.count - 1;
    // ...and only where x runs one way through the sample (a line that
    // doubles back in x, e.g. a circle or a trajectory, has no dy/dx there).
    if (lo < index && index < hi)
    {
        const double a = s.x[index] - s.x[lo];
        const double b = s.x[hi] - s.x[index];
        if (!((a > 0.0 && b > 0.0) || (a < 0.0 && b < 0.0)))
            return false;
    }
    if (half_window > 0.0 && std::isfinite(half_window))
    {
        // Least-squares slope over the samples within ±half_window (S3-16:
        // adjacent noisy samples gave -0.75 then -13.45 a few pixels apart).
        // Bounded, so a huge window stays cheap.
        constexpr size_t MAX_SIDE = 4096;
        const double     xi       = s.x[index];
        size_t           a        = lo;
        size_t           b        = hi;
        while (a > 0 && index - a < MAX_SIDE && std::abs(xi - s.x[a - 1]) <= half_window)
            --a;
        while (b + 1 < s.count && b - index < MAX_SIDE && std::abs(s.x[b + 1] - xi) <= half_window)
            ++b;
        // The window must not run back on itself (x monotonic at its ends).
        if (a < index && index < b && (s.x[a] < xi) != (s.x[b] > xi))
            return false;
        double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        for (size_t k = a; k <= b; ++k)
        {
            const double x = s.x[k] - xi;
            const double y = s.y[k];
            if (!std::isfinite(x) || !std::isfinite(y))
                continue;
            n += 1.0;
            sx += x;
            sy += y;
            sxx += x * x;
            sxy += x * y;
        }
        const double den = n * sxx - sx * sx;
        if (n < 2.0 || !(std::abs(den) > 0.0))
            return false;
        dy_dx = static_cast<float>((n * sxy - sx * sy) / den);
        if (reach && (a < lo || b > hi))
            *reach = std::max(std::abs(xi - s.x[a]), std::abs(s.x[b] - xi));
        return std::isfinite(dy_dx);
    }
    const double dx = s.x[hi] - s.x[lo];
    if (!(std::abs(dx) > 1e-30))
        return false;
    dy_dx = static_cast<float>((s.y[hi] - s.y[lo]) / dx);
    return std::isfinite(dy_dx);
}

double slope_half_window(const Axes* axes, double x)
{
    if (!axes)
        return 0.0;
    return SLOPE_HALF_WINDOW_PX
           * pixel_resolution(axes->xscale(), axes->x_limits(), axes->viewport().w, x);
}

bool is_local_extremum(const Series& series, size_t index)
{
    if (dynamic_cast<const LineSeries*>(&series) == nullptr)
        return false;
    const SeriesSamples s = samples_of(series);
    if (s.count < 3 || index == 0 || index + 1 >= s.count)
        return false;
    const double a = s.y[index - 1];
    const double b = s.y[index];
    if (!std::isfinite(a) || !std::isfinite(b) || a == b)
        return false;
    size_t after = index + 1;
    while (after < s.count && s.y[after] == b)
        ++after;
    if (after == s.count || !std::isfinite(s.y[after]))
        return false;
    return (b > a) == (b > s.y[after]);
}

std::optional<size_t> next_local_extremum(const Series& series, size_t index, int dir)
{
    const size_t n = point_count(series);
    if (dir == 0 || n < 3)
        return std::nullopt;
    if (dir > 0)
    {
        for (size_t i = index + 1; i + 1 < n; ++i)
            if (is_local_extremum(series, i))
                return i;
    }
    else
    {
        for (size_t i = std::min(index, n - 1); i-- > 1;)
            if (is_local_extremum(series, i))
                return i;
    }
    return std::nullopt;
}

// ─── Snapping ───────────────────────────────────────────────────────────────

namespace
{
SnapPoint snap_on(const Axes& axes, const AxisMapping& map, double sx, double sy, double radius_px)
{
    SnapPoint   best;
    double      best_d2 = radius_px * radius_px;
    const Rect& vp      = map.viewport();

    for (const auto& series_ptr : axes.series())
    {
        if (!series_ptr || !series_ptr->visible())
            continue;
        const SeriesSamples s = samples_of(*series_ptr);
        if (s.count == 0)
            continue;
        const double xoff = series_ptr->x_offset();
        const double yoff = series_ptr->y_offset();

        size_t begin = 0;
        size_t end   = s.count;
        if (s.sorted && vp.w > 0.0f)
        {
            // Only samples within the radius horizontally can win.
            const double lo = map.to_data_x(sx - radius_px);
            const double hi = map.to_data_x(sx + radius_px);
            if (std::isfinite(lo) && std::isfinite(hi))
            {
                const auto r = sorted_x_query_range(s.x.first(s.count),
                                                    (lo + hi) * 0.5 - xoff,
                                                    std::abs(hi - lo) * 0.5);
                begin        = r.begin;
                end          = r.end;
            }
        }

        for (size_t i = begin; i < end; ++i)
        {
            const double x = s.x[i] + xoff;
            const double y = s.y[i] + yoff;
            if (!std::isfinite(x) || !std::isfinite(y) || !map.x_drawable(x) || !map.y_drawable(y))
                continue;
            const double dx = map.to_screen_x(x) - sx;
            const double dy = map.to_screen_y(y) - sy;
            const double d2 = dx * dx + dy * dy;
            if (d2 <= best_d2)
            {
                best_d2          = d2;
                best.found       = true;
                best.x           = x;
                best.y           = y;
                best.series      = series_ptr.get();
                best.axes        = &axes;
                best.index       = i;
                best.distance_px = std::sqrt(d2);
            }
        }
    }
    return best;
}
}   // namespace

SnapPoint snap_to_data(const Axes&        axes,
                       const AxisMapping& map,
                       double             sx,
                       double             sy,
                       double             radius_px)
{
    const SnapPoint left = snap_on(axes, map, sx, sy, radius_px);
    if (!axes.twin())
        return left;
    const SnapPoint right = snap_on(*axes.twin(), AxisMapping(*axes.twin()), sx, sy, radius_px);
    return right.found && (!left.found || right.distance_px < left.distance_px) ? right : left;
}

// ─── Measurement ────────────────────────────────────────────────────────────

std::string axis_unit(std::string_view label)
{
    const std::string t = trim(label);
    if (t.size() < 3)
        return {};
    const char close = t.back();
    char       open  = 0;
    if (close == ')')
        open = '(';
    else if (close == ']')
        open = '[';
    else
        return {};
    // Match the bracket that opens the trailing group (allows "(m/s)").
    int depth = 0;
    for (size_t i = t.size(); i-- > 0;)
    {
        if (t[i] == close)
            ++depth;
        else if (t[i] == open && --depth == 0)
        {
            if (i == 0)
                return {};   // the whole label is in brackets: not a unit
            return trim(std::string_view(t).substr(i + 1, t.size() - i - 2));
        }
    }
    return {};
}

Measurement compute_measurement(double           x0,
                                double           y0,
                                double           x1,
                                double           y1,
                                ScaleType        xscale,
                                ScaleType        yscale,
                                std::string_view x_unit,
                                std::string_view y_unit)
{
    Measurement m;
    m.x0 = x0;
    m.y0 = y0;
    m.x1 = x1;
    m.y1 = y1;
    m.dx = x1 - x0;
    m.dy = y1 - y0;

    if (m.dx != 0.0 && std::isfinite(m.dx) && std::isfinite(m.dy))
    {
        m.slope       = m.dy / m.dx;
        m.slope_valid = std::isfinite(m.slope);
    }

    if (is_log_scale(xscale) && x0 > 0.0 && x1 > 0.0)
    {
        m.x_ratio       = x1 / x0;
        m.x_ratio_valid = std::isfinite(m.x_ratio);
    }
    if (is_log_scale(yscale) && y0 > 0.0 && y1 > 0.0)
    {
        m.y_ratio       = y1 / y0;
        m.y_ratio_valid = std::isfinite(m.y_ratio);
    }

    // A length only makes sense when one unit spans both axes, linearly.
    if (xscale == ScaleType::Linear && yscale == ScaleType::Linear && !x_unit.empty()
        && x_unit == y_unit)
    {
        m.distance       = std::hypot(m.dx, m.dy);
        m.distance_valid = std::isfinite(m.distance);
    }
    return m;
}

double pixel_resolution(ScaleType scale, AxisLimits limits, double pixels, double v)
{
    if (!(pixels > 0.0))
        return 0.0;
    const AxisLimits a    = axis_space_limits(scale, limits);
    const double     step = (a.max - a.min) / pixels;
    if (!std::isfinite(step) || step == 0.0)
        return 0.0;
    if (scale == ScaleType::Linear)
        return std::abs(step);
    if (is_log_scale(scale) && !(v > 0.0))
        return 0.0;
    const double av  = to_axis_space(scale, v);
    const double res = std::abs(from_axis_space(scale, av + step) - v);
    return std::isfinite(res) ? res : 0.0;
}

std::string format_value(double v, double resolution)
{
    if (std::isnan(v))
        return "nan";
    if (std::isinf(v))
        return v > 0.0 ? "inf" : "-inf";
    if (resolution > 0.0 && std::isfinite(resolution))
    {
        if (std::abs(v) < resolution * 0.5)
            return "0";
        // Enough decimals that the last digit is about one pixel (0.5 -> 0,
        // 0.03 -> 2, 0.01 -> 2).
        const int decimals =
            std::max(0, static_cast<int>(std::floor(-std::log10(resolution) + 0.5)));
        if (decimals <= 6 && std::abs(v) >= 1e-4 && std::abs(v) < 1e12)
            return std::format("{:.{}f}", v, decimals);
        const int sig =
            std::clamp(static_cast<int>(std::ceil(std::log10(std::abs(v) / resolution))) + 1,
                       2,
                       12);
        return std::format("{:.{}g}", v, sig);
    }
    if (v == 0.0)
        return "0";
    if (std::abs(v) >= 1e6 && std::abs(v) < 1e12)
        return std::format("{:.0f}", v);   // epoch seconds etc.: no "1.7e+09"
    return std::format("{:.6g}", v);
}

namespace
{
// A right Y axis (twinx) has the X axis of its plot.
const Axes& x_axis_of(const Axes& axes)
{
    return axes.is_twin() ? *axes.twin_host() : axes;
}

std::string x_unit_of(const Axes& on_x)
{
    const std::string unit = axis_unit(on_x.xlabel());
    return unit.empty() && on_x.xaxis_datetime() ? "s" : unit;
}
}   // namespace

MeasureFormat measure_format(const Axes& axes, double x_at, double y_at)
{
    MeasureFormat f;
    const Axes&   on_x = x_axis_of(axes);
    f.x_unit           = x_unit_of(on_x);
    f.y_unit           = axis_unit(axes.ylabel());
    if (f.y_unit.empty() && axes.yaxis_datetime())
        f.y_unit = "s";
    f.xscale       = axes.xscale();
    f.yscale       = axes.yscale();
    const Rect& vp = axes.viewport();
    f.x_resolution = pixel_resolution(f.xscale, axes.x_limits(), vp.w, x_at);
    f.y_resolution = pixel_resolution(f.yscale, axes.y_limits(), vp.h, y_at);
    f.x_datetime   = on_x.xaxis_datetime() && f.xscale == ScaleType::Linear;
    f.y_datetime   = axes.yaxis_datetime() && f.yscale == ScaleType::Linear;
    f.zone         = axes.date_zone();
    return f;
}

namespace
{
std::string with_unit(std::string s, const std::string& unit)
{
    if (!unit.empty())
        s += " " + unit;
    return s;
}

std::string on_axis(std::string s, const MeasureFormat& fmt)
{
    return fmt.y_axis.empty() ? s : s + "  (" + fmt.y_axis + ")";
}

std::string ratio(double r)
{
    return std::format("  (\xC3\x97{:.3g}, {:.2f} dec)", r, std::log10(r));
}

std::string point_text(double x, double y, const MeasureFormat& fmt)
{
    auto coord = [&fmt](double v, double res, bool datetime)
    { return datetime ? format_datetime_readout(v, res, fmt.zone) : format_value(v, res); };
    return coord(x, fmt.x_resolution, fmt.x_datetime) + ", "
           + coord(y, fmt.y_resolution, fmt.y_datetime);
}

void add_dx_lines(const Measurement& m, const MeasureFormat& fmt, std::vector<std::string>& lines)
{
    const std::string dx_val = format_value(m.dx, fmt.x_resolution);
    std::string       dx     = "\xCE\x94x  " + with_unit(dx_val, fmt.x_unit);
    if (m.x_ratio_valid)
        dx += ratio(m.x_ratio);
    lines.push_back(std::move(dx));
    // A period on a time axis reads as a frequency too.
    if (fmt.endpoints && !fmt.x_datetime && fmt.x_unit == "s" && dx_val != "0"
        && std::isfinite(m.dx) && m.dx != 0.0)
        lines.push_back("1/\xCE\x94x  " + std::format("{:.4g}", 1.0 / std::abs(m.dx)) + " Hz");
}
}   // namespace

std::string slope_text(float dy_dx, double reach, const Axes* axes)
{
    std::string text = std::format("{:.4g}", dy_dx);
    if (reach > 0.0)
        text += " (\xC2\xB1"
                + with_unit(std::format("{:.2g}", reach),
                            axes ? x_unit_of(x_axis_of(*axes)) : std::string())
                + ")";
    return text;
}

std::string x_difference_line(const Axes& axes, double from, double to, std::string_view unit)
{
    MeasureFormat fmt = measure_format(axes, from, 0.0);
    fmt.x_resolution  = 0.0;
    fmt.x_unit        = unit;
    const Measurement m =
        compute_measurement(from, 0.0, to, 0.0, fmt.xscale, ScaleType::Linear, fmt.x_unit, {});
    std::vector<std::string> lines;
    add_dx_lines(m, fmt, lines);
    return lines.front();
}

std::string x_difference_text(const Axes& axes, double from, double to, std::string_view unit)
{
    const std::string line = x_difference_line(axes, from, to, unit);
    return line.substr(line.find("  ") + 2);
}

std::vector<std::string> measurement_lines(const Measurement& m, const MeasureFormat& fmt)
{
    std::vector<std::string> lines;
    // Start / end values, so reading the peak needs no extra hover (S3-19).
    if (fmt.endpoints)
    {
        lines.push_back("start  " + point_text(m.x0, m.y0, fmt));
        lines.push_back("end  " + point_text(m.x1, m.y1, fmt));
    }
    add_dx_lines(m, fmt, lines);

    std::string dy = "\xCE\x94y  " + with_unit(format_value(m.dy, fmt.y_resolution), fmt.y_unit);
    if (m.y_ratio_valid)
        dy += ratio(m.y_ratio);
    lines.push_back(on_axis(std::move(dy), fmt));

    // Avoid showing a contradictory finite slope when Δx rounded to "0".
    if (m.slope_valid && format_value(m.dx, fmt.x_resolution) != "0" && std::isfinite(m.slope))
    {
        std::string unit;
        if (!fmt.x_unit.empty() && !fmt.y_unit.empty())
            unit = fmt.y_unit + "/" + fmt.x_unit;
        lines.push_back(with_unit("slope  " + std::format("{:.4g}", m.slope), unit));
    }
    if (m.distance_valid)
    {
        const double res = std::max(fmt.x_resolution, fmt.y_resolution);
        lines.push_back(with_unit("dist  " + format_value(m.distance, res), fmt.x_unit));
    }
    return lines;
}

std::vector<std::string> measure_tool_lines(const MeasureEnd& a, const MeasureEnd& b)
{
    if (!a.axes || !b.axes)
        return {};
    const bool exact  = a.snapped && b.snapped;
    const auto format = [exact](const MeasureEnd& at, const MeasureEnd& end)
    {
        MeasureFormat f = measure_format(*end.axes, at.x, end.y);
        f.endpoints     = true;
        if (exact)
        {
            // Both ends are exact samples: full precision, not pixel precision.
            f.x_resolution = 0.0;
            f.y_resolution = 0.0;
        }
        if (end.axes->is_twin())
            f.y_axis = "right axis";
        else if (end.axes->twin())
            f.y_axis = "left axis";
        return f;
    };
    const MeasureFormat fb = format(b, b);
    const Measurement   m =
        compute_measurement(a.x, a.y, b.x, b.y, fb.xscale, fb.yscale, fb.x_unit, fb.y_unit);
    if (a.axes == b.axes)
        return measurement_lines(m, fb);

    const MeasureFormat      fa = format(b, a);
    std::vector<std::string> lines;
    lines.push_back(on_axis("start  " + with_unit(point_text(a.x, a.y, fa), fa.y_unit), fa));
    lines.push_back(on_axis("end  " + with_unit(point_text(b.x, b.y, fb), fb.y_unit), fb));
    add_dx_lines(m, fb, lines);
    lines.push_back("\xCE\x94y  -  (two different axes)");
    return lines;
}

// ─── Screen geometry ────────────────────────────────────────────────────────

bool clip_segment(const Rect& rect, double& x0, double& y0, double& x1, double& y1)
{
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1))
        return false;
    const double dx  = x1 - x0;
    const double dy  = y1 - y0;
    double       t0  = 0.0;
    double       t1  = 1.0;
    const double p[] = {-dx, dx, -dy, dy};
    const double q[] = {x0 - rect.x, rect.x + rect.w - x0, y0 - rect.y, rect.y + rect.h - y0};
    for (int i = 0; i < 4; ++i)
    {
        if (p[i] == 0.0)
        {
            if (q[i] < 0.0)
                return false;   // parallel to this edge and outside it
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0.0)
            t0 = std::max(t0, t);
        else
            t1 = std::min(t1, t);
        if (t0 > t1)
            return false;
    }
    const double ox = x0;
    const double oy = y0;
    x0              = ox + t0 * dx;
    y0              = oy + t0 * dy;
    x1              = ox + t1 * dx;
    y1              = oy + t1 * dy;
    return true;
}

int dash_count(double length_px, double dash_px)
{
    if (!std::isfinite(length_px) || !(dash_px > 0.0))
        return 1;
    const double n = std::floor(length_px / dash_px);
    return static_cast<int>(std::clamp(n, 1.0, static_cast<double>(MAX_DASHES)));
}

// ─── Data tip navigation ────────────────────────────────────────────────────

std::optional<size_t> step_index(const Series& series, size_t index, int delta)
{
    const size_t n = point_count(series);
    if (n == 0 || delta == 0)
        return std::nullopt;
    const long long target =
        std::clamp(static_cast<long long>(index) + delta, 0LL, static_cast<long long>(n) - 1);
    if (static_cast<size_t>(target) == index)
        return std::nullopt;
    return static_cast<size_t>(target);
}

bool slides_along_x(const Series& series)
{
    return samples_of(series).sorted;
}

std::optional<size_t> drag_index(const Series& series, const AxisMapping& map, double sx, double sy)
{
    const SeriesSamples s = samples_of(series);
    if (s.count == 0)
        return std::nullopt;

    if (s.sorted)
    {
        const double target = map.to_data_x(sx) - series.x_offset();
        if (!std::isfinite(target))
            return std::nullopt;
        size_t i = s.x.first(s.count).lower_bound(target);
        if (i >= s.count)
            return s.count - 1;
        if (i > 0)
        {
            // Pick the closer neighbour on screen (log axes: in axis space).
            const double xoff = series.x_offset();
            const double d_hi = std::abs(map.to_screen_x(s.x[i] + xoff) - sx);
            const double d_lo = std::abs(map.to_screen_x(s.x[i - 1] + xoff) - sx);
            if (d_lo < d_hi || !std::isfinite(d_hi))
                --i;
        }
        return i;
    }

    double best_d2 = std::numeric_limits<double>::max();
    size_t best    = s.count;
    for (size_t i = 0; i < s.count; ++i)
    {
        const double x = s.x[i] + series.x_offset();
        const double y = s.y[i] + series.y_offset();
        if (!map.x_drawable(x) || !map.y_drawable(y))
            continue;
        const double dx = map.to_screen_x(x) - sx;
        const double dy = map.to_screen_y(y) - sy;
        const double d2 = dx * dx + dy * dy;
        if (std::isfinite(d2) && d2 < best_d2)
        {
            best_d2 = d2;
            best    = i;
        }
    }
    if (best == s.count)
        return std::nullopt;
    return best;
}

}   // namespace spectra::measure
