#include "display/marker_display.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>

#include "display/marker_scene.hpp"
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
uint64_t steady_now_ns()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}
}   // namespace

MarkerDisplay::MarkerDisplay()
{
    set_topic("/visualization_marker");
}

void MarkerDisplay::on_enable(const DisplayContext& context)
{
    update_context(context);
#ifdef SPECTRA_USE_ROS2
    node_ = context.node;
#endif
    subscribe_retry_.request();
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for marker topic";
}

void MarkerDisplay::on_disable()
{
#ifdef SPECTRA_USE_ROS2
    marker_sub_.reset();
    marker_array_sub_.reset();
    node_.reset();
#endif
    subscribed_topic_.clear();
    subscribed_type_.clear();
    status_      = DisplayStatus::Disabled;
    status_text_ = "Disabled";
}

void MarkerDisplay::on_destroy()
{
    on_disable();
    clear_playback();
}

void MarkerDisplay::clear_playback()
{
    std::lock_guard<std::mutex> lock(markers_mutex_);
    markers_.clear();
    poses_.clear();
}

void MarkerDisplay::on_update(float)
{
    ensure_subscription();
    sweep_expired_markers();
    resolve_poses();
    update_meshes();

    const size_t count = marker_count();
    if (status_ != DisplayStatus::Disabled)
    {
        if (count == 0)
        {
            if (subscribed_topic_.empty())
            {
                status_      = DisplayStatus::Warn;
                status_text_ = "Waiting for marker topic";
            }
            else
            {
                status_      = DisplayStatus::Warn;
                status_text_ = "Subscribed, no markers received";
            }
        }
        else
        {
            status_      = DisplayStatus::Ok;
            status_text_ = std::to_string(count) + " active markers";
            apply_pose_problem(mesh_problem_);
            std::lock_guard<std::mutex> lock(markers_mutex_);
            for (const auto& [key, shared] : poses_)
            {
                const std::string problem = shared->pose.problem();
                if (problem.empty())
                    continue;
                apply_pose_problem(problem);
                break;
            }
        }
    }
}

void MarkerDisplay::resolve_poses()
{
    std::lock_guard<std::mutex> lock(markers_mutex_);
    for (auto it = poses_.begin(); it != poses_.end();)
    {
        SharedPose& shared = *it->second;
        if (it->second.use_count() == 1)   // no marker left
        {
            it = poses_.erase(it);
            continue;
        }
        shared.pose.resolve(tf_buffer_,
                            fixed_frame_,
                            shared.frame_id,
                            use_message_stamp_ ? shared.stamp_ns : 0);
        ++it;
    }
}

void MarkerDisplay::update_meshes()
{
    std::lock_guard<std::mutex> lock(markers_mutex_);
    mesh_problem_.clear();
    for (auto& [key, marker] : markers_)
    {
        if (!marker.mesh || marker.entity->mesh)
            continue;
        const MeshState state = marker.mesh->state();
        if (state == MeshState::Ready)
            marker.entity->mesh = marker.mesh->mesh(marker.mesh_colors);
        else if (state == MeshState::Failed && mesh_problem_.empty())
            mesh_problem_ = marker.entity->label + ": " + marker.mesh->error();
    }
}

void MarkerDisplay::submit_renderables(SceneManager& scene)
{
    if (!enabled_)
        return;

    std::lock_guard<std::mutex> lock(markers_mutex_);
    for (auto& [key, marker] : markers_)
    {
        if (!marker.frame->pose.valid())
            continue;
        marker.entity->transform = marker.frame->pose.transform().compose(marker.local);
        scene.add_entity(marker.entity);
    }
}

void MarkerDisplay::draw_inspector_ui()
{
#ifdef SPECTRA_USE_IMGUI
    if (!ImGui::GetCurrentContext())
        return;

    ImGui::Checkbox("Use Message Stamp", &use_message_stamp_);
    ImGui::Checkbox("Show Expired Count", &show_expired_count_);
    ImGui::Text("Active markers: %zu", marker_count());
    if (show_expired_count_)
        ImGui::Text("Expired markers: %llu", static_cast<unsigned long long>(expired_count_));
    if (!subscribed_type_.empty())
        ImGui::TextWrapped("Subscription type: %s", subscribed_type_.c_str());
    ImGui::TextWrapped("Status: %s", status_text_.c_str());
#endif
}

void MarkerDisplay::set_topic(const std::string& topic)
{
    topic_ = topic;
    topic_.copy(topic_input_.data(), topic_input_.size() - 1);
    topic_input_[std::min(topic_.size(), topic_input_.size() - 1)] = '\0';
    subscribe_retry_.request();
}

std::string MarkerDisplay::serialize_config_blob() const
{
    return std::format("topic={};use_message_stamp={};show_expired_count={}",
                       topic_,
                       use_message_stamp_ ? 1 : 0,
                       show_expired_count_ ? 1 : 0);
}

