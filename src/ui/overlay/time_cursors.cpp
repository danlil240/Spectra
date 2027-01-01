#include "ui/overlay/time_cursors.hpp"

#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include <bit>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <string_view>

#include "core/mathtext.hpp"
#include "core/x_unit.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/overlay/measure_math.hpp"

namespace spectra::cursors
{

namespace
{

const Axes& host_of(const Axes& axes)
{
    return axes.is_twin() && axes.twin_host() ? *axes.twin_host() : axes;
}

bool same_kind_of_x(const Axes& a, const Axes& b)
{
    if (a.xaxis_datetime() != b.xaxis_datetime())
        return false;
    const XLabel la = x_label(a);
    const XLabel lb = x_label(b);
    if (la.name.empty() || lb.name.empty())
        return true;
    // The same quantity in another unit is at another place.
    return la.unit == lb.unit ? !la.unit.empty() || la.name == lb.name
                              : (la.unit.empty() || lb.unit.empty()) && la.name == lb.name;
}

bool is_time(const Axes& axes)
{
    const XLabel label = x_label(axes);
    return axes.xaxis_datetime() || seconds_per(label.unit) || label.name == "t"
           || label.name == "time";
}

// A curve over x: not a chart whose bars stand for groups or counts.
bool is_curve(const Series& s)
{
    return dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s)
           || dynamic_cast<const ChunkedLineSeries*>(&s) || dynamic_cast<const StemSeries*>(&s)
           || dynamic_cast<const BandSeries*>(&s) || dynamic_cast<const StateSeries*>(&s);
}

// Has a value at an x (sample_series_at_x()), or a state.
bool has_values(const Series& s)
{
    return dynamic_cast<const LineSeries*>(&s) || dynamic_cast<const ScatterSeries*>(&s)
           || dynamic_cast<const ChunkedLineSeries*>(&s) || dynamic_cast<const StemSeries*>(&s)
           || dynamic_cast<const BarSeries*>(&s) || dynamic_cast<const HistogramSeries*>(&s)
           || dynamic_cast<const StateSeries*>(&s);
}

bool has_curves(const Axes& axes)
{
    const auto curve = [](const auto& s) { return s && is_curve(*s); };
    const auto in    = [&](const Axes& a)
    { return std::any_of(a.series().begin(), a.series().end(), curve); };
    return in(axes) || (axes.twin() && in(*axes.twin()));
}

bool is_empty(const Axes& axes)
{
    return axes.series().empty() && (!axes.twin() || axes.twin()->series().empty());
}

// "5 µs" for 5e-06 s and "200 kHz" for 2e+05 Hz.  Empty for a number that reads well
// as it is: 0.1 s and longer (no kiloseconds), 0.001 Hz to 9999 Hz.
std::string with_prefix(double v, int digits, std::string_view unit)
{
    constexpr std::pair<double, const char*> PREFIXES[] = {{1e12, "T"},
                                                           {1e9, "G"},
                                                           {1e6, "M"},
                                                           {1e3, "k"},
                                                           {1.0, ""},
                                                           {1e-3, "m"},
                                                           {1e-6, "\xC2\xB5"},
                                                           {1e-9, "n"},
                                                           {1e-12, "p"}};
    // The digits shown decide: 0.9999999 ms is 1 ms.
    const auto   shown = [digits](double x) { return std::format("{:.{}g}", x, digits); };
    const double size  = std::abs(std::strtod(shown(v).c_str(), nullptr));
    const bool   plain = unit == "s" ? size >= 0.1 : size >= 1e-3 && size < 1e4;
    if (plain || !std::isfinite(size))
        return {};
    for (const auto& [factor, prefix] : PREFIXES)
        if (size >= factor)
            return shown(v / factor).append(" ").append(prefix).append(unit);
    return {};   // zero, or beyond them
}

uint64_t bits(double v)
{
    return std::bit_cast<uint64_t>(v);
}

}   // namespace

bool linked_x(const Axes& a, const Axes& b, const AxisLinkManager* links)
{
    if (!links)
        return false;
    const std::vector<Axes*> peers = links->linked_peers(&a, LinkAxis::X);
    return std::find(peers.begin(), peers.end(), &b) != peers.end();
}

