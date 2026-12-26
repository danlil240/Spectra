#include "ui/overlay/limit_monitor.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <type_traits>
#include <utility>

#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"

namespace spectra::limits
{

namespace
{

struct Samples
{
    data::SampleView x, y;
};

Samples samples_of(const Series& s)
{
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        return {detail::StoredSamples::x(*chunked), detail::StoredSamples::y(*chunked)};
    return {detail::stored_x(s), detail::stored_y(s)};
}

// The limits as the stored samples hold them, so that a sample on a limit is not
// taken for one beyond it: 20.1 kept in a float is more than 20.1.
template <typename T>
ValueLimits stored_as(ValueLimits l, double offset)
{
    for (auto* level : {&l.warning_low, &l.warning_high, &l.alarm_low, &l.alarm_high})
        if (*level)
            *level = static_cast<double>(static_cast<T>(**level - offset));
    return l;
}

void count(SeriesLog& log, LimitLevel level, std::ptrdiff_t by)
{
    auto& n = level == LimitLevel::Alarm ? log.alarms : log.warnings;
    n       = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(n) + by);
}

// The sample (x, y) of level @p level, which is above the limits when @p high.
void take(SeriesLog& log, double x, double y, LimitLevel level, bool high)
{
    log.now = level;
    Violation* open =
        !log.violations.empty() && log.violations.back().active ? &log.violations.back() : nullptr;
    if (open)
    {
        open->end = x;
        // From one side to the other: another violation.
        if (level == LimitLevel::Normal || open->high != high)
        {
            open->active = false;
            open         = nullptr;
        }
    }
    if (level == LimitLevel::Normal)
        return;
    if (!open)
    {
        if (log.violations.size() == SeriesLog::KEPT)
            log.violations.pop_front();
        open         = &log.violations.emplace_back();
        open->level  = level;
        open->high   = high;
        open->active = true;
        open->start  = x;
        open->end    = x;
        open->peak   = y;
        open->peak_x = x;
        count(log, level, 1);
    }
    else if (level > open->level)
    {
        count(log, open->level, -1);
        count(log, level, 1);
        open->level = level;
    }
    ++open->samples;
    if (high ? y > open->peak : y < open->peak)
    {
        open->peak   = y;
        open->peak_x = x;
    }
    log.worst = std::max(log.worst, level);
}

}   // namespace

std::size_t Monitor::read(const Series& series, SeriesLog& log, std::size_t budget)
{
    const Samples        samples = samples_of(series);
    const std::uint64_t  size    = std::min(samples.x.size(), samples.y.size());
    const StreamPosition place   = detail::StoredSamples::position(series);
    // An offset moves the samples that are there; those already gone were as the log says.
    const bool moved = log.x_offset != series.x_offset() || log.y_offset != series.y_offset();
    if (log.edition != place.edition || !(log.limits == series.value_limits())
        || log.next > place.first + size || (moved && log.next > place.first))
    {
        SeriesLog fresh;
        fresh.series  = log.series;
        fresh.limits  = series.value_limits();
        fresh.edition = place.edition;
        fresh.used    = log.used;
        fresh.binding = std::move(log.binding);
        log           = std::move(fresh);
    }
    log.x_offset = series.x_offset();
    log.y_offset = series.y_offset();
    // Samples that went before they were read are not known.
    log.next = std::max(log.next, place.first);

    const auto   begin    = static_cast<std::size_t>(log.next - place.first);
    const auto   end      = static_cast<std::size_t>(std::min<std::uint64_t>(size, begin + budget));
    const double x_offset = series.x_offset();
    const double y_offset = series.y_offset();
    samples.y.for_each_run(
        begin,
        end,
        [&](auto run, std::size_t at)
        {
            using T                 = std::remove_cv_t<typename decltype(run)::element_type>;
            const ValueLimits l     = stored_as<T>(log.limits, y_offset);
            const LimitBands  bands = limit_bands(l);
            // The values that need no more than a comparison.
            const auto* normal = std::ranges::find(bands, LimitLevel::Normal, &LimitBand::level);
            const LimitBand within = normal != bands.end() ? *normal : LimitBand{1.0, 0.0};
            for (std::size_t i = 0; i < run.size(); ++i)
            {
                const auto y = static_cast<double>(run[i]);
                if (log.now == LimitLevel::Normal && y >= within.lo && y <= within.hi)
                    continue;
                const double x = static_cast<double>(samples.x[at + i]) + x_offset;
                if (!std::isfinite(x) || std::isnan(y))
                    continue;   // a gap: nothing is known there
                const LimitLevel level = limit_level(l, y);
                const bool       high =
                    (l.alarm_high && y > *l.alarm_high) || (l.warning_high && y > *l.warning_high);
                take(log, x, y + y_offset, level, high);
            }
        });
    log.next     = place.first + end;
    log.complete = end == size;
    return end - begin;
}

void Monitor::update(const std::vector<const Figure*>& figures, std::size_t budget)
{
    behind_ = false;
    for (SeriesLog& log : logs_)
        log.used = false;
    for (const Figure* figure : figures)
    {
        if (!figure)
            continue;
        // Right-axis series are in a twin of their axes.
        figure->for_each_axes(
            [&](const AxesBase* axes)
            {
                for (const auto& series : axes->series())
                {
                    if (!series || !checks_limits(*series))
                        continue;
                    auto it = std::ranges::find(logs_, series->instance_id(), &SeriesLog::series);
                    if (it == logs_.end())
                    {
                        it         = logs_.insert(it, SeriesLog{});
                        it->series = series->instance_id();
                    }
                    it->used    = true;
                    it->binding = series->data_binding();
                    budget -= read(*series, *it, budget);
                    behind_ = behind_ || !it->complete;
                }
            });
    }
    std::erase_if(logs_, [](const SeriesLog& log) { return !log.used; });
}

const SeriesLog* Monitor::of(const Series& series) const
{
    const auto it = std::ranges::find(logs_, series.instance_id(), &SeriesLog::series);
    return it != logs_.end() ? &*it : nullptr;
}

LimitLevel Monitor::topic_level(std::string_view name) const
{
    LimitLevel level = LimitLevel::Normal;
    for (const SeriesLog& log : logs_)
        if (log.now > level)
            if (const auto from = parse_data_binding(log.binding);
                from && from->scheme == BindingScheme::Topic && from->source == name)
                level = log.now;
    return level;
}

const char* level_name(LimitLevel level)
{
    switch (level)
    {
        case LimitLevel::Warning:
            return "Warning";
        case LimitLevel::Alarm:
            return "Alarm";
        case LimitLevel::Normal:
            break;
    }
    return "Normal";
}

std::string counts_text(const SeriesLog& log)
{
    std::string out;
    const auto  add = [&](std::size_t n, const char* what)
    {
        if (n > 0)
            out += std::format("{}{} {}{}", out.empty() ? "" : ", ", n, what, n == 1 ? "" : "s");
    };
    add(log.alarms, "alarm");
    add(log.warnings, "warning");
    return out;
}

std::string problem(const ValueLimits& l)
{
    const auto above = [](const std::optional<double>& a, const std::optional<double>& b)
    { return a && b && *a > *b; };
    if (above(l.warning_low, l.warning_high) || above(l.alarm_low, l.alarm_high)
        || above(l.warning_low, l.alarm_high) || above(l.alarm_low, l.warning_high))
        return "A low limit is above a high one: no value is within the limits.";
    if (above(l.alarm_low, l.warning_low) || above(l.warning_high, l.alarm_high))
        return "The alarm comes before the warning, so the warning never shows.";
    return {};
}

}   // namespace spectra::limits
