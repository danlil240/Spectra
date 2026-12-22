#include "math/expression_points.hpp"

#include "math/expression_engine.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>
#include <system_error>
#include <utility>

namespace spectra
{

namespace
{

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// A hole this many times wider than a series' usual spacing is missing data,
// not a slope to interpolate on.
constexpr double kHoleSpacings = 10.0;

// How far apart floats are at `v`: a time stored as one is known this well.
double float_step(double v)
{
    const float a = std::abs(static_cast<float>(v));
    return static_cast<double>(std::nextafter(a, std::numeric_limits<float>::infinity())) - a;
}

// Only an x that never decreases (and has no NaN) is a time axis.
bool is_time_axis(std::span<const float> x)
{
    if (x.empty() || std::isnan(x[0]))
        return false;
    for (size_t j = 1; j < x.size(); ++j)
        if (!(x[j] >= x[j - 1]))
            return false;
    return true;
}

// The median distance between the samples of a time axis, repeated times left
// out; of evenly spread samples when there are many.  0 when there is none.
double usual_spacing(std::span<const float> x)
{
    constexpr size_t   kMost = 100000;
    std::vector<float> steps;
    const size_t       intervals = x.empty() ? 0 : x.size() - 1;
    const size_t       used      = std::min(intervals, kMost);
    steps.reserve(used);
    for (size_t k = 0; k < used; ++k)
    {
        const size_t j = used == intervals ? k : k * intervals / used;
        if (x[j + 1] > x[j])
            steps.push_back(x[j + 1] - x[j]);
    }
    if (steps.empty())
        return 0.0;
    const auto mid = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
    std::nth_element(steps.begin(), mid, steps.end());
    return static_cast<double>(*mid);
}

// "s12_y" -> series 12, component 'y'.  False for any other name.
bool parse_series_name(const std::string& name, size_t& series, char& component)
{
    if (name.size() < 4 || name[0] != 's' || !std::isdigit(static_cast<unsigned char>(name[1])))
        return false;
    size_t end = 1;
    while (end < name.size() && std::isdigit(static_cast<unsigned char>(name[end])))
        ++end;
    if (end + 2 != name.size() || name[end] != '_')
        return false;
    component = name[end + 1];
    if (component != 'x' && component != 'y' && component != 'n')
        return false;
    const char* first = name.data() + 1;
    const char* last  = name.data() + end;
    auto [ptr, ec]    = std::from_chars(first, last, series);
    return ec == std::errc{} && ptr == last;
}

// Series k whose label names `name` (see series_formula_name()), or npos.
size_t series_by_name(const std::vector<ExpressionSeriesData>& series, const std::string& name)
{
    for (size_t k = 0; k < series.size(); ++k)
    {
        const std::string& label = series[k].label;
        if (label.empty())
            continue;
        if (series_formula_name(label) == name)
            return k;
        if (name.size() > 1 && name[0] == '$' && name.compare(1, std::string::npos, label) == 0)
            return k;
    }
    return std::string::npos;
}

}   // namespace

std::string series_formula_name(std::string_view label)
{
    std::string out;
    bool        gap = false;
    for (char c : label)
    {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '_')
        {
            if (gap && !out.empty())
                out += '_';
            gap = false;
            out += c;
        }
        else
        {
            gap = true;
        }
    }
    if (!out.empty() && std::isdigit(static_cast<unsigned char>(out[0])))
        out.insert(out.begin(), '_');
    return out;
}

ExpressionPoints::ExpressionPoints(ExpressionEngine&                 engine,
                                   std::vector<ExpressionSeriesData> series)
    : engine_(&engine), series_(std::move(series)), match_(series_.size(), Match::Unknown),
      cursor_(series_.size(), 0), hole_(series_.size(), 0.0)
{
    const std::vector<std::string>& names = engine.variables();
    slots_.resize(names.size());
    values_.assign(names.size(), kNaN);
    for (size_t k = 0; k < names.size(); ++k)
    {
        const std::string& name      = names[k];
        Slot&              slot      = slots_[k];
        size_t             index     = 0;
        char               component = 0;
        if (name == "x" || name == "t")
            slot.source = Source::X;
        else if (name == "y")
            slot.source = Source::Y;
        else if (name == "i")
            slot.source = Source::Index;
        else if (name == "n")
            slot.source = Source::Count;
        else if (parse_series_name(name, index, component) && index < series_.size())
        {
            slot.series = index;
            slot.source = component == 'x'   ? Source::SeriesX
                          : component == 'y' ? Source::SeriesY
                                             : Source::SeriesCount;
        }
        else if (const size_t by_name = series_by_name(series_, name); by_name != std::string::npos)
        {
            slot.series = by_name;
            slot.source = Source::SeriesY;
        }
        if (slot.source == Source::Unknown)
            unknown_.push_back(name);
    }
    engine.reset_state();
}

