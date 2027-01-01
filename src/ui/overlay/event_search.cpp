#include "ui/overlay/event_search.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <system_error>
#include <utility>

#include "core/stored_samples.hpp"
#include "math/expression_engine.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/overlay/formula_series.hpp"
#include "ui/overlay/time_cursors.hpp"

namespace spectra::events
{

namespace
{

constexpr double NONE = std::numeric_limits<double>::quiet_NaN();

const Axes& host_of(const Axes& axes)
{
    return axes.is_twin() ? *axes.twin_host() : axes;
}

// Copies of the samples; nothing for a series without any of its own.
std::shared_ptr<const detail::StoredSamples::Columns> columns_of(const Series& s)
{
    using detail::StoredSamples;
    const auto share = [](const auto& of)
    { return std::make_shared<const StoredSamples::Columns>(StoredSamples::columns(of)); };
    if (s.is_reference_line())
        return nullptr;
    if (const auto* line = dynamic_cast<const LineSeries*>(&s))
        return share(*line);
    if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&s))
        return share(*scatter);
    if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&s))
        return share(*chunked);
    if (const auto* states = dynamic_cast<const StateSeries*>(&s))
        return share(*states);
    return nullptr;
}

bool blank(const std::string& text)
{
    return text.find_first_not_of(" \t") == std::string::npos;
}

// The highest and the lowest value of a hit: which one counts is known at the end.
struct Stretch
{
    Interval high;
    Interval low;

    void open(double x, double y)
    {
        high.open(x, y);
        low.open(x, y);
        add(x, y);
    }
    void add(double x, double y)
    {
        high.add(x, y, true);
        low.add(x, y, false);
    }
    void close(double x)
    {
        high.close(x);
        low.close(x);
    }
};

// Takes the hits in order: joins close ones, leaves out short ones.
class Hits
{
   public:
    explicit Hits(const Query& query) : join_(query.join), shortest_(query.shortest) {}

    // False when there are enough.
    bool add(const Stretch& s)
    {
        if (last_ && join_ > 0.0 && std::abs(s.high.start - last_->high.end) < join_)
        {
            merge(last_->high, s.high, true);
            merge(last_->low, s.low, false);
            return true;
        }
        settle();
        if (kept_.size() == Found::MOST)
            return false;
        last_ = s;
        return true;
    }

    void take(Found& found, bool lowest)
    {
        settle();
        found.lowest = lowest;
        found.hits.reserve(kept_.size());
        for (const Stretch& s : kept_)
            found.hits.push_back(lowest ? s.low : s.high);
    }

   private:
    static void merge(Interval& into, const Interval& next, bool high)
    {
        const std::size_t samples = into.samples + next.samples;
        into.add(next.peak_x, next.peak, high);
        into.end     = next.end;
        into.active  = next.active;
        into.samples = samples;
    }
    void settle()
    {
        if (last_ && last_->high.duration() >= shortest_)
            kept_.push_back(*last_);
        last_.reset();
    }

    double                 join_     = 0.0;
    double                 shortest_ = 0.0;
    std::optional<Stretch> last_;
    std::vector<Stretch>   kept_;
};

class Search
{
   public:
    Search(const Task& task, const std::atomic<bool>& stop, Found& found)
        : task_(task), query_(task.query), stop_(stop), found_(found), hits_(task.query)
    {
    }

    void run()
    {
        switch (query_.kind)
        {
            case Kind::Condition:
                condition();
                return;
            case Kind::Rises:
            case Kind::Falls:
                crossings(query_.kind == Kind::Rises ? 1.0 : -1.0);
                return;
            case Kind::Peaks:
                peaks();
                return;
            case Kind::Gaps:
                gaps();
                return;
        }
    }

   private:
    bool stopped() { return (++steps_ % 4096) == 0 && stop_.load(std::memory_order_relaxed); }

