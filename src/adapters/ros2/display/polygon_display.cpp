#include "display/polygon_display.hpp"

#include <utility>
#include <vector>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void PolygonDisplay::on_frame(const MessageFrame& frame)
{
    const auto& polygon = static_cast<const PolygonFrame&>(frame);
    entity_.reset();
    if (polygon.points.size() < 2)
        return;

    origin_ = polygon.points.front();
    std::vector<spectra::ScenePointGpu> points;
    points.reserve(polygon.points.size() + 1);
    for (const auto& point : polygon.points)
    {
        const spectra::vec3 p = point - origin_;
        points.push_back({static_cast<float>(p.x),
                          static_cast<float>(p.y),
                          static_cast<float>(p.z),
                          0xFFFFFFFFu});
    }
    points.push_back(points.front());

    ++id_.generation;
    entity_           = std::make_shared<SceneEntity>(make_entity(frame, "polygon"));
    entity_->polyline = ScenePolyline{id_, make_scene_points(std::move(points))};
    entity_->properties.push_back({"points", std::to_string(polygon.points.size())});
}

void PolygonDisplay::submit(SceneManager& scene,
                            const MessageFrame&,
                            const spectra::Transform& frame_pose)
{
    if (!entity_)
        return;
    entity_->polyline->width       = width_;
    entity_->color                 = color_;
    entity_->transform             = frame_pose;
    entity_->transform.translation = frame_pose.transform_point(origin_);
    scene.add_entity(entity_);
}

std::string PolygonDisplay::describe(const MessageFrame& frame) const
{
    return std::to_string(static_cast<const PolygonFrame&>(frame).points.size()) + " points";
}

void PolygonDisplay::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::SliderFloat("Line Width", &width_, 1.0f, 8.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
    edit_color("Color", color_);
#endif
}

void PolygonDisplay::write_config(ConfigWriter& out) const
{
    out.set("line_width", width_);
    out.set("color", color_);
}

void PolygonDisplay::read_config(const ConfigReader& in)
{
    in.get("line_width", width_, 1.0f, 8.0f);
    in.get("color", color_);
}

}   // namespace spectra::adapters::ros2
