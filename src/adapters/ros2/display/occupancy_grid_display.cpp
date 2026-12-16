#include "display/occupancy_grid_display.hpp"

#include <cstdio>
#include <format>
#include <utility>

#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

OccupancyGridDisplay::OccupancyGridDisplay()
{
    set_topic("/map");
}

void OccupancyGridDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for map topic";
}

void OccupancyGridDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void OccupancyGridDisplay::on_destroy()
{
    on_disable();
    std::lock_guard<std::mutex> lock(frame_mutex_);
    frame_.reset();
    pose_.reset();
}

void OccupancyGridDisplay::on_update(float)
{
    ensure_subscription();

    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (frame_)
        pose_.resolve(tf_buffer_, fixed_frame_, frame_->frame_id, frame_->stamp_ns);
    if (status_ == DisplayStatus::Disabled)
        return;
    if (!frame_)
    {
        status_      = DisplayStatus::Warn;
        status_text_ = subscribed_topic_.empty() ? "Waiting for map topic" : "Subscribed, no map";
        return;
    }
    status_      = DisplayStatus::Ok;
    status_text_ = "OK";
    apply_pose_problem(pose_.problem());
}

void OccupancyGridDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    std::shared_ptr<const OccupancyGridFrame> frame;
    spectra::Transform                        transform;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!frame_ || !frame_->image || !pose_.valid())
            return;
        frame     = frame_;
        transform = pose_.transform();
    }

    if (frame != built_frame_ || topic_ != built_topic_)
    {
        built_frame_ = frame;
        built_topic_ = topic_;
        rebuild_entity(*frame);
    }

    // The message gives the pose of the lower left corner; the picture is
    // placed by its centre.
    const spectra::Transform centre{{entity_->scale.x * 0.5, entity_->scale.y * 0.5, 0.0},
                                    spectra::quat_identity()};
    entity_->transform = transform.compose(frame->origin).compose(centre);
    entity_->color.a   = alpha_;
    scene.add_entity(entity_);
}

void OccupancyGridDisplay::rebuild_entity(const OccupancyGridFrame& frame)
{
    const double map_w = static_cast<double>(frame.width) * frame.resolution;
    const double map_h = static_cast<double>(frame.height) * frame.resolution;

    entity_               = std::make_shared<SceneEntity>();
    entity_->type         = "occupancy_grid";
    entity_->label        = topic_.empty() ? display_name() : topic_;
    entity_->display_name = display_name();
    entity_->topic        = frame.topic;
    entity_->frame_id     = frame.frame_id;
    entity_->scale        = {map_w, map_h, 1.0};
    entity_->stamp_ns     = frame.stamp_ns;
    entity_->billboard    = SceneBillboard{map_w, map_h};

    ++image_id_.generation;
    SceneImage image;
    image.id       = image_id_;
    image.data     = frame.image;
    image.flip_v   = true;   // row 0 is at the origin
    entity_->image = std::move(image);

    entity_->properties = {
        {"resolution", std::to_string(frame.resolution)},
        {"size", std::to_string(frame.width) + "x" + std::to_string(frame.height)},
    };
}

void OccupancyGridDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    subscribe_retry_.request();
}

void OccupancyGridDisplay::clear_playback()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    frame_.reset();
    pose_.reset();
    built_frame_.reset();
    entity_.reset();
}

void OccupancyGridDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    ImGui::SliderFloat("Alpha", &alpha_, 0.1f, 1.0f);
    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Resolution: %.3f m/px", frame->resolution);
        ImGui::Text("Size: %ux%u", frame->width, frame->height);
    }
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#else
    (void)alpha_;
#endif
}

std::string OccupancyGridDisplay::serialize_config_blob() const
{
    return std::format("topic={};alpha={:.3f}", topic_, alpha_);
}

void OccupancyGridDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    size_t pos = 0;
    while (pos < blob.size())
    {
        size_t semi = blob.find(';', pos);
        if (semi == std::string::npos)
            semi = blob.size();
        const std::string token = blob.substr(pos, semi - pos);
        if (token.rfind("topic=", 0) == 0)
        {
            set_topic(token.substr(6));
        }
        else if (token.rfind("alpha=", 0) == 0)
        {
            float a = alpha_;
            if (std::sscanf(token.c_str(), "alpha=%f", &a) == 1)
                alpha_ = a;
        }
        pos = semi + 1;
    }
}

void OccupancyGridDisplay::ingest_grid_frame(OccupancyGridFrame frame)
{
    auto               shared  = std::make_shared<const OccupancyGridFrame>(std::move(frame));
    const FrameContext context = message_frame_context();
    FramePose          pose;
    pose.resolve(context.tf_buffer, context.fixed_frame, shared->frame_id, shared->stamp_ns);

    std::lock_guard<std::mutex> lock(frame_mutex_);
    frame_ = std::move(shared);
    pose_  = std::move(pose);
}

std::shared_ptr<const OccupancyGridFrame> OccupancyGridDisplay::latest_frame() const
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    return frame_;
}

void OccupancyGridDisplay::ensure_subscription()
{
#ifdef SPECTRA_USE_ROS2
    if (node_ && subscription_ && subscription_qos_.outdated(*node_, topic_))
        subscribe_retry_.request();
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
    if (info.types.front() != "nav_msgs/msg/OccupancyGrid")
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscription_ = node_->create_subscription<nav_msgs::msg::OccupancyGrid>(
        topic_,
        subscription_qos_.choose(*node_, topic_, 1),
        [this](const nav_msgs::msg::OccupancyGrid::ConstSharedPtr msg)
        { ingest_grid_frame(decode_occupancy_grid(*msg, topic_)); });

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

}   // namespace spectra::adapters::ros2
