#include "ui/workspace/csv_follow.hpp"

#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <numeric>
#include <set>
#include <unordered_map>
#include <utility>

#include "core/axis_scale.hpp"
#include "core/data_binding.hpp"
#include "core/series_columns.hpp"
#include "core/state_slots.hpp"
#include "core/stored_samples.hpp"
#include "ui/commands/transform_steps.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/workspace/binding_resolver.hpp"

namespace spectra
{

namespace
{

constexpr std::string_view CSV_SCHEME = "csv://";

// Steps over more rows than this would be felt.
constexpr size_t ROWS_AT_ONCE = 100'000;

std::string path_key(const std::string& path)
{
    return std::filesystem::path(path).generic_string();
}

// f(axes, series) for every curve from a CSV file.
template <typename F>
void for_each_csv_series(Figure& figure, F&& f)
{
    const auto in_axes = [&](Axes* axes)
    {
        if (!axes)
            return;
        for (const auto& series : axes->series())
            if (series && series->data_binding().starts_with(CSV_SCHEME))
                f(*axes, *series);
    };
    for (const auto& axes : figure.axes())
    {
        in_axes(axes.get());
        in_axes(axes ? axes->twin() : nullptr);
    }
}

// Live windows are those of the axes whose x a twin shares.
Axes& view_axes(Axes& axes)
{
    return axes.is_twin() ? *axes.twin_host() : axes;
}

bool has_topic(const Axes& axes)
{
    const auto on = [](const Axes& a)
    {
        return std::ranges::any_of(a.series(),
                                   [](const auto& s)
                                   { return s && s->data_binding().starts_with("topic://"); });
    };
    return on(axes) || (axes.twin() && on(*axes.twin()));
}

struct Samples
{
    std::vector<double> x{};
    std::vector<double> y{};
    // Of a state series, whose y are indices of these: those it has, then new ones.
    std::vector<std::string> states{};
};

// The y values that `rows` gave, as the states of `series`.
void name_states(const CsvData&     rows,
                 const DataBinding& binding,
                 const StateSeries& series,
                 Samples&           samples)
{
    constexpr double NONE = std::numeric_limits<double>::quiet_NaN();
    samples.states        = series.state_names();
    std::unordered_map<std::string, double> index;
    for (const std::string& name : samples.states)
        index.emplace(name, static_cast<double>(index.size()));
    const auto index_of = [&](const std::string& name)
    {
        if (name.empty())
            return NONE;
        const auto [it, is_new] = index.emplace(name, static_cast<double>(index.size()));
        if (is_new)
            samples.states.push_back(name);
        return it->second;
    };
    const std::vector<std::string>* const words = csv_binding_words(rows, binding);

    double last  = NONE;
    double state = NONE;
    for (double& v : samples.y)
    {
        if (v != last)
        {
            last  = v;
            state = std::isnan(v) ? NONE
                    : words       ? index_of((*words)[static_cast<size_t>(v)])
                                  : index_of(detail::number_state_name(v));
        }
        v = state;
    }
}

// The samples that a curve has, or would have, of `rows`: like resolving its binding,
// but on the time base that the first x of the whole file (`first_x`) gives the axes.
std::optional<Samples> samples_of(const CsvData&         rows,
                                  const DataBinding&     binding,
                                  const Axes&            axes,
                                  const Series&          series,
                                  std::optional<double>& first_x)
{
    Samples     out;
    const auto* states = dynamic_cast<const StateSeries*>(&series);
    if (!csv_binding_samples(rows, binding, nullptr, out.x, out.y, states != nullptr).empty())
        return std::nullopt;
    if (states)
        name_states(rows, binding, *states, out);
    std::vector<double>& x = out.x;
    if (binding.x_field.empty() && binding.x_formula.empty())
        return out;
    if (!first_x)
    {
        const auto first = std::ranges::find_if(x, [](double v) { return std::isfinite(v); });
        if (first != x.end())
            first_x = *first;
        to_axis_time(axes, x);
        return out;
    }
    x.insert(x.begin(), *first_x);
    to_axis_time(axes, x);
    x.erase(x.begin());
    return out;
}

// All samples of a curve.
void set_all(Series&                  series,
             std::span<const double>  x,
             std::span<const double>  y,
             std::vector<std::string> states)
{
    auto* strip = dynamic_cast<StateSeries*>(&series);
    if (!strip)
    {
        set_samples(series, x, y);
        return;
    }
    // Without the states that none of them has.
    std::vector<double> index(states.size(), -1.0);
    for (const double state : y)
        if (!std::isnan(state))
            index[static_cast<size_t>(state)] = 0.0;
    std::vector<std::string> used;
    for (size_t i = 0; i < states.size(); ++i)
        if (index[i] == 0.0)
        {
            index[i] = static_cast<double>(used.size());
            used.push_back(std::move(states[i]));
        }
    std::vector<double> now(y.begin(), y.end());
    for (double& state : now)
        if (!std::isnan(state))
            state = index[static_cast<size_t>(state)];
    strip->set_data(x, now, std::move(used));
}

// The samples of a series, x without its time shift: as the file has them.
struct Shown
{
    explicit Shown(const Series& s)
        : x(detail::stored_x(s)), y(detail::stored_y(s)),
          x_offset(detail::StoredSamples::source_x_offset(s)), y_offset(s.y_offset())
    {
        if (const auto* strip = dynamic_cast<const StateSeries*>(&s))
        {
            x = data::SampleView(strip->columns().x());
            y = data::SampleView(strip->columns().y());
        }
    }

    size_t size() const { return std::min(x.size(), y.size()); }

