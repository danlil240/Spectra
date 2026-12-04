#include "display/odometry_display.hpp"

#include <algorithm>
#include <format>
#include <utility>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

void OdometryDisplay::on_frame(const MessageFrame& frame)
{
    if (!frame.problem.empty())
        return;
    // Another source, or a simulation or bag that started over.
    if (frame.frame_id != trail_frame_ || frame.stamp_ns < trail_stamp_ns_)
        on_clear();
    trail_frame_    = frame.frame_id;
    trail_stamp_ns_ = frame.stamp_ns;

    const auto& position = static_cast<const OdometryFrame&>(frame).pose.translation;
    if (!trail_.empty()
        && spectra::vec3_length(position - trail_.back()) < static_cast<double>(trail_spacing_))
        return;
    trail_.push_back(position);
    limit_trail();
    trail_changed_ = true;
}

void OdometryDisplay::limit_trail()
{
    const auto limit = static_cast<size_t>(trail_points_);
    // Some slack, so that a full trail is not moved down for every message.
    if (trail_.size() <= limit + limit / 8)
        return;
    trail_.erase(trail_.begin(), trail_.end() - static_cast<std::ptrdiff_t>(limit));
    trail_changed_ = true;
}

void OdometryDisplay::on_clear()
{
    trail_.clear();
    trail_frame_.clear();
    trail_stamp_ns_ = 0;
    trail_changed_  = true;
}

void OdometryDisplay::submit(SceneManager&             scene,
                             const MessageFrame&       frame,
                             const spectra::Transform& frame_pose)
{
    const auto& odometry = static_cast<const OdometryFrame&>(frame);

    SceneEntity entity = make_entity(frame, "odometry");
    entity.transform   = frame_pose.compose(odometry.pose);
    shape_.apply(entity);
    const auto add_vector = [&](const char* key, const spectra::vec3& v)
    { entity.properties.push_back({key, std::format("{:.3f}, {:.3f}, {:.3f}", v.x, v.y, v.z)}); };
    entity.properties.push_back({"child_frame", odometry.child_frame_id});
    add_vector("position", odometry.pose.translation);
    add_vector("linear_velocity", odometry.linear_velocity);
    add_vector("angular_velocity", odometry.angular_velocity);
    scene.add_entity(std::move(entity));

    SceneEntity ellipsoid = make_entity(frame, "pose_covariance", " covariance");
    if (covariance_.apply(ellipsoid, odometry, frame_pose))
        scene.add_entity(std::move(ellipsoid));

    if (!show_trail_ || trail_.size() < 2)
        return;
    if (trail_changed_ || !trail_entity_)
    {
        trail_changed_ = false;
        trail_origin_  = trail_.front();
        std::vector<spectra::ScenePointGpu> points;
        points.reserve(trail_.size());
        for (const auto& position : trail_)
        {
            const spectra::vec3 p = position - trail_origin_;
            points.push_back({static_cast<float>(p.x),
                              static_cast<float>(p.y),
                              static_cast<float>(p.z),
                              0xFFFFFFFFu});
        }
        ++trail_id_.generation;
        trail_entity_ =
            std::make_shared<SceneEntity>(make_entity(frame, "odometry_trail", " trail"));
        trail_entity_->polyline = ScenePolyline{trail_id_, make_scene_points(std::move(points))};
        trail_entity_->properties.push_back({"points", std::to_string(trail_.size())});
    }
    trail_entity_->polyline->width       = trail_width_;
    trail_entity_->color                 = trail_color_;
    trail_entity_->transform             = frame_pose;
    trail_entity_->transform.translation = frame_pose.transform_point(trail_origin_);
    scene.add_entity(trail_entity_);
}

std::string OdometryDisplay::describe(const MessageFrame& frame) const
{
    const auto& odometry = static_cast<const OdometryFrame&>(frame);
    return std::format("{} at {:.2f}, {:.2f}, {:.2f}, {:.2f} m/s",
                       odometry.child_frame_id.empty() ? "Pose" : odometry.child_frame_id,
                       odometry.pose.translation.x,
                       odometry.pose.translation.y,
                       odometry.pose.translation.z,
                       spectra::vec3_length(odometry.linear_velocity));
}

void OdometryDisplay::draw_settings()
{
#ifdef SPECTRA_USE_IMGUI
    shape_.draw_settings();
    covariance_.draw_settings();
    ImGui::Checkbox("Trail", &show_trail_);
    if (show_trail_)
    {
        if (ImGui::SliderInt("Trail Points",
                             &trail_points_,
                             2,
                             kMaxTrailPoints,
                             "%d",
                             ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
            limit_trail();
        ImGui::SliderFloat("Trail Spacing",
                           &trail_spacing_,
                           0.0f,
                           2.0f,
                           "%.2f m",
                           ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Trail Width",
                           &trail_width_,
                           1.0f,
                           8.0f,
                           "%.1f px",
                           ImGuiSliderFlags_AlwaysClamp);
        edit_color("Trail Color", trail_color_);
        if (ImGui::Button("Clear Trail"))
            on_clear();
    }
#endif
}

void OdometryDisplay::write_config(ConfigWriter& out) const
{
    shape_.write_config(out);
    covariance_.write_config(out);
    out.set("trail", show_trail_);
    out.set("trail_points", trail_points_);
    out.set("trail_spacing", trail_spacing_);
    out.set("trail_width", trail_width_);
    out.set("trail_color", trail_color_);
}

void OdometryDisplay::read_config(const ConfigReader& in)
{
    shape_.read_config(in);
    covariance_.read_config(in);
    in.get("trail", show_trail_);
    in.get("trail_points", trail_points_, 2, kMaxTrailPoints);
    in.get("trail_spacing", trail_spacing_, 0.0f, 2.0f);
    in.get("trail_width", trail_width_, 1.0f, 8.0f);
    in.get("trail_color", trail_color_);
}

}   // namespace spectra::adapters::ros2
