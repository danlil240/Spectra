#include "ui/data/data_table.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <format>
#include <new>
#include <span>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

#include "core/datetime_ticks.hpp"
#include "core/figure_layout.hpp"
#include "core/live_objects.hpp"
#include "core/mathtext.hpp"
#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "core/time_zone.hpp"
#include "math/expression_engine.hpp"
#include "math/expression_points.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/figures/spectrum_figure.hpp"
#include "ui/overlay/axis_readout.hpp"
#include "ui/overlay/time_cursors.hpp"

namespace spectra::ui
{

namespace
{

constexpr double NONE = std::numeric_limits<double>::quiet_NaN();
constexpr double DAY  = 86400.0;

// Samples whose x is compared with that of the rows in one frame: some ms.
constexpr std::size_t CHECKS = 2'000'000;
// Longer tables whose x is in no order are not searched for an x.
constexpr std::size_t MAX_SCAN = 2'000'000;

std::string_view trimmed(std::string_view s)
{
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && space(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && space(s.back()))
        s.remove_suffix(1);
    return s;
}

template <typename... Ts>
void add_bits(std::vector<std::uint64_t>& key, Ts... values)
{
    const auto bits = [](auto v) -> std::uint64_t
    {
        if constexpr (std::is_floating_point_v<decltype(v)>)
            return std::bit_cast<std::uint64_t>(static_cast<double>(v));
        else
            return static_cast<std::uint64_t>(v);
    };
    (key.push_back(bits(values)), ...);
}

// What a curve reads at @p at_x.  @p s: found there, as stored.
TableCell cell_of(const probe::ProbeSample& s,
                  double                    at_x,
                  const data::SampleView&   x,
                  const data::SampleView&   y,
                  double                    x_offset,
                  double                    y_offset)
{
    if (!s.valid)
        return {};
    // The offsets of two curves can round the same x differently.
    if (s.index < y.size() && x_offset + x[s.index] == at_x && std::isfinite(y[s.index]))
        return {CellKind::Sample, y_offset + y[s.index], y[s.index]};
    if (!s.interpolated)
        return {CellKind::Nearest, y_offset + s.y, s.y};
    // The sample on the other side of @p at_x.
    const std::size_t other = x_offset + x[s.index] < at_x ? s.index + 1 : s.index - 1;
    const double      step  = other < y.size() ? std::abs(y[other] - y[s.index]) : 0.0;
    return {CellKind::Interpolated, y_offset + s.y, s.y, step};
}

// A value between two samples that are @p step apart, to about a thousandth of that:
// more digits would only be noise.
std::string between_text(double value, double step)
{
    if (!std::isfinite(value) || !std::isfinite(step) || value == 0.0)
        return std::format("{:g}", value);
    const int before = static_cast<int>(std::floor(std::log10(std::abs(value)))) + 1;
    // 10.02 - 10.01 is a little less than 0.01.
    const int digits = before + 3 - static_cast<int>(std::floor(std::log10(step) + 1e-6));
    return std::format("{:.{}g}", value, std::clamp(std::max(digits, before), 4, 15));
}

TableCell sample_cell(double stored, double offset)
{
    if (std::isnan(stored))
        return {};
    return {CellKind::Sample, offset + stored, stored};
}

// The cell of a column of @p words words; @p index: as stored.
TableCell word_cell(double index, std::size_t words, CellKind kind = CellKind::Sample)
{
    if (!(index >= 0.0 && index < static_cast<double>(words)))
        return {};
    return {kind, index, index};
}

// The place of each word in the order of the alphabet.  Whole numbers come first, by
// their value; upper and lower case matter only between words that are otherwise equal.
std::vector<double> places_of(const std::vector<std::string>& words)
{
    using Key = std::tuple<bool, long long, std::string, std::string>;
    std::vector<Key> keys;
    keys.reserve(words.size());
    for (const std::string& word : words)
    {
        long long   number  = 0;
        const char* end     = word.data() + word.size();
        const auto [at, ec] = std::from_chars(word.data(), end, number);
        const bool  text    = ec != std::errc{} || at != end;
        std::string lower   = word;
        std::ranges::transform(lower,
                               lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        keys.emplace_back(text, text ? 0 : number, std::move(lower), word);
    }
    std::vector<Key> sorted = keys;
    std::ranges::sort(sorted);
    std::vector<double> places;
    places.reserve(keys.size());
    for (const Key& key : keys)
        places.push_back(
            static_cast<double>(std::ranges::lower_bound(sorted, key) - sorted.begin()));
    return places;
}

// A text that fits in one cell of the table, and of a copied one.
std::string in_one_cell(std::string text)
{
    std::ranges::replace_if(text, [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
    return text;
}

bool is_midnight(double t, const TimeZone* zone)
{
    return std::fmod(zone ? zone->to_wall(t) : t, DAY) == 0.0;
}

// Digits after the seconds that time @p t has, up to the microseconds that a double
// with the seconds since 1970 can hold.
int second_digits(double t)
{
    constexpr int DIGITS = 6;
    double        scale  = 1.0;
    for (int digits = 0; digits < DIGITS; ++digits, scale *= 10.0)
        if (std::abs(t * scale - std::round(t * scale)) < 5e-7 * scale)
            return digits;
    return DIGITS;
}

// The same memory holds samples [begin, end) of both.
bool same_memory(const data::SampleView& a,
                 const data::SampleView& b,
                 std::size_t             begin,
                 std::size_t             end)
{
    using Run          = std::pair<const void*, std::size_t>;
    const auto runs_of = [&](const data::SampleView& v)
    {
        std::vector<Run> runs;
        v.for_each_run(begin,
                       end,
                       [&](auto run, std::size_t)
                       { runs.emplace_back(run.data(), run.size_bytes()); });
        return runs;
    };
    return runs_of(a) == runs_of(b);
}

// A row on its way into order.
struct Entry
{
    double        key = 0.0;
    std::uint32_t row = 0;

    bool operator<(const Entry& b) const { return key < b.key || (key == b.key && row < b.row); }
};

// False when stopped.
bool sort_entries(std::vector<Entry>&                entries,
                  const std::atomic<bool>&           stop,
                  const std::function<void(double)>& progress)
{
    constexpr std::size_t BLOCK = std::size_t{1} << 17;
    const std::size_t     n     = entries.size();
    double                steps = 1.0;
    for (std::size_t width = BLOCK; width < n; width *= 2)
        steps += 1.0;
    const auto part = [&](std::size_t from, std::size_t count)
    {
        const auto begin = entries.begin() + static_cast<std::ptrdiff_t>(from);
        return std::pair{begin, begin + static_cast<std::ptrdiff_t>(count)};
    };
    for (std::size_t at = 0; at < n; at += BLOCK)
    {
        if (stop.load(std::memory_order_relaxed))
            return false;
        const auto [begin, end] = part(at, std::min(BLOCK, n - at));
        std::sort(begin, end);
        progress(static_cast<double>(at) / static_cast<double>(n) / steps);
    }
    if (n <= BLOCK)
        return true;
    std::vector<Entry> merged(n);
    double             step = 1.0;
    for (std::size_t width = BLOCK; width < n; width *= 2, step += 1.0)
    {
        for (std::size_t at = 0; at < n; at += 2 * width)
        {
            if (stop.load(std::memory_order_relaxed))
                return false;
            const std::size_t half      = std::min(width, n - at);
            const auto [a_begin, a_end] = part(at, half);
            const auto [b_begin, b_end] = part(at + half, std::min(width, n - at - half));
            std::merge(a_begin,
                       a_end,
                       b_begin,
                       b_end,
                       merged.begin() + static_cast<std::ptrdiff_t>(at));
            progress((step + static_cast<double>(at) / static_cast<double>(n)) / steps);
        }
        entries.swap(merged);
    }
    return true;
}

// A column as one thread reads it, row after row.
struct Reader
{
    data::SampleView            x;
    data::SampleView            y;
    double                      x_offset  = 0.0;
    double                      y_offset  = 0.0;
    bool                        numbers   = false;
    std::uint64_t               first     = 0;   // the number of the first one
    bool                        same_x    = true;
    bool                        ascending = true;
    bool                        cloud     = false;
    probe::ProbeMode            mode      = probe::ProbeMode::Interpolate;
    probe::ProbeScale           scale;
    bool                        holds = false;   // words, and how many there are
    std::size_t                 words = 0;
    std::shared_ptr<const void> keep;
    std::size_t                 at = 0;   // the sample of the last row

    explicit Reader(const TableColumn& c)
        : x(c.x), y(c.y), x_offset(c.x_offset), y_offset(c.y_offset), numbers(c.numbers),
          first(c.first), same_x(c.same_x), ascending(c.ascending), cloud(c.cloud), mode(c.mode),
          scale{c.xscale, c.yscale, c.x_offset, c.y_offset}, holds(c.words != nullptr),
          words(c.words ? c.words->size() : 0)
    {
    }

    // Curves that are read at an x, and have to be put into its order for that.
    bool unordered() const { return !same_x && !ascending && !cloud; }

    TableCell read(std::size_t sample, double at_x)
    {
        if (numbers)
            return sample_cell(static_cast<double>(first + sample), 0.0);
        if (same_x && sample >= y.size())
            return {};
        if (same_x)
            return holds ? word_cell(y[sample], words) : sample_cell(y[sample], y_offset);
        if (cloud || !std::isfinite(at_x))
            return {};
        if (holds)
            return held(at_x);
        const double lx = at_x - x_offset;
        // The next row is mostly near the last one.
        const std::size_t  lo = at - std::min<std::size_t>(at, 2);
        const std::size_t  hi = std::min(x.size(), at + 8);
        probe::ProbeSample s;
        if (hi > lo + 1 && x[lo] < lx && lx < x[hi - 1])
        {
            s = probe::sample_sorted_at_x(x.subview(lo, hi - lo),
                                          y.subview(lo, hi - lo),
                                          lx,
                                          mode,
                                          scale);
            s.index += lo;
        }
        else
        {
            s = probe::sample_sorted_at_x(x, y, lx, mode, scale);
        }
        if (s.valid)
            at = s.index;
        return cell_of(s, at_x, x, y, x_offset, y_offset);
    }

    // The state at @p at_x, as StateSeries::run_at() finds it: that of the last sample
    // up to there, and none after the last of all.
    TableCell held(double at_x)
    {
        const std::size_t n = std::min(x.size(), y.size());
        // The offsets of two series can round the same x differently.
        const auto time = [this](std::size_t i) { return x_offset + x[i]; };
        // The next row is mostly near the last one.
        std::size_t next = std::min(at, n);
        if (next == 0 || time(next - 1) > at_x || (next + 1 < n && time(next + 1) <= at_x))
            next = x.first(n).upper_bound(at_x - x_offset);
        while (next < n && time(next) <= at_x)
            ++next;
        at = next;
        if (next == 0 || (next == n && time(n - 1) < at_x))
            return {};
        return word_cell(y[next - 1],
                         words,
                         time(next - 1) == at_x ? CellKind::Sample : CellKind::Held);
    }

    // Samples that are not in the order of x, put into it, so that read() finds what
    // probe::sample_unsorted_at_x() does: the line where x goes one way, else the
    // nearest sample.  Of states every sample stays, also those without one.
    void make_ascending()
    {
        const std::size_t n    = std::min(x.size(), y.size());
        bool              up   = false;
        bool              down = false;
        double            last = NONE;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double v = x[i];
            if (!std::isfinite(v))
                continue;
            up   = up || v > last;
            down = down || v < last;
            last = v;
        }
        auto samples   = std::make_shared<std::pair<std::vector<double>, std::vector<double>>>();
        auto& [xs, ys] = *samples;
        if (holds || (up && down))
        {
            std::vector<std::pair<double, double>> points;
            for (std::size_t i = 0; i < n; ++i)
                if (std::isfinite(x[i]) && (holds || std::isfinite(y[i])))
                    points.emplace_back(x[i], y[i]);
            std::ranges::stable_sort(points, {}, &std::pair<double, double>::first);
            for (const auto& [px, py] : points)
            {
                xs.push_back(px);
                ys.push_back(py);
            }
            mode = probe::ProbeMode::Nearest;
        }
        else
        {
            for (std::size_t k = 0; k < n; ++k)
            {
                const std::size_t i = down ? n - 1 - k : k;
                if (std::isfinite(x[i]))
                {
                    xs.push_back(x[i]);
                    ys.push_back(y[i]);
                }
                else if (!xs.empty())   // a gap
                {
                    xs.push_back(xs.back());
                    ys.push_back(NONE);
                }
            }
        }
        x         = SampleChunk({}, xs);
        y         = SampleChunk({}, ys);
        keep      = std::move(samples);
        ascending = true;
    }
};

// Makes @p r independent of its series, which may change while a thread reads.
// @p is_x: its values are the x of the series.
void keep_samples(Reader& r, const Series& series, bool is_x)
{
    const auto columns = [&](const auto& of)
    {
        auto copy =
            std::make_shared<detail::StoredSamples::Columns>(detail::StoredSamples::columns(of));
        r.x    = data::SampleView(copy->first).first(r.x.size());
        r.y    = data::SampleView(is_x ? copy->first : copy->second).first(r.y.size());
        r.keep = std::move(copy);
    };
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
        columns(*line);
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
        columns(*scatter);
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
        columns(*chunked);
    else if (const auto* states = dynamic_cast<const StateSeries*>(&series))
        columns(*states);
}

// The same for a file whose rows are still being written: they come to the memory that
// it has now.
void copy_rows(Reader& r)
{
    const auto copy = std::make_shared<std::vector<double>>();
    copy->reserve(r.y.size());
    r.y.for_each_run(0,
                     r.y.size(),
                     [&](auto run, std::size_t)
                     { copy->insert(copy->end(), run.begin(), run.end()); });
    r.y = SampleChunk({}, *copy);
    if (!r.x.empty())   // of the first column, which is x itself
        r.x = r.y;
    r.keep = copy;
}

// The column of a line, a scatter, a chunked line or a strip of states; nothing of
// another type.
std::optional<TableColumn> column_of_series(const Series& series, probe::ProbeMode mode)
{
    TableColumn c;
    std::size_t count = 0;
    c.mode            = mode;
    if (const auto* line = dynamic_cast<const LineSeries*>(&series))
    {
        if (endless_axis(*line) != Endless::No)
            return std::nullopt;
        c.x         = x_samples(*line);
        c.y         = y_samples(*line);
        c.ascending = line->x_is_sorted();
        count       = line->point_count();
        if (line->line_style() == LineStyle::None)
            c.mode = probe::ProbeMode::Nearest;
    }
    else if (const auto* scatter = dynamic_cast<const ScatterSeries*>(&series))
    {
        c.x         = x_samples(*scatter);
        c.y         = y_samples(*scatter);
        c.ascending = scatter->x_is_sorted();
        c.cloud     = !c.ascending;
        c.mode      = probe::ProbeMode::Nearest;
        count       = scatter->point_count();
    }
    else if (const auto* chunked = dynamic_cast<const ChunkedLineSeries*>(&series))
    {
        c.x         = detail::StoredSamples::x(*chunked);
        c.y         = detail::StoredSamples::y(*chunked);
        c.ascending = chunked->x_is_sorted();
        count       = chunked->point_count();
    }
    else if (const auto* states = dynamic_cast<const StateSeries*>(&series))
    {
        c.x         = states->columns().x();
        c.y         = states->columns().y();
        c.ascending = states->columns().x_sorted();
        c.words     = &states->state_names();
        count       = states->point_count();
    }
    else
    {
        return std::nullopt;
    }
    c.key            = series.instance_id();
    c.series         = &series;
    c.x              = c.x.first(std::min(count, c.x.size()));
    c.y              = c.y.first(std::min(count, c.y.size()));
    c.x_offset       = series.x_offset();
    c.y_offset       = c.words ? 0.0 : series.y_offset();
    c.color          = c.words ? std::nullopt : std::optional(series.color());
    const auto place = detail::StoredSamples::position(series);
    c.edition        = place.edition;
    c.first          = place.first;
    return c;
}

// Names that mean something else in a filter.
bool is_taken(std::string_view name)
{
    return name == "x" || name == "t" || name == "i" || name == "pi" || name == "e" || name == "inf"
           || name == "nan";
}

}   // namespace

// ─── The rows a filter keeps, in the order of a column ───────────────────────

struct DataTable::Rows
{
    std::vector<Reader>      columns;     // x, those of the filter, then the one to sort by
    std::vector<std::size_t> from;        // their positions in DataTable::columns_
    std::vector<std::size_t> variables;   // of the filter: positions in columns, ROW_NUMBER
    std::vector<double>      places;      // of the words to sort by
    bool                     filtered   = false;
    ExpressionEngine*        filter     = nullptr;   // when filtered
    bool                     sorted     = false;
    bool                     descending = false;
    double                   seconds    = 1.0;   // of one unit of x
    std::uint64_t            first      = 0;
    std::size_t              begin      = 0;
    std::size_t              end        = 0;

    std::size_t cost() const
    {
        std::size_t n = (end - begin) * (variables.size() + (sorted ? 6 : 1));
        for (const Reader& r : columns)
            if (r.unordered())
                n += 6 * r.x.size();
        return n;
    }

    // Adds samples of [begin, end) to @p out; false when stopped.
    bool find(std::vector<std::uint32_t>& out,
              const std::atomic<bool>&    stop,
              std::atomic<float>*         progress)
    {
        for (Reader& r : columns)
        {
            if (stop.load(std::memory_order_relaxed))
                return false;
            if (r.unordered())
                r.make_ascending();
        }
        const auto report = [&](double done)
        {
            if (progress)
                progress->store(static_cast<float>(done), std::memory_order_relaxed);
        };
        const double               half = sorted ? 0.5 : 1.0;
        std::vector<Entry>         entries;
        std::vector<std::uint32_t> blank;   // rows without a value to sort by
        std::vector<double>        values(variables.size());
        if (filter)
            filter->reset_state();
        for (std::size_t i = begin; i < end; ++i)
        {
            if ((i - begin) % 4096 == 0)
            {
                if (stop.load(std::memory_order_relaxed))
                    return false;
                report(half * static_cast<double>(i - begin) / static_cast<double>(end - begin));
            }
            const double x = columns[0].read(i, NONE).value;
            if (filter)
            {
                for (std::size_t v = 0; v < values.size(); ++v)
                    values[v] = variables[v] == ROW_NUMBER ? static_cast<double>(first + i)
                                                           : columns[variables[v]].read(i, x).value;
                const double kept = filter->evaluate_values(values, x * seconds);
                if (kept == 0.0 || std::isnan(kept))
                    continue;
            }
            const auto row = static_cast<std::uint32_t>(i);
            if (!sorted)
            {
                out.push_back(row);
                continue;
            }
            double key = columns.back().read(i, x).value;
            if (std::isnan(key))
            {
                blank.push_back(row);
                continue;
            }
            if (columns.back().holds)
                key = places[static_cast<std::size_t>(key)];
            entries.push_back({descending ? -key : key, row});
        }
        if (sorted)
        {
            if (!sort_entries(entries, stop, [&](double done) { report(half + half * done); }))
                return false;
            out.reserve(out.size() + entries.size() + blank.size());
            for (const Entry& e : entries)
                out.push_back(e.row);
            out.insert(out.end(), blank.begin(), blank.end());
        }
        return true;
    }
};

struct DataTable::Job
{
    Rows                              rows;
    std::unique_ptr<ExpressionEngine> filter;
    std::vector<std::uint32_t>        order;
    bool                              failed = false;   // out of memory
    std::atomic<float>                progress{0.0f};
    std::atomic<bool>                 stop{false};
    std::atomic<bool>                 finished{false};
    std::thread                       thread;

    void run()
    {
        try
        {
            if (!rows.find(order, stop, &progress))
                order.clear();
        }
        catch (const std::bad_alloc&)
        {
            order  = {};
            failed = true;
        }
    }
};

DataTable::DataTable() = default;

DataTable::~DataTable()
{
    stop_job();
    for (const auto& job : stopped_)
        if (job->thread.joinable())
            job->thread.join();
}

void DataTable::set_background(std::function<void()> wake, std::size_t effort)
{
    wake_   = std::move(wake);
    effort_ = effort;
}

// ─── What is shown ───────────────────────────────────────────────────────────

void DataTable::set_source(std::uint64_t source)
{
    columns_.clear();
    all_rows_ = 0;
    row_key_  = 0;
    edition_  = 0;
    first_    = 0;
    axes_     = 0;
    other_x_  = 0;
    texts_    = 0;
    too_many_ = 0;
    if (source == source_)
        return;
    source_ = source;
    same_x_.clear();
    formats_.clear();
    ascending_.clear();
    index_ = {};
}

void DataTable::show_figure(const Figure*          figure,
                            const AxisLinkManager* links,
                            probe::ProbeMode       mode,
                            Clock::time_point      now)
{
    file_         = nullptr;
    file_growing_ = false;
    set_source(figure ? figure->instance_id() << 1 : 0);
    index_.begin_frame();
    checks_left_ = CHECKS;
    checking_    = false;
    if (!figure)
    {
        update_order(now);
        return;
    }

    struct Curve
    {
        const Axes* axes = nullptr;
        TableColumn column;
    };
    std::vector<Curve> curves;
    const auto         all = axes_with_twins(*figure);
    for (const Axes* ax : all)
    {
        const bool right = std::ranges::any_of(all, [&](const Axes* a) { return a->twin() == ax; });
        for (std::size_t i = 0; i < ax->series().size(); ++i)
        {
            const auto& series = ax->series()[i];
            if (!series || !series->visible())
                continue;
            auto column = column_of_series(*series, mode);
            if (!column)
                continue;
            column->title      = series->label().empty() ? "Series " + std::to_string(i + 1)
                                                         : mathtext::to_plain_text(series->label());
            column->where      = mathtext::to_plain_text(ax->title());
            column->right_axis = right;
            column->dates      = axis_is_datetime(ax, ReadoutAxis::Y);
            column->zone       = ax->date_zone();
            column->xscale     = ax->xscale();
            column->yscale     = ax->yscale();
            curves.push_back({ax, std::move(*column)});
        }
    }
    if (curves.empty())
    {
        update_order(now);
        return;
    }

    // The rows: the curve asked for, or the first one with samples.  States often have
    // only those where they change.
    auto rows =
        std::ranges::find(curves, wanted_rows_, [](const Curve& c) { return c.column.key; });
    if (rows == curves.end())
        rows = std::ranges::find_if(curves,
                                    [](const Curve& c)
                                    { return !c.column.x.empty() && !c.column.words; });
    if (rows == curves.end())
        rows = std::ranges::find_if(curves, [](const Curve& c) { return !c.column.x.empty(); });
    if (rows == curves.end())
        rows = curves.begin();
    const Axes&  ax = *rows->axes;
    TableColumn& of = rows->column;
    axes_           = ax.instance_id();
    row_key_        = of.key;
    edition_        = of.edition;
    first_          = of.first;
    all_rows_       = std::min<std::size_t>(of.x.size(), std::numeric_limits<std::uint32_t>::max());

    TableColumn x;
    x.key       = source_ | std::uint64_t{1} << 63;
    x.x         = of.x;
    x.y         = of.x;
    x.x_offset  = of.x_offset;
    x.y_offset  = of.x_offset;
    x.edition   = of.edition;
    x.first     = of.first;
    x.series    = of.series;
    x.ascending = of.ascending;
    x.dates     = axis_is_datetime(&ax, ReadoutAxis::X);
    x.zone      = ax.date_zone();
    // Often only the lowest plot of a column has a label: it says what x is, also for
    // the comparison with the other plots.
    const Axes* named = &ax;
    for (const Curve& c : curves)
        if (named->xlabel().empty() && cursors::same_x(ax, *c.axes, links))
            named = c.axes;
    x.title = mathtext::to_plain_text(named->xlabel());
    if (x.title.empty())
        x.title = "x";
    columns_.push_back(std::move(x));

    for (Curve& c : curves)
    {
        if (!cursors::same_x(ax, *c.axes, links) || !cursors::same_x(*named, *c.axes, links))
            ++other_x_;
        else if (columns_.size() >= MAX_COLUMNS)
            ++too_many_;
        else
            columns_.push_back(std::move(c.column));
    }
    for (std::size_t i = 1; i < columns_.size(); ++i)
        check_same_x(columns_[i]);
    add_names();
    update_order(now);
}

void DataTable::show_file(const std::shared_ptr<const CsvData>& file,
                          int                                   x_column,
                          bool                                  growing,
                          Clock::time_point                     now)
{
    if (file != file_ || x_column != file_x_)
        ++files_;
    file_         = file;
    file_x_       = x_column;
    file_growing_ = growing;
    set_source(file ? files_ << 1 | 1 : 0);
    if (file && (x_column >= static_cast<int>(file->columns.size())))
        x_column = -1;
    if (file)
    {
        row_key_ = source_;
        edition_ = source_;
        first_   = file->rows_before;
        all_rows_ =
            std::min<std::size_t>(file->num_rows, std::numeric_limits<std::uint32_t>::max());
        const auto key = [&](std::size_t c)
        { return source_ << 16 | std::uint64_t{1} << 62 | static_cast<std::uint64_t>(c); };
        const auto add = [&](std::size_t c)
        {
            TableColumn column;
            column.key     = key(c + 1);
            column.title   = file->header(c);
            column.dates   = file->is_datetime(c);
            column.zone    = file->has_zone(c) ? TimeZone::find("UTC") : nullptr;
            column.edition = edition_;
            column.first   = first_;
            column.y       = SampleChunk({}, file->columns[c]);
            column.words   = file->has_states(c) ? &file->column_words[c] : nullptr;
            columns_.push_back(std::move(column));
        };
        if (x_column >= 0)
        {
            add(static_cast<std::size_t>(x_column));
        }
        else
        {
            TableColumn numbers;
            numbers.key     = key(0);
            numbers.title   = "Row";
            numbers.edition = edition_;
            numbers.first   = first_;
            numbers.numbers = true;
            columns_.push_back(std::move(numbers));
        }
        TableColumn& x   = columns_.front();
        x.x              = x.y;
        Ascending& known = ascending_[x.key];
        for (auto i = static_cast<std::size_t>(std::max(known.end, first_) - first_);
             i < x.y.size() && known.holds;
             ++i)
        {
            known.holds = x.y[i] >= known.last;   // false for NaN
            known.last  = x.y[i];
        }
        known.end   = first_ + x.y.size();
        x.ascending = known.holds;
        for (std::size_t c = 0; c < file->columns.size(); ++c)
        {
            if (static_cast<int>(c) == x_column)
                continue;
            if (!file->plottable(c) && !file->has_states(c))
                ++texts_;
            else if (columns_.size() >= MAX_COLUMNS)
                ++too_many_;
            else
                add(c);
        }
        add_names();
    }
    update_order(now);
}

const Axes* DataTable::axes() const
{
    return dynamic_cast<const Axes*>(live_axes(axes_));
}

std::optional<std::size_t> DataTable::column_of(std::uint64_t key) const
{
    const auto it = std::ranges::find(columns_, key, &TableColumn::key);
    if (it == columns_.end())
        return std::nullopt;
    return static_cast<std::size_t>(it - columns_.begin());
}

// The name of a column in a filter is what a formula calls the curve; of two with the
// same one the second gets a number.
void DataTable::add_names()
{
    std::unordered_map<std::string, int> used;
    columns_.front().name = "t";
    for (std::size_t i = 1; i < columns_.size(); ++i)
    {
        std::string name = series_formula_name(columns_[i].title);
        if (name.empty())
            name = "column";
        std::string free = name;
        while (is_taken(free) || used.contains(free))
            free = std::format("{}_{}", name, std::max(2, ++used[name]));
        used.try_emplace(free, 1);
        columns_[i].name = std::move(free);
    }
}

// Compares some more of the x values of @p c with those of the rows.
void DataTable::check_same_x(TableColumn& c)
{
    constexpr std::size_t PIECE = 4096;
    if (c.key == row_key_)
        return;
    const TableColumn&  rows  = columns_.front();
    const std::uint64_t shift = c.first - rows.first;
    SameX&              s     = same_x_[c.key];
    if (s.rows_edition != rows.edition || s.edition != c.edition || s.shift != shift)
        s = {rows.edition, c.edition, shift, rows.first, false};
    const std::size_t n           = std::min(rows.x.size(), c.x.size());
    std::size_t       at          = std::max(s.checked, rows.first) - rows.first;
    const bool        same_offset = rows.x_offset == c.x_offset;
    while (!s.differ && at < n && checks_left_ > 0)
    {
        const std::size_t end  = std::min(n, at + PIECE);
        std::size_t       cost = PIECE / 16;
        if (!same_offset || !same_memory(rows.x, c.x, at, end))
        {
            cost = PIECE;
            for (std::size_t i = at; i < end && !s.differ; ++i)
            {
                const double a    = rows.x[i];
                const double b    = c.x[i];
                const bool   same = same_offset ? a == b : rows.x_offset + a == c.x_offset + b;
                s.differ          = !same && !(std::isnan(a) && std::isnan(b));
            }
        }
        checks_left_ -= std::min(checks_left_, cost);
        at = end;
    }
    s.checked = rows.first + at;
    c.settled = s.differ || at >= n;
    c.same_x  = c.settled && !s.differ;
    checking_ = checking_ || !c.settled;
}

std::vector<std::size_t> DataTable::row_choices() const
{
    std::vector<std::size_t> choices;
    if (file_)
        return choices;
    for (std::size_t i = 1; i < columns_.size(); ++i)
        if (columns_[i].key == row_key_ || (columns_[i].settled && !columns_[i].same_x))
            choices.push_back(i);
    if (choices.size() < 2)
        choices.clear();
    return choices;
}

// ─── Rows ────────────────────────────────────────────────────────────────────

std::size_t DataTable::sample_of(std::size_t row) const
{
    const std::size_t at = reversed_ ? rows() - 1 - row : row;
    return ordered_ ? order_[at] : at;
}

std::optional<std::size_t> DataTable::row_of(std::uint64_t id) const
{
    if (id < first_ || id - first_ >= all_rows_)
        return std::nullopt;
    std::size_t at = static_cast<std::size_t>(id - first_);
    if (ordered_)
    {
        const auto sample = static_cast<std::uint32_t>(at);
        auto       it     = order_.begin();
        if (order_by_column_)
        {
            // Asked for in every frame, mostly for the same one.
            if (found_id_ != id || found_version_ != order_version_ || !found_row_)
            {
                it             = std::ranges::find(order_, sample);
                found_id_      = id;
                found_version_ = order_version_;
                found_row_     = it == order_.end() ? order_.size()
                                                    : static_cast<std::size_t>(it - order_.begin());
            }
            it = order_.begin() + static_cast<std::ptrdiff_t>(std::min(*found_row_, order_.size()));
        }
        else
        {
            it = std::ranges::lower_bound(order_, sample);
        }
        if (it == order_.end() || *it != sample)
            return std::nullopt;
        at = static_cast<std::size_t>(it - order_.begin());
    }
    return reversed_ ? rows() - 1 - at : at;
}

double DataTable::x_of(std::size_t row) const
{
    return read(sample_of(row), 0).value;
}

namespace
{

// Of [0, n), whose x (at(i)) ascend, the one nearest to @p x.
template <typename At>
std::size_t nearest_of(std::size_t n, double x, At&& at)
{
    std::size_t lo = 0;
    std::size_t hi = n;
    while (lo < hi)
    {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (at(mid) < x)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == n || (lo > 0 && x - at(lo - 1) <= at(lo) - x))
        --lo;
    return lo;
}

// The same when they are in no order; nothing when none is finite.
template <typename At>
std::optional<std::size_t> nearest_scan(std::size_t n, double x, At&& at)
{
    std::optional<std::size_t> nearest;
    double                     best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < n; ++i)
    {
        const double d = std::abs(at(i) - x);
        if (d < best)
        {
            best    = d;
            nearest = i;
        }
    }
    return nearest;
}

}   // namespace

std::optional<std::size_t> DataTable::row_at(double x) const
{
    if (all_rows_ == 0 || std::isnan(x))
        return std::nullopt;
    const auto                 at = [this](std::size_t sample) { return read(sample, 0).value; };
    std::optional<std::size_t> sample;
    if (columns_.front().ascending)
    {
        if (x < at(0) || x > at(all_rows_ - 1))
            return std::nullopt;
        sample = nearest_of(all_rows_, x, at);
    }
    else if (all_rows_ <= MAX_SCAN)
    {
        sample = nearest_scan(all_rows_, x, at);
    }
    return sample ? row_of(first_ + *sample) : std::nullopt;
}

std::optional<std::size_t> DataTable::nearest_row(double x) const
{
    const std::size_t n = rows();
    if (n == 0 || std::isnan(x))
        return std::nullopt;
    const auto at = [this](std::size_t i) { return read(ordered_ ? order_[i] : i, 0).value; };
    std::optional<std::size_t> found;
    if (columns_.front().ascending && !(ordered_ && order_by_column_))
        found = nearest_of(n, x, at);
    else
        found = nearest_scan(n, x, at);
    if (found && reversed_)
        found = n - 1 - *found;
    return found;
}

TableCell DataTable::read(std::size_t sample, std::size_t column) const
{
    const TableColumn& c = columns_[column];
    if (c.numbers)
        return sample_cell(static_cast<double>(c.first + sample), 0.0);
    if (c.same_x && sample >= c.y.size())
        return {};
    if (c.same_x)
        return c.words ? word_cell(c.y[sample], c.words->size())
                       : sample_cell(c.y[sample], c.y_offset);
    const double at_x = read(sample, 0).value;
    if (c.cloud || !std::isfinite(at_x))
        return {};
    if (c.ascending)
        return Reader(c).read(sample, at_x);
    if (c.words)
    {
        // Which samples it had there is not looked for.
        const StateRun* run = static_cast<const StateSeries*>(c.series)->run_at(at_x);
        return run ? word_cell(run->state, c.words->size(), CellKind::Held) : TableCell{};
    }
    const double            lx = at_x - c.x_offset;
    const probe::ProbeScale scale{c.xscale, c.yscale, c.x_offset, c.y_offset};
    const auto              s = std::min(c.x.size(), c.y.size()) >= probe::XIndex::MIN_SAMPLES
                                    ? index_.at(*c.series, c.x, c.y, lx, c.mode, scale, 0.0)
                                    : probe::sample_unsorted_at_x(c.x, c.y, lx, c.mode, scale);
    return cell_of(s, at_x, c.x, c.y, c.x_offset, c.y_offset);
}

TableCell DataTable::cell(std::size_t row, std::size_t column) const
{
    return read(sample_of(row), column);
}

// How the samples of a column are written: found once, and again when the curve is
// another one or much longer.
const DataTable::Format& DataTable::format_of(std::size_t column) const
{
    constexpr std::size_t LOOKED_AT = 500;   // times at the start, and as many all over
    const TableColumn&    c         = columns_[column];
    Format&               f         = formats_[c.key];
    const std::size_t     n         = c.y.size();
    if (f.samples > 0 && f.edition == c.edition && f.how.offset == c.y_offset && n < 2 * f.samples
        && f.how.doubles == c.y.has_doubles() && f.how.zone == c.zone)
        return f;
    f          = {};
    f.edition  = c.edition;
    f.samples  = n;
    f.how.zone = c.zone;
    if (c.dates)
    {
        f.how.offset  = c.y_offset;
        f.how.doubles = c.y.has_doubles();
        bool any      = false;
        bool days     = true;
        for (std::size_t k = 0; k < 2 * LOOKED_AT; ++k)
        {
            const std::size_t i = k < LOOKED_AT ? k : (k - LOOKED_AT) * (n / LOOKED_AT);
            if (i >= n || !std::isfinite(c.y[i]))
                continue;
            const double t = c.y_offset + c.y[i];
            any            = true;
            days           = days && is_midnight(t, c.zone) && !is_time_of_day(t);
            f.digits       = std::max(f.digits, second_digits(t));
        }
        f.days = any && days;
        if (any && c.zone)
        {
            f.lowest  = std::numeric_limits<double>::infinity();
            f.highest = -f.lowest;
            for (std::size_t i = 0; i < n; ++i)
                if (std::isfinite(c.y[i]))
                {
                    f.lowest  = std::min(f.lowest, c.y_offset + c.y[i]);
                    f.highest = std::max(f.highest, c.y_offset + c.y[i]);
                }
        }
    }
    else if (column == 0 && c.ascending && n > 1 && !c.y.has_doubles())
    {
        // The largest is at an end: no need to look at all.
        const float ends[] = {static_cast<float>(c.y[0]), static_cast<float>(c.y[n - 1])};
        f.how              = export_format_for_column(c.y_offset, std::span<const float>(ends));
    }
    else
    {
        f.how = export_format_for_column(c.y_offset, c.y);
    }
    return f;
}

std::string DataTable::zone_text(std::size_t column) const
{
    const TableColumn& c = columns_[column];
    if (!c.dates || !c.zone || c.y.empty())
        return {};
    double low  = c.y_offset + c.y[0];
    double high = c.y_offset + c.y[c.y.size() - 1];
    if (column != 0 || !c.ascending)
    {
        const Format& f = format_of(column);
        low             = f.lowest;
        high            = f.highest;
    }
    // Times of day without a date have no zone.
    return !(low <= high) || is_time_of_day(high) ? std::string() : c.zone->label(low, high);
}

std::string DataTable::heading(std::size_t column) const
{
    const std::string zone = zone_text(column);
    return columns_[column].title + (zone.empty() ? "" : " (" + zone + ")");
}

std::string DataTable::text(std::size_t row, std::size_t column) const
{
    return text(cell(row, column), column);
}

std::string DataTable::text(const TableCell& cell, std::size_t column) const
{
    if (cell.kind == CellKind::Blank)
        return {};
    const TableColumn& c = columns_[column];
    if (c.numbers)
        return std::format("{:.0f}", cell.value);
    if (c.words)
        return in_one_cell((*c.words)[static_cast<std::size_t>(cell.value)]);
    const Format& f = format_of(column);
    if (c.dates)
    {
        // One time may have more digits than those that were looked at.
        const int digits = cell.kind == CellKind::Interpolated
                               ? std::max(f.digits, 3)
                               : std::max(f.digits, second_digits(cell.value));
        return format_datetime_readout(
            cell.value,
            f.days && is_midnight(cell.value, c.zone) ? DAY : std::pow(10.0, -digits),
            c.zone);
    }
    if (cell.kind != CellKind::Interpolated)
        return format_export_value(cell.stored, f.how);
    return cell.step > 0.0 ? between_text(cell.value, cell.step)
                           : format_export_value(cell.stored, f.how);
}

// ─── Sort and filter ─────────────────────────────────────────────────────────

// Finds the columns of the filter.  False without one, and when it has an error.
bool DataTable::compile_filter()
{
    filter_error_.clear();
    filter_columns_.clear();
    const std::string text(trimmed(filter_));
    if (text.empty() || columns_.empty())
        return false;
    if (!engine_ || compiled_ != text)
    {
        engine_           = std::make_unique<ExpressionEngine>();
        compiled_         = text;
        const auto result = engine_->compile(text, {.plain_names = true, .state_names = true});
        compile_error_    = result.ok ? "" : result.error;
    }
    if (!engine_->is_compiled() || !compile_error_.empty())
    {
        filter_error_ = compile_error_;
        return false;
    }
    for (const std::string& variable : engine_->variables())
    {
        std::string_view name = variable;
        if (name == "i")
        {
            filter_columns_.push_back(ROW_NUMBER);
            continue;
        }
        if (name == "t" || name == "x")
        {
            filter_columns_.push_back(0);
            continue;
        }
        const bool as_label = name.starts_with('$');
        if (as_label)
            name.remove_prefix(1);
        std::vector<std::size_t> found;
        const auto               find = [&](auto&& matches)
        {
            for (std::size_t c = 0; c < columns_.size() && found.size() < 2; ++c)
                if (matches(columns_[c]))
                    found.push_back(c);
        };
        find([&](const TableColumn& c) { return (as_label ? c.title : c.name) == name; });
        if (found.empty() && !as_label)
            find(
                [&](const TableColumn& c) {
                    return c.name.ends_with(name) && c.name[c.name.size() - name.size() - 1] == '_';
                });
        if (found.empty() && series_formula_name(columns_.front().title) == name)
            found.push_back(0);
        if (found.size() == 1)
        {
            filter_columns_.push_back(found.front());
            continue;
        }
        if (found.size() > 1)
        {
            filter_error_ = std::format("{} can be {} or {}",
                                        name,
                                        columns_[found[0]].name,
                                        columns_[found[1]].name);
        }
        else
        {
            constexpr std::size_t SHOWN = 6;
            std::string           names = "t";
            for (std::size_t c = 1; c < std::min(columns_.size(), SHOWN); ++c)
                names += ", " + columns_[c].name;
            filter_error_ = std::format("There is no column {}. The columns are {}{}",
                                        name,
                                        names,
                                        columns_.size() > SHOWN ? ", ..." : "");
        }
        filter_columns_.clear();
        return false;
    }
    filter_error_ = in_one_cell(bind_words(*engine_));
    if (!filter_error_.empty())
        filter_columns_.clear();
    return filter_error_.empty();
}

std::string DataTable::bind_words(ExpressionEngine& engine) const
{
    return bind_states(engine,
                       [this](std::size_t variable)
                       {
                           const std::size_t c = filter_columns_[variable];
                           return c == ROW_NUMBER ? nullptr : columns_[c].words;
                       });
}

// The columns that decide the order, as they are now.
DataTable::Rows DataTable::rows_to_order(bool                       filtered,
                                         std::optional<std::size_t> sort_column) const
{
    Rows       rows;
    const auto add = [&](std::size_t column)
    {
        rows.columns.emplace_back(columns_[column]);
        rows.from.push_back(column);
    };
    add(0);
    rows.filtered = filtered;
    if (filtered)
    {
        for (const std::size_t c : filter_columns_)
        {
            const auto place = std::ranges::find(rows.from, c);
            rows.variables.push_back(
                c == ROW_NUMBER ? c : static_cast<std::size_t>(place - rows.from.begin()));
            if (c != ROW_NUMBER && place == rows.from.end())
                add(c);
        }
    }
    if (sort_column)
    {
        add(*sort_column);
        if (const auto* words = columns_[*sort_column].words)
            rows.places = places_of(*words);
        rows.sorted     = true;
        rows.descending = sort_ && sort_->descending;
    }
    rows.first   = first_;
    rows.end     = all_rows_;
    rows.seconds = file_ ? 1.0 : spectrum_seconds_per_unit(x_time_unit(axes()));
    return rows;
}

void DataTable::show_all()
{
    if (!ordered_)
        return;
    ordered_ = false;
    order_   = {};
    order_key_.clear();
    order_counts_.clear();
    ++order_version_;
}

void DataTable::update_order(Clock::time_point now)
{
    reap(now);
    job_waits_           = false;
    const bool filtered  = compile_filter();
    const auto by        = sort_ ? column_of(sort_->key) : std::nullopt;
    const bool by_x      = by && *by == 0 && columns_.front().ascending;
    const bool reversed  = by_x && sort_->descending;
    const auto by_column = by_x ? std::nullopt : by;
    if (reversed != reversed_)
    {
        reversed_ = reversed;
        ++order_version_;
    }
    if (!filtered && !by_column)
    {
        stop_job();
        show_all();
        return;
    }

    // What the order depends on, the number of samples aside.
    std::vector<std::uint64_t> key{row_key_, edition_};
    std::vector<std::uint64_t> counts{first_, all_rows_};
    if (filtered)
    {
        add_bits(key, filter_columns_.size());
        for (const char c : compiled_)
            add_bits(key, static_cast<unsigned char>(c));
    }
    if (by_column)
        add_bits(key, 1, sort_->descending);
    bool       settled = true;
    const auto depend  = [&](std::size_t column)
    {
        if (column == ROW_NUMBER)
            return;
        const TableColumn& c = columns_[column];
        settled              = settled && c.settled;
        add_bits(key,
                 c.key,
                 c.edition,
                 c.cloud,
                 c.mode,
                 c.xscale,
                 c.yscale,
                 c.x_offset,
                 c.y_offset);
        add_bits(counts, c.first, c.y.size());
    };
    depend(0);
    std::ranges::for_each(filter_columns_, depend);
    if (by_column)
        depend(*by_column);

    if (ordered_
        && (order_key_[0] != row_key_ || order_key_[1] != edition_ || first_ < order_first_))
        show_all();   // it is of other rows
    if (key == failed_key_)
    {
        stop_job();
        show_all();
        filter_error_ = "There is not enough memory to sort or filter so many rows";
        return;
    }
    if (ordered_ && first_ > order_first_)
    {
        // Older samples are gone.
        const auto gone = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(first_ - order_first_,
                                    std::numeric_limits<std::uint32_t>::max()));
        std::erase_if(order_, [&](std::uint32_t s) { return s < gone; });
        for (std::uint32_t& s : order_)
            s -= gone;
        order_settled_ -= std::min<std::size_t>(order_settled_, gone);
        order_first_ = first_;
        ++order_version_;
    }

