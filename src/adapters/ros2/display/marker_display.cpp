#include "display/marker_display.hpp"

#include <chrono>
#include <utility>

#include "display/config_blob.hpp"
#include "display/marker_scene.hpp"
#include "display/setting_widgets.hpp"
#include "scene/scene_manager.hpp"
#include "tf/tf_buffer.hpp"

#include <visualization_msgs/msg/marker.hpp>
#include <visualization_msgs/msg/marker_array.hpp>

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
    subscription_.enable(context.node);
    status_      = DisplayStatus::Warn;
    status_text_ = "Waiting for marker topic";
}

void MarkerDisplay::on_disable()
{
    subscription_.disable();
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
    DisplayFacts facts;
    subscription_.describe(facts);
    facts.expected     = "marker";
    facts.has_data     = count > 0;
    facts.summary      = std::to_string(count) + " active markers";
    facts.data_problem = mesh_problem_;
    {
        std::lock_guard<std::mutex> lock(markers_mutex_);
        for (const auto& [key, shared] : poses_)
        {
            facts.pose_problem = shared->pose.problem();
            if (!facts.pose_problem.empty())
                break;
        }
    }
    show_state(std::move(facts));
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

    checkbox("Use Message Stamp", use_message_stamp_);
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
    if (topic == topic_)
        return;
    subscription_.restart();
    topic_ = topic;
    subscribed_type_.clear();
    clear_playback();
}

std::string MarkerDisplay::serialize_config_blob() const
{
    ConfigWriter out;
    out.set("topic", topic_);
    out.set("use_message_stamp", use_message_stamp_.load());
    out.set("show_expired_count", show_expired_count_);
    return out.text();
}

void MarkerDisplay::deserialize_config_blob(const std::string& blob)
{
    const ConfigReader in(blob);
    std::string        topic             = topic_;
    bool               use_message_stamp = use_message_stamp_;
    in.get("topic", topic);
    in.get("use_message_stamp", use_message_stamp);
    in.get("show_expired_count", show_expired_count_);
    set_topic(topic);
    use_message_stamp_ = use_message_stamp;
}

size_t MarkerDisplay::marker_count() const
{
    std::lock_guard<std::mutex> lock(markers_mutex_);
    return markers_.size();
}

void MarkerDisplay::ensure_subscription()
{
    const auto type = subscription_.due(topic_discovery_, topic_, compatible_message_types());
    if (!type)
        return;

    subscribed_type_ = *type;
    if (*type == "visualization_msgs/msg/Marker")
    {
        subscription_.subscribe<visualization_msgs::msg::Marker>(
            topic_,
            100,
            [this, topic = topic_](const visualization_msgs::msg::Marker::ConstSharedPtr& msg)
            {
                if (const auto marker = adapt_marker_message(*msg, topic))
                    ingest_marker_data(*marker);
            });
    }
    else
    {
        subscription_.subscribe<visualization_msgs::msg::MarkerArray>(
            topic_,
            100,
            [this, topic = topic_](const visualization_msgs::msg::MarkerArray::ConstSharedPtr& msg)
            {
                for (const MarkerData& marker : adapt_marker_array_message(*msg, topic))
                    ingest_marker_data(marker);
            });
    }
}

void MarkerDisplay::sweep_expired_markers()
{
    // A paused bag stops the lifetimes too.
    const uint64_t              now_ns = bag_mode_ ? bag_time_ns_ : steady_now_ns();
    std::lock_guard<std::mutex> lock(markers_mutex_);
    for (auto it = markers_.begin(); it != markers_.end();)
    {
        if (it->second.expires_ns != 0 && it->second.expires_ns <= now_ns)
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

void MarkerDisplay::ingest_marker_data(const MarkerData& marker, uint64_t now_ns)
{
    const MarkerKey key{marker.ns, marker.id};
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

    if (marker.primitive == MarkerPrimitive::Unknown)
        return;

    StoredMarker stored;
    stored.local = marker.pose;
    if (marker.lifetime_ns > 0)
        stored.expires_ns = (now_ns != 0 ? now_ns : steady_now_ns()) + marker.lifetime_ns;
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
