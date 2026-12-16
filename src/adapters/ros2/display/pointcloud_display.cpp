#include "display/pointcloud_display.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <utility>
#include <vector>

#include "display/display_colors.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

namespace
{
uint32_t pointcloud_default_color(PointCloudDisplay::ColorMode mode)
{
    switch (mode)
    {
        case PointCloudDisplay::ColorMode::Flat:
            return pack_rgba(132, 206, 255, 255);
        case PointCloudDisplay::ColorMode::Intensity:
            return pack_rgba(255, 214, 92, 255);
        case PointCloudDisplay::ColorMode::Height:
            return pack_rgba(170, 228, 130, 255);
        case PointCloudDisplay::ColorMode::RGB:
            return pack_rgba(255, 255, 255, 255);
    }
    return pack_rgba(132, 206, 255, 255);
}

bool has_point_colors(const PointCloudFrame& frame, PointCloudDisplay::ColorMode mode)
{
    switch (mode)
    {
        case PointCloudDisplay::ColorMode::Flat:
            return false;
        case PointCloudDisplay::ColorMode::Intensity:
            return frame.has_intensity;
        case PointCloudDisplay::ColorMode::Height:
            return true;
        case PointCloudDisplay::ColorMode::RGB:
            return frame.has_rgb;
    }
    return false;
}

// The cloud relative to its centroid, coloured for one mode.
std::shared_ptr<const ScenePointData> build_points(const PointCloudFrame&       frame,
                                                   PointCloudDisplay::ColorMode mode)
{
    const uint32_t default_rgba = pointcloud_default_color(mode);
    const bool     colored      = has_point_colors(frame, mode);
    const auto     min_z        = static_cast<float>(frame.min_bounds.z);
    const auto     max_z        = static_cast<float>(frame.max_bounds.z);

    std::vector<spectra::ScenePointGpu> points;
    points.reserve(frame.points.size());
    for (const auto& point : frame.points)
    {
        uint32_t rgba = default_rgba;
        if (colored && mode == PointCloudDisplay::ColorMode::RGB && point.has_rgb)
        {
            rgba = point.rgba | 0xFF000000u;   // drivers leave the alpha byte unset
        }
        else if (colored && mode == PointCloudDisplay::ColorMode::Intensity && point.has_intensity)
        {
            rgba = gradient_color(
                normalize_range(point.intensity, frame.min_intensity, frame.max_intensity));
        }
        else if (colored && mode == PointCloudDisplay::ColorMode::Height)
        {
            rgba =
                gradient_color(normalize_range(static_cast<float>(point.position.z), min_z, max_z));
        }
        points.push_back({static_cast<float>(point.position.x - frame.centroid.x),
                          static_cast<float>(point.position.y - frame.centroid.y),
                          static_cast<float>(point.position.z - frame.centroid.z),
                          rgba});
    }
    return make_scene_points(std::move(points));
}
}   // namespace

PointCloudDisplay::PointCloudDisplay()
{
    set_topic("/points");
}

void PointCloudDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for point cloud topic";
}

void PointCloudDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void PointCloudDisplay::on_destroy()
{
    on_disable();
    std::lock_guard<std::mutex> lock(frame_mutex_);
    cloud_ = {};
}

void PointCloudDisplay::on_update(float)
{
    ensure_subscription();

    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (cloud_.frame)
        cloud_.pose.resolve(tf_buffer_,
                            fixed_frame_,
                            cloud_.frame->frame_id,
                            use_message_stamp_ ? cloud_.frame->stamp_ns : 0);
    if (status_ == DisplayStatus::Disabled)
        return;

    if (!cloud_.frame)
    {
        status_      = DisplayStatus::Warn;
        status_text_ = subscribed_topic_.empty() ? "Waiting for point cloud topic"
                                                 : "Subscribed, no point cloud received";
        return;
    }

    status_      = DisplayStatus::Ok;
    status_text_ = std::to_string(cloud_.frame->point_count) + " pts";
    if (frames_decimated_ > 0)
    {
        status_text_ += " (dropped " + std::to_string(points_dropped_total_) + " pts in "
                        + std::to_string(frames_decimated_) + " frames)";
    }
    apply_pose_problem(cloud_.pose.problem());
}

void PointCloudDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    Cloud cloud;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!cloud_.frame || !cloud_.pose.valid())
            return;
        if (!cloud_.points || cloud_.color_mode != color_mode_)
        {
            cloud_.points     = build_points(*cloud_.frame, color_mode_);
            cloud_.color_mode = color_mode_;
            cloud_.generation = ++generation_;
        }
        cloud = cloud_;
    }

    const std::string& label = topic_.empty() ? cloud.frame->topic : topic_;
    if (!entity_ || entity_generation_ != cloud.generation || entity_point_size_ != point_size_
        || entity_label_ != label)
    {
        entity_label_ = label;
        rebuild_entity(cloud);
    }
    entity_->transform             = cloud.pose.transform();
    entity_->transform.translation = entity_->transform.transform_point(cloud.frame->centroid);
    scene.add_entity(entity_);
}