    // Calls f(x, y) for the samples of the curve until it returns false.  y without its
    // offset; missing values too.
    template <typename F>
    void each_sample(F&& f)
    {
        const ExpressionSeriesData& s = curve();
        const std::size_t           n = std::min(s.x.size(), s.y.size());
        for (std::size_t i = 0; i < n; ++i)
        {
            const double x = s.x[i] + s.x_offset;
            if (stopped() || (std::isfinite(x) && !f(x, s.y[i])))
                return;
        }
    }

    const ExpressionSeriesData& curve() const { return task_.series[task_.read.front()]; }
    double                      curve_offset() const { return task_.y_offset[task_.read.front()]; }

    // A value as the samples hold it, so that one on it is not taken for one beyond it:
    // 20.1 kept in a float is more than 20.1.
    double stored(double value) const
    {
        value -= curve_offset();
        return curve().y.has_doubles() ? value : static_cast<double>(static_cast<float>(value));
    }

    double ignored()
    {
        if (query_.ignore)
            return std::abs(*query_.ignore);
        found_.chosen = noise_level(curve().y);
        return *found_.chosen;
    }

    // The curve goes through the value; with @p sign -1 it falls.
    void crossings(double sign)
    {
        const double value  = sign * stored(*query_.value);
        const double back   = value - ignored();
        const double offset = curve_offset();
        bool         first  = true;
        bool         before = false;   // it was on the other side
        Stretch      now;
        each_sample(
            [&](double x, double y)
            {
                if (std::isnan(y))
                    return true;   // nothing is known there
                const double up = sign * y;
                if (std::exchange(first, false))
                    before = up < value;
                if (now.high.active)
                {
                    if (up >= back)
                    {
                        now.add(x, y + offset);
                        return true;
                    }
                    now.close(x);
                    before = true;
                    return add(now);
                }
                if (up < back)
                    before = true;
                else if (up >= value && std::exchange(before, false))
                    now.open(x, y + offset);
                return true;
            });
        finish(now, sign < 0.0);
    }

    // A top is one when the curve came up to it and goes down from it by more than what
    // is ignored.  It lasts while the curve is above the value, or from valley to valley.
    void peaks()
    {
        struct Place
        {
            double      x = NONE;
            double      y = 0.0;
            std::size_t i = 0;
        };
        const double value  = stored(*query_.value);
        const double ignore = ignored();
        const double offset = curve_offset();
        std::size_t  i      = 0;
        Place        valley, top;
        Place        from;    // where the curve came above the value; x is NaN: not yet
        Place        until;   // where it went back under it
        Stretch      now;     // the last top, while the curve is still above the value
        std::size_t  opened = 0;
        bool         rising = false;

        const auto known      = [](const Place& p) { return !std::isnan(p.x); };
        const auto new_valley = [&](const Place& p)
        {
            valley = p;
            from   = p.y > value ? p : Place{};
        };
        const auto close = [&](const Place& p)
        {
            now.close(p.x);
            now.high.samples = p.i - opened;
            return add(std::exchange(now, Stretch{}));
        };
        each_sample(
            [&](double x, double y)
            {
                const Place p{x, y, i++};
                if (std::isnan(y))
                    return true;
                if (!known(valley))
                    new_valley(p);
                if (!rising)
                {
                    if (now.high.active && y <= value && !close(p))
                        return false;
                    if (y < valley.y)
                        new_valley(p);
                    if (y > valley.y && y - valley.y >= ignore)
                    {
                        if (now.high.active && !close(valley))
                            return false;
                        rising = true;
                        top    = p;
                        until  = {};
                    }
                }
                if (y > value && !known(from))
                    from = p;
                if (!rising)
                    return true;
                if (y > top.y)
                    top = p;
                if (y > value)
                    until = {};
                else if (!known(until))
                    until = p;
                if (y >= top.y || top.y - y < ignore)
                    return true;

                rising           = false;
                const Place came = from;
                const Place went = until;
                new_valley(p);
                if (!(top.y > value))
                    return true;
                now.open(came.x, top.y + offset);
                now.high.peak_x = top.x;
                now.high.end = now.low.end = x;
                now.high.samples           = i - came.i;
                opened                     = came.i;
                return !known(went) || close(went);
            });
        finish(now, false);
    }

