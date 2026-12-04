#include "display/path_display.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#include "display/display_qos.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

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
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for path topic";
}

void PathDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void PathDisplay::on_destroy()
{
    on_disable();
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.reset();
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
    if (status_ == DisplayStatus::Disabled)
        return;

    if (!latest_frame_)
    {
        status_ = DisplayStatus::Warn;
        status_text_ =
            subscribed_topic_.empty() ? "Waiting for path topic" : "Subscribed, no path received";
        return;
    }

    status_      = DisplayStatus::Ok;
    status_text_ = std::to_string(latest_frame_->pose_count) + " poses";
    apply_pose_problem(pose_.problem());
}

void PathDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    std::shared_ptr<const PathFrame> frame;
    spectra::Transform               transform;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!latest_frame_ || !pose_.valid())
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
    if (entity_->color.a != alpha_ || entity_->polyline->width != line_width_)
    {
        entity_->color.a         = alpha_;
        entity_->polyline->width = line_width_;
        arrows_->color.a         = alpha_;
    }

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
    entity_->color        = {0.31f, 0.78f, 1.0f, alpha_};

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

    auto instances = std::make_shared<SceneInstanceData>();
    for (size_t i = 0; i < frame.orientations.size() && i < frame.points.size(); ++i)
    {
        // Local columns: cone width along Y and Z of the pose, its axis along X.
        const spectra::quat& q      = frame.orientations[i];
        const spectra::vec3  x      = spectra::quat_rotate(q, {1.0, 0.0, 0.0}) * length;
        const spectra::vec3  y      = spectra::quat_rotate(q, {0.0, 1.0, 0.0}) * (length * 0.35);
        const spectra::vec3  z      = spectra::quat_rotate(q, {0.0, 0.0, 1.0}) * (length * 0.35);
        const spectra::vec3  centre = frame.points[i] - frame.centroid + x * 0.5;
        if (!std::isfinite(centre.x + centre.y + centre.z))
            continue;
        spectra::SceneInstanceGpu instance;
        const spectra::vec3       columns[4]{y, z, x, centre};
        for (size_t column = 0; column < 4; ++column)
        {
            instance.rows[column]     = static_cast<float>(columns[column].x);
            instance.rows[4 + column] = static_cast<float>(columns[column].y);
            instance.rows[8 + column] = static_cast<float>(columns[column].z);
        }
        instances->instances.push_back(instance);
        instances->bounds.include(centre);
    }
    instances->bounds.expand(length * 0.5);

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
    ImGui::SliderFloat("Alpha", &alpha_, 0.1f, 1.0f, "%.2f");
    ImGui::Checkbox("Pose Arrows", &show_pose_arrows_);
    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);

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
    topic_ = topic;
    topic_.copy(topic_input_.data(), topic_input_.size() - 1);
    topic_input_[std::min(topic_.size(), topic_input_.size() - 1)] = '\0';
    subscribe_retry_.request();
}

std::string PathDisplay::serialize_config_blob() const
{
    return std::format(
        "topic={};line_width={:.2f};alpha={:.2f};pose_arrows={};use_message_stamp={}",
        topic_,
        line_width_,
        alpha_,
        show_pose_arrows_ ? 1 : 0,
        use_message_stamp_ ? 1 : 0);
}

void PathDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    char  topic[256]        = {};
    float line_width        = line_width_;
    float alpha             = alpha_;
    int   pose_arrows       = show_pose_arrows_ ? 1 : 0;
    int   use_message_stamp = use_message_stamp_ ? 1 : 0;
    if (std::sscanf(blob.c_str(),
                    "topic=%255[^;];line_width=%f;alpha=%f;pose_arrows=%d;use_message_stamp=%d",
                    topic,
                    &line_width,
                    &alpha,
                    &pose_arrows,
                    &use_message_stamp)
        >= 1)
    {
        set_topic(topic);
        if (line_width > 0.0f)
            line_width_ = line_width;
        alpha_             = std::clamp(alpha, 0.1f, 1.0f);
        show_pose_arrows_  = pose_arrows != 0;
        use_message_stamp_ = use_message_stamp != 0;
    }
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

void PathDisplay::clear_playback_frame()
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
#ifdef SPECTRA_USE_ROS2
    if (!subscribe_retry_.due())
        return;

    subscription_.reset();
    subscribed_topic_.clear();

    if (!node_ || !topic_discovery_ || topic_.empty())
        return;

    const TopicInfo info = topic_discovery_->topic(topic_);
    if (info.name.empty() || info.types.empty())
    {
        status_      = DisplayStatus::Warn;
        status_text_ = "Topic not discovered yet";
        return;
    }
    if (info.types.front() != "nav_msgs/msg/Path")
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscription_ = node_->create_subscription<nav_msgs::msg::Path>(
        topic_,
        latched_display_qos(*node_, topic_, 4),
        [this](const nav_msgs::msg::Path::SharedPtr msg)
        {
            auto frame = adapt_path_message(*msg, topic_);
            if (frame.has_value())
                ingest_path_frame(std::move(*frame));
        });

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

}   // namespace spectra::adapters::ros2
