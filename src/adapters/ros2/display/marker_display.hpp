#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "display_plugin.hpp"
#include "display_qos.hpp"
#include "subscribe_retry.hpp"
#include "mesh/mesh_library.hpp"
#include "messages/marker_adapter.hpp"
#include "scene/scene_manager.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <visualization_msgs/msg/marker.hpp>
    #include <visualization_msgs/msg/marker_array.hpp>
#endif

namespace spectra::adapters::ros2
{

class MarkerDisplay : public DisplayPlugin
{
   public:
    MarkerDisplay();

    std::string type_id() const override { return "marker"; }
    std::string display_name() const override { return "Marker"; }
    std::string icon() const override { return "MK"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {
            "visualization_msgs/msg/Marker",
            "visualization_msgs/msg/MarkerArray",
        };
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void   ingest_marker_data(const MarkerData& marker);
    void   clear_playback() override;
    size_t marker_count() const;

   private:
    // Markers of one message usually share frame and stamp, and so the pose.
    struct SharedPose
    {
        std::string frame_id;
        uint64_t    stamp_ns{0};   // 0 for frame-locked markers: follow the frame
        FramePose   pose;
    };
    struct StoredMarker
    {
        spectra::Transform           local;   // pose in the marker's frame
        std::shared_ptr<SceneEntity> entity;
        std::shared_ptr<SharedPose>  frame;
        SceneResourceId              id;
        uint64_t                     expires_steady_ns{0};
        // Mesh resources only; the entity gets its mesh when the file is loaded.
        std::shared_ptr<const MeshAsset> mesh;
        bool                             mesh_colors{false};
    };
    using MarkerKey = std::pair<std::string, int32_t>;    // namespace, id
    using PoseKey   = std::pair<std::string, uint64_t>;   // frame, stamp

    void ensure_subscription();
    void sweep_expired_markers();
    void resolve_poses();
    void update_meshes();
    void handle_marker(const MarkerData& marker);

    SubscribeRetry        subscribe_retry_;
    std::string           subscribed_topic_;
    std::string           subscribed_type_;
    bool                  show_expired_count_{false};
    bool                  use_message_stamp_{true};
    std::array<char, 256> topic_input_{};

    mutable std::mutex                             markers_mutex_;   // down to expired_count_
    std::map<MarkerKey, StoredMarker>              markers_;         // ordered: stable drawing
    std::map<PoseKey, std::shared_ptr<SharedPose>> poses_;
    uint64_t                                       expired_count_{0};
    std::string                                    mesh_problem_;   // UI thread only

#ifdef SPECTRA_USE_ROS2
    DisplayQos                                                            subscription_qos_;
    rclcpp::Node::SharedPtr                                               node_;
    rclcpp::Subscription<visualization_msgs::msg::Marker>::SharedPtr      marker_sub_;
    rclcpp::Subscription<visualization_msgs::msg::MarkerArray>::SharedPtr marker_array_sub_;
#endif
};

}   // namespace spectra::adapters::ros2
