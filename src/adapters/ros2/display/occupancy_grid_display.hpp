#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "display_plugin.hpp"
#include "display_subscription.hpp"
#include "messages/occupancy_grid_adapter.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

class OccupancyGridDisplay : public DisplayPlugin
{
   public:
    OccupancyGridDisplay();

    std::string type_id() const override { return "occupancy_grid"; }
    std::string display_name() const override { return "OccupancyGrid"; }
    std::string icon() const override { return "OG"; }

    std::vector<std::string> compatible_message_types() const override
    {
        return {"nav_msgs/msg/OccupancyGrid"};
    }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void        set_topic(const std::string& topic) override;
    void        clear_playback() override;
    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void                                      ingest_grid_frame(OccupancyGridFrame frame);
    std::shared_ptr<const OccupancyGridFrame> latest_frame() const;

   private:
    void ensure_subscription();
    void rebuild_entity(const OccupancyGridFrame& frame);

    float             alpha_{0.85f};
    std::atomic<bool> use_message_stamp_{false};   // a map is sent once and stays true

    mutable std::mutex                        frame_mutex_;   // frame_, pose_
    std::shared_ptr<const OccupancyGridFrame> frame_;
    FramePose                                 pose_;

    SceneResourceId                           image_id_{next_scene_key(), 0};
    std::shared_ptr<const OccupancyGridFrame> built_frame_;
    std::string                               built_topic_;
    std::shared_ptr<SceneEntity>              entity_;

    DisplaySubscription subscription_;   // last: its callback uses the rest
};

}   // namespace spectra::adapters::ros2
