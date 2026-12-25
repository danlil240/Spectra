#include "display/pointcloud_display.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>
#include <vector>

#include "display/config_blob.hpp"
#include "display/display_colors.hpp"
#include "display/pose_shape.hpp"
#include "display/setting_widgets.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

#include <sensor_msgs/msg/point_cloud2.hpp>

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

namespace
{
std::string color_text(const spectra::Color& color)
{
    return std::format("{:.3f}, {:.3f}, {:.3f}, {:.3f}", color.r, color.g, color.b, color.a);
}

// Of a cloud that lacks what the mode shows.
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
    subscription_.enable(context.node);
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for point cloud topic";
}

void PointCloudDisplay::on_disable()
{
    subscription_.disable();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void PointCloudDisplay::on_destroy()
{
    on_disable();
    clear_playback();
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

    DisplayFacts facts;
    subscription_.describe(facts);
    facts.expected = "point cloud";
    facts.has_data = cloud_.frame != nullptr;
    if (cloud_.frame)
    {
        facts.summary = std::to_string(cloud_.frame->point_count) + " pts";
        if (frames_decimated_ > 0)
        {
            facts.summary += " (dropped " + std::to_string(points_dropped_total_) + " pts in "
                             + std::to_string(frames_decimated_) + " frames)";
        }
        facts.pose_problem = cloud_.pose.problem();
    }
    show_state(std::move(facts));
}

void PointCloudDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    Cloud cloud;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!cloud_.frame || cloud_.frame->points.empty() || !cloud_.pose.valid())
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
        || entity_label_ != label || entity_color_ != color_text(flat_color_))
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
    entity_color_         = color_text(flat_color_);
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
        cloud.color_mode == ColorMode::Flat
            ? flat_color_
            : unpack_scene_rgba(pointcloud_default_color(cloud.color_mode));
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
        {"color", color_text(default_color)},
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

    if (current_mode == static_cast<int>(ColorMode::Flat))
        edit_color("Color", flat_color_, false);
    ImGui::SliderFloat("Point Size", &point_size_, 1.0f, 10.0f, "%.1f");
    slider("Max Points", max_points_, 1'000, 500'000);
    checkbox("Use Message Stamp", use_message_stamp_);

    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Latest points: %zu / %zu", frame->point_count, frame->original_point_count);
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
    }
    uint64_t dropped   = 0;
    uint64_t decimated = 0;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        dropped   = points_dropped_total_;
        decimated = frames_decimated_;
    }
    ImGui::Text("Dropped points (total): %llu", static_cast<unsigned long long>(dropped));
    ImGui::Text("Decimated frames: %llu", static_cast<unsigned long long>(decimated));
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void PointCloudDisplay::set_topic(const std::string& topic)
{
    if (topic == topic_)
        return;
    subscription_.restart();
    topic_ = topic;
    clear_playback();
}

std::string PointCloudDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("color_mode", static_cast<int>(color_mode_));
    out.set("point_size", point_size_);
    out.set("max_points", max_points_.load());
    out.set("use_message_stamp", use_message_stamp_.load());
    out.set("color", flat_color_);
    return out.text();
}

void PointCloudDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic             = topic_;
    int                color_mode        = static_cast<int>(color_mode_);
    int                max_points        = max_points_;
    bool               use_message_stamp = use_message_stamp_;
    in.get("topic", topic);
    in.get("color_mode", color_mode, 0, 3);
    in.get("point_size", point_size_, 0.1f, 100.0f);
    in.get("max_points", max_points, 1, std::numeric_limits<int>::max());
    in.get("use_message_stamp", use_message_stamp);
    in.get("color", flat_color_);

    set_topic(topic);
    max_points_        = max_points;
    use_message_stamp_ = use_message_stamp;
    std::lock_guard<std::mutex> lock(frame_mutex_);
    color_mode_ = static_cast<ColorMode>(color_mode);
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

void PointCloudDisplay::clear_playback()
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
    if (!subscription_.due(topic_discovery_, topic_, compatible_message_types()))
        return;
    subscription_.subscribe<sensor_msgs::msg::PointCloud2>(
        topic_,
        4,
        [this, topic = topic_](const sensor_msgs::msg::PointCloud2::ConstSharedPtr& msg)
        {
            const auto limit = static_cast<size_t>(std::max(1, max_points_.load()));
            if (auto frame = adapt_pointcloud_message(*msg, topic, limit))
                ingest_pointcloud_frame(std::move(*frame));
        });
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
