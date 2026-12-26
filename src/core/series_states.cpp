#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <mutex>
#include <spectra/series_states.hpp>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/data_origin.hpp"
#include "core/series_columns.hpp"
#include "core/state_slots.hpp"
#include "data/sample_view.hpp"

namespace spectra
{

namespace
{
constexpr double NO_VALUE = std::numeric_limits<double>::quiet_NaN();
}

namespace detail
{

namespace
{

struct SlotTable
{
    std::mutex                                     mutex;
    std::unordered_map<std::string, std::uint32_t> slots;
    std::unordered_set<std::uint32_t>              taken;
    std::uint32_t                                  next = 0;   // none is free below

    // A file may bring any number; the palette repeats long before this one.
    static constexpr std::uint32_t MAX_SLOT = 0xFFFF;

    std::uint32_t find(std::string_view name, const std::uint32_t* wanted)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        std::string                       key(name);
        if (const auto it = slots.find(key); it != slots.end())
            return it->second;
        std::uint32_t slot = 0;
        if (wanted && *wanted <= MAX_SLOT && !taken.contains(*wanted))
        {
            slot = *wanted;
        }
        else
        {
            while (taken.contains(next))
                ++next;
            slot = next;
        }
        taken.insert(slot);
        slots.emplace(std::move(key), slot);
        return slot;
    }
};

// Never destroyed: a series in a static object may outlive a static table at exit.
SlotTable& slot_table()
{
    static auto* table = new SlotTable;
    return *table;
}

}   // namespace

std::uint32_t state_slot(std::string_view name)
{
    return slot_table().find(name, nullptr);
}

std::uint32_t claim_state_slot(std::string_view name, std::uint32_t slot)
{
    return slot_table().find(name, &slot);
}

std::string number_state_name(double value)
{
    static constexpr double WHOLE = 9007199254740992.0;   // 2^53
    if (!std::isfinite(value))
        return {};
    if (value == std::trunc(value) && std::abs(value) <= WHOLE)
        return std::to_string(static_cast<long long>(value));
    const auto as_float = static_cast<float>(value);
    return static_cast<double>(as_float) == value ? std::format("{}", as_float)
                                                  : std::format("{:.9g}", value);
}

std::optional<double> state_number(std::string_view name)
{
    const std::string text(name);
    const double      value = std::strtod(text.c_str(), nullptr);
    if (text.empty() || number_state_name(value) != text)
        return std::nullopt;
    return value;
}

namespace
{

// The different finite values, in ascending order; one more than `limit` at most.
std::vector<double> different_values(const data::SampleView& values, std::size_t limit)
{
    std::vector<double> found;
    double              last = NO_VALUE;
    values.for_each_run(0,
                        values.size(),
                        [&](auto run, std::size_t)
                        {
                            for (const auto stored : run)
                            {
                                const auto v = static_cast<double>(stored);
                                if (found.size() > limit)
                                    return;
                                if (v == last || !std::isfinite(v))
                                    continue;
                                last          = v;
                                const auto at = std::ranges::lower_bound(found, v);
                                if (at == found.end() || *at != v)
                                    found.insert(at, v);
                            }
                        });
    return found;
}

}   // namespace

std::optional<NumberStates> number_states(const data::SampleView& values,
                                          double                  offset,
                                          std::size_t             limit)
{
    const std::vector<double> found = different_values(values, limit);
    if (found.size() > limit)
        return std::nullopt;
    NumberStates        out;
    std::vector<double> index_of(found.size());
    for (std::size_t i = 0; i < found.size(); ++i)
    {
        std::string name = number_state_name(found[i] + offset);
        // Two that are written the same are one state.
        if (out.names.empty() || out.names.back() != name)
            out.names.push_back(std::move(name));
        index_of[i] = static_cast<double>(out.names.size() - 1);
    }
    out.indices.reserve(values.size());
    double last       = NO_VALUE;
    double last_index = NO_VALUE;
    values.for_each_run(
        0,
        values.size(),
        [&](auto run, std::size_t)
        {
            for (const auto stored : run)
            {
                const auto v = static_cast<double>(stored);
                if (v != last)
                {
                    last       = v;
                    last_index = std::isfinite(v)
                                     ? index_of[static_cast<std::size_t>(
                                           std::ranges::lower_bound(found, v) - found.begin())]
                                     : NO_VALUE;
                }
                out.indices.push_back(last_index);
            }
        });
    return out;
}

bool has_few_values(const data::SampleView& values, std::size_t limit)
{
    const std::size_t count = different_values(values, limit).size();
    return count > 0 && count <= limit;
}

}   // namespace detail

