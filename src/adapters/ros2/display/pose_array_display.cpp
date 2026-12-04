#include "display/pose_array_display.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void PoseArrayDisplay::rebuild(const PoseArrayFrame& frame)
{
    origin_             = frame.poses.front().translation;
    const double length = static_cast<double>(length_);

    const auto build = [&](const char* label, ScenePrimitive primitive, SceneResourceId& id)
    {
        const bool head      = primitive == ScenePrimitive::Cone;
        auto       instances = make_pose_instances(frame.poses,
                                             origin_,
                                             head ? length * 0.7 : 0.0,
                                             head ? length * 0.3 : length * 0.7,
                                             head ? length * 0.22 : length * 0.07);
        ++id.generation;
        auto entity       = std::make_shared<SceneEntity>(make_entity(frame, "pose_array", label));
        entity->primitive = primitive;
        entity->instances = SceneInstances{id, std::move(instances)};
        entity->properties.push_back({"poses", std::to_string(frame.poses.size())});
        return entity;
    };
    shafts_ = build("", ScenePrimitive::Cylinder, shafts_id_);
    heads_  = build(" heads", ScenePrimitive::Cone, heads_id_);
}

void PoseArrayDisplay::submit(SceneManager&             scene,
                              const MessageFrame&       frame,
                              const spectra::Transform& frame_pose)
{
    const auto& poses = static_cast<const PoseArrayFrame&>(frame);
    if (poses.poses.empty())
        return;
    if (changed_)
    {
        changed_ = false;
        rebuild(poses);
    }
    for (const auto& entity : {shafts_, heads_})
    {
        entity->color                 = color_;
        entity->transform             = frame_pose;
        entity->transform.translation = frame_pose.transform_point(origin_);
        scene.add_entity(entity);
    }
}

std::string PoseArrayDisplay::describe(const MessageFrame& frame) const
{
    const auto& poses = static_cast<const PoseArrayFrame&>(frame);
    std::string text  = std::to_string(poses.poses.size()) + " poses";
    if (poses.dropped > 0)
        text += ", " + std::to_string(poses.dropped) + " not finite";
    return text;
}

void PoseArrayDisplay::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    if (ImGui::SliderFloat("Arrow Length",
                           &length_,
                           0.02f,
                           10.0f,
                           "%.2f m",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
        changed_ = true;
    edit_color("Color", color_);
#endif
}

void PoseArrayDisplay::write_config(ConfigWriter& out) const
{
    out.set("length", length_);
    out.set("color", color_);
}

void PoseArrayDisplay::read_config(const ConfigReader& in)
{
    in.get("length", length_, 0.02f, 10.0f);
    in.get("color", color_);
    changed_ = true;
}

}   // namespace spectra::adapters::ros2
