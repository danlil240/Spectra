#include "display/path_display.hpp"

#include <algorithm>
#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#include "display/config_blob.hpp"
#include "display/pose_shape.hpp"
#include "display/setting_widgets.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

#include <nav_msgs/msg/path.hpp>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

PathDisplay::PathDisplay()
{
    set_topic("/plan");
}

void PathDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
    subscription_.enable(context.node);
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for path topic";
}

void PathDisplay::on_disable()
{
    subscription_.disable();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void PathDisplay::on_destroy()
{
    on_disable();
    clear_playback();
}

void PathDisplay::on_update(float)
{
    ensure_subscription();

    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (latest_frame_)
        pose_.resolve(tf_buffer_,
                      fixed_frame_,
                      latest_frame_->frame_id,
                      use_message_stamp_ ? latest_frame_->stamp_ns : 0);

    DisplayFacts facts;
    subscription_.describe(facts);
    facts.expected = "path";
    facts.has_data = latest_frame_ != nullptr;
    if (latest_frame_)
    {
        facts.summary      = std::to_string(latest_frame_->pose_count) + " poses";
        facts.pose_problem = pose_.problem();
    }
    show_state(std::move(facts));
}

void PathDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    std::shared_ptr<const PathFrame> frame;
    spectra::Transform               transform;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!latest_frame_ || latest_frame_->points.empty() || !pose_.valid())
            return;
        frame     = latest_frame_;
        transform = pose_.transform();
    }

    if (frame != built_frame_ || topic_ != built_label_)
    {
        built_frame_ = frame;
        built_label_ = topic_;
        rebuild_entity(*frame);
    }
    entity_->color           = color_;
    entity_->color.a         = alpha_;
    entity_->polyline->width = line_width_;
    arrows_->color           = entity_->color;

    transform.translation = transform.transform_point(frame->centroid);
    entity_->transform    = transform;
    scene.add_entity(entity_);
    if (show_pose_arrows_ && !frame->orientations.empty())
    {
        arrows_->transform = transform;
        scene.add_entity(arrows_);
    }
}

void PathDisplay::rebuild_entity(const PathFrame& frame)
{
    std::vector<spectra::ScenePointGpu> points;
    points.reserve(frame.points.size());
    for (const auto& point : frame.points)
    {
        const spectra::vec3 local = point - frame.centroid;
        points.push_back({static_cast<float>(local.x),
                          static_cast<float>(local.y),
                          static_cast<float>(local.z),
                          0xFFFFFFFFu});
    }

    entity_               = std::make_shared<SceneEntity>();
    entity_->type         = "path";
    entity_->label        = topic_.empty() ? display_name() : topic_;
    entity_->display_name = display_name();
    entity_->topic        = frame.topic;
    entity_->frame_id     = frame.frame_id;
    entity_->scale        = frame.max_bounds - frame.min_bounds;
    entity_->stamp_ns     = frame.stamp_ns;

    ++line_id_.generation;
    ScenePolyline polyline;
    polyline.id       = line_id_;
    polyline.data     = make_scene_points(std::move(points));
    polyline.width    = line_width_;
    entity_->polyline = std::move(polyline);

    entity_->properties = {
        {"poses", std::to_string(frame.pose_count)},
        {"length_m", std::to_string(frame.path_length_m)},
        {"pose_arrows", show_pose_arrows_ ? "true" : "false"},
    };

    // A cone along +X of every pose, about as long as the poses are apart.
    const double spacing = frame.pose_count > 1
                               ? frame.path_length_m / static_cast<double>(frame.pose_count - 1)
                               : 0.3;
    const double length  = std::clamp(spacing * 0.8, 0.05, 0.5);

    std::vector<spectra::Transform> poses;
    poses.reserve(frame.orientations.size());
    for (size_t i = 0; i < frame.orientations.size() && i < frame.points.size(); ++i)
        poses.push_back({frame.points[i], frame.orientations[i]});
    auto instances = make_pose_instances(poses, frame.centroid, 0.0, length, length * 0.35);

    ++arrows_id_.generation;
    arrows_            = std::make_shared<SceneEntity>(*entity_);
    arrows_->type      = "path_poses";
    arrows_->label     = entity_->label + " poses";
    arrows_->polyline  = std::nullopt;
    arrows_->primitive = ScenePrimitive::Cone;
    arrows_->instances = SceneInstances{arrows_id_, std::move(instances)};
}

void PathDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    ImGui::SliderFloat("Line Width", &line_width_, 1.0f, 8.0f, "%.1f");
    edit_color("Color", color_, false);
    ImGui::SliderFloat("Alpha", &alpha_, 0.1f, 1.0f, "%.2f");
    ImGui::Checkbox("Pose Arrows", &show_pose_arrows_);
    checkbox("Use Message Stamp", use_message_stamp_);

    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Poses: %zu", frame->pose_count);
        ImGui::Text("Length: %.2f m", frame->path_length_m);
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
    }
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void PathDisplay::set_topic(const std::string& topic)
{
    if (topic == topic_)
        return;
    subscription_.restart();
    topic_ = topic;
    clear_playback();
}

std::string PathDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("line_width", line_width_);
    out.set("alpha", alpha_);
    out.set("pose_arrows", show_pose_arrows_);
    out.set("use_message_stamp", use_message_stamp_.load());
    out.set("color", color_);
    return out.text();
}

void PathDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic;
    if (in.get("topic", topic))
        set_topic(topic);
    in.get("line_width", line_width_, 0.5f, 100.0f);
    in.get("alpha", alpha_, 0.1f, 1.0f);
    in.get("pose_arrows", show_pose_arrows_);
    bool use_message_stamp = use_message_stamp_;
    if (in.get("use_message_stamp", use_message_stamp))
        use_message_stamp_ = use_message_stamp;
    in.get("color", color_);
}

void PathDisplay::ingest_path_frame(PathFrame frame)
{
    auto               shared  = std::make_shared<const PathFrame>(std::move(frame));
    const FrameContext context = message_frame_context();
    FramePose          pose;
    pose.resolve(context.tf_buffer,
                 context.fixed_frame,
                 shared->frame_id,
                 use_message_stamp_ ? shared->stamp_ns : 0);

    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_ = std::move(shared);
    pose_         = std::move(pose);
}

void PathDisplay::clear_playback()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.reset();
    pose_.reset();
}

std::shared_ptr<const PathFrame> PathDisplay::latest_frame() const
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    return latest_frame_;
}

void PathDisplay::ensure_subscription()
{
    if (!subscription_.due(topic_discovery_, topic_, compatible_message_types()))
        return;
    subscription_.subscribe<nav_msgs::msg::Path>(
        topic_,
        4,
        [this, topic = topic_](const nav_msgs::msg::Path::ConstSharedPtr& msg)
        {
            if (auto frame = adapt_path_message(*msg, topic))
                ingest_path_frame(std::move(*frame));
        });
}

}   // namespace spectra::adapters::ros2