StateSeries::StateSeries(std::span<const double> x, std::span<const std::string> states)
{
    set_data(x, states);
}

StateSeries::StateSeries(const StateSeries& other)
    : Series(other), columns_(other.columns_), names_(other.names_), slots_(other.slots_),
      colors_(other.colors_)
{
}

StateSeries& StateSeries::operator=(const StateSeries& other)
{
    if (this == &other)
        return *this;
    Series::operator=(other);
    columns_ = other.columns_;
    names_   = other.names_;
    slots_   = other.slots_;
    colors_  = other.colors_;
    dirty_   = true;
    return *this;
}

StateSeries& StateSeries::set_data(std::span<const double> x, std::span<const std::string> states)
{
    std::vector<std::string>                  names;
    std::unordered_map<std::string_view, int> known;
    std::vector<double>                       indices;
    indices.reserve(states.size());
    for (const std::string& state : states)
    {
        if (state.empty())
        {
            indices.push_back(NO_VALUE);
            continue;
        }
        const auto [it, added] = known.try_emplace(state, static_cast<int>(names.size()));
        if (added)
            names.push_back(state);
        indices.push_back(it->second);
    }
    return set_data(x, indices, std::move(names));
}

StateSeries& StateSeries::set_data(std::span<const double>  x,
                                   std::span<const double>  indices,
                                   std::vector<std::string> names)
{
    const std::size_t  n = std::min(x.size(), indices.size());
    std::vector<float> states(n);
    const auto         count = static_cast<double>(names.size());
    std::transform(
        indices.begin(),
        indices.begin() + static_cast<std::ptrdiff_t>(n),
        states.begin(),
        [count](double v)
        { return static_cast<float>(v >= 0.0 && v < count && v == std::floor(v) ? v : NO_VALUE); });
    x                   = x.first(n);
    const double origin = detail::choose_data_origin(x);
    columns_->set_x(x, origin);
    columns_->set_y(std::span<const float>(states));
    x_offset_ = origin;
    set_names(std::move(names), {});
    dirty_ = true;
    return *this;
}

void StateSeries::set_names(std::vector<std::string> names, std::span<const std::uint32_t> slots)
{
    names_ = std::move(names);
    slots_.resize(names_.size());
    for (std::size_t i = 0; i < names_.size(); ++i)
        slots_[i] = i < slots.size() ? detail::claim_state_slot(names_[i], slots[i])
                                     : detail::state_slot(names_[i]);
    colors_.clear();
}

int StateSeries::find_state(std::string_view name) const
{
    const auto it = std::ranges::find(names_, name);
    return it != names_.end() ? static_cast<int>(it - names_.begin()) : NO_STATE;
}

double StateSeries::index_of(std::string_view name)
{
    if (name.empty())
        return NO_VALUE;
    int state = find_state(name);
    if (state == NO_STATE)
    {
        state = static_cast<int>(names_.size());
        names_.emplace_back(name);
        slots_.push_back(detail::state_slot(name));
    }
    return state;
}

void StateSeries::append_state(double x, std::string_view state)
{
    columns_->append_absolute_x(x, index_of(state), x_offset_);
    dirty_ = true;
}

void StateSeries::append(float x, float y)
{
    columns_->append(x, static_cast<float>(index_of(detail::number_state_name(y))));
    dirty_ = true;
}

void StateSeries::append_f64(double x, double y)
{
    append_state(x, detail::number_state_name(y));
}

std::size_t StateSeries::point_count() const
{
    return columns_->point_count();
}

double StateSeries::x_at(std::size_t index) const
{
    return columns_->x()[index];
}

int StateSeries::state_at(std::size_t index) const
{
    const double v = columns_->y()[index];
    return v >= 0.0 && v < static_cast<double>(names_.size()) ? static_cast<int>(v) : NO_STATE;
}

const std::string& StateSeries::name_at(std::size_t index) const
{
    static const std::string none;
    const int                state = state_at(index);
    return state == NO_STATE ? none : names_[static_cast<std::size_t>(state)];
}

