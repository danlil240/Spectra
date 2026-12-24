#include "ui/data/series_statistics.hpp"

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

#include "core/series_columns.hpp"

namespace spectra
{

void series_xy_data(const Series&     s,
                    data::SampleView& x_data,
                    data::SampleView& y_data,
                    size_t&           count)
{
    x_data = {};
    y_data = {};
    count  = 0;
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
    {
        x_data = x_samples(*line);
        y_data = y_samples(*line);
        count  = line->point_count();
    }
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
    {
        x_data = x_samples(*scatter);
        y_data = y_samples(*scatter);
        count  = scatter->point_count();
    }
    else if (const auto* bar = dynamic_cast<const BarSeries*>(&s))
    {
        x_data = bar->bar_positions();
        y_data = bar->bar_heights();
        count  = std::min(x_data.size(), y_data.size());
    }
    else if (const auto* hist = dynamic_cast<const HistogramSeries*>(&s))
    {
        y_data = hist->bin_counts();
        count  = y_data.size();
    }
    else if (const auto* stem = dynamic_cast<const StemSeries*>(&s))
    {
        x_data = stem->x_data();
        y_data = stem->y_data();
        count  = std::min(x_data.size(), y_data.size());
    }
    else if (const auto* line3d = dynamic_cast<const LineSeries3D*>(&s))
    {
        x_data = line3d->x_samples();
        y_data = line3d->y_samples();
        count  = line3d->point_count();
    }
    else if (const auto* scatter3d = dynamic_cast<const ScatterSeries3D*>(&s))
    {
        x_data = scatter3d->x_samples();
        y_data = scatter3d->y_samples();
        count  = scatter3d->point_count();
    }
    else if (const auto* surface = dynamic_cast<const SurfaceSeries*>(&s))
    {
        y_data = surface->z_samples();
        count  = y_data.size();
    }
    else if (const auto* img = dynamic_cast<const ImageSeries*>(&s))
    {
        y_data = img->data();
        count  = y_data.size();
    }
    else if (const auto* cont = dynamic_cast<const ContourSeries*>(&s))
    {
        y_data = cont->z_data();
        count  = y_data.size();
    }
}

double sorted_percentile(const std::vector<double>& sorted, double p)
{
    if (sorted.empty())
        return 0.0;
    if (sorted.size() == 1)
        return sorted[0];
    const double idx = p * static_cast<double>(sorted.size() - 1);
    const auto   lo  = static_cast<size_t>(idx);
    const size_t hi  = lo + 1;
    if (hi >= sorted.size())
        return sorted.back();
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

SeriesStatistics compute_series_statistics(const Series& s, std::optional<XRange> x_range)
{
    data::SampleView x_data;
    data::SampleView y_data;
    size_t           count = 0;
    series_xy_data(s, x_data, y_data, count);

    SeriesStatistics st;
    const double     x_off = s.x_offset();
    const double     y_off = s.y_offset();
    // The x range applies only where every y sample has an x.
    const bool ranged = x_range && x_data.size() >= count && y_data.size() >= count;

    double              x_min = std::numeric_limits<double>::infinity();
    double              x_max = -std::numeric_limits<double>::infinity();
    double              x_sum = 0.0;
    std::vector<double> finite_y;
    finite_y.reserve(y_data.size());
    double y_min = std::numeric_limits<double>::infinity();
    double y_max = -std::numeric_limits<double>::infinity();
    double y_sum = 0.0;
    double y_sq  = 0.0;

    const size_t n = std::max(ranged ? count : x_data.size(), ranged ? count : y_data.size());
    for (size_t i = 0; i < n; ++i)
    {
        if (ranged)
        {
            const double x = x_off + x_data[i];
            if (!(x >= x_range->lo && x <= x_range->hi))
                continue;
        }
        ++st.count;
        if (i < x_data.size())
        {
            const double x = x_off + x_data[i];
            if (std::isfinite(x))
            {
                x_min = std::min(x_min, x);
                x_max = std::max(x_max, x);
                x_sum += x;
                ++st.x_finite;
            }
        }
        if (i < y_data.size())
        {
            const double raw = y_data[i];
            const double v   = y_off + raw;
            if (!std::isfinite(v))
            {
                ++st.y_nonfinite;
                continue;
            }
            finite_y.push_back(raw);
            y_min = std::min(y_min, v);
            y_max = std::max(y_max, v);
            y_sum += v;
            y_sq += v * v;
        }
    }
    if (!ranged)
        st.count = count;

    if (st.x_finite > 0)
    {
        st.xmin   = x_min;
        st.xmax   = x_max;
        st.x_mean = x_sum / static_cast<double>(st.x_finite);
    }

    st.y_finite = finite_y.size();
    if (st.y_finite == 0)
        return st;
    st.ymin   = y_min;
    st.ymax   = y_max;
    st.y_mean = y_sum / static_cast<double>(st.y_finite);
    st.y_rms  = std::sqrt(y_sq / static_cast<double>(st.y_finite));

    std::sort(finite_y.begin(), finite_y.end());
    st.y_median = y_off + sorted_percentile(finite_y, 0.5);
    if (st.y_finite >= 4)
    {
        st.p05 = y_off + sorted_percentile(finite_y, 0.05);
        st.p25 = y_off + sorted_percentile(finite_y, 0.25);
        st.p75 = y_off + sorted_percentile(finite_y, 0.75);
        st.p95 = y_off + sorted_percentile(finite_y, 0.95);
    }

    double var_sum = 0.0;
    for (const double raw : finite_y)
    {
        const double diff = (y_off + raw) - st.y_mean;
        var_sum += diff * diff;
    }
    const double denom = st.y_finite > 1 ? static_cast<double>(st.y_finite - 1) : 1.0;
    st.y_std           = std::sqrt(var_sum / denom);
    return st;
}

// ─── Statistics table ───────────────────────────────────────────────────────

namespace
{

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
        StatisticsRow row;
        row.series     = s;
        row.axes       = &ax;
        row.name       = s->label().empty() ? "Series " + std::to_string(index) : s->label();
        row.right_axis = right_axis;
        row.stats      = compute_series_statistics(*s, range);
        rows.push_back(std::move(row));
    }
}

}   // namespace

