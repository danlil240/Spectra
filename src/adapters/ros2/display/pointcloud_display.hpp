#pragma once

#include <array>
#include <mutex>
#include <memory>
#include <string>

#include "display_plugin.hpp"
#include "subscribe_retry.hpp"
#include "messages/pointcloud_adapter.hpp"
#include "scene/scene_manager.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
    #include <sensor_msgs/msg/point_cloud2.hpp>
#endif

namespace spectra::adapters::ros2
{

class PointCloudDisplay : public DisplayPlugin
{
   public:
    enum class ColorMode
    {
        Flat,
        Intensity,
        Height,
        RGB,
    };

    PointCloudDisplay();

    std::string type_id() const override { return "pointcloud"; }
    std::string display_name() const override { return "PointCloud2"; }
    std::string icon() const override { return "PC"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"sensor_msgs/msg/PointCloud2"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void                                   ingest_pointcloud_frame(PointCloudFrame frame);
    void                                   clear_playback_frame();
    std::shared_ptr<const PointCloudFrame> latest_frame() const;
    int                                    max_points() const { return max_points_; }

   private:
    // The last message and what was made of it.
    struct Cloud
    {
        std::shared_ptr<const PointCloudFrame> frame;
        std::shared_ptr<const ScenePointData>  points;   // coloured for `color_mode`
        ColorMode                              color_mode{ColorMode::Flat};
        uint64_t                               generation{0};
        FramePose                              pose;
    };

    void               ensure_subscription();
    void               rebuild_entity(const Cloud& cloud);
    static const char* color_mode_name(ColorMode mode);

    SubscribeRetry        subscribe_retry_;
    std::string           subscribed_topic_;
    bool                  use_message_stamp_{true};
    float                 point_size_{3.0f};
    int                   max_points_{500'000};
    std::array<char, 256> topic_input_{};

    mutable std::mutex frame_mutex_;   // the members up to the blank line
    ColorMode          color_mode_{ColorMode::Flat};
    Cloud              cloud_;
    uint64_t           generation_{0};
    uint64_t           points_dropped_total_{0};
    uint64_t           frames_decimated_{0};

    // Kept between frames; a moving frame changes only its transform.
    const uint64_t               scene_key_{next_scene_key()};
    std::shared_ptr<SceneEntity> entity_;
    uint64_t                     entity_generation_{0};
    float                        entity_point_size_{0.0f};
    std::string                  entity_label_;

#ifdef SPECTRA_USE_ROS2
    rclcpp::Node::SharedPtr                                        node_;
    rclcpp::Subscription<sensor_msgs::msg::PointCloud2>::SharedPtr subscription_;
#endif
};

}   // namespace spectra::adapters::ros2