bool same_x(const Axes& a, const Axes& b, const AxisLinkManager* links)
{
    const Axes& ha = host_of(a);
    const Axes& hb = host_of(b);
    return &ha == &hb || linked_x(ha, hb, links) || same_kind_of_x(ha, hb);
}

const Axes* reference_axes(const Figure&          figure,
                           const CursorPair&      pair,
                           const AxisLinkManager* links)
{
    const Axes* home  = pair.home.get();
    const Axes* first = nullptr;
    for (const auto& ax : figure.axes())
    {
        if (!ax)
            continue;
        if (ax.get() == home)
            return home;
        if (!first && (home ? linked_x(*home, *ax, links) : has_curves(*ax)))
            first = ax.get();
    }
    return first;
}

std::vector<const Axes*> crossed_axes(const Figure&          figure,
                                      const CursorPair&      pair,
                                      const AxisLinkManager* links)
{
    std::vector<const Axes*> crossed;
    const Axes*              ref = reference_axes(figure, pair, links);
    if (!ref)
        return crossed;
    for (const auto& ax : figure.axes())
        if (ax
            && (ax.get() == ref || linked_x(*ref, *ax, links)
                || (same_kind_of_x(*ref, *ax) && (has_curves(*ax) || is_empty(*ax)))))
            crossed.push_back(ax.get());
    return crossed;
}

std::optional<CursorRange> between(const Figure&          figure,
                                   const CursorPair&      pair,
                                   const AxisLinkManager* links)
{
    if (!pair.both())
        return std::nullopt;
    CursorRange range{pair.range(), crossed_axes(figure, pair, links)};
    if (range.axes.empty())
        return std::nullopt;
    return range;
}

std::string x_unit(const Axes& axes)
{
    return axes.xaxis_datetime() ? std::string() : x_label(axes).unit;
}

std::string length_unit(const Axes& axes)
{
    return axes.xaxis_datetime() ? "s" : x_unit(axes);
}

std::vector<std::string> difference_lines(const Axes& axes, double from, double to)
{
    const std::string unit = x_unit(axes);
    const bool        time = is_time(axes);
    std::string       line = measure::x_difference_line(axes, from, to, unit);
    if (time && line.starts_with("\xCE\x94x"))
        line.replace(0, 3, "\xCE\x94t");
    if (unit == "s")
        if (const std::string short_time = with_prefix(to - from, 6, unit); !short_time.empty())
        {
            const size_t at = line.find("  ") + 2;
            line.replace(at, line.find(" s", at) + 2 - at, short_time);
        }
    std::vector<std::string> lines{std::move(line)};
    // A period reads as a frequency too.
    const auto   seconds = seconds_per(unit);
    const double period  = seconds ? std::abs(to - from) * *seconds : 0.0;
    if (period > 0.0 && std::isfinite(1.0 / period))
    {
        std::string rate = with_prefix(1.0 / period, 4, "Hz");
        if (rate.empty())
            rate = std::format("{:.4g}", 1.0 / period) + " Hz";
        lines.push_back("1/\xCE\x94t  " + rate);
    }
    return lines;
}

std::optional<double> step(const Series& series, double x, int steps, bool to_extremum)
{
    const size_t n = measure::point_count(series);
    double       at_x{};
    double       at_y{};
    if (n == 0 || steps == 0)
        return std::nullopt;

    size_t                   index = 0;
    const probe::ProbeSample sample =
        probe::sample_series_at_x(series, x, probe::ProbeMode::Nearest);
    if (sample.valid)
        index = sample.index;
    else
    {
        // Beside the data: its nearer end.
        double first{};
        double last{};
        measure::point_at(series, 0, first, at_y);
        measure::point_at(series, n - 1, last, at_y);
        index = std::abs(x - first) <= std::abs(x - last) ? 0 : n - 1;
    }
    measure::point_at(series, index, at_x, at_y);

    if (to_extremum)
    {
        const auto next = measure::next_local_extremum(series, index, steps);
        if (!next || !measure::point_at(series, *next, at_x, at_y))
            return std::nullopt;
        return at_x;
    }
    // Between two samples the first step goes to the next one.
    if (steps > 0 ? at_x > x : at_x < x)
        steps -= steps > 0 ? 1 : -1;
    if (steps != 0)
        if (const auto next = measure::step_index(series, index, steps))
            measure::point_at(series, *next, at_x, at_y);
    return at_x != x ? std::optional(at_x) : std::nullopt;
}

