#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "display_plugin.hpp"
#include "display_qos.hpp"
#include "subscribe_retry.hpp"
#include "messages/occupancy_grid_adapter.hpp"
#include "scene/scene_manager.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <nav_msgs/msg/occupancy_grid.hpp>
#endif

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

    SubscribeRetry subscribe_retry_;
    std::string    subscribed_topic_;
    float          alpha_{0.85f};

    mutable std::mutex                        frame_mutex_;   // frame_, pose_
    std::shared_ptr<const OccupancyGridFrame> frame_;
    FramePose                                 pose_;

    SceneResourceId                           image_id_{next_scene_key(), 0};
    std::shared_ptr<const OccupancyGridFrame> built_frame_;
    std::string                               built_topic_;
    std::shared_ptr<SceneEntity>              entity_;

#ifdef SPECTRA_USE_ROS2
    DisplayQos                                                    subscription_qos_;
    rclcpp::Node::SharedPtr                                       node_;
    rclcpp::Subscription<nav_msgs::msg::OccupancyGrid>::SharedPtr subscription_;
#endif
};

}   // namespace spectra::adapters::ros2
