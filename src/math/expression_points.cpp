#include "math/expression_points.hpp"

#include "math/expression_engine.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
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

}   // namespace

ExpressionPoints::ExpressionPoints(ExpressionEngine&                 engine,
                                   std::vector<ExpressionSeriesData> series)
    : engine_(&engine), series_(std::move(series))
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
        if (slot.source == Source::Unknown)
            unknown_.push_back(name);
    }
    engine.reset_state();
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
    return out;
}

double ExpressionPoints::evaluate(double x, double y, size_t i, size_t n)
{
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
            {
                const auto& s = series_[slot.series].x;
                if (i < s.size())
                    v = s[i];
                break;
            }
            case Source::SeriesY:
            {
                const auto& s = series_[slot.series].y;
                if (i < s.size())
                    v = s[i];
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