    void gaps()
    {
        const ExpressionSeriesData& s = curve();
        if (!query_.value)
            found_.chosen = 10.0 * usual_spacing(s.x);
        const double longest = std::max(0.0, query_.value ? *query_.value : *found_.chosen);
        double       seen    = NONE;   // x of the last value
        double       last    = NONE;
        std::size_t  back    = 0;
        std::size_t  samples = 0;
        const auto   gap     = [&](double end, bool active)
        {
            Stretch g;
            g.high.start  = seen;
            g.high.end    = end;
            g.high.active = active;
            return !(end - seen > longest) || add(g);
        };
        each_sample(
            [&](double x, double y)
            {
                ++samples;
                back += x < last ? 1 : 0;
                last = x;
                if (std::isnan(seen))
                    seen = x;
                if (!std::isfinite(y))
                    return true;
                if (!gap(x, false))
                    return false;
                seen = std::max(seen, x);
                return true;
            });
        if (!found_.more && last > seen)
            gap(last, true);
        hits_.take(found_, false);
        if (back > samples / 10)
        {
            found_.hits.clear();
            found_.more    = false;
            found_.problem = "The x values of " + s.label
                             + " go back and forth, so there is no gap to look for.";
        }
    }

    void condition()
    {
        ExpressionEngine engine;
        if (!engine.compile(query_.condition, {.plain_names = true, .state_names = true}).ok)
            return;
        std::vector<ExpressionSeriesData> series = task_.series;
        std::vector<data::Column>         shifted;
        shifted.reserve(task_.read.size());
        for (const std::size_t k : task_.read)
            if (task_.y_offset[k] != 0.0)
                series[k].y =
                    shifted.emplace_back(detail::column_of(series[k].y, task_.y_offset[k]));

        // Where to look: at every sample of the curves it reads.
        const ExpressionSeriesData& first  = series[task_.read.front()];
        const double                origin = first.x_offset;
        data::SampleView            times = first.x.first(std::min(first.x.size(), first.y.size()));
        data::Column                merged;
        if (task_.read.size() > 1)
        {
            std::vector<ExpressionSeriesData> read;
            for (const std::size_t k : task_.read)
                read.push_back(series[k]);
            const auto all = merged_times(read, origin);
            if (!all)
            {
                if (std::ranges::any_of(read, [](const auto& s) { return !s.x.empty(); }))
                    found_.problem =
                        "The x values of these curves go back and forth, so they cannot be "
                        "compared with each other.";
                return;
            }
            merged.append(std::span<const double>(*all));
            times = merged;
        }

        ExpressionPoints points(engine, series);
        points.set_target(times, origin);
        points.set_seconds_per_x(task_.seconds_per_x);
        // The curves it reads, one by one.
        struct Probe
        {
            ExpressionEngine                engine;
            std::optional<ExpressionPoints> points;
        };
        const auto set_up = [&](Probe& probe, const std::string& formula)
        {
            probe.engine.compile(formula, {.plain_names = true, .state_names = true});
            probe.points.emplace(probe.engine, series);
            probe.points->set_target(times, origin);
            probe.points->set_seconds_per_x(task_.seconds_per_x);
        };
        std::vector<Probe> probes(task_.read.size());
        for (std::size_t r = 0; r < probes.size(); ++r)
            set_up(probes[r], "s" + std::to_string(task_.read[r]) + "_y");
        Probe expression;
        if (!task_.compared.empty())
            set_up(expression, task_.compared);

        const std::size_t n     = times.size();
        const auto        value = [&](std::size_t r, std::size_t i)
        { return probes[r].points->evaluate(times[i], NONE, i, n); };
        const auto missing = [&](std::size_t i)
        {
            for (std::size_t r = 0; r < probes.size(); ++r)
                if (std::isnan(value(r, i)))
                    return true;
            return false;
        };
        Stretch     now;
        long long   came_up = 0;   // hits that what is measured went up to, less the others
        std::size_t before  = n;   // the last sample outside
        double      expression_before = NONE;   // the value of the expression there
        for (std::size_t i = 0; i < n && !stopped(); ++i)
        {
            const double t = times[i];
            if (!std::isfinite(t))
                continue;
            const double x      = origin + t;
            const double y      = i < first.y.size() ? first.y[i] : NONE;
            const double result = points.evaluate(t, y, i, n);
            // At every sample: deriv, mean and the others look back.
            const double expressed =
                expression.points ? expression.points->evaluate(t, y, i, n) : NONE;
            const auto leave = [&]()
            {
                before            = i;
                expression_before = expressed;
            };
            if (result != 0.0 && !std::isnan(result))
            {
                const double v = expression.points ? expressed : value(0, i);
                if (now.high.active)
                    now.add(x, v);
                else
                {
                    now.open(x, v);
                    const double out = expression.points ? expression_before
                                       : before < n      ? value(0, before)
                                                         : NONE;
                    came_up += v > out ? 1 : v < out ? -1 : 0;
                }
            }
            // Where a curve has no value the condition says nothing.
            else if (now.high.active && !std::isnan(result) && !missing(i))
            {
                now.close(x);
                if (!add(std::exchange(now, Stretch{})))
                    break;
                leave();
            }
            else if (!now.high.active)
                leave();
        }
        finish(now, task_.lowest.value_or(came_up < 0));
        if (query_.join == 0.0)
            found_.join_at = pieces(times);
    }