void StateSeries::update_runs() const
{
    const std::size_t   n     = point_count();
    const std::uint64_t first = columns_->x().first_index();
    const std::uint64_t end   = first + n;
    if (runs_edition_ == columns_->edition() && runs_begin_ == first && runs_end_ == end)
        return;

    const bool sorted = columns_->x_sorted();
    // Samples only came at the end and went at the start.
    const bool grown = sorted && runs_edition_ == columns_->edition() && first >= runs_begin_
                       && first < runs_end_ && end >= runs_end_;
    std::size_t next = 0;
    if (grown)
    {
        next = static_cast<std::size_t>(runs_end_ - first);
        if (first > runs_begin_)
        {
            const double x0   = x_at(0);
            const auto   gone = [x0](const StateRun& r)
            { return r.end < x0 || (r.end == x0 && r.begin < x0); };
            runs_.erase(runs_.begin(), std::ranges::find_if_not(runs_, gone));
            if (!runs_.empty())
                runs_.front().begin = std::max(runs_.front().begin, x0);
            runs_open_ = runs_open_ && !runs_.empty();
        }
    }
    else
    {
        runs_.clear();
        runs_open_ = false;
    }

    const auto add = [this](double x, int state)
    {
        if (runs_open_)
            runs_.back().end = x;
        if (runs_open_ && runs_.back().state == state)
            return;
        runs_open_ = state != NO_STATE;
        if (runs_open_)
            runs_.push_back({.begin = x, .end = x, .state = state});
    };
    if (sorted)
    {
        // Columns are read in runs: an index lookup per sample costs three times as much.
        const data::SampleView x(columns_->x());
        const data::SampleView y(columns_->y());
        const auto             states = static_cast<double>(names_.size());
        x.for_each_run(next,
                       n,
                       [&](auto run, std::size_t at)
                       {
                           y.for_each_run(
                               at,
                               at + run.size(),
                               [&](auto values, std::size_t from)
                               {
                                   for (std::size_t i = 0; i < values.size(); ++i)
                                   {
                                       const auto v = static_cast<double>(values[i]);
                                       add(static_cast<double>(run[from - at + i]),
                                           v >= 0.0 && v < states ? static_cast<int>(v) : NO_STATE);
                                   }
                               });
                       });
    }
    else
    {
        std::vector<std::size_t> order;
        order.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            if (std::isfinite(x_at(i)))
                order.push_back(i);
        std::ranges::stable_sort(order, {}, [this](std::size_t i) { return x_at(i); });
        for (const std::size_t i : order)
            add(x_at(i), state_at(i));
    }
    runs_edition_ = columns_->edition();
    runs_begin_   = first;
    runs_end_     = end;
}

std::span<const StateRun> StateSeries::runs() const
{
    const std::lock_guard<std::mutex> lock(runs_mutex_);
    update_runs();
    return runs_;
}

const StateRun* StateSeries::run_at(double x) const
{
    const auto   all = runs();
    const double at  = x - x_offset();
    auto         it  = std::ranges::upper_bound(all, at, {}, &StateRun::begin);
    if (it == all.begin())
        return nullptr;
    --it;
    // A sample at the end of a run belongs to the next one, or to a gap; the last of
    // all belongs to its own.
    const bool last = it + 1 == all.end();
    return at < it->end || at == it->begin || (last && runs_open_ && at == it->end) ? &*it
                                                                                    : nullptr;
}

const Color& StateSeries::state_color(std::size_t state) const
{
    if (state < colors_.size())
        return colors_[state];
    return palette::default_cycle[(state < slots_.size() ? slots_[state] : state)
                                  % palette::default_cycle_size];
}

void StateSeries::resolve_state_colors(std::span<const Color> colors)
{
    colors_.assign(colors.begin(), colors.end());
}

std::size_t StateSeries::erased(std::size_t count)
{
    if (count > 0)
        dirty_ = true;
    return count;
}

std::size_t StateSeries::erase_before(float x_threshold)
{
    return erased(columns_->erase_before(x_threshold));
}

std::size_t StateSeries::erase_after(float x_threshold)
{
    return erased(columns_->erase_after(x_threshold));
}

std::size_t StateSeries::erase_before_f64(double x_threshold)
{
    return erased(columns_->erase_before(x_threshold - x_offset_));
}

std::size_t StateSeries::erase_after_f64(double x_threshold)
{
    return erased(columns_->erase_after(x_threshold - x_offset_));
}

std::size_t StateSeries::trim_to_max_points(std::size_t max_points)
{
    return erased(columns_->trim(max_points));
}

std::size_t StateSeries::memory_bytes() const
{
    return columns_->memory_bytes();
}

}   // namespace spectra