std::vector<double> values_at_times(const ExpressionSeriesData& series,
                                    std::span<const float>      x,
                                    double                      x_offset)
{
    ExpressionEngine engine;
    engine.compile("s0_y", {.plain_names = true});
    ExpressionPoints points(engine, {series});
    points.set_target(x, x_offset);
    std::vector<double> out(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        out[i] = points.evaluate(static_cast<double>(x[i]), kNaN, i, x.size());
    return out;
}

std::optional<std::vector<float>> merged_times(std::span<const ExpressionSeriesData> series,
                                               double                                x_offset)
{
    const auto times = [](const ExpressionSeriesData& s)
    { return s.x.first(std::min(s.x.size(), s.y.size())); };
    std::vector<const ExpressionSeriesData*> used;
    for (const auto& s : series)
        if (!times(s).empty())
            used.push_back(&s);
    if (used.empty())
        return std::nullopt;

    const auto first = times(*used[0]);
    if (used[0]->x_offset == x_offset
        && std::all_of(used.begin() + 1,
                       used.end(),
                       [&](const ExpressionSeriesData* s)
                       {
                           const auto x = times(*s);
                           return s->x_offset == x_offset
                                  && std::equal(x.begin(), x.end(), first.begin(), first.end());
                       }))
        return std::vector<float>(first.begin(), first.end());

    std::vector<float> out;
    std::vector<float> next;
    for (const auto* s : used)
    {
        const auto x = times(*s);
        if (!is_time_axis(x))
            return std::nullopt;
        next.clear();
        next.reserve(out.size() + x.size());
        size_t i = 0;
        for (const float stored : x)
        {
            const float t =
                static_cast<float>(s->x_offset - x_offset + static_cast<double>(stored));
            while (i < out.size() && out[i] <= t)
                next.push_back(out[i++]);
            // The same instant stored with another offset is a rounding away.
            const double step  = std::max(float_step(t), float_step(stored));
            const bool   known = (!next.empty() && next.back() == t)
                               || (i > 0 && static_cast<double>(t) - out[i - 1] <= step)
                               || (i < out.size() && static_cast<double>(out[i]) - t <= step);
            if (!known)
                next.push_back(t);
        }
        next.insert(next.end(), out.begin() + static_cast<std::ptrdiff_t>(i), out.end());
        out.swap(next);
    }
    return out;
}

bool ExpressionPoints::reads_target_y() const
{
    return std::any_of(slots_.begin(),
                       slots_.end(),
                       [](const Slot& s) { return s.source == Source::Y; });
}

std::vector<size_t> ExpressionPoints::series_read() const
{
    std::vector<size_t> out;
    for (const Slot& s : slots_)
    {
        const bool reads = s.source == Source::SeriesX || s.source == Source::SeriesY
                           || s.source == Source::SeriesCount;
        if (reads && std::find(out.begin(), out.end(), s.series) == out.end())
            out.push_back(s.series);
    }
    return out;
}

std::string ExpressionPoints::unknown_names_error() const
{
    if (unknown_.empty())
        return {};
    std::string out = unknown_.size() == 1 ? "Unknown name " : "Unknown names ";
    for (size_t k = 0; k < unknown_.size(); ++k)
        out += (k > 0 ? ", '" : "'") + unknown_[k] + "'";
    out += ". Use x, t, y, i, n";
    if (series_.size() == 1)
        out += ", s0_y, s0_x, s0_n";
    else if (series_.size() > 1)
        out += ", s0_y ... s" + std::to_string(series_.size() - 1) + "_y (also _x, _n)";
    for (const auto& s : series_)
    {
        const std::string name = series_formula_name(s.label);
        const bool        built_in =
            name == "x" || name == "t" || name == "y" || name == "i" || name == "n";
        if (!name.empty() && !built_in)
        {
            out += " or a series name such as " + name;
            break;
        }
    }
    return out;
}

void ExpressionPoints::set_target(std::span<const float> x, double x_offset)
{
    target_x_      = x;
    target_offset_ = x_offset;
    has_target_    = true;
    std::fill(match_.begin(), match_.end(), Match::Unknown);
}

ExpressionPoints::Match ExpressionPoints::match(size_t k)
{
    if (match_[k] != Match::Unknown)
        return match_[k];
    const ExpressionSeriesData& s = series_[k];
    if (has_target_ && s.x.size() == target_x_.size() && s.x_offset == target_offset_
        && (s.x.data() == target_x_.data()
            || std::equal(s.x.begin(), s.x.end(), target_x_.begin())))
    {
        match_[k] = Match::ByIndex;
        return match_[k];
    }
    match_[k] = is_time_axis(s.x) ? Match::ByTime : Match::ByIndex;
    if (match_[k] == Match::ByTime)
        hole_[k] = kHoleSpacings * usual_spacing(s.x);
    return match_[k];
}

double ExpressionPoints::at_time(size_t                 k,
                                 std::span<const float> values,
                                 double                 rel,
                                 double                 resolution)
{
    const ExpressionSeriesData& s = series_[k];
    const size_t                n = std::min(s.x.size(), values.size());
    if (n == 0)
        return kNaN;
    if (!(rel >= s.x[0] && rel <= s.x[n - 1]))
    {
        // Outside the series, or NaN time.  Its own first and last sample can
        // look outside by a rounding, as stored in the target's x.
        const double slack = resolution + float_step(rel);
        if (rel < s.x[0] && s.x[0] - rel <= slack)
            return values[0];
        if (rel > s.x[n - 1] && rel - s.x[n - 1] <= slack)
            return values[n - 1];
        return kNaN;
    }
    // x[j] <= rel < x[j + 1]; points mostly come in order, so try the last interval first.
    size_t j = cursor_[k];
    if (j >= n || s.x[j] > rel || (j + 1 < n && s.x[j + 1] <= rel))
    {
        const auto end = s.x.begin() + static_cast<std::ptrdiff_t>(n);
        const auto it =
            std::upper_bound(s.x.begin(),
                             end,
                             rel,
                             [](double v, float e) { return v < static_cast<double>(e); });
        j = static_cast<size_t>(it - s.x.begin()) - 1;
    }
    cursor_[k]      = j;
    const double x0 = s.x[j];
    if (rel == x0 || j + 1 >= n)
        return values[j];
    const double x1 = s.x[j + 1];
    if (hole_[k] > 0.0 && x1 - x0 > hole_[k])
    {
        const double slack = resolution + float_step(rel);
        return rel - x0 <= slack ? values[j] : x1 - rel <= slack ? values[j + 1] : kNaN;
    }
    const double w = (rel - x0) / (x1 - x0);
    return static_cast<double>(values[j]) + w * (static_cast<double>(values[j + 1]) - values[j]);
}

double ExpressionPoints::evaluate(double x, double y, size_t i, size_t n)
{
    const double time = has_target_ && i < target_x_.size() ? static_cast<double>(target_x_[i]) : x;
    const double resolution = has_target_ && i < target_x_.size() ? float_step(target_x_[i]) : 0.0;
    for (size_t k = 0; k < slots_.size(); ++k)
    {
        const Slot& slot = slots_[k];
        double      v    = kNaN;
        switch (slot.source)
        {
            case Source::X:
                v = x;
                break;
            case Source::Y:
                v = y;
                break;
            case Source::Index:
                v = static_cast<double>(i);
                break;
            case Source::Count:
                v = static_cast<double>(n);
                break;
            case Source::SeriesX:
            case Source::SeriesY:
            {
                const auto& s      = series_[slot.series];
                const auto& values = slot.source == Source::SeriesX ? s.x : s.y;
                if (match(slot.series) == Match::ByIndex)
                {
                    if (i < values.size())
                        v = static_cast<double>(values[i]);
                }
                else
                {
                    // Offsets first: at a date's offset the sum of offset and
                    // x is coarser than a small x, and would miss a sample.
                    const double rel =
                        has_target_ ? target_offset_ - s.x_offset + time : time - s.x_offset;
                    v = at_time(slot.series, values, rel, resolution);
                }
                // s<k>_x is in the frame of `x`: relative to the target
                // series' x offset (absolute without a target).  Transforms
                // store x relative to the source's offset, so an absolute
                // value here added the offset twice.
                if (slot.source == Source::SeriesX && !std::isnan(v))
                    v += s.x_offset - (has_target_ ? target_offset_ : 0.0);
                break;
            }
            case Source::SeriesCount:
            {
                const auto& s = series_[slot.series];
                v             = static_cast<double>(std::min(s.x.size(), s.y.size()));
                break;
            }
            case Source::Unknown:
                break;
        }
        values_[k] = v;
    }
    return engine_->evaluate_values(values_, x);
}

void ExpressionPoints::reset()
{
    engine_->reset_state();
}

}   // namespace spectra