    // Most hits begin within ten samples of the one before: how close that is.
    std::optional<double> pieces(const data::SampleView& times) const
    {
        const std::vector<Interval>& hits = found_.hits;
        if (hits.size() < 3)
            return std::nullopt;
        const double near  = 10.0 * usual_spacing(times);
        std::size_t  close = 0;
        for (std::size_t i = 1; i < hits.size(); ++i)
            close += std::abs(hits[i].start - hits[i - 1].end) < near ? 1 : 0;
        return 2 * close > hits.size() ? std::optional(near) : std::nullopt;
    }

    bool add(const Stretch& s)
    {
        if (hits_.add(s))
            return true;
        found_.more = true;
        return false;
    }

    // The one that has not ended with the data, and the rest.
    void finish(const Stretch& now, bool lowest)
    {
        if (now.high.active && !found_.more)
            add(now);
        hits_.take(found_, lowest);
    }

    const Task&              task_;
    const Query&             query_;
    const std::atomic<bool>& stop_;
    Found&                   found_;
    Hits                     hits_;
    std::size_t              steps_ = 0;
};

// Whatever decides which samples a query reads, and those samples.
std::uint64_t state_of(const Figure& figure, const AxisLinkManager* links)
{
    std::uint64_t h    = 1469598103934665603ull;
    const auto    mix  = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    const auto    text = [&](const std::string& s) { mix(std::hash<std::string>{}(s)); };
    mix(links ? links->group_count() : 0);
    for (const auto& axes : figure.axes())
        if (axes)
        {
            mix(axes->instance_id());
            mix(axes->xaxis_datetime() ? 1 : 0);
            text(axes->xlabel());
        }
    for (const ui::FormulaCurve& c : ui::formula_curves(figure))
    {
        mix(c.series->instance_id());
        mix(c.series->change_generation());
        mix(std::hash<double>{}(c.series->x_offset()));
        mix(std::hash<double>{}(c.series->y_offset()));
        text(c.series->label());
    }
    return h;
}

// The first comparison that reads the curve `task` measures: when it compares an expression
// of it, and not the curve alone, the size of a hit is that of the expression.
void measure_compared_side(const ExpressionEngine& condition, Task& task)
{
    for (const NumberComparison& c : condition.comparisons())
        for (const bool left : {true, false})
        {
            const std::string& side = left ? c.left : c.right;
            ExpressionEngine   engine;
            if (!engine.compile(side, {.plain_names = true, .state_names = true}).ok)
                continue;
            const ExpressionPoints         points(engine, task.series);
            const std::vector<std::size_t> read = points.series_read();
            if (!points.reads_target_y()
                && std::ranges::find(read, task.read.front()) == read.end())
                continue;
            if (engine.variables().front() == side)
                return;
            task.compared = task.found.measured = side;
            task.found.y_axes                   = 0;
            if (c.op != '=')
                task.lowest = (c.op == '<') == left;
            return;
        }
}

}   // namespace