    if (ordered_ && order_key_ == key)
    {
        if (job_ && job_key_ != key)
            stop_job();
        if (counts == order_counts_ || job_)
            return;
        if (!by_column && settled && filter_new_rows())
        {
            order_counts_ = std::move(counts);
            return;
        }
        if (now < next_job_)
        {
            job_waits_ = true;
            return;
        }
    }
    else if (job_ && job_key_ == key)
    {
        return;
    }
    stop_job();
    if (!settled)
    {
        job_waits_ = true;   // the columns are still compared
        return;
    }
    start_job(rows_to_order(filtered, by_column), std::move(key), std::move(counts), now);
}

// Adds the samples that came since; false when a new job has to do it.
bool DataTable::filter_new_rows()
{
    if (engine_->is_stateful())
        return false;
    Rows rows   = rows_to_order(true, std::nullopt);
    rows.begin  = std::min(order_settled_, all_rows_);
    rows.filter = engine_.get();
    if (std::ranges::any_of(rows.columns, &Reader::unordered) || (wake_ && rows.cost() > effort_))
        return false;
    const auto from = static_cast<std::uint32_t>(rows.begin);
    order_.erase(std::ranges::lower_bound(order_, from), order_.end());
    rows.find(order_, std::atomic<bool>{false}, nullptr);
    settle(rows);
    return true;
}

// Other curves may still get samples at the x of the last rows.
void DataTable::settle(const Rows& rows)
{
    order_settled_       = rows.end;
    const TableColumn& x = columns_.front();
    for (const Reader& r : rows.columns)
    {
        std::size_t known = rows.end;
        if (r.numbers || r.cloud)
            continue;
        if (r.same_x)
            known = r.y.size();
        else if (r.x.empty() || !x.ascending)
            known = 0;
        else   // counted from the first sample when the rows were made
            known = static_cast<std::size_t>(first_ - rows.first)
                    + x.y.lower_bound(r.x_offset + r.x[r.x.size() - 1] - x.y_offset);
        order_settled_ = std::min(order_settled_, known);
    }
}

void DataTable::start_job(Rows                       rows,
                          std::vector<std::uint64_t> key,
                          std::vector<std::uint64_t> counts,
                          Clock::time_point          now)
{
    job_         = std::make_unique<Job>();
    job_key_     = std::move(key);
    job_counts_  = std::move(counts);
    job_started_ = now;
    Job& job     = *job_;
    job.rows     = std::move(rows);
    if (job.rows.filtered)
    {
        job.filter = std::make_unique<ExpressionEngine>();
        job.filter->compile(compiled_, {.plain_names = true, .state_names = true});
        bind_words(*job.filter);
        job.rows.filter = job.filter.get();
    }
    if (wake_ && job.rows.cost() > effort_)
    {
        // The worker reads copies, which share their memory with the series.
        for (std::size_t i = 0; i < job.rows.columns.size(); ++i)
        {
            const std::size_t column = job.rows.from[i];
            if (file_growing_)
                copy_rows(job.rows.columns[i]);
            else if (file_)
                job.rows.columns[i].keep = file_;
            else
                keep_samples(job.rows.columns[i], *columns_[column].series, column == 0);
        }
        try
        {
            job.thread = std::thread(
                [&job, wake = wake_]
                {
                    job.run();
                    job.finished.store(true, std::memory_order_release);
                    wake();
                });
            return;
        }
        catch (const std::system_error&)
        {
            // No thread to be had: do it here.
        }
    }
    job.run();
    take_result(job, now);
    job_.reset();
}

void DataTable::take_result(Job& job, Clock::time_point now)
{
    if (job.failed)
    {
        failed_key_ = job_key_;
        return;
    }
    failed_key_.clear();
    const bool changed = !ordered_ || order_key_ != job_key_ || job.rows.sorted;
    ordered_           = true;
    order_by_column_   = job.rows.sorted;
    order_             = std::move(job.order);
    order_first_       = job.rows.first;
    order_key_         = job_key_;
    order_counts_      = job_counts_;
    settle(job.rows);
    if (changed)
        ++order_version_;
    // While samples keep coming: a quarter of the time at most, once a second.
    next_job_ = now + std::max<Clock::duration>(std::chrono::seconds(1), 3 * (now - job_started_));
}

// Nobody waits for the job any more: it ends soon, and reap() then takes it away.
void DataTable::stop_job()
{
    if (!job_)
        return;
    job_->stop.store(true, std::memory_order_relaxed);
    stopped_.push_back(std::move(job_));
}

void DataTable::reap(Clock::time_point now)
{
    // On this thread, as the copies of the columns have to be.
    std::erase_if(stopped_,
                  [](const std::unique_ptr<Job>& job)
                  {
                      if (!job->finished.load(std::memory_order_acquire))
                          return false;
                      job->thread.join();
                      return true;
                  });
    if (!job_ || !job_->finished.load(std::memory_order_acquire))
        return;
    job_->thread.join();
    if (job_key_[0] == row_key_ && job_key_[1] == edition_ && job_->rows.first <= first_)
        take_result(*job_, now);
    job_.reset();
}

double DataTable::progress() const
{
    return job_ ? job_->progress.load(std::memory_order_relaxed) : 0.0;
}

bool DataTable::wants_frame() const
{
    return checking_ || job_waits_ || index_.incomplete()
           || (job_ && job_->finished.load(std::memory_order_acquire));
}

// ─── Of some cells ───────────────────────────────────────────────────────────

const CellSummary& DataTable::summarize(const CellRange& range, std::chrono::microseconds budget)
{
    std::vector<std::uint64_t> key{row_key_, edition_, first_, order_version_};
    for (const std::size_t c : range.columns)
        if (c < columns_.size())
            add_bits(key, columns_[c].key, columns_[c].edition, columns_[c].same_x);
    if (range != summary_range_ || key != summary_key_)
    {
        summary_range_ = range;
        summary_key_   = std::move(key);
        summary_at_    = 0;
        summary_lost_  = 0.0;
        summary_       = {};
        for (const std::size_t c : range.columns)
            if (c != 0 && c < columns_.size() && !columns_[c].words)
                summary_.columns.push_back(c);
        if (summary_.columns.empty()
            && std::ranges::find(range.columns, std::size_t{0}) != range.columns.end()
            && !columns_.empty())
            summary_.columns.push_back(0);
    }
    const std::size_t last  = std::min(range.last_row + 1, rows());
    const std::size_t count = last > range.first_row ? last - range.first_row : 0;
    const std::size_t cells = count * summary_.columns.size();
    if (summary_at_ >= cells)
    {
        summary_.done = 1.0;
        return summary_;
    }
    if (summary_.complete())
        return summary_;

    const auto end = Clock::now() + budget;
    while (summary_at_ < cells)
    {
        const std::size_t  column = summary_.columns[summary_at_ / count];
        const std::size_t  from   = summary_at_ % count;
        const std::size_t  to     = std::min(count, from + 2048);
        const TableColumn& c      = columns_[column];
        Reader             reader(c);
        const bool         ordinary = c.same_x || c.ascending;
        for (std::size_t r = from; r < to; ++r)
        {
            const std::size_t sample = sample_of(range.first_row + r);
            const double      v =
                ordinary ? reader.read(sample, c.same_x ? NONE : read(sample, 0).value).value
                              : read(sample, column).value;
            if (!std::isfinite(v))
                continue;
            ++summary_.count;
            summary_.min = std::min(summary_.min, v);
            summary_.max = std::max(summary_.max, v);
            // Neumaier's sum: long columns of small values lose nothing.
            const double sum = summary_.sum + v;
            summary_lost_ += std::abs(summary_.sum) >= std::abs(v) ? (summary_.sum - sum) + v
                                                                   : (v - sum) + summary_.sum;
            summary_.sum = sum;
        }
        summary_at_ += to - from;
        if (Clock::now() >= end)
            break;
    }
    if (summary_at_ >= cells)
    {
        summary_.sum += summary_lost_;
        summary_.done = 1.0;
    }
    else
    {
        summary_.done = static_cast<double>(summary_at_) / static_cast<double>(cells);
    }
    return summary_;
}

std::optional<std::string> DataTable::tsv(const CellRange& range,
                                          bool             header,
                                          std::size_t      max_bytes) const
{
    std::string out;
    if (header)
    {
        for (std::size_t k = 0; k < range.columns.size(); ++k)
        {
            if (k > 0)
                out += '\t';
            out += in_one_cell(heading(range.columns[k]));
        }
        out += '\n';
    }
    const std::size_t last = std::min(range.last_row + 1, rows());
    for (std::size_t r = range.first_row; r < last; ++r)
    {
        for (std::size_t k = 0; k < range.columns.size(); ++k)
        {
            if (k > 0)
                out += '\t';
            out += text(r, range.columns[k]);
        }
        out += '\n';
        if (out.size() > max_bytes)
            return std::nullopt;
    }
    return out;
}

std::optional<double> DataTable::parse_x(std::string_view text) const
{
    text = trimmed(text);
    if (text.empty() || columns_.empty())
        return std::nullopt;
    const std::string s(text);
    char*             end    = nullptr;
    const double      number = std::strtod(s.c_str(), &end);
    if (end == s.c_str() + s.size())
        return std::isfinite(number) ? std::optional(number) : std::nullopt;

    // The dates that a CSV file may have.
    const Axes*  ax     = axes();
    const double origin = ax && !columns_.front().dates ? ax->xaxis_time_origin() : 0.0;
    if (!columns_.front().dates && origin == 0.0)
        return std::nullopt;
    const CsvData cell = parse_csv_text(s,
                                        nullptr,
                                        nullptr,
                                        {.header_line = CsvOptions::NO_HEADER, .separator = '\t'});
    if (cell.num_rows != 1 || cell.num_cols != 1 || !cell.is_datetime(0)
        || !std::isfinite(cell.columns[0][0]))
        return std::nullopt;
    double                t    = cell.columns[0][0];
    const TimeZone* const zone = ax ? ax->date_zone() : columns_.front().zone;
    const auto            at   = [&](double wall) { return zone ? zone->from_wall(wall) : wall; };
    if (!is_time_of_day(t))
        return (cell.has_zone(0) ? t : at(t)) - origin;
    if (all_rows_ > 0)
    {
        // On the day of the first sample, or the next one.
        const double first = origin + read(0, 0).value;
        const double last  = origin + read(all_rows_ - 1, 0).value;
        if (std::isfinite(first) && !is_time_of_day(first))
        {
            const double day = std::floor((zone ? zone->to_wall(first) : first) / DAY) * DAY;
            const double on  = at(day + t);
            t                = on < first && at(day + t + DAY) <= last ? at(day + t + DAY) : on;
        }
    }
    return t - origin;
}

}   // namespace spectra::ui
