#include "display/range_display.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <utility>

namespace spectra::adapters::ros2
{

void RangeDisplay::submit(SceneManager&             scene,
                          const MessageFrame&       frame,
                          const spectra::Transform& frame_pose)
{
    const auto& range = static_cast<const RangeFrame&>(frame);
    if (!range.detected)
        return;

    // A cone stops making sense well before 180 degrees.
    const double half_angle = std::clamp(range.field_of_view, 0.001, 2.8) * 0.5;
    const double diameter   = 2.0 * range.distance * std::tan(half_angle);

    // The tip of the built-in cone is at +Z; here it goes to the sensor.
    const spectra::Transform cone{
        {range.distance * 0.5, 0.0, 0.0},
        spectra::quat_from_axis_angle({0.0, 1.0, 0.0}, -std::numbers::pi / 2.0)};

    SceneEntity entity = make_entity(frame, "range");
    entity.primitive   = ScenePrimitive::Cone;
    entity.transform   = frame_pose.compose(cone);
    entity.scale       = {diameter, diameter, range.distance};
    entity.color       = color_;
    entity.properties  = {
        {"range_m", std::format("{:.3f}", range.range)},
        {"min_range_m", std::format("{:.3f}", range.min_range)},
        {"max_range_m", std::format("{:.3f}", range.max_range)},
        {"field_of_view_deg",
          std::format("{:.1f}", range.field_of_view * 180.0 / std::numbers::pi)},
    };
    scene.add_entity(std::move(entity));
}

std::string RangeDisplay::describe(const MessageFrame& frame) const
{
    const auto& range = static_cast<const RangeFrame&>(frame);
    return range.detected ? std::format("{:.2f} m", range.distance)
                          : std::format("Nothing in range ({:.2f} to {:.2f} m)",
                                        range.min_range,
                                        range.max_range);
}

void RangeDisplay::draw_settings()
{
    edit_color("Color", color_);
}

void RangeDisplay::write_config(ConfigWriter& out) const
{
    out.set("color", color_);
}

void RangeDisplay::read_config(const ConfigReader& in)
{
    in.get("color", color_);
}

}   // namespace spectra::adapters::ros2
