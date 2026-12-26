#include "core/x_unit.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <format>
#include <spectra/axes.hpp>
#include <utility>

#include "core/mathtext.hpp"

namespace spectra
{

namespace
{

std::string trim(std::string_view s)
{
    const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    while (!s.empty() && space(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && space(s.back()))
        s.remove_suffix(1);
    return std::string(s);
}

}   // namespace

std::string bracket_unit(std::string_view label)
{
    const std::string t = trim(label);
    if (t.size() < 3)
        return {};
    const char close = t.back();
    char       open  = 0;
    if (close == ')')
        open = '(';
    else if (close == ']')
        open = '[';
    else
        return {};
    // Match the bracket that opens the trailing group (allows "(m/s)").
    int depth = 0;
    for (size_t i = t.size(); i-- > 0;)
    {
        if (t[i] == close)
            ++depth;
        else if (t[i] == open && --depth == 0)
        {
            if (i == 0)
                return {};   // the whole label is in brackets: not a unit
            return trim(std::string_view(t).substr(i + 1, t.size() - i - 2));
        }
    }
    return {};
}

std::optional<double> seconds_per(std::string_view unit)
{
    constexpr std::pair<std::string_view, double> UNITS[] = {{"s", 1.0},
                                                             {"sec", 1.0},
                                                             {"ms", 1.0e-3},
                                                             {"us", 1.0e-6},
                                                             {"\xC2\xB5s", 1.0e-6},
                                                             {"\xCE\xBCs", 1.0e-6},
                                                             {"ns", 1.0e-9},
                                                             {"min", 60.0},
                                                             {"h", 3600.0}};
    for (const auto& [name, seconds] : UNITS)
        if (unit == name)
            return seconds;
    return std::nullopt;
}

XLabel x_label(const Axes& axes)
{
    const std::string text = mathtext::to_plain_text(axes.xlabel());
    XLabel            label;
    for (const char c : text)
        if (!std::isspace(static_cast<unsigned char>(c)))
            label.name += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    label.unit = bracket_unit(text);
    if (!label.unit.empty())
        label.name.erase(label.name.find_last_of("(["));
    else if (const size_t at = label.name.rfind('_'); at != std::string::npos)
    {
        // A column of a file: "time_s", "t_ms", "elapsed_time_us".
        const std::string before = label.name.substr(0, at);
        const std::string after  = label.name.substr(at + 1);
        if (seconds_per(after) && (before == "t" || before.find("time") != std::string::npos))
        {
            label.name = before;
            label.unit = after;
        }
    }
    return label;
}

std::string shift_unit(const Axes& axes)
{
    const Axes& plot = axes.is_twin() && axes.twin_host() ? *axes.twin_host() : axes;
    if (plot.xaxis_datetime())
        return "s";
    if (!plot.xlabel().empty())
        return x_label(plot).unit;
    for (const Axes* other : plot.shared_x_axes())
        if (other && !other->xlabel().empty())
            return x_label(*other).unit;
    return {};
}

std::string time_shift_text(double shift, std::string_view unit)
{
    const double size     = std::abs(shift);
    int          decimals = size >= 1000.0 ? 1 : 3;
    if (size > 0.0 && size < 0.1)
        decimals = static_cast<int>(std::ceil(-std::log10(size))) + 2;
    std::string text =
        decimals > 12 ? std::format("{:+.3g}", shift) : std::format("{:+.{}f}", shift, decimals);
    if (decimals <= 12)
    {
        const size_t keep = text.find('.') + (size >= 1000.0 ? 0 : 3);
        while (text.size() > keep && (text.back() == '0' || text.back() == '.'))
            text.pop_back();
    }
    if (!unit.empty())
        text.append(" ").append(unit);
    return text;
}

}   // namespace spectra
