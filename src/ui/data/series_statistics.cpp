#include "ui/data/series_statistics.hpp"

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <utility>

#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "ui/overlay/axis_readout.hpp"

namespace spectra
{

namespace
{

SampleColumn& add_column(std::vector<SampleColumn>& to,
                         const char*                name,
                         char                       axis,
                         data::SampleView           samples,
                         double                     offset,
                         bool                       values)
{
    SampleColumn& c = to.emplace_back();
    c.name          = name;
    c.axis          = axis;
    c.samples       = samples;
    c.offset        = offset;
    c.values        = values;
    return c;
}

// x and y of a series with one y for each x.
void add_xy(std::vector<SampleColumn>& to,
            const Series&              s,
            data::SampleView           x,
            data::SampleView           y,
            bool                       sorted = false)
{
    const size_t n = std::min(x.size(), y.size());
    add_column(to, "X Axis", 'x', x.first(n), s.x_offset(), false).sorted = sorted;
    add_column(to, "Y Axis", 'y', y.first(n), s.y_offset(), true);
}

void add_xyz(std::vector<SampleColumn>& to,
             data::SampleView           x,
             data::SampleView           y,
             data::SampleView           z,
             bool                       values)
{
    add_column(to, "X Axis", 'x', x, 0.0, false);
    add_column(to, "Y Axis", 'y', y, 0.0, false);
    add_column(to, "Z Axis", 'z', z, 0.0, values);
}

std::string at_x(double x)
{
    return std::format("At x = {:.6g}", x);
}

}   // namespace

std::vector<SampleColumn> sample_columns(const Series& s)
{
    std::vector<SampleColumn> out;
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        add_xy(out, s, x_samples(*line), y_samples(*line), line->x_is_sorted());
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        add_xy(out, s, x_samples(*scatter), y_samples(*scatter), scatter->x_is_sorted());
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        add_xy(out,
               s,
               detail::StoredSamples::x(*chunked),
               detail::StoredSamples::y(*chunked),
               chunked->x_is_sorted());
    else if (const auto* bar = dynamic_cast<const BarSeries*>(&s))
        add_xy(out, s, bar->bar_positions(), bar->bar_heights());
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
        add_xy(out, s, stem->stem_x(), stem->stem_y());
    else if (const auto* band = dynamic_cast<const BandSeries*>(&s))
    {
        add_column(out, "X Axis", 'x', band->x_values(), s.x_offset(), false);
        add_column(out, "Lower Edge", 'y', band->lower_values(), s.y_offset(), true);
        add_column(out, "Upper Edge", 'y', band->upper_values(), s.y_offset(), true);
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        add_column(out, "Values", 'x', hist->raw_values(), s.x_offset(), true);
        const char* name = hist->density() ? "Density" : "Counts";
        add_column(out, name, 'y', hist->bin_counts(), s.y_offset(), false);
    }
    else if (const auto* violin = dynamic_cast<const ViolinSeries*>(&s))
    {
        for (const auto& v : violin->violins())
            add_column(out, "", 'y', v.values, s.y_offset(), true).name =
                at_x(s.x_offset() + v.x_position);
    }
    else if (const auto* line3d = dynamic_cast<const LineSeries3D*>(&s))
        add_xyz(out, line3d->x_samples(), line3d->y_samples(), line3d->z_samples(), true);
    else if (const auto* scatter3d = dynamic_cast<const ScatterSeries3D*>(&s))
        add_xyz(out, scatter3d->x_samples(), scatter3d->y_samples(), scatter3d->z_samples(), true);
    else if (const auto* surface = dynamic_cast<const SurfaceSeries*>(&s))
        add_xyz(out,
                surface->x_grid_samples(),
                surface->y_grid_samples(),
                surface->z_samples(),
                true);
    else if (const auto* mesh = dynamic_cast<const MeshSeries*>(&s))
    {
        constexpr size_t  STRIDE   = 6;   // x, y, z and the normal
        const SampleChunk vertices = mesh->vertex_samples();
        add_xyz(out, {}, {}, {}, true);
        for (size_t axis = 0; axis < out.size(); ++axis)
        {
            std::vector<double>& own = out[axis].own;
            own.reserve(mesh->vertex_count());
            for (size_t i = axis; i < mesh->vertex_count() * STRIDE; i += STRIDE)
                own.push_back(vertices[i]);
            out[axis].samples = SampleChunk({}, own);
        }
    }
    else if (const auto* img = dynamic_cast<const ImageSeries*>(&s))
        add_column(out, "Values", 0, img->data(), 0.0, true);
    else if (const auto* cont = dynamic_cast<const ContourSeries*>(&s))
        add_column(out, "Values", 0, cont->z_data(), 0.0, true);
    return out;
}

namespace
{

// The percentile (p in 0..1, linear interpolation as numpy) of the values from
// `from` on, those before it being smaller.  Puts them in order as far as needed;
// `from` moves up for the next, larger p.
double percentile_of(std::vector<double>& values, size_t& from, double p)
{
    const double idx   = p * static_cast<double>(values.size() - 1);
    const auto   lo    = static_cast<size_t>(idx);
    const auto   begin = values.begin();
    const auto   at    = [begin](size_t i) { return begin + static_cast<std::ptrdiff_t>(i); };
    if (lo > from || from == 0)
        std::nth_element(at(from), at(lo), values.end());
    from = lo;
    if (lo + 1 >= values.size())
        return values[lo];
    const double next = *std::min_element(at(lo + 1), values.end());
    const double frac = idx - static_cast<double>(lo);
    return values[lo] * (1.0 - frac) + next * frac;
}

struct Extent
{
    size_t finite = 0;
    double min    = std::numeric_limits<double>::infinity();
    double max    = -std::numeric_limits<double>::infinity();
    double sum    = 0.0;