const Series* followed_series(const TimeCursor& cursor, const Axes& home)
{
    const auto usable = [](const Series* s)
    {
        return s && s->visible() && !s->is_reference_line() && measure::point_count(*s) > 0
               && measure::slides_along_x(*s);
    };
    if (const Series* s = cursor.series.get(); usable(s))
        return s;
    for (const Axes* side : std::initializer_list<const Axes*>{&home, home.twin()})
        if (side)
            for (const auto& s : side->series())
                if (usable(s.get()))
                    return s.get();
    return nullptr;
}

// ─── Table ──────────────────────────────────────────────────────────────────

bool Table::refresh(const Figure&          figure,
                    const CursorPair&      pair,
                    const AxisLinkManager* links,
                    probe::ProbeMode       mode,
                    Clock::time_point      now)
{
    using namespace std::chrono_literals;
    constexpr size_t MANY_SAMPLES = 200'000;   // some milliseconds
    constexpr auto   CURSORS_REST = 100ms;
    constexpr auto   NEXT_DATA    = 500ms;   // a stream has new samples in every frame
    constexpr auto   NOT_SET      = std::numeric_limits<uint64_t>::max();

    struct Shown
    {
        const Series* series;
        const Axes*   axes;
        size_t        number;
    };
    std::vector<Shown>    shown;
    std::vector<uint64_t> asked{std::bit_cast<uintptr_t>(&figure), static_cast<uint64_t>(mode)};
    std::vector<uint64_t> data;
    for (const Axes* host : crossed_axes(figure, pair, links))
        for (const Axes* side : std::initializer_list<const Axes*>{host, host->twin()})
        {
            if (!side)
                continue;
            asked.insert(asked.end(),
                         {side->instance_id(),
                          static_cast<uint64_t>(side->xscale()),
                          static_cast<uint64_t>(side->yscale())});
            size_t number = 0;
            for (const auto& s : side->series())
            {
                ++number;
                if (!s || !s->visible() || s->is_reference_line() || !has_values(*s))
                    continue;
                shown.push_back({s.get(), side, number});
                asked.insert(asked.end(),
                             {s->instance_id(),
                              std::hash<std::string>{}(s->label()),
                              bits(s->x_offset()),
                              bits(s->y_offset())});
                data.push_back(s->change_generation());
            }
        }
    const std::vector<uint64_t> places{pair.a ? bits(pair.a->x) : NOT_SET,
                                       pair.b ? bits(pair.b->x) : NOT_SET};

    const bool new_rows = asked != asked_;
    if (new_rows)
    {
        rows_.clear();
        for (const Shown& s : shown)
        {
            Row row;
            row.series     = s.series;
            row.axes       = s.axes;
            row.name       = s.series->label().empty() ? "Series " + std::to_string(s.number)
                                                       : s.series->label();
            row.right_axis = s.axes->is_twin();
            rows_.push_back(std::move(row));
        }
        asked_ = std::move(asked);
        summed_.clear();
        read_ = 0;
    }
    const bool new_values = new_rows || places != places_ || data != data_ || index_.incomplete();
    if (new_values)
    {
        places_ = places;
        data_   = data;
        index_.begin_frame();
        const auto value = [&](const Row& row, const std::optional<TimeCursor>& cursor)
        {
            std::optional<double> v;
            if (!cursor)
                return v;
            const Axes&  ax = *row.axes;
            const double tolerance =
                0.25
                * measure::pixel_resolution(ax.xscale(), ax.x_limits(), ax.viewport().w, cursor->x);
            const auto sample = probe::sample_series_at_x(*row.series,
                                                          cursor->x,
                                                          mode,
                                                          ax.xscale(),
                                                          ax.yscale(),
                                                          &index_,
                                                          tolerance);
            if (sample.valid && std::isfinite(sample.y))
                v = sample.y;
            return v;
        };
        const auto state = [](const StateSeries& states, const std::optional<TimeCursor>& cursor)
        {
            const StateRun* run = cursor ? states.run_at(cursor->x) : nullptr;
            return run ? states.state_names()[static_cast<size_t>(run->state)] : std::string();
        };
        for (Row& row : rows_)
        {
            if (const auto* states = dynamic_cast<const StateSeries*>(row.series))
            {
                row.state_a = state(*states, pair.a);
                row.state_b = state(*states, pair.b);
                continue;
            }
            row.at_a = value(row, pair.a);
            row.at_b = value(row, pair.b);
        }
    }

    // ── What lies between them ──────────────────────────────────────────
    std::vector<uint64_t> state = places;
    state.insert(state.end(), data.begin(), data.end());
    if (state != seen_)
    {
        const bool moved = seen_.size() < 2 || seen_[0] != state[0] || seen_[1] != state[1];
        seen_            = state;
        if (moved)
            moved_at_ = now;
    }
    waiting_ = false;
    if (state == summed_)
        return new_values;
    if (read_ >= MANY_SAMPLES && !summed_.empty())
    {
        const bool moved = summed_[0] != state[0] || summed_[1] != state[1];
        waiting_         = moved ? now - moved_at_ < CURSORS_REST : now - summed_at_ < NEXT_DATA;
        if (waiting_)
            return new_values;
    }
    summed_    = std::move(state);
    summed_at_ = now;
    read_      = 0;
    for (Row& row : rows_)
    {
        row.samples = 0;
        if (!pair.both())
            continue;
        const XRange range = pair.range();
        double       sum   = 0.0;
        // Of the distances from the first sample: far from zero, squares lose the rest.
        double first   = 0.0;
        double middle  = 0.0;
        double squares = 0.0;
        double lo      = std::numeric_limits<double>::max();
        double hi      = std::numeric_limits<double>::lowest();
        probe::visit_samples(*row.series,
                             range.lo,
                             range.hi,
                             [&](size_t, double x, double y)
                             {
                                 ++read_;
                                 if (x >= range.lo && x <= range.hi && std::isfinite(y))
                                 {
                                     if (row.samples++ == 0)
                                         first = y;
                                     const double off = (y - first) - middle;
                                     middle += off / static_cast<double>(row.samples);
                                     squares += off * ((y - first) - middle);
                                     sum += y;
                                     lo = std::min(lo, y);
                                     hi = std::max(hi, y);
                                 }
                                 return true;
                             });
        if (row.samples > 0)
        {
            row.min      = lo;
            row.max      = hi;
            const auto n = static_cast<double>(row.samples);
            row.mean     = sum / n;
            row.std      = std::sqrt(squares / (row.samples > 1 ? n - 1.0 : 1.0));
            row.rms      = std::hypot(row.mean, std::sqrt(squares / n));
        }
    }
    return true;
}

