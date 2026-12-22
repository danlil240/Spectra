#include "ros_plot_spec.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace spectra::adapters::ros2
{

std::vector<std::pair<std::string, std::string>> RosPlotSpec::fields() const
{
    std::vector<std::pair<std::string, std::string>> out;
    if (is_expression())
    {
        for (const ExpressionInput& in : inputs)
            out.emplace_back(in.topic, in.field_path);
        return out;
    }
    if (is_xy())
        out.emplace_back(topic, x_field);
    out.emplace_back(topic, field);
    return out;
}

std::vector<std::string> RosPlotSpec::topics() const
{
    std::vector<std::string> out;
    for (auto& [name, path] : fields())
    {
        if (std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    }
    return out;
}

bool valid_scale(double scale, double offset)
{
    return std::isfinite(scale) && scale != 0.0 && std::isfinite(offset);
}

std::string plot_label(const RosPlotSpec& spec)
{
    std::string out;
    if (spec.is_expression())
        out = spec.expression;
    else
        out = spec.field.empty() ? spec.topic : spec.topic + "/" + spec.field;
    if (spec.is_xy())
        out += " vs " + spec.x_field;
    if (spec.scale != 1.0)
        out += std::format(" x {:g}", spec.scale);
    if (spec.offset > 0.0)
        out += std::format(" + {:g}", spec.offset);
    else if (spec.offset < 0.0)
        out += std::format(" - {:g}", -spec.offset);
    return out;
}

}   // namespace spectra::adapters::ros2
