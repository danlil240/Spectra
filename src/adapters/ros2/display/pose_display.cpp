#include "display/pose_display.hpp"

#include <algorithm>
#include <utility>

#include "display/config_blob.hpp"
#include "display/pose_shape.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"
#include "topic_discovery.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

PoseDisplay::PoseDisplay()
{
    set_topic("/pose");
}

void PoseDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for pose topic";
}

void PoseDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    subscription_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void PoseDisplay::on_destroy()
{
    on_disable();
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.reset();
}

void PoseDisplay::on_update(float)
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
            subscribed_topic_.empty() ? "Waiting for pose topic" : "Subscribed, no pose received";
        return;
    }

    status_      = DisplayStatus::Ok;
    status_text_ = "Pose received";
    apply_pose_problem(pose_.problem());
}

void PoseDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    std::shared_ptr<const PoseFrame> frame;
    spectra::Transform               frame_transform;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (!latest_frame_ || !pose_.valid())
            return;
        frame           = latest_frame_;
        frame_transform = pose_.transform();
    }

    SceneEntity entity;
    entity.type         = "pose";
    entity.label        = topic_.empty() ? display_name() : topic_;
    entity.display_name = display_name();
    entity.topic        = frame->topic;
    entity.frame_id     = frame->frame_id;
    entity.transform    = frame_transform.compose(frame->pose);
    entity.scale        = {shaft_length_, shaft_width_, head_length_};
    entity.stamp_ns     = frame->stamp_ns;
    entity.color        = color_;
    SceneArrow arrow;
    arrow.origin       = {0.0, 0.0, 0.0};
    arrow.direction    = {1.0, 0.0, 0.0};
    arrow.shaft_length = shaft_length_;
    arrow.shaft_width  = shaft_width_;
    arrow.head_length  = head_length_;
    arrow.head_width   = head_width_;
    entity.arrow       = arrow;
    entity.properties.push_back({"shaft_length", std::to_string(shaft_length_)});
    entity.properties.push_back({"shaft_width", std::to_string(shaft_width_)});
    entity.properties.push_back({"head_length", std::to_string(head_length_)});
    entity.properties.push_back({"head_width", std::to_string(head_width_)});
    scene.add_entity(std::move(entity));
}

void PoseDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    ImGui::SliderFloat("Shaft Length", &shaft_length_, 0.1f, 4.0f, "%.2f");
    ImGui::SliderFloat("Shaft Width", &shaft_width_, 0.01f, 1.0f, "%.2f");
    ImGui::SliderFloat("Head Length", &head_length_, 0.05f, 2.0f, "%.2f");
    ImGui::SliderFloat("Head Width", &head_width_, 0.05f, 2.0f, "%.2f");
    edit_color("Color", color_);
    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);

    const auto frame = latest_frame();
    if (frame)
    {
        ImGui::Text("Frame: %s", frame->frame_id.empty() ? "(none)" : frame->frame_id.c_str());
        ImGui::Text("Position: (%.2f, %.2f, %.2f)",
                    frame->pose.translation.x,
                    frame->pose.translation.y,
                    frame->pose.translation.z);
    }
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void PoseDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    topic_.copy(topic_input_.data(), topic_input_.size() - 1);
    topic_input_[std::min(topic_.size(), topic_input_.size() - 1)] = '\0';
    subscribe_retry_.request();
}

std::string PoseDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("shaft_length", shaft_length_);
    out.set("shaft_width", shaft_width_);
    out.set("head_length", head_length_);
    out.set("head_width", head_width_);
    out.set("use_message_stamp", use_message_stamp_);
    out.set("color", color_);
    return out.text();
}

void PoseDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic;
    if (in.get("topic", topic))
        set_topic(topic);
    in.get("shaft_length", shaft_length_, 0.01f, 1000.0f);
    in.get("shaft_width", shaft_width_, 0.001f, 1000.0f);
    in.get("head_length", head_length_, 0.001f, 1000.0f);
    in.get("head_width", head_width_, 0.001f, 1000.0f);
    in.get("use_message_stamp", use_message_stamp_);
    in.get("color", color_);
}

void PoseDisplay::ingest_pose_frame(PoseFrame frame)
{
    auto               shared  = std::make_shared<const PoseFrame>(std::move(frame));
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

void PoseDisplay::clear_playback_frame()
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.reset();
    pose_.reset();
}

std::shared_ptr<const PoseFrame> PoseDisplay::latest_frame() const
{
    std::lock_guard<std::mutex> lock(frame_mutex_);
    return latest_frame_;
}

void PoseDisplay::ensure_subscription()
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
    if (info.types.front() != "geometry_msgs/msg/PoseStamped")
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + info.types.front();
        return;
    }

    subscription_ = node_->create_subscription<geometry_msgs::msg::PoseStamped>(
        topic_,
        rclcpp::QoS(rclcpp::KeepLast(8)).best_effort(),
        [this](const geometry_msgs::msg::PoseStamped::ConstSharedPtr msg)
        {
            auto frame = adapt_pose_stamped_message(*msg, topic_);
            if (frame.has_value())
                ingest_pose_frame(std::move(*frame));
        });

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

}   // namespace spectra::adapters::ros2