std::vector<StatisticsRow> statistics_rows(const Figure&                  fig,
                                           std::span<const Series* const> only,
                                           bool                           visible_range)
{
    std::vector<StatisticsRow> rows;
    for (const auto& ap : fig.axes())
    {
        if (!ap)
            continue;
        std::optional<XRange> range;
        if (visible_range)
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
        data::SampleView x_data;
        data::SampleView y_data;
        size_t           count = 0;
        series_xy_data(*s, x_data, y_data, count);
        out.points += count;
        extend(x_data, s->x_offset(), out.x);
        extend(y_data, s->y_offset(), out.y);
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
    auto num = [](double v) { return std::format("{:.6g}", v); };
    for (const auto& r : rows)
    {
        const auto& s = r.stats;
        out += r.name + '\t' + (r.right_axis ? "right" : "left") + '\t' + std::to_string(s.y_finite)
               + '\t';
        if (s.y_finite == 0)
            out += "\t\t\t\t\t\t\t\t";
        else
        {
            out += num(s.ymin) + '\t' + num(s.ymax) + '\t' + num(s.y_mean) + '\t' + num(s.y_median)
                   + '\t' + num(s.y_std) + '\t' + num(s.y_rms) + '\t'
                   + (s.y_finite >= 4 ? num(s.p05) : "") + '\t'
                   + (s.y_finite >= 4 ? num(s.p95) : "") + '\t';
        }
        if (s.x_finite > 0)
            out += num(s.xmin) + '\t' + num(s.xmax);
        else
            out += '\t';
        out += '\t' + std::to_string(s.y_nonfinite) + '\n';
    }
    return out;
}

}   // namespace spectra