double noise_level(const data::SampleView& y)
{
    // How far a sample is from the middle of its two neighbours: nothing on a smooth curve.
    constexpr std::size_t KEPT = 50'000;
    const std::size_t     n    = y.size();
    if (n < 3)
        return 0.0;
    const std::size_t   used = std::min(n - 2, KEPT);
    std::vector<double> off;
    off.reserve(used);
    double lo = std::numeric_limits<double>::infinity();
    double hi = -lo;
    for (std::size_t k = 0; k < used; ++k)
    {
        const std::size_t           i = used == n - 2 ? k : k * (n - 2) / used;
        const std::array<double, 3> v = {y[i], y[i + 1], y[i + 2]};
        if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]))
            continue;
        off.push_back(std::abs(v[1] - 0.5 * (v[0] + v[2])));
        lo = std::min({lo, v[0], v[1], v[2]});
        hi = std::max({hi, v[0], v[1], v[2]});
    }
    if (off.empty() || !(hi > lo))
        return 0.0;
    const auto mid = off.begin() + static_cast<std::ptrdiff_t>(off.size() / 2);
    std::nth_element(off.begin(), mid, off.end());
    // Of normal noise s this median is 0.826 s; nearly all of the noise is within 6 s.
    const double level = std::min(6.0 / 0.826 * *mid, 0.1 * (hi - lo));
    if (!(level > 0.0))
        return 0.0;
    const double digits = std::pow(10.0, std::floor(std::log10(level)) - 1.0);
    return std::round(level / digits) * digits;
}

Task prepare(const Figure& figure, const Query& query, const AxisLinkManager* links)
{
    Task task;
    task.query   = query;
    Found& found = task.found;

    const std::vector<ui::FormulaCurve> curves = ui::formula_curves(figure);
    for (const ui::FormulaCurve& c : curves)
    {
        // The samples of those that are read come later.
        ExpressionSeriesData data = ui::formula_data(*c.series);
        data.x = data.y = {};
        task.series.push_back(std::move(data));
        task.y_offset.push_back(c.series->y_offset());
    }
    const auto problem = [&](std::string text)
    {
        found.problem = std::move(text);
        return std::move(task);
    };

    ExpressionEngine   engine;
    const bool         condition = query.kind == Kind::Condition;
    const std::string& text      = condition ? query.condition : query.curve;
    if (blank(text) || (!condition && query.kind != Kind::Gaps && !query.value))
        return task;
    found.asked = true;
    if (const CompileResult r = engine.compile(text, {.plain_names = true, .state_names = true});
        !r.ok)
    {
        if (r.error_col >= 0 && static_cast<std::size_t>(r.error_col) < text.size()
            && text[static_cast<std::size_t>(r.error_col)] == '=')
            return problem("Write == to compare two values.");
        return problem(r.error
                       + (r.error_col >= 0 ? std::format(" (column {})", r.error_col + 1) : ""));
    }

    const ExpressionPoints points(engine, task.series);
    if (!points.unknown_names().empty())
        return problem("No curve of this figure is called " + points.unknown_names().front() + ".");
    if (const std::string wrong = points.errors(); !wrong.empty())
        return problem(wrong + ".");
    task.read = points.series_read();
    // The peak of a hit is that of the first curve: a strip of states has none.
    const auto is_curve = [&](std::size_t k) { return task.series[k].states.empty(); };
    std::ranges::stable_partition(task.read, is_curve);
    if (points.reads_target_y())
    {
        // "y" is the curve of a figure that has just one.
        std::vector<std::size_t> usable;
        for (std::size_t k = 0; k < curves.size(); ++k)
            if (is_curve(k) && columns_of(*curves[k].series))
                usable.push_back(k);
        if (usable.size() != 1)
            return problem("This figure has more than one curve: write the name of one, not y.");
        std::erase(task.read, usable.front());
        task.read.insert(task.read.begin(), usable.front());
    }
    if (task.read.empty())
        return problem("Name a curve of the figure in the condition.");

    const Axes& axes = host_of(*curves[task.read.front()].axes);
    for (const std::size_t k : task.read)
    {
        const Axes& other = host_of(*curves[k].axes);
        if (&other != &axes && !cursors::same_x(axes, other, links))
            return problem(std::format("{} and {} are not over the same x axis.",
                                       ui::formula_name(task.series, task.read.front()),
                                       ui::formula_name(task.series, k)));
        const auto columns = columns_of(*curves[k].series);
        if (!columns)
            return problem(ui::formula_name(task.series, k)
                           + " is not a line or a scatter: only their samples can be searched.");
        task.series[k].x = columns->first;
        task.series[k].y = columns->second;
        task.keep.push_back(columns);
    }
    task.seconds_per_x = spectrum_seconds_per_unit(x_time_unit(&axes));
    found.x_axes       = axes.instance_id();
    if (const std::size_t k = task.read.front(); query.kind != Kind::Gaps && is_curve(k))
    {
        found.y_axes = curves[k].axes->instance_id();
        found.measured =
            task.series[k].label.empty() ? ui::formula_name(task.series, k) : task.series[k].label;
        if (condition)
            measure_compared_side(engine, task);
    }
    return task;
}