std::string Table::tsv(const Axes* reference, const CursorPair& pair) const
{
    const auto text = [](const Axes* axes, char axis, const std::optional<double>& v)
    { return v ? exact_text(axes, axis, *v) : std::string(); };
    const auto place = [](const std::optional<TimeCursor>& c)
    { return c ? std::optional(c->x) : std::nullopt; };

    std::string x_name = reference ? mathtext::to_plain_text(reference->xlabel()) : std::string();
    if (x_name.empty())
        x_name = "x";
    std::string out = "series\taxis\tat A\tat B\tchange\tmin\tmax\tmean\tstd\trms\tn\n";
    out += x_name + "\t\t" + text(reference, 'x', place(pair.a)) + '\t'
           + text(reference, 'x', place(pair.b)) + '\t'
           + (pair.both() ? exact_text(nullptr, 0, pair.b->x - pair.a->x) : std::string())
           + "\t\t\t\t\t\t\n";
    for (const Row& r : rows_)
    {
        // A series has either values or states.
        out += r.name + '\t' + (r.right_axis ? "right" : "left") + '\t' + r.state_a
               + text(r.axes, 'y', r.at_a) + '\t' + r.state_b + text(r.axes, 'y', r.at_b) + '\t'
               + text(nullptr, 0, r.change()) + '\t';
        if (r.samples > 0)
            out += exact_text(r.axes, 'y', r.min) + '\t' + exact_text(r.axes, 'y', r.max) + '\t'
                   + exact_text(r.axes, 'y', r.mean) + '\t' + exact_text(nullptr, 0, r.std) + '\t'
                   + exact_text(r.axes, 'y', r.rms);
        else
            out += "\t\t\t\t";
        out += '\t' + std::to_string(r.samples) + '\n';
    }
    return out;
}

}   // namespace spectra::cursors
