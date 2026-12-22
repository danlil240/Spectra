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
      cursor_(series_.size(), 0)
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
    // Only an x that never decreases is a time axis to interpolate on.
    bool increasing = !s.x.empty() && !std::isnan(s.x[0]);
    for (size_t j = 1; increasing && j < s.x.size(); ++j)
        increasing = s.x[j] >= s.x[j - 1];   // false for NaN too
    match_[k] = increasing ? Match::ByTime : Match::ByIndex;
    return match_[k];
}

double ExpressionPoints::at_time(size_t k, std::span<const float> values, double time)
{
    const ExpressionSeriesData& s = series_[k];
    const size_t                n = std::min(s.x.size(), values.size());
    if (n == 0)
        return kNaN;
    const double rel = time - s.x_offset;
    if (!(rel >= s.x[0] && rel <= s.x[n - 1]))
        return kNaN;   // outside the series, or NaN time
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
    const double w  = (rel - x0) / (x1 - x0);
    return static_cast<double>(values[j]) + w * (static_cast<double>(values[j + 1]) - values[j]);
}

double ExpressionPoints::evaluate(double x, double y, size_t i, size_t n)
{
    const double time = has_target_ && i < target_x_.size()
                            ? target_offset_ + static_cast<double>(target_x_[i])
                            : x;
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
                    v = at_time(slot.series, values, time);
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
