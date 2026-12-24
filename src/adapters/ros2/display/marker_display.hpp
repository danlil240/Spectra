#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "display_plugin.hpp"
#include "display_subscription.hpp"
#include "mesh/mesh_library.hpp"
#include "messages/marker_adapter.hpp"
#include "scene/scene_manager.hpp"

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

    // As if the marker had arrived at `now_ns`: bag time during playback, else the steady
    // clock, which is also the default.
    void ingest_marker_data(const MarkerData& marker, uint64_t now_ns = 0);
    void clear_playback() override;
    // Markers stay until they are replaced, deleted or expire.
    int64_t playback_history_ns() const override { return std::numeric_limits<int64_t>::max(); }
    size_t  marker_count() const;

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
        uint64_t                     expires_ns{0};   // on the clock it arrived by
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

    std::string       subscribed_type_;
    bool              show_expired_count_{false};
    std::atomic<bool> use_message_stamp_{true};

    mutable std::mutex                             markers_mutex_;   // down to expired_count_
    std::map<MarkerKey, StoredMarker>              markers_;         // ordered: stable drawing
    std::map<PoseKey, std::shared_ptr<SharedPose>> poses_;
    uint64_t                                       expired_count_{0};
    std::string                                    mesh_problem_;   // UI thread only

    DisplaySubscription subscription_;   // last: its callback uses the rest
};

}   // namespace spectra::adapters::ros2
