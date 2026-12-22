#include "ros_plot_spec.hpp"

#include <cmath>
#include <format>

namespace spectra::adapters::ros2
{

bool valid_scale(double scale, double offset)
{
    return std::isfinite(scale) && scale != 0.0 && std::isfinite(offset);
}

std::string plot_label(const RosPlotSpec& spec)
{
    std::string out = spec.field.empty() ? spec.topic : spec.topic + "/" + spec.field;
    if (spec.scale != 1.0)
        out += std::format(" x {:g}", spec.scale);
    if (spec.offset > 0.0)
        out += std::format(" + {:g}", spec.offset);
    else if (spec.offset < 0.0)
        out += std::format(" - {:g}", -spec.offset);
    return out;
}

}   // namespace spectra::adapters::ros2
