#include "ui/commands/series_fit.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <utility>

#include "core/axis_scale.hpp"
#include "core/datetime_ticks.hpp"
#include "core/time_zone.hpp"
#include "core/value_limits.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_ops.hpp"
#include "ui/figures/subplot_ops.hpp"

namespace spectra
{

namespace
{

constexpr const char* DOT = " \xC2\xB7 ";   // U+00B7 middle dot

// The plot of an axes that can be the right Y axis of it.
const Axes& plot_of(const Figure& figure, const Axes& axes)
{
    for (const auto& own : figure.axes())
        if (own && own->twin() == &axes)
            return *own;
    return axes;
}

Series* add_series(Axes&               axes,
                   SeriesSnapshot      style,
                   std::vector<double> x,
                   std::vector<double> y,
                   const Series&       source)
{
    style.x_doubles = std::move(x);
    style.y_doubles = std::move(y);
    Series* made    = SeriesClipboard::paste_to(axes, style);
    if (made)
    {
        made->x_offset(source.x_offset());
        made->y_offset(source.y_offset());
    }
    return made;
}

}   // namespace

std::unique_ptr<FitSource> fit_source(const Series& series)
{
    if (!takes_limits(series))
        return nullptr;
    auto out      = std::make_unique<FitSource>();
    out->x_offset = series.x_offset();
    out->y_offset = series.y_offset();
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
        out->samples = detail::StoredSamples::columns(*line);
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
        out->samples = detail::StoredSamples::columns(*scatter);
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
        out->samples = detail::StoredSamples::columns(*chunked);
    return out;
}

FitData fit_data(const FitSource& source, bool dates, const std::optional<XRange>& range)
{
    FitData           out;
    const auto&       x = source.samples.first;
    const auto&       y = source.samples.second;
    const std::size_t n = std::min(x.size(), y.size());
    out.x_offset        = source.x_offset;
    out.dates           = dates;
    if (!range)
    {
        out.x.reserve(n);
        out.y.reserve(n);
    }
    for (std::size_t i = 0; i < n; ++i)
    {
        const double at = x[i];
        if (range && !(at >= range->lo - source.x_offset && at <= range->hi - source.x_offset))
            continue;
        out.x.push_back(at);
        out.y.push_back(y[i] + source.y_offset);
    }
    return out;
}

std::vector<double> fit_curve_x(const FitResult& fit, bool log_x)
{
    const double lo   = fit.x_min;
    const double hi   = fit.x_max;
    const double span = hi - lo;
    if (!fit.ok() || !(span > 0.0))
        return {};
    std::size_t count = 500;
    if (fit.per_period > 0.0)
    {
        // 64 for each period, fewer when there are very many.
        const double periods = span / fit.per_period;
        count                = static_cast<std::size_t>(
            std::clamp(periods * 64.0, 500.0, std::clamp(periods * 8.0, 2e5, 1e7)));
    }
    std::vector<double> grid(count + 1);
    log_x = log_x && lo > 0.0;
    for (std::size_t i = 0; i <= count; ++i)
    {
        const double part = static_cast<double>(i) / static_cast<double>(count);
        grid[i]           = log_x ? lo * std::pow(hi / lo, part) : lo + span * part;
    }
    grid.back() = hi;
    if (fit.per_period > 0.0)
        return grid;

    // More where the curve is not straight between two of them.
    double low  = std::numeric_limits<double>::infinity();
    double high = -low;
    for (double x : grid)
        if (const double y = fit.at(x); std::isfinite(y))
        {
            low  = std::min(low, y);
            high = std::max(high, y);
        }
    const double          allowed = (high - low) * 1e-3;
    constexpr std::size_t MOST    = 100000;
    for (int round = 0; round < 12 && grid.size() < MOST; ++round)
    {
        std::vector<double> finer;
        finer.reserve(grid.size() * 2);
        for (std::size_t i = 0; i + 1 < grid.size(); ++i)
        {
            finer.push_back(grid[i]);
            const double middle = 0.5 * (grid[i] + grid[i + 1]);
            const double off    = fit.at(middle) - 0.5 * (fit.at(grid[i]) + fit.at(grid[i + 1]));
            if (std::abs(off) > allowed && middle > grid[i] && middle < grid[i + 1])
                finer.push_back(middle);
        }
        finer.push_back(grid.back());
        if (finer.size() == grid.size())
            break;
        grid = std::move(finer);
    }
    return grid;
}

std::string fit_series_name(const Series& source, const FitResult& fit, const FitSettings& settings)
{
    const std::string equation = "fit: " + fit_equation(fit, settings, 4);
    return source.label().empty() ? equation : source.label() + DOT + equation;
}

std::string fit_origin_text(const FitResult& fit, bool dates, const TimeZone* zone)
{
    if (fit.x_origin == 0.0)
        return {};
    if (!dates)
        return std::format("{} counted from {:.17g}", fit.x_name, fit.x_origin);
    std::string since = format_datetime_readout(fit.x_origin, 0.0, zone);
    // A time that the clock shows twice has its offset already.
    if (zone && !zone->repeats(fit.x_origin))
        since += " " + zone->label(fit.x_origin, fit.x_origin);
    return fit.x_name + " = seconds since " + since;
}

std::string fit_text(const Series&      source,
                     const FitResult&   fit,
                     const FitSettings& settings,
                     bool               dates,
                     const TimeZone*    zone)
{
    std::string out = source.label().empty() ? "" : source.label() + "\n";
    out += fit_equation(fit, settings, 15) + "\n";
    if (const std::string origin = fit_origin_text(fit, dates, zone); !origin.empty())
        out += origin + "\n";
    out += fit.form + "\n";
    for (const FitParameter& p : fit.parameters)
    {
        out += std::format("{} = {:.15g}", p.name, p.value);
        if (std::isfinite(p.error))
            out += std::format(" \xC2\xB1 {:.6g}", p.error);
        out += "\n";
    }
    if (std::isfinite(fit.r_squared))
        out += std::format("R\xC2\xB2 = {:.10g}\n", fit.r_squared);
    out += std::format("RMSE = {:.10g}\n{} points\n", fit.rmse, fit.points);
    return out;
}

AddedFit add_fit(UndoManager*                 undo,
                 Figure&                      figure,
                 Axes&                        axes,
                 const Series&                source,
                 const FitResult&             fit,
                 const FitSettings&           settings,
                 const std::optional<XRange>& range,
                 bool                         residuals)
{
    AddedFit out;
    if (!fit.ok())
        return out;
    const Axes&  plot = plot_of(figure, axes);
    const double off  = source.y_offset();

    std::vector<double> x = fit_curve_x(fit, is_log_scale(axes.xscale()));
    std::vector<double> y;
    y.reserve(x.size());
    for (double at : x)
        y.push_back(fit.at(at) - off);
    if (x.empty())
        return out;

    std::vector<double> left_x;
    std::vector<double> left_y;
    if (const auto samples = residuals ? fit_source(source) : nullptr)
    {
        FitData data = fit_data(*samples, false, range);
        left_x       = std::move(data.x);
        left_y       = std::move(data.y);
        for (std::size_t i = 0; i < left_x.size(); ++i)
        {
            left_y[i] -= fit.at(left_x[i]);
            if (!std::isfinite(left_y[i]))
                left_y[i] = std::numeric_limits<double>::quiet_NaN();
        }
    }

    edit_structure(
        undo,
        figure,
        source.label().empty() ? "Fit curve" : "Fit " + source.label(),
        [&](StructureChange&)
        {
            SeriesSnapshot line;
            line.label            = fit_series_name(source, fit, settings);
            line.auto_color_index = series_ops::unused_color_slot(series_ops::series_of_plot(plot));
            out.curve             = add_series(axes, line, std::move(x), std::move(y), source);
            if (left_x.empty())
                return;
            Axes* made = add_subplot(figure, &plot, false);
            if (!made)
                return;   // a figure with 3D plots
            SeriesSnapshot rest;
            rest.type  = dynamic_cast<const ScatterSeries*>(&source) ? SeriesSnapshot::Type::Scatter
                                                                     : SeriesSnapshot::Type::Line;
            rest.label = (source.label().empty() ? "" : source.label() + DOT) + "residuals";
            rest.auto_color_index = source.auto_color_index() >= 0 ? source.auto_color_index() : 0;
            Series* s = add_series(*made, rest, std::move(left_x), std::move(left_y), source);
            if (s)
                s->y_offset(0.0);
            made->xlabel(plot.xlabel());
            made->ylabel(axes.ylabel());
            made->xscale(axes.xscale());
            made->grid(plot.grid_enabled());
            // Around 0, not where the samples are.
            made->unshare_y();
            made->clear_ylim();
            if (!made->x_shared())
                made->clear_xlim();
            out.residuals = made;
        });
    return out;
}

}   // namespace spectra