void MarkerDisplay::deserialize_config_blob(const std::string& blob)
{
    if (blob.empty())
        return;

    char topic[256]         = {};
    int  use_message_stamp  = use_message_stamp_ ? 1 : 0;
    int  show_expired_count = show_expired_count_ ? 1 : 0;
    if (std::sscanf(blob.c_str(),
                    "topic=%255[^;];use_message_stamp=%d;show_expired_count=%d",
                    topic,
                    &use_message_stamp,
                    &show_expired_count)
        >= 1)
    {
        set_topic(topic);
        use_message_stamp_  = use_message_stamp != 0;
        show_expired_count_ = show_expired_count != 0;
    }
}

void MarkerDisplay::ingest_marker_data(const MarkerData& marker)
{
    handle_marker(marker);
}

size_t MarkerDisplay::marker_count() const
{
    std::lock_guard<std::mutex> lock(markers_mutex_);
    return markers_.size();
}

void MarkerDisplay::ensure_subscription()
{
#ifdef SPECTRA_USE_ROS2
    if (node_ && (marker_sub_ || marker_array_sub_) && subscription_qos_.outdated(*node_, topic_))
        subscribe_retry_.request();
    if (!subscribe_retry_.due())
        return;

    marker_sub_.reset();
    marker_array_sub_.reset();
    subscribed_topic_.clear();
    subscribed_type_.clear();

    if (!node_ || !topic_discovery_ || topic_.empty())
        return;

    const TopicInfo info = topic_discovery_->topic(topic_);
    if (info.name.empty() || info.types.empty())
    {
        status_      = DisplayStatus::Warn;
        status_text_ = "Topic not discovered yet";
        return;
    }

    const std::string type = info.types.front();
    if (type == "visualization_msgs/msg/Marker")
    {
        marker_sub_ = node_->create_subscription<visualization_msgs::msg::Marker>(
            topic_,
            subscription_qos_.choose(*node_, topic_, 100),
            [this](const visualization_msgs::msg::Marker::ConstSharedPtr msg)
            {
                auto marker = adapt_marker_message(*msg, topic_);
                if (marker.has_value())
                    handle_marker(*marker);
            });
    }
    else if (type == "visualization_msgs/msg/MarkerArray")
    {
        marker_array_sub_ = node_->create_subscription<visualization_msgs::msg::MarkerArray>(
            topic_,
            subscription_qos_.choose(*node_, topic_, 100),
            [this](const visualization_msgs::msg::MarkerArray::ConstSharedPtr msg)
            {
                for (const MarkerData& marker : adapt_marker_array_message(*msg, topic_))
                    handle_marker(marker);
            });
    }
    else
    {
        status_      = DisplayStatus::Error;
        status_text_ = "Incompatible topic type: " + type;
        return;
    }

    subscribe_retry_.done();
    subscribed_topic_ = topic_;
    subscribed_type_  = type;
    status_           = DisplayStatus::Ok;
    status_text_      = "Subscribed to " + topic_;
#endif
}

void MarkerDisplay::sweep_expired_markers()
{
    const uint64_t              now_ns = steady_now_ns();
    std::lock_guard<std::mutex> lock(markers_mutex_);
    for (auto it = markers_.begin(); it != markers_.end();)
    {
        if (it->second.expires_steady_ns != 0 && it->second.expires_steady_ns <= now_ns)
        {
            ++expired_count_;
            it = markers_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void MarkerDisplay::handle_marker(const MarkerData& marker)
{
    const MarkerKey key{marker.ns, marker.id};
#ifdef SPECTRA_USE_ROS2
    if (marker.action == visualization_msgs::msg::Marker::DELETEALL)
    {
        std::lock_guard<std::mutex> lock(markers_mutex_);
        markers_.clear();
        return;
    }
    if (marker.action == visualization_msgs::msg::Marker::DELETE)
    {
        std::lock_guard<std::mutex> lock(markers_mutex_);
        markers_.erase(key);
        return;
    }
#endif

    if (marker.primitive == MarkerPrimitive::Unknown)
        return;

    StoredMarker stored;
    stored.local             = marker.pose;
    stored.expires_steady_ns = marker.lifetime_ns > 0 ? steady_now_ns() + marker.lifetime_ns : 0;
    {
        std::lock_guard<std::mutex> lock(markers_mutex_);
        const auto                  it = markers_.find(key);
        stored.id = it != markers_.end() ? it->second.id : SceneResourceId{next_scene_key(), 0};
    }
    ++stored.id.generation;
    stored.entity = build_marker_entity(marker, stored.id, display_name());

    const FrameContext context = message_frame_context();
    if (marker.primitive == MarkerPrimitive::MeshResource && context.meshes != nullptr)
    {
        stored.mesh        = context.meshes->request(marker.mesh_resource);
        stored.mesh_colors = marker.mesh_use_embedded_materials;
    }
    const PoseKey pose_key{marker.frame_id, marker.frame_locked ? 0 : marker.stamp_ns};

    std::lock_guard<std::mutex> lock(markers_mutex_);
    auto&                       shared = poses_[pose_key];
    if (!shared)
    {
        shared           = std::make_shared<SharedPose>();
        shared->frame_id = pose_key.first;
        shared->stamp_ns = pose_key.second;
        shared->pose.resolve(context.tf_buffer,
                             context.fixed_frame,
                             shared->frame_id,
                             use_message_stamp_ ? shared->stamp_ns : 0);
    }
    stored.frame  = shared;
    markers_[key] = std::move(stored);
}

}   // namespace spectra::adapters::ros2