Found search(const Task& task, const std::atomic<bool>& stop)
{
    Found found = task.found;
    if (found.asked && found.problem.empty())
        Search(task, stop, found).run();
    return found;
}

Found find(const Figure& figure, const Query& query, const AxisLinkManager* links)
{
    return search(prepare(figure, query, links), std::atomic<bool>{false});
}

// ─── Finder ─────────────────────────────────────────────────────────────────

void Finder::start(Task task, Clock::time_point now)
{
    started_   = now;
    job_       = std::make_unique<Job>();
    job_->task = std::move(task);
    if (wake_ && job_->task.found.asked && job_->task.found.problem.empty())
    {
        try
        {
            job_->thread = std::thread(
                [job = job_.get(), wake = wake_]()
                {
                    job->found = search(job->task, job->stop);
                    job->finished.store(true, std::memory_order_release);
                    wake();
                });
            return;
        }
        catch (const std::system_error&)
        {
            // No thread to be had: here, then.
        }
    }
    job_->found = search(job_->task, job_->stop);
    job_->finished.store(true, std::memory_order_release);
    collect(Clock::now());
}

void Finder::collect(Clock::time_point now)
{
    if (job_->thread.joinable())
        job_->thread.join();
    const std::unique_ptr<Job> job = std::move(job_);
    if (job->stop.load(std::memory_order_relaxed))
        return;
    found_ = std::move(job->found);
    next_  = now + std::max<Clock::duration>(AGAIN, 9 * (now - started_));
}

void Finder::update(const Figure&          figure,
                    const Query&           query,
                    const AxisLinkManager* links,
                    Clock::time_point      now)
{
    if (job_ && job_->finished.load(std::memory_order_acquire))
        collect(now);
    const std::uint64_t data   = state_of(figure, links);
    const bool          asked  = figure.instance_id() != figure_ || !(query == query_);
    const bool          behind = asked || data != data_;
    if (figure.instance_id() != figure_)
        found_ = {};
    waiting_ = false;
    if (asked && job_)
        job_->stop.store(true, std::memory_order_relaxed);   // nobody needs its result
    if (behind && !job_)
    {
        if (asked || now >= next_)
        {
            figure_ = figure.instance_id();
            query_  = query;
            data_   = data;
            start(prepare(figure, query, links), now);
        }
        else
            waiting_ = true;
    }
    searching_ = job_ != nullptr || (asked && waiting_);
}

void Finder::stop()
{
    if (job_)
    {
        job_->stop.store(true, std::memory_order_relaxed);
        collect(Clock::now());
    }
    found_     = {};
    figure_    = 0;
    searching_ = false;
    waiting_   = false;
}

}   // namespace spectra::events