    static bool same(double a, double b, double offset)
    {
        if (std::isnan(a) || std::isnan(b))
            return std::isnan(a) && std::isnan(b);
        // What adding and taking away the offset may cost.
        return a == b
               || std::abs(a - b) <= 1e-14 * std::max({std::abs(a), std::abs(b), std::abs(offset)});
    }
    bool same_x(size_t i, double value) const { return same(x[i] + x_offset, value, x_offset); }
    bool same_y(size_t i, double value) const { return same(y[i] + y_offset, value, y_offset); }

    data::SampleView x;
    data::SampleView y;
    double           x_offset;
    double           y_offset;
};

// How many samples of `shown` are the rows from `at` on.  Not `exactly`: x has to be
// theirs, and most of y (points may have been edited).
size_t same_rows(const Shown&            shown,
                 std::span<const double> x,
                 std::span<const double> y,
                 size_t                  at,
                 bool                    exactly)
{
    const size_t most  = std::min(shown.size(), x.size() - at);
    size_t       other = 0;
    for (size_t i = 0; i < most; ++i)
    {
        if (!shown.same_x(i, x[at + i]))
            return i;
        if (!shown.same_y(i, y[at + i]) && (exactly || ++other > most / 2))
            return i;
    }
    return most;
}

// The rows in the order that csv_sorted_by() gives them.
std::vector<size_t> order_by(std::span<const double> x)
{
    std::vector<size_t> order(x.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::ranges::stable_sort(order,
                             [&](size_t a, size_t b)
                             {
                                 const bool fa = std::isfinite(x[a]);
                                 const bool fb = std::isfinite(x[b]);
                                 return fa != fb ? fa : fa && x[a] < x[b];
                             });
    return order;
}

std::vector<double> in_order(std::span<const double> values, std::span<const size_t> order)
{
    std::vector<double> out(order.size());
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = values[order[i]];
    return out;
}

// Whether x never goes back, from `last` on, which becomes the last one.
bool goes_forward(std::span<const double> x, double& last)
{
    for (const double v : x)
    {
        if (!std::isfinite(v))
            continue;
        if (v < last)
            return false;
        last = v;
    }
    return true;
}

}   // namespace

CsvFollow::CsvFollow(Host host, std::chrono::milliseconds every)
    : host_(std::move(host)), watch_(host_.wake, every)
{
}

CsvFollow::~CsvFollow() = default;

// ─── Which files ────────────────────────────────────────────────────────────

void CsvFollow::follow(const std::string& path, std::shared_ptr<CsvStream> stream)
{
    File& file = files_[path_key(path)];
    if (file.followed)
        return;
    watch_.stop(std::exchange(file.id, 0));
    file          = File{};
    file.followed = true;
    file.stream   = std::move(stream);
    look_         = true;
}

void CsvFollow::unfollow(const std::string& path)
{
    const auto it = files_.find(path_key(path));
    if (it == files_.end() || !it->second.followed)
        return;
    for (const auto& [read, tail] : it->second.tails)
        watch_.stop(tail.id);
    it->second = File{};
    look_      = true;
}

bool CsvFollow::follows(const std::string& path) const
{
    const auto it = files_.find(path_key(path));
    return it != files_.end() && it->second.followed;
}

void CsvFollow::follow_later(const std::vector<std::string>& sources)
{
    later_.insert(later_.end(), sources.begin(), sources.end());
    look_ = true;
}

void CsvFollow::read_again(const std::string& path)
{
    const auto it = files_.find(path_key(path));
    if (it == files_.end() || it->second.followed)
        return;
    watch_.stop(std::exchange(it->second.id, 0));
    look_ = true;
}

std::vector<std::string> CsvFollow::files_in(const std::vector<const Figure*>& figures)
{
    std::set<std::string> found;
    for (const Place& place : places())
        if (std::ranges::find(figures, place.figure) != figures.end())
            found.insert(place.path);
    return {found.begin(), found.end()};
}

std::shared_ptr<const CsvData> CsvFollow::rows_of(const std::string& path,
                                                  const CsvOptions&  options) const
{
    const auto it = files_.find(path_key(path));
    if (it == files_.end())
        return nullptr;
    const auto tail = it->second.tails.find(csv_options_text(options));
    return tail == it->second.tails.end() ? nullptr : tail->second.all;
}

bool CsvFollow::follows_any() const
{
    return std::ranges::any_of(files_, [](const auto& item) { return item.second.followed; });
}

// Changes when a curve comes, goes, moves or gets other samples.
std::uint64_t CsvFollow::signature() const
{
    std::uint64_t sum = 0;
    const auto    add = [&](std::uint64_t v)
    { sum = (sum ^ (v + 0x9e3779b97f4a7c15ULL + (sum << 6) + (sum >> 2))) * 1099511628211ULL; };
    for (Figure* figure : host_.figures())
        for_each_csv_series(*figure,
                            [&](const Axes& axes, const Series& series)
                            {
                                add(axes.instance_id());
                                add(series.instance_id());
                                add(series.data_revision());
                                add(std::hash<std::string>{}(series.data_binding()));
                            });
    return sum;
}

std::vector<CsvFollow::Place> CsvFollow::places()
{
    std::vector<Place>                                           found;
    std::map<std::pair<const Figure*, std::string>, std::string> known;
    decltype(located_)                                           located;
    for (Figure* figure : host_.figures())
        for_each_csv_series(*figure,
                            [&](Axes& axes, Series& series)
                            {
                                const auto binding = parse_data_binding(series.data_binding());
                                if (!binding)
                                    return;
                                // Another layout may call another file by the same name:
                                // each curve keeps the one it was found in.
                                const auto at = located_.find(series.instance_id());
                                if (at != located_.end() && at->second.first == binding->source)
                                {
                                    located.insert(*at);
                                    known.try_emplace({figure, binding->source}, at->second.second);
                                }
                                found.push_back({figure, &axes, &series, binding->source});
                            });
    for (Place& place : found)
    {
        const std::string source = place.path;
        const auto        id     = place.series->instance_id();
        if (const auto at = located.find(id); at != located.end())
        {
            place.path = at->second.second;
            continue;
        }
        auto [path, is_new] = known.try_emplace({place.figure, source});
        if (is_new)
            path->second = path_key(host_.locate(*place.figure, source));
        place.path = path->second;
        if (!place.path.empty())
            located.emplace(id, std::pair(source, place.path));
    }
    located_ = std::move(located);
    std::erase_if(found, [](const Place& place) { return place.path.empty(); });
    return found;
}

void CsvFollow::watch_files(const std::vector<Place>& places)
{
    std::map<std::string, std::set<std::string>> plotted;   // how, by path
    for (const Place& place : places)
    {
        const auto binding = parse_data_binding(place.series->data_binding());
        const auto named   = [&](const std::string& source)
        { return source == binding->source || path_key(source) == place.path; };
        if (std::erase_if(later_, named) > 0)
            follow(place.path);
        plotted[place.path].insert(binding->read);
        files_.try_emplace(place.path);
    }
    for (auto it = files_.begin(); it != files_.end();)
    {
        const std::string& path   = it->first;
        File&              file   = it->second;
        const auto         ways   = plotted.find(path);
        const auto         listed = host_.listed(path);
        if (ways == plotted.end() && !(file.followed && (listed || file.stream)))
        {
            watch_.stop(file.id);
            for (const auto& [read, tail] : file.tails)
                watch_.stop(tail.id);
            it = files_.erase(it);
            continue;
        }
        ++it;
        if (!file.followed)
        {
            if (file.id == 0)
                file.id = watch_.watch(path, listed ? listed->stamp : std::nullopt);
            continue;
        }
        std::set<std::string> wanted;
        if (listed || ways == plotted.end())
            wanted.insert(csv_options_text(listed ? listed->options : CsvOptions{}));
        // Two that read a stream would cut rows out of it under each other.
        if (ways != plotted.end() && !(file.stream && listed))
            wanted.insert(ways->second.begin(), ways->second.end());
        std::erase_if(file.tails,
                      [&](const auto& item)
                      {
                          if (wanted.contains(item.first))
                              return false;
                          watch_.stop(item.second.id);
                          return true;
                      });
        for (const std::string& read : wanted)
        {
            const auto [tail, is_new] = file.tails.try_emplace(read);
            if (!is_new)
                continue;
            tail->second.path    = path;
            tail->second.options = csv_options_from_text(read);
            tail->second.id      = watch_.follow(path, tail->second.options, file.stream);
        }
    }
}

// ─── What came ──────────────────────────────────────────────────────────────

// The curves of a stream may be plotted after its end, from what was read before it.
void CsvFollow::let_ended_go()
{
    for (auto& [path, file] : files_)
        if (file.ended
            && std::ranges::any_of(file.tails,
                                   [](const auto& item) { return !item.second.curves.empty(); })
            && std::ranges::none_of(file.tails,
                                    [](const auto& item)
                                    {
                                        return std::ranges::any_of(
                                            item.second.curves,
                                            [](const auto& curve)
                                            { return curve.second.computed != nullptr; });
                                    }))
            unfollow(path);
}

std::vector<CsvFollowEvent> CsvFollow::update()
{
    let_ended_go();
    std::vector<CsvNews> news  = watch_.file_count() > 0 ? watch_.take() : std::vector<CsvNews>{};
    const bool           moved = signature() != signature_ || look_;
    if (!moved && news.empty() && !computed())
    {
        move_views();   // following may have been resumed
        if (std::exchange(changing_, false))
            host_.after();
        return {};
    }
    look_                        = false;
    const std::vector<Place> all = places();
    if (moved)
    {
        watch_files(all);
        for (auto& [path, file] : files_)
            for (auto& [read, tail] : file.tails)
                if (tail.all)
                    attach_changed(tail, all);
    }
    for (CsvNews& n : news)
        take_news(n, all);
    take_computed(all);
    update_results(all);
    end_views(all);
    move_views();
    if (std::exchange(changing_, false))
        host_.after();
    signature_ = signature();
    changed_.clear();
    return std::exchange(events_, {});
}

void CsvFollow::changing()
{
    if (!std::exchange(changing_, true))
        host_.before();
}

void CsvFollow::take_news(CsvNews& news, const std::vector<Place>& places)
{
    for (auto& [path, file] : files_)
    {
        CsvFollowEvent event{.path = path, .stamp = news.stamp};
        if (file.id == news.id)
        {
            event.kind = news.kind == CsvNews::Kind::Grew ? CsvFollowEvent::Kind::Grew
                                                          : CsvFollowEvent::Kind::Changed;
            events_.push_back(std::move(event));
            return;
        }
        const auto it =
            std::ranges::find(file.tails, news.id, [](const auto& item) { return item.second.id; });
        if (it == file.tails.end())
            continue;
        Tail& tail = it->second;
        switch (news.kind)
        {
            case CsvNews::Kind::Grew:
            case CsvNews::Kind::Changed:
                return;
            case CsvNews::Kind::Trouble:
                if (std::exchange(file.in_trouble, true))
                    return;
                event.kind = CsvFollowEvent::Kind::Trouble;
                event.text = std::move(news.text);
                events_.push_back(std::move(event));
                return;
            case CsvNews::Kind::Ended:
                event.kind = CsvFollowEvent::Kind::Ended;
                event.data = tail.all;
                event.text = std::move(news.text);
                events_.push_back(std::move(event));
                file.ended = true;
                if (host_.wake)
                    host_.wake();   // for let_ended_go()
                return;
            case CsvNews::Kind::Whole:
                tail.all = std::move(news.data);
                take_whole(path, file, tail, places);
                break;
            case CsvNews::Kind::Rows:
                if (!tail.all)
                    return;
                csv_add_rows(*tail.all, *news.data);
                take_rows(tail, *news.data, places);
                event.rows = std::move(news.data);
                break;
        }
        file.in_trouble = false;
        if (let_old_rows_go(tail, places) && !std::exchange(file.trimmed, true))
            events_.push_back(
                {.kind = CsvFollowEvent::Kind::Trimmed, .path = path, .data = tail.all});
        event.kind       = CsvFollowEvent::Kind::Rows;
        event.data       = tail.all;
        const bool grown = event.rows && event.rows->num_rows > 0;
        events_.push_back(std::move(event));
        if (!grown)
            return;
        if (auto names = newly_left(path, file, places); !names.empty())
            events_.push_back({.kind        = CsvFollowEvent::Kind::Left,
                               .path        = path,
                               .not_updated = std::move(names)});
        return;
    }
}

std::vector<const CsvFollow::Place*> CsvFollow::curves_of(const Tail&               tail,
                                                          const std::vector<Place>& places) const
{
    std::vector<const Place*> plain;
    std::vector<const Place*> steps;
    for (const Place& place : places)
    {
        if (place.path != tail.path)
            continue;
        const auto binding = parse_data_binding(place.series->data_binding());
        if (binding && csv_options_from_text(binding->read) == tail.options)
            (binding->steps.empty() ? plain : steps).push_back(&place);
    }
    // Those that tell how many rows were there before.
    plain.insert(plain.end(), steps.begin(), steps.end());
    return plain;
}

void CsvFollow::take_whole(const std::string&        path,
                           File&                     file,
                           Tail&                     tail,
                           const std::vector<Place>& places)
{
    if (tail.max_rows == 0)
        tail.max_rows =
            std::max(std::min(max_rows_, MAX_VALUES / std::max<size_t>(tail.all->num_cols, 1)),
                     tail.all->num_rows);
    std::vector<const Place*>  others;
    std::vector<std::uint64_t> ids;
    std::set<std::uint64_t>    sorted;
    std::vector<std::string>   older;
    for (const Place* place : curves_of(tail, places))
    {
        const auto known = tail.curves.find(place->series->instance_id());
        // One that had other samples than the file before stays as it is.
        const bool own = known != tail.curves.end() && known->second.how == Curve::How::Own;
        if (known != tail.curves.end() && known->second.how == Curve::How::Sorted)
            sorted.insert(known->first);
        if (attach(tail, *place, true))
            continue;
        if (own)
        {
            older.push_back(curve_name(*place->series));
            continue;
        }
        others.push_back(place);
        ids.push_back(place->series->instance_id());
    }
    if (others.empty())
        return;

    // It is another file now.
    std::map<UndoManager*, std::vector<Figure*>> figures;
    for (const Place* place : others)
    {
        auto& in = figures[host_.undo(*place->figure)];
        if (std::ranges::find(in, place->figure) == in.end())
            in.push_back(place->figure);
    }
    // What was computed from them may be in others.
    for (Figure* figure : host_.figures())
        if (const auto in = figures.find(host_.undo(*figure));
            in != figures.end() && std::ranges::find(in->second, figure) == in->second.end())
            in->second.push_back(figure);
    changing();
    CsvFollowEvent event{.kind = CsvFollowEvent::Kind::Reloaded, .path = path, .data = tail.all};
    for (const auto& [undo, in] : figures)
    {
        const CsvReload read = reload_csv(undo, in, path, tail.all, &ids);
        event.curves += read.series;
        event.kept += read.kept;
        event.not_updated.insert(event.not_updated.end(),
                                 read.not_updated.begin(),
                                 read.not_updated.end());
        if (event.text.empty())
            event.text = read.failed;
    }
    for (const Place* place : others)
    {
        const std::uint64_t id = place->series->instance_id();
        if (!attach(tail, *place, true) || !sorted.contains(id))
            continue;
        tail.curves[id].how = Curve::How::Sorted;
        sort_again(tail, tail.curves[id], *place);
    }
    file.in_trouble = false;
    event.not_updated.insert(event.not_updated.end(), older.begin(), older.end());
    if (event.curves > 0)
        newly_left(path, file, places);   // this event names them
    events_.push_back(std::move(event));
}

// The curves beside those of the file that stand still while it changes, and those with
// samples that it had before, but for those that were named already.
std::vector<std::string> CsvFollow::newly_left(const std::string&        path,
                                               File&                     file,
                                               const std::vector<Place>& places)
{
    std::vector<Figure*> figures;
    for (const Place& place : places)
        if (place.path == path && std::ranges::find(figures, place.figure) == figures.end())
            figures.push_back(place.figure);
    std::vector<const Series*> still = curves_of_no_file(figures);
    for (const auto& [read, tail] : file.tails)
        for (const Place* place : curves_of(tail, places))
            if (const auto at = tail.curves.find(place->series->instance_id());
                at != tail.curves.end() && at->second.how == Curve::How::Own)
                still.push_back(place->series);
    const auto               grows = growing(places);
    std::vector<std::string> names;
    std::set<std::uint64_t>  left;
    for (const Series* s : still)
    {
        if (grows.contains(s))
            continue;
        left.insert(s->instance_id());
        if (!file.left.contains(s->instance_id()))
            names.push_back(curve_name(*s));
    }
    file.left = std::move(left);
    return names;
}

void CsvFollow::take_rows(Tail& tail, const CsvData& rows, const std::vector<Place>& places)
{
    if (rows.num_rows == 0)
        return;
    for (const Place* place : curves_of(tail, places))
    {
        const auto it = tail.curves.find(place->series->instance_id());
        if (it == tail.curves.end())
            continue;
        Curve& curve = it->second;
        switch (curve.how)
        {
            case Curve::How::Own:
                break;
            case Curve::How::Ahead:
                attach(tail, *place, false);
                break;
            case Curve::How::Steps:
                compute(tail, curve, *place);
                break;
            case Curve::How::Rows:
            case Curve::How::Sorted:
            {
                const auto s = samples_of(rows,
                                          *parse_data_binding(curve.uri),
                                          *place->axes,
                                          *place->series,
                                          curve.first_x);
                if (!s)
                    break;
                double     last = curve.last_x;
                const bool forward =
                    goes_forward(s->x, last)
                    && std::ranges::all_of(s->x, [](double v) { return std::isfinite(v); });
                if (curve.how == Curve::How::Sorted && !forward)
                    sort_again(tail, curve, *place);
                else
                    add(curve, *place, s->x, s->y, s->states);
                break;
            }
        }
    }
}

bool CsvFollow::let_old_rows_go(Tail& tail, const std::vector<Place>& places)
{
    // Not for every few rows: each time moves all that stay.
    if (tail.all->num_rows <= tail.max_rows + tail.max_rows / 16)
        return false;
    csv_drop_rows(*tail.all, tail.all->num_rows - tail.max_rows);
    const size_t first = tail.all->rows_before;
    for (const Place* place : curves_of(tail, places))
    {
        const auto it = tail.curves.find(place->series->instance_id());
        if (it == tail.curves.end() || it->second.how == Curve::How::Own
            || it->second.how == Curve::How::Ahead)
            continue;
        Curve& curve = it->second;
        if (curve.how == Curve::How::Steps)
        {
            compute(tail, curve, *place);
            continue;
        }
        if (curve.how == Curve::How::Sorted)
        {
            sort_again(tail, curve, *place);
            continue;
        }
        if (curve.first >= first)
            continue;
        const size_t gone = std::min(first - curve.first, curve.count);
        const size_t has  = Shown(*place->series).size();
        changing();
        place->series->trim_to_max_points(has - std::min(gone, has));
        changed_.insert(place->series);
        curve.first    = first;
        curve.count    = curve.count - gone;
        curve.revision = place->series->data_revision();
    }
    return true;
}

// ─── Curves ─────────────────────────────────────────────────────────────────

void CsvFollow::attach_changed(Tail& tail, const std::vector<Place>& places)
{
    std::set<std::uint64_t> here;
    for (const Place* place : curves_of(tail, places))
    {
        const std::uint64_t id = place->series->instance_id();
        here.insert(id);
        const auto it = tail.curves.find(id);
        if (it == tail.curves.end() || it->second.revision != place->series->data_revision()
            || it->second.uri != place->series->data_binding())
            attach(tail, *place, false);
    }
    std::erase_if(tail.curves, [&](const auto& item) { return !here.contains(item.first); });
}

bool CsvFollow::attach(Tail& tail, const Place& place, bool exactly)
{
    Series& series        = *place.series;
    Curve&  curve         = tail.curves[series.instance_id()];
    curve                 = Curve{.revision = series.data_revision(), .uri = series.data_binding()};
    const bool in_columns = dynamic_cast<const LineSeries*>(&series)
                            || dynamic_cast<const ScatterSeries*>(&series)
                            || dynamic_cast<const StateSeries*>(&series);
    const auto binding = parse_data_binding(curve.uri);
    if (!in_columns || !binding)
        return false;
    if (!binding->steps.empty())
        return attach_steps(tail, curve, place, exactly);

    const auto samples = samples_of(*tail.all, *binding, *place.axes, series, curve.first_x);
    if (!samples)
        return false;
    const std::vector<double>& x = samples->x;
    const std::vector<double>& y = samples->y;

    const Shown  shown(series);
    const size_t n     = shown.size();
    const size_t none  = x.size() + 1;
    size_t       at    = none;
    size_t       half  = none;
    bool         ahead = !exactly && n > x.size();
    int          tries = 0;
    for (size_t k = 0; k < x.size() && at == none && tries < 16; ++k)
    {
        if (n > 1 && (!shown.same_x(0, x[k]) || (exactly && !shown.same_y(0, y[k]))))
            continue;
        ++tries;
        const size_t same = same_rows(shown, x, y, k, exactly);
        if (same == n)
            at = k;
        else if (same + 1 == n && half == none)
            half = k;
        else if (!exactly && same == x.size() - k)
            ahead = true;
    }

    // The rows sorted by x: nothing but the samples says so.
    if (at == none && n <= x.size() && !std::ranges::is_sorted(x))
    {
        const std::span<const double> head  = std::span(x).first(n);
        const std::vector<size_t>     order = order_by(head);
        const std::vector<double>     by_x  = in_order(head, order);
        if (same_rows(shown, by_x, in_order(std::span(y).first(n), order), 0, exactly) == n)
        {
            curve.how   = Curve::How::Sorted;
            curve.count = n;
            goes_forward(by_x, curve.last_x);
            start_view(curve.forward, *place.axes);
            if (n < x.size())
                sort_again(tail, curve, place);
            return true;
        }
    }

    // All but the last sample, which may be of a row that was half written when it
    // was read.
    curve.half_row = at == none;
    if (at == none)
        at = half;
    if (at == none && ahead)
        curve.how = Curve::How::Ahead;
    if (at == none)
        return ahead;
    curve.how       = Curve::How::Rows;
    curve.first     = tail.all->rows_before + at;
    curve.count     = curve.half_row ? n - 1 : n;
    curve.forward   = goes_forward(std::span(x).subspan(at, curve.count), curve.last_x);
    const auto rest = [&](const std::vector<double>& v)
    { return std::span<const double>(v).subspan(at + curve.count); };
    const auto rest_x = rest(x);
    const auto rest_y = rest(y);
    if (n > 0)
        start_view(curve.forward, *place.axes);
    add(curve, place, rest_x, rest_y, samples->states);
    if (n == 0)
        start_view(curve.forward, *place.axes);
    return true;
}

// Gives a curve the rows that came after those it has.
void CsvFollow::add(Curve&                          curve,
                    const Place&                    place,
                    std::span<const double>         x,
                    std::span<const double>         y,
                    const std::vector<std::string>& states)
{
    if (x.empty())
        return;
    changing();
    Series& series = *place.series;
    changed_.insert(&series);
    auto* strip = dynamic_cast<StateSeries*>(&series);
    if (strip && (curve.half_row || curve.count == 0))
    {
        // The word of its last row may have been cut short, too: it is no state then.
        const Shown         shown(series);
        const size_t        stay = std::exchange(curve.half_row, false) ? shown.size() - 1 : 0;
        std::vector<double> all_x(stay);
        std::vector<double> all_y(stay);
        for (size_t k = 0; k < stay; ++k)
        {
            all_x[k] = shown.x[k] + shown.x_offset;
            all_y[k] = shown.y[k];
        }
        all_x.insert(all_x.end(), x.begin(), x.end());
        all_y.insert(all_y.end(), y.begin(), y.end());
        set_all(series, all_x, all_y, states);
        curve.count += x.size();
        curve.forward  = goes_forward(x, curve.last_x) && curve.forward;
        curve.revision = series.data_revision();
        return;
    }
    size_t i = 0;
    if (std::exchange(curve.half_row, false))
    {
        // The row is complete now.
        const size_t last = Shown(series).size() - 1;
        const double sx   = x[0] - detail::StoredSamples::source_x_offset(series);
        const double sy   = y[0] - series.y_offset();
        if (auto* line = dynamic_cast<LineSeries*>(&series))
            detail::StoredSamples::set_point(*line, last, sx, sy);
        else if (auto* scatter = dynamic_cast<ScatterSeries*>(&series))
            detail::StoredSamples::set_point(*scatter, last, sx, sy);
        i = 1;
    }
    if (curve.count + i == 0)
        set_samples(series, x, y);
    else if (strip)
        detail::StoredSamples::append(*strip, x, y, states);
    else
        for (; i < x.size(); ++i)
            series.append(x[i], y[i]);
    curve.count += x.size();
    curve.forward  = goes_forward(x, curve.last_x) && curve.forward;
    curve.revision = series.data_revision();
}

void CsvFollow::sort_again(Tail& tail, Curve& curve, const Place& place)
{
    curve.first_x.reset();
    const auto samples = samples_of(*tail.all,
                                    *parse_data_binding(curve.uri),
                                    *place.axes,
                                    *place.series,
                                    curve.first_x);
    if (!samples)
        return;
    changing();
    const std::vector<size_t> order = order_by(samples->x);
    const std::vector<double> x     = in_order(samples->x, order);
    set_all(*place.series, x, in_order(samples->y, order), samples->states);
    changed_.insert(place.series);
    curve.last_x = std::numeric_limits<double>::lowest();
    goes_forward(x, curve.last_x);
    curve.count    = x.size();
    curve.revision = place.series->data_revision();
}

// A curve that was computed from the rows: from which ones?
bool CsvFollow::attach_steps(Tail& tail, Curve& curve, const Place& place, bool exactly)
{
    const auto binding = parse_data_binding(curve.uri);
    const auto samples = samples_of(*tail.all, *binding, *place.axes, *place.series, curve.first_x);
    if (!samples)
        return false;
    const std::vector<double>& x = samples->x;
    const std::vector<double>& y = samples->y;
    std::vector<size_t>        counts{x.size()};
    if (const auto listed = host_.listed(tail.path))
        counts.push_back(listed->rows);
    for (const auto& [id, other] : tail.curves)
        if (other.how == Curve::How::Rows && other.first == tail.all->rows_before)
            counts.push_back(other.count);
    const Shown shown(*place.series);
    counts.push_back(shown.size());   // most steps keep the number of samples
    std::set<size_t> tried;
    for (const size_t count : counts)
    {
        if (count > x.size() && !exactly)
            curve.how = Curve::How::Ahead;
        if (count > x.size() || !tried.insert(count).second)
            continue;
        std::vector<double> sx(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(count));
        std::vector<double> sy(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(count));
        std::string         error;
        if (!apply_steps(binding->steps, sx, sy, error))
            return false;
        if (sx.size() != shown.size())
            continue;
        const auto most = [](const std::vector<double>& v)
        {
            double out = 0.0;
            for (const double a : v)
                out = std::isfinite(a) ? std::max(out, std::abs(a)) : out;
            return out;
        };
        const auto near = [](double a, double b, double range)
        { return std::isnan(a) ? std::isnan(b) : a == b || std::abs(a - b) <= 1e-9 * range; };
        const double range_x = most(sx);
        const double range_y = most(sy);
        size_t       i       = 0;
        while (i < sx.size() && near(sx[i], shown.x[i] + shown.x_offset, range_x)
               && near(sy[i], shown.y[i] + shown.y_offset, range_y))
            ++i;
        if (i < sx.size())
            continue;
        curve.how   = Curve::How::Steps;
        curve.count = count;
        // A spectrum has other x values than the rows.
        double last   = std::numeric_limits<double>::lowest();
        curve.forward = count == sx.size() && std::equal(sx.begin(), sx.end(), x.begin())
                        && goes_forward(x, last);
        start_view(curve.forward, *place.axes);
        if (count < x.size())
            compute(tail, curve, place);
        return true;
    }
    return curve.how == Curve::How::Ahead;
}

void CsvFollow::compute(Tail& tail, Curve& curve, const Place& place)
{
    if (curve.computed)
    {
        curve.stale = true;
        return;
    }
    const auto binding = parse_data_binding(curve.uri);
    auto       result  = std::make_shared<Curve::Computed>();
    curve.first_x.reset();
    auto samples = samples_of(*tail.all, *binding, *place.axes, *place.series, curve.first_x);
    if (!samples)
        return;
    result->x      = std::move(samples->x);
    result->y      = std::move(samples->y);
    curve.count    = result->x.size();
    curve.stale    = false;
    curve.computed = result;
    if (curve.count <= ROWS_AT_ONCE)
    {
        apply_steps(binding->steps, result->x, result->y, result->error);
        result->done = true;
        return;
    }
    curve.computing = std::async(std::launch::async,
                                 [result, steps = binding->steps, wake = host_.wake]
                                 {
                                     apply_steps(steps, result->x, result->y, result->error);
                                     result->done = true;
                                     if (wake)
                                         wake();
                                 });
}

bool CsvFollow::computed() const
{
    for (const auto& [path, file] : files_)
        for (const auto& [read, tail] : file.tails)
            for (const auto& [id, curve] : tail.curves)
                if (curve.computed && curve.computed->done)
                    return true;
    return std::ranges::any_of(results_, [](const auto& item) { return item.second->done.load(); });
}

void CsvFollow::take_computed(const std::vector<Place>& places)
{
    for (auto& [path, file] : files_)
        for (auto& [read, tail] : file.tails)
            for (const Place* place : curves_of(tail, places))
            {
                const auto it = tail.curves.find(place->series->instance_id());
                if (it == tail.curves.end() || !it->second.computed || !it->second.computed->done)
                    continue;
                Curve&     curve  = it->second;
                const auto result = std::exchange(curve.computed, nullptr);
                if (result->error.empty())
                {
                    changing();
                    set_samples(*place->series, result->x, result->y);
                    changed_.insert(place->series);
                    curve.revision = place->series->data_revision();
                }
                if (curve.stale)
                    compute(tail, curve, *place);
            }
}

// ─── Results ────────────────────────────────────────────────────────────────

std::map<const Series*, std::pair<Axes*, bool>> CsvFollow::growing(
    const std::vector<Place>& places) const
{
    std::map<const Series*, std::pair<Axes*, bool>> out;
    std::set<const Series*>                         of_files;
    for (const auto& [path, file] : files_)
        for (const auto& [read, tail] : file.tails)
            for (const Place* place : curves_of(tail, places))
            {
                const auto it = tail.curves.find(place->series->instance_id());
                if (it == tail.curves.end() || it->second.how == Curve::How::Own)
                    continue;
                out.emplace(place->series, std::pair(place->axes, it->second.forward));
                of_files.insert(place->series);
            }
    if (of_files.empty())
        return out;
    for (const ComputedCurve& curve : curves_to_compute(computed_curves(host_.figures()), of_files))
    {
        const auto goes = [&](const Series* s)
        {
            const auto it = out.find(s);
            return it == out.end() || it->second.second;
        };
        const bool forward =
            !curve.from.to_x && goes(curve.target) && std::ranges::all_of(curve.inputs, goes);
        out.emplace(curve.series, std::pair(curve.axes, forward));
    }
    return out;
}

// Computes the curves again that were computed from those that changed.
void CsvFollow::update_results(const std::vector<Place>& places)
{
    if (changed_.empty() && results_.empty())
        return;
    const std::vector<Figure*> figures = host_.figures();
    const auto                 grows   = growing(places);
    const auto                 set     = [&](const ComputedCurve& curve, const Result& result)
    {
        changing();
        if (const auto at = grows.find(curve.series); at != grows.end())
            start_view(at->second.second, *curve.axes);
        set_computed(*curve.series, result.inputs, result.samples);
        changed_.insert(curve.series);
    };
    std::set<std::uint64_t> here;
    for (const ComputedCurve& curve : computed_curves(figures))
    {
        const std::uint64_t id    = curve.series->instance_id();
        bool                stale = curve.reads(changed_);
        if (const auto it = results_.find(id); it != results_.end())
        {
            Result& result = *it->second;
            result.stale   = result.stale || stale;
            here.insert(id);
            if (!result.done)
                continue;
            // Not when the user changed it meanwhile, or the formula.
            if (result.revision == curve.series->data_revision()
                && result.inputs.from == curve.from)
                set(curve, result);
            stale = result.stale;
            results_.erase(it);
        }
        if (!stale || !can_compute(curve))
            continue;
        auto result      = std::make_unique<Result>();
        result->inputs   = computed_inputs(curve);
        result->revision = curve.series->data_revision();
        if (result->inputs.most_samples() <= ROWS_AT_ONCE)
        {
            result->samples = compute_samples(result->inputs);
            set(curve, *result);
            continue;
        }
        result->computing = std::async(std::launch::async,
                                       [&work = *result, wake = host_.wake]
                                       {
                                           work.samples = compute_samples(work.inputs);
                                           work.done    = true;
                                           if (wake)
                                               wake();
                                       });
        here.insert(id);
        results_.emplace(id, std::move(result));
    }
    std::erase_if(results_,
                  [&](const auto& item)
                  { return item.second->done && !here.contains(item.first); });
}

// ─── Views ──────────────────────────────────────────────────────────────────

namespace
{

// The live window that shows all of the data, with the room that a fitted view has
// before the first sample.
float whole_window(const Axes& axes)
{
    AxisLimits x;
    AxisLimits y;
    axes.fitted_limits(x, y);
    const auto head = axes.presented_buffer_head();
    return head ? static_cast<float>(*head - x.min) : 0.0f;
}

bool nearly(float a, float b)
{
    return std::abs(a - b) <= 1e-5f * std::max(std::abs(a), std::abs(b));
}

}   // namespace

void CsvFollow::start_view(bool forward, Axes& of)
{
    Axes& axes = view_axes(of);
    if (!forward || is_log_scale(axes.xscale()) || views_.contains(axes.instance_id())
        || axes.autoscale_mode() == AutoscaleMode::Manual)
        return;
    changing();
    View view;
    if (axes.has_presented_buffer())
    {
        // Of topics, of a layout that was saved while it was followed, or of an axes
        // that shares its x with this one.
        view.seconds = axes.presented_buffer_seconds();
        view.theirs =
            std::ranges::any_of(axes.shared_x_axes(), [](const Axes* a) { return has_topic(*a); })
            || has_topic(axes);
        view.whole = !view.theirs && nearly(view.seconds, whole_window(axes));
        views_.emplace(axes.instance_id(), view);
        return;
    }
    const bool       fitted = !view_differs_from_fit(axes);
    const AxisLimits x      = axes.x_limits();
    const AxisLimits y      = axes.y_limits();
    const bool       free_y = !axes.explicit_ylim() && !axes.keep_y_fitted();
    axes.presented_buffer(1.0f);
    const auto newest = axes.presented_buffer_head();
    if (!newest || x.max < x.min)
    {
        axes.presented_buffer(0.0f);
        if (!fitted)
            axes.xlim(x.min, x.max);
        return;
    }
    view.whole       = fitted;
    const bool shown = x.min < *newest && *newest <= x.max;
    view.seconds     = static_cast<float>((shown ? *newest : x.max) - x.min);
    axes.presented_buffer(view.seconds);
    if (!shown)
    {
        axes.xlim(x.min, x.max);
        // They would be fitted to the samples in view now.
        if (free_y)
        {
            axes.ylim(y.min, y.max);
            view.frozen_y = y;
        }
    }
    views_.emplace(axes.instance_id(), view);
}

void CsvFollow::move_views()
{
    if (views_.empty())
        return;
    for (Figure* figure : host_.figures())
        for (const auto& axes : figure->axes())
        {
            const auto it = axes ? views_.find(axes->instance_id()) : views_.end();
            if (it == views_.end() || !axes->is_presented_buffer_following())
                continue;
            View& view = it->second;
            if (const auto frozen = std::exchange(view.frozen_y, std::nullopt))
            {
                const auto y = axes->explicit_ylim();
                if (y && y->min == frozen->min && y->max == frozen->max)
                {
                    changing();
                    axes->clear_ylim();
                }
            }
            // Zoomed: it shows a part from now on.
            if (view.whole && axes->presented_buffer_seconds() != view.seconds)
                view.whole = false;
            if (!view.whole)
                continue;
            const float whole = whole_window(*axes);
            if (whole <= 0.0f || whole == view.seconds)
                continue;
            changing();
            view.seconds = whole;
            axes->presented_buffer(whole);
        }
}

// The live windows of axes without a followed curve end, with the view they have.
void CsvFollow::end_views(const std::vector<Place>& places)
{
    if (views_.empty())
        return;
    std::map<std::uint64_t, bool> live;   // false: x does not go forward any more
    for (const auto& [series, on] : growing(places))
    {
        const auto add = [&live, goes = on.second](Axes& axes)
        {
            bool& forward = live.try_emplace(view_axes(axes).instance_id(), true).first->second;
            forward       = forward && goes;
        };
        for (Axes* axes : view_axes(*on.first).shared_x_axes())
            add(*axes);
        add(*on.first);
    }
    std::set<std::uint64_t> here;
    for (Figure* figure : host_.figures())
        for (const auto& axes : figure->axes())
        {
            const auto it = axes ? views_.find(axes->instance_id()) : views_.end();
            if (it == views_.end())
                continue;
            const auto lives = live.find(it->first);
            if (lives != live.end() && lives->second && axes->has_presented_buffer())
            {
                here.insert(it->first);
                continue;
            }
            const View& view = it->second;
            if (view.theirs || !axes->has_presented_buffer())
                continue;
            changing();
            const AxisLimits x   = axes->x_limits();
            const AxisLimits y   = axes->y_limits();
            const bool       all = view.whole && axes->is_presented_buffer_following();
            axes->presented_buffer(0.0f);
            if (all)
            {
                axes->clear_xlim();
                continue;
            }
            axes->xlim(x.min, x.max);
            if (!axes->keep_y_fitted())
                axes->ylim(y.min, y.max);
        }
    std::erase_if(views_, [&](const auto& item) { return !here.contains(item.first); });
}

}   // namespace spectra