    void add(double v)
    {
        if (!std::isfinite(v))
            return;
        ++finite;
        min = std::min(min, v);
        max = std::max(max, v);
        sum += v;
    }
};

Extent extent_of(const SampleColumn& c, size_t begin, size_t end)
{
    Extent e;
    c.samples.for_each_run(begin,
                           end,
                           [&](auto run, size_t)
                           {
                               for (const double v : run)
                                   e.add(c.offset + v);
                           });
    return e;
}

SeriesStatistics column_statistics(const SampleColumn*   x,
                                   const SampleColumn&   values,
                                   std::optional<XRange> x_range)
{
    SeriesStatistics st;
    size_t           begin = 0;
    size_t           end   = values.samples.size();
    // The x range applies only where every value has an x.
    if (x && x->samples.size() < end)
        x = nullptr;
    const auto inside = [&](size_t i)
    {
        const double v = x->offset + x->samples[i];
        return v >= x_range->lo && v <= x_range->hi;
    };
    const bool ranged = x && x_range;
    const bool search = ranged && x->sorted;
    if (search)
    {
        // The offset may round: one sample more on either side, then the test itself.
        begin = x->samples.lower_bound(x_range->lo - x->offset);
        end   = std::max(begin, x->samples.upper_bound(x_range->hi - x->offset));
        begin = begin > 0 ? begin - 1 : 0;
        end   = std::min(end + 1, values.samples.size());
        while (begin < end && !inside(begin))
            ++begin;
        while (end > begin && !inside(end - 1))
            --end;
    }

    st.read = end - begin;
    Extent              xs;
    Extent              ys;
    double              y_sq = 0.0;
    std::vector<double> finite;
    finite.reserve(end - begin);
    const auto add = [&](double raw)
    {
        const double v = values.offset + raw;
        ++st.count;
        if (!std::isfinite(v))
        {
            ++st.y_nonfinite;
            return;
        }
        finite.push_back(raw);
        ys.add(v);
        y_sq += v * v;
    };
    if (ranged && !search)
    {
        for (size_t i = begin; i < end; ++i)
        {
            if (!inside(i))
                continue;
            xs.add(x->offset + x->samples[i]);
            add(values.samples[i]);
        }
    }
    else
    {
        if (x)
            xs = extent_of(*x, begin, end);
        values.samples.for_each_run(begin,
                                    end,
                                    [&](auto run, size_t)
                                    {
                                        for (const double raw : run)
                                            add(raw);
                                    });
    }

    st.x_finite = xs.finite;
    if (xs.finite > 0)
    {
        st.xmin = xs.min;
        st.xmax = xs.max;
    }
    st.y_finite = finite.size();
    if (finite.empty())
        return st;
    const auto n = static_cast<double>(finite.size());
    st.ymin      = ys.min;
    st.ymax      = ys.max;
    st.y_mean    = ys.sum / n;
    st.y_rms     = std::sqrt(y_sq / n);

    double var_sum = 0.0;
    for (const double raw : finite)
    {
        const double diff = (values.offset + raw) - st.y_mean;
        var_sum += diff * diff;
    }
    st.y_std = std::sqrt(var_sum / (finite.size() > 1 ? n - 1.0 : 1.0));

    // In ascending order: each search starts where the last one ended.
    const bool quartiles = finite.size() >= 4;
    size_t     from      = 0;
    if (quartiles)
    {
        st.p05 = values.offset + percentile_of(finite, from, 0.05);
        st.p25 = values.offset + percentile_of(finite, from, 0.25);
    }
    st.y_median = values.offset + percentile_of(finite, from, 0.5);
    if (quartiles)
    {
        st.p75 = values.offset + percentile_of(finite, from, 0.75);
        st.p95 = values.offset + percentile_of(finite, from, 0.95);
    }
    return st;
}

const SampleColumn* x_column(const std::vector<SampleColumn>& columns)
{
    return !columns.empty() && columns.front().axis == 'x' && !columns.front().values
               ? &columns.front()
               : nullptr;
}

// Line numbers for a small line: the values, the bars of a histogram, the middle
// of a band.  Nothing for boxes and violins.
std::vector<float> preview_of(const Series& s, const std::vector<SampleColumn>& columns)
{
    constexpr size_t SLICES = 100;
    if (columns.empty() || dynamic_cast<const ViolinSeries*>(&s))
        return {};
    const SampleColumn& last  = columns.back();
    const SampleColumn* other = dynamic_cast<const BandSeries*>(&s) ? &columns[1] : nullptr;
    const size_t        n     = last.samples.size();
    const auto          value = [&](size_t i)
    {
        const double v = last.samples[i];
        return static_cast<float>(other ? (other->samples[i] + v) / 2.0 : v);
    };
    std::vector<float> values;
    values.reserve(std::min(n, SLICES * 2));
    if (n <= SLICES * 2)
    {
        for (size_t i = 0; i < n; ++i)
            values.push_back(value(i));
        return values;
    }
    // The smallest and the largest of each slice in their order: a single spike shows.
    for (size_t slice = 0; slice < SLICES; ++slice)
    {
        const size_t end = (slice + 1) * n / SLICES;
        size_t       lo  = end;
        size_t       hi  = end;
        for (size_t i = slice * n / SLICES; i < end; ++i)
        {
            const float v = value(i);
            if (!std::isfinite(v))
                continue;
            if (lo == end || v < value(lo))
                lo = i;
            if (hi == end || v > value(hi))
                hi = i;
        }
        if (lo == end)
            continue;
        values.push_back(value(std::min(lo, hi)));
        values.push_back(value(std::max(lo, hi)));
    }
    return values;
}

}   // namespace

SeriesStatistics compute_series_statistics(const Series& s, std::optional<XRange> x_range)
{
    const std::vector<SampleColumn> columns = sample_columns(s);
    const auto                      first =
        std::find_if(columns.begin(), columns.end(), [](const auto& c) { return c.values; });
    return first == columns.end() ? SeriesStatistics{}
                                  : column_statistics(x_column(columns), *first, x_range);
}

SeriesDescription describe_series(const Series& s)
{
    using Kind = StatValue::Kind;
    SeriesDescription out;
    if (const auto* box = dynamic_cast<const BoxPlotSeries*>(&s))
    {
        const double off = s.y_offset();
        for (size_t i = 0; i < box->stats().size(); ++i)
        {
            const BoxPlotStats& b       = box->stats()[i];
            StatSection&        section = out.sections.emplace_back();
            section.title               = at_x(s.x_offset() + box->positions()[i]);
            section.axis                = 'y';
            out.points += b.count;
            if (b.count > 0)
                section.values.push_back({"Values", static_cast<double>(b.count), Kind::Count});
            for (const auto& [label, value] : {std::pair{"Median", b.median},
                                               std::pair{"Q1", b.q1},
                                               std::pair{"Q3", b.q3},
                                               std::pair{"Whisker Low", b.whisker_low},
                                               std::pair{"Whisker High", b.whisker_high}})
                section.values.push_back({label, off + value});
            section.values.push_back(
                {"Outliers", static_cast<double>(b.outliers.size()), Kind::Count});
            section.range = {off + b.whisker_low, off + b.whisker_high};
        }
        return out;
    }

    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
    {
        // How often and how long the series was in each state.
        const size_t        count = states->state_names().size();
        std::vector<double> bands(count);
        std::vector<double> length(count);
        for (const StateRun& run : states->runs())
        {
            bands[static_cast<size_t>(run.state)] += 1.0;
            length[static_cast<size_t>(run.state)] += run.end - run.begin;
        }
        out.points = states->point_count();
        for (size_t i = 0; i < out.points; ++i)
            out.nonfinite += states->state_at(i) == StateSeries::NO_STATE ? 1 : 0;
        for (size_t i = 0; i < std::min(count, StateSeries::MAX_PLOTTED_STATES); ++i)
            if (bands[i] > 0.0)
                out.sections.push_back({states->state_names()[i],
                                        'x',
                                        {0.0, length[i]},
                                        {{"Bands", bands[i], Kind::Count},
                                         {"Total length", length[i], Kind::Difference}}});
        return out;
    }

    const std::vector<SampleColumn> columns = sample_columns(s);
    const bool                      groups =
        std::count_if(columns.begin(), columns.end(), [](const auto& c) { return c.values; }) > 1;
    const bool band = dynamic_cast<const BandSeries*>(&s) != nullptr;
    for (const SampleColumn& c : columns)
    {
        if (c.values)
            out.points = band ? c.samples.size() : out.points + c.samples.size();
        StatSection section{c.name, c.axis, {}, {}};
        const auto  add = [&section](const char* label, double value, Kind kind = Kind::Value)
        { section.values.push_back({label, value, kind}); };
        if (!c.values)
        {
            const Extent e = extent_of(c, 0, c.samples.size());
            if (e.finite == 0)
                continue;
            section.range = {e.min, e.max};
            add("Min", e.min);
            add("Max", e.max);
            add("Range", e.max - e.min, Kind::Difference);
            add("Mean", e.sum / static_cast<double>(e.finite));
            out.sections.push_back(std::move(section));
            continue;
        }
        const SeriesStatistics st = column_statistics(nullptr, c, std::nullopt);
        out.nonfinite += st.y_nonfinite;
        if (st.y_finite == 0)
            continue;
        if (groups)
            section.values.push_back({"Values", static_cast<double>(st.y_finite), Kind::Count});
        section.range = {st.ymin, st.ymax};
        add("Min", st.ymin);
        add("Max", st.ymax);
        add("Range", st.ymax - st.ymin, Kind::Difference);
        add("Mean", st.y_mean);
        add("Median", st.y_median);
        add("Std (sample)", st.y_std, Kind::Difference);
        add("RMS", st.y_rms);
        if (st.y_finite >= 4)
        {
            if (!groups)
            {
                out.sections.push_back(std::move(section));
                section = {"Percentiles", c.axis, section.range, {}};
            }
            add("P5", st.p05);
            add("P25 (Q1)", st.p25);
            if (!groups)
                add("P50 (Med)", st.y_median);
            add("P75 (Q3)", st.p75);
            add("P95", st.p95);
            add("IQR", st.p75 - st.p25, Kind::Difference);
        }
        out.sections.push_back(std::move(section));
    }
    out.preview = preview_of(s, columns);
    return out;
}

// ─── Numbers as text ────────────────────────────────────────────────────────

namespace
{

constexpr double SECONDS_PER_DAY = 86400.0;

bool is_date(const Axes* axes, char axis)
{
    return (axis == 'x' && ui::axis_is_datetime(axes, ui::ReadoutAxis::X))
           || (axis == 'y' && ui::axis_is_datetime(axes, ui::ReadoutAxis::Y));
}

bool whole_day(double t, const TimeZone* zone)
{
    return std::fmod(zone ? zone->to_wall(t) : t, SECONDS_PER_DAY) == 0.0 && !is_time_of_day(t);
}

}   // namespace

std::string statistics_text(const Axes* axes, char axis, double v, const XRange& range)
{
    const double span = range.hi - range.lo;
    if (is_date(axes, axis))
    {
        const TimeZone* zone = axes->date_zone();
        if (whole_day(v, zone) && whole_day(range.lo, zone) && whole_day(range.hi, zone))
            return format_datetime_readout(v, SECONDS_PER_DAY, zone);
        return format_datetime_readout(v, span > 0.0 ? std::min(1.0, span * 1e-3) : 0.0, zone);
    }
    constexpr int LEAST   = 6;
    constexpr int MOST    = 15;
    int           digits  = LEAST;
    const double  largest = std::max(std::abs(range.lo), std::abs(range.hi));
    if (span > 0.0 && std::isfinite(span))
        digits = std::max(digits, static_cast<int>(std::ceil(std::log10(largest / span))) + 4);
    // No exponent for a number that is only somewhat longer.
    if (const double size = std::abs(v); size >= 1.0 && size < 1e12)
        digits = std::max(digits, static_cast<int>(std::floor(std::log10(size))) + 1);
    return std::format("{:.{}g}", v, std::min(digits, MOST));
}

std::string exact_text(const Axes* axes, char axis, double v)
{
    if (is_date(axes, axis))
        return format_datetime_readout(v, v == std::floor(v) ? 1.0 : 1e-6, axes->date_zone());
    // 47 + 0.3977419 is not exactly 47.3977419, but as near as a sum gets.
    std::string  text = std::format("{:.15g}", v);
    const double read = std::strtod(text.c_str(), nullptr);
    if (std::abs(read - v) <= 2.0 * std::numeric_limits<double>::epsilon() * std::abs(v))
        return text;
    return std::format("{}", v);
}

std::string stat_value_text(const Axes*        axes,
                            const StatSection& section,
                            const StatValue&   v,
                            bool               exact)
{
    if (v.kind == StatValue::Kind::Count)
        return std::format("{:.0f}", v.value);
    if (v.kind == StatValue::Kind::Difference)
    {
        if (exact || !is_date(axes, section.axis))
            return exact ? exact_text(nullptr, 0, v.value)
                         : statistics_text(nullptr, 0, v.value, {});
        constexpr double HOUR = 3600.0;
        if (v.value >= 2.0 * SECONDS_PER_DAY)
            return std::format("{:.4g} days", v.value / SECONDS_PER_DAY);
        if (v.value >= 2.0 * HOUR)
            return std::format("{:.4g} h", v.value / HOUR);
        return std::format("{:.6g} s", v.value);
    }
    return exact ? exact_text(axes, section.axis, v.value)
                 : statistics_text(axes, section.axis, v.value, section.range);
}

// ─── Statistics table ───────────────────────────────────────────────────────

namespace
{

// What a box plot keeps of its values.  NaN: not known.
SeriesStatistics box_statistics(const BoxPlotSeries& s, size_t index)
{
    constexpr double    UNKNOWN = std::numeric_limits<double>::quiet_NaN();
    const BoxPlotStats& box     = s.stats()[index];
    SeriesStatistics    st;
    st.count    = box.count;
    st.y_finite = box.count;
    st.ymin     = box.whisker_low;
    st.ymax     = box.whisker_high;
    for (const float v : box.outliers)
    {
        st.ymin = std::min<double>(st.ymin, v);
        st.ymax = std::max<double>(st.ymax, v);
    }
    st.ymin += s.y_offset();
    st.ymax += s.y_offset();
    st.y_median = s.y_offset() + box.median;
    st.y_mean = st.y_std = st.y_rms = UNKNOWN;
    st.p05 = st.p25 = st.p75 = st.p95 = UNKNOWN;
    return st;
}

void add_axes_rows(std::vector<StatisticsRow>&    rows,
                   const Axes&                    ax,
                   bool                           right_axis,
                   std::optional<XRange>          range,
                   std::span<const Series* const> only)
{
    int index = 0;
    for (const auto& sp : ax.series())
    {
        ++index;
        const Series* s = sp.get();
        if (!s || !s->visible())
            continue;
        if (!only.empty() && std::find(only.begin(), only.end(), s) == only.end())
            continue;
        const std::string name =
            s->label().empty() ? "Series " + std::to_string(index) : s->label();
        const auto add = [&](std::string part, const SeriesStatistics& stats)
        {
            for (char& c : part)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (!part.empty())
                part = " (" + part + ")";
            rows.push_back({s, &ax, name + part, right_axis, stats});
        };
        if (const auto* box = dynamic_cast<const BoxPlotSeries*>(s))
        {
            for (size_t i = 0; i < box->stats().size(); ++i)
                add(at_x(s->x_offset() + box->positions()[i]), box_statistics(*box, i));
            continue;
        }
        if (dynamic_cast<const StateSeries*>(s))
            continue;   // names, no numbers
        const std::vector<SampleColumn> columns   = sample_columns(*s);
        const auto                      is_values = [](const SampleColumn& c) { return c.values; };
        const auto count  = std::count_if(columns.begin(), columns.end(), is_values);
        const bool violin = dynamic_cast<const ViolinSeries*>(s) != nullptr;
        for (const SampleColumn& c : columns)
            if (c.values)
                add(count > 1 || violin ? c.name : std::string(),
                    column_statistics(x_column(columns), c, range));
        if (count == 0)
            add({}, {});
    }
}

}   // namespace

std::vector<StatisticsRow> statistics_rows(const Figure&                  fig,
                                           std::span<const Series* const> only,
                                           bool                           visible_range,
                                           const CursorRange*             between)
{
    std::vector<StatisticsRow> rows;
    for (const auto& ap : fig.axes())
    {
        if (!ap)
            continue;
        std::optional<XRange> range;
        if (between)
        {
            if (std::find(between->axes.begin(), between->axes.end(), ap.get())
                == between->axes.end())
                continue;
            range = between->x;
        }
        else if (visible_range)
        {
            // A twin shares its host's x axis.
            const AxisLimits lim = ap->x_limits();
            range                = XRange{std::min(lim.min, lim.max), std::max(lim.min, lim.max)};
        }
        add_axes_rows(rows, *ap, false, range, only);
        if (const Axes* twin = ap->twin())
            add_axes_rows(rows, *twin, true, range, only);
    }
    return rows;
}

AxesExtent compute_axes_extent(const Axes& ax)
{
    constexpr double MAX = std::numeric_limits<double>::max();
    AxesExtent       out{0, {MAX, -MAX}, {MAX, -MAX}};
    const auto       extend = [](const data::SampleView& v, double offset, XRange& range)
    {
        v.for_each_run(0,
                       v.size(),
                       [&](auto run, size_t)
                       {
                           for (const double sample : run)
                           {
                               range.lo = std::min(range.lo, offset + sample);
                               range.hi = std::max(range.hi, offset + sample);
                           }
                       });
    };
    for (const auto& s : ax.series())
    {
        if (!s)
            continue;
        // The drawing of boxes, violins and contours; the samples of the others.
        const auto drawn = [&](const auto& of)
        {
            extend(of.x_data(), s->x_offset(), out.x);
            extend(of.y_data(), s->y_offset(), out.y);
        };
        if (const auto* box = dynamic_cast<const BoxPlotSeries*>(s.get()))
        {
            for (const BoxPlotStats& b : box->stats())
                out.points += b.count;
            drawn(*box);
            extend(box->outlier_y(), s->y_offset(), out.y);
            continue;
        }
        if (const auto* violin = dynamic_cast<const ViolinSeries*>(s.get()))
            drawn(*violin);
        if (const auto* contour = dynamic_cast<const ContourSeries*>(s.get()))
            drawn(*contour);
        if (const auto* image = dynamic_cast<const ImageSeries*>(s.get()); image && !image->empty())
        {
            extend(std::array{static_cast<float>(image->x0()), static_cast<float>(image->x1())},
                   s->x_offset(),
                   out.x);
            extend(std::array{static_cast<float>(image->y0()), static_cast<float>(image->y1())},
                   s->y_offset(),
                   out.y);
        }
        if (const auto* states = dynamic_cast<const StateSeries*>(s.get()))
        {
            extend(states->columns().x(), s->x_offset(), out.x);
            out.points += states->point_count();
        }
        size_t points = 0;
        for (const SampleColumn& c : sample_columns(*s))
        {
            if (c.values)
                points = c.name == "Upper Edge" ? points : points + c.samples.size();
            if (c.axis == 'x' || c.axis == 'y')
                extend(c.samples, c.offset, c.axis == 'x' ? out.x : out.y);
        }
        out.points += points;
    }
    return out;
}

const AxesExtent& AxesExtentCache::get(const Axes& ax)
{
    std::vector<Key> key;
    key.reserve(ax.series().size());
    for (const auto& s : ax.series())
        if (s)
            key.push_back({s->instance_id(), s->change_generation(), s->x_offset(), s->y_offset()});
    if (computed_ == 0 || key != key_)
    {
        key_    = std::move(key);
        extent_ = compute_axes_extent(ax);
        ++computed_;
    }
    return extent_;
}

std::string statistics_tsv(const std::vector<StatisticsRow>& rows)
{
    std::string out =
        "series\taxis\tn\tmin\tmax\tmean\tmedian\tstd\trms\tp5\tp95\tx from\tx to\tNaN\n";
    for (const auto& r : rows)
    {
        const auto& s   = r.stats;
        const auto  num = [&r](double v, char axis = 'y')
        { return std::isnan(v) ? std::string() : exact_text(r.axes, axis, v); };
        out += r.name + '\t' + (r.right_axis ? "right" : "left") + '\t' + std::to_string(s.y_finite)
               + '\t';
        if (s.y_finite == 0)
            out += "\t\t\t\t\t\t\t\t";
        else
        {
            out += num(s.ymin) + '\t' + num(s.ymax) + '\t' + num(s.y_mean) + '\t' + num(s.y_median)
                   + '\t' + num(s.y_std, 0) + '\t' + num(s.y_rms) + '\t'
                   + (s.y_finite >= 4 ? num(s.p05) : "") + '\t'
                   + (s.y_finite >= 4 ? num(s.p95) : "") + '\t';
        }
        if (s.x_finite > 0)
            out += num(s.xmin, 'x') + '\t' + num(s.xmax, 'x');
        else
            out += '\t';
        out += '\t' + std::to_string(s.y_nonfinite) + '\n';
    }
    return out;
}

}   // namespace spectra