void PointCloudDisplay::rebuild_entity(const Cloud& cloud)
{
    const PointCloudFrame& frame = *cloud.frame;

    entity_               = std::make_shared<SceneEntity>();
    entity_generation_    = cloud.generation;
    entity_point_size_    = point_size_;
    entity_->type         = "pointcloud";
    entity_->label        = entity_label_.empty() ? display_name() : entity_label_;
    entity_->display_name = display_name();
    entity_->topic        = frame.topic;
    entity_->frame_id     = frame.frame_id;
    entity_->scale        = frame.max_bounds - frame.min_bounds;
    entity_->stamp_ns     = frame.stamp_ns;

    const bool    colored = has_point_colors(frame, cloud.color_mode);
    ScenePointSet point_set;
    point_set.id              = {scene_key_, cloud.generation};
    point_set.data            = cloud.points;
    point_set.point_size      = point_size_;
    point_set.per_point_color = colored;
    entity_->point_set        = std::move(point_set);

    const spectra::Color default_color =
        unpack_scene_rgba(pointcloud_default_color(cloud.color_mode));
    if (!colored)
        entity_->color = default_color;

    entity_->properties = {
        {"points", std::to_string(frame.point_count)},
        {"input_points", std::to_string(frame.original_point_count)},
        {"color_mode", color_mode_name(cloud.color_mode)},
        {"gpu_color_mode", colored ? "per-point" : "flat"},
        {"point_size", std::to_string(point_size_)},
        {"has_rgb", frame.has_rgb ? "true" : "false"},
        {"has_intensity", frame.has_intensity ? "true" : "false"},
        {"color",
         std::format("{:.3f}, {:.3f}, {:.3f}, {:.3f}",
                     default_color.r,
                     default_color.g,
                     default_color.b,
                     default_color.a)},
    };
}

void PointCloudDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    const char* modes[]      = {"Flat", "Intensity", "Height", "RGB"};
    int         current_mode = static_cast<int>(color_mode_);
    if (ImGui::Combo("Color Mode", &current_mode, modes, 4))
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        color_mode_ = static_cast<ColorMode>(current_mode);
    }

    ImGui::SliderFloat("Point Size", &point_size_, 1.0f, 10.0f, "%.1f");
    ImGui::SliderInt("Max Points", &max_points_, 1'000, 500'000);
    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);

    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Latest points: %zu / %zu", frame->point_count, frame->original_point_count);
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
    }
    ImGui::Text("Dropped points (total): %llu",
                static_cast<unsigned long long>(points_dropped_total_));
    ImGui::Text("Decimated frames: %llu", static_cast<unsigned long long>(frames_decimated_));
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void PointCloudDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    topic_.copy(topic_input_.data(), topic_input_.size() - 1);
    topic_input_[std::min(topic_.size(), topic_input_.size() - 1)] = '\0';
    subscribe_retry_.request();
}

std::string PointCloudDisplay::serialize_config_blob() const
{
    return std::format(
        "topic={};color_mode={};point_size={:.2f};max_points={};use_message_stamp={}",
        topic_,
        static_cast<int>(color_mode_),
        point_size_,
        max_points_,
        use_message_stamp_ ? 1 : 0);
}

void PointCloudDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    char  topic[256]        = {};
    int   color_mode        = static_cast<int>(color_mode_);
    float point_size        = point_size_;
    int   max_points        = max_points_;
    int   use_message_stamp = use_message_stamp_ ? 1 : 0;
    if (std::sscanf(blob.c_str(),
                    "topic=%255[^;];color_mode=%d;point_size=%f;max_points=%d;use_message_stamp=%d",
                    topic,
                    &color_mode,
                    &point_size,
                    &max_points,
                    &use_message_stamp)
        >= 1)
    {
        set_topic(topic);
        {
            std::lock_guard<std::mutex> lock(frame_mutex_);
            color_mode_ = static_cast<ColorMode>(std::clamp(color_mode, 0, 3));
        }
        if (point_size > 0.0f)
            point_size_ = point_size;
        if (max_points > 0)
            max_points_ = max_points;
        use_message_stamp_ = use_message_stamp != 0;
    }
}

void PointCloudDisplay::ingest_pointcloud_frame(PointCloudFrame frame)
{
    Cloud cloud;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        cloud.color_mode = color_mode_;
    }
    // Colour the points here, on the thread that received the message.
    cloud.points = build_points(frame, cloud.color_mode);
    cloud.frame  = std::make_shared<const PointCloudFrame>(std::move(frame));

    const FrameContext context = message_frame_context();
    cloud.pose.resolve(context.tf_buffer,
                       context.fixed_frame,
                       cloud.frame->frame_id,
                       use_message_stamp_ ? cloud.frame->stamp_ns : 0);

    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (cloud.frame->original_point_count > cloud.frame->point_count)
    {
        points_dropped_total_ += cloud.frame->original_point_count - cloud.frame->point_count;
        ++frames_decimated_;
    }
    cloud.generation = ++generation_;
    cloud_           = std::move(cloud);
}

void PointCloudDisplay::clear_playback_frame()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    cloud_ = {};
}

std::shared_ptr<const PointCloudFrame> PointCloudDisplay::latest_frame() const
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    return cloud_.frame;
}

void PointCloudDisplay::ensure_subscription()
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
    if (info.types.front() != "sensor_msgs/msg/PointCloud2")
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscription_ = node_->create_subscription<sensor_msgs::msg::PointCloud2>(
        topic_,
        rclcpp::QoS(rclcpp::KeepLast(4)).best_effort(),
        [this](const sensor_msgs::msg::PointCloud2::ConstSharedPtr msg)
        {
            auto frame = adapt_pointcloud_message(*msg,
                                                  topic_,
                                                  static_cast<size_t>(std::max(1, max_points_)));
            if (frame.has_value())
                ingest_pointcloud_frame(std::move(*frame));
        });

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

const char* PointCloudDisplay::color_mode_name(ColorMode mode)
{
    switch (mode)
    {
        case ColorMode::Flat:
            return "flat";
        case ColorMode::Intensity:
            return "intensity";
        case ColorMode::Height:
            return "height";
        case ColorMode::RGB:
            return "rgb";
    }
    return "flat";
}

}   // namespace spectra::adapters::ros2
