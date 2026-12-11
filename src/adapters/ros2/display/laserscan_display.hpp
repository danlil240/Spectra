#pragma once

#include <array>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "display_plugin.hpp"
#include "subscribe_retry.hpp"
#include "messages/laserscan_adapter.hpp"
#include "scene/scene_manager.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
    #include <sensor_msgs/msg/laser_scan.hpp>
#endif

namespace spectra::adapters::ros2
{

class LaserScanDisplay : public DisplayPlugin
{
   public:
    enum class RenderStyle
    {
        Points,
        Lines,
    };

    enum class ColorMode
    {
        Flat,
        Range,
        Intensity,
    };

    LaserScanDisplay();

    std::string type_id() const override { return "laserscan"; }
    std::string display_name() const override { return "LaserScan"; }
    std::string icon() const override { return "LS"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"sensor_msgs/msg/LaserScan"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void   ingest_scan_frame(LaserScanFrame frame);
    void   clear_scan_history();
    size_t scan_count() const;
    float  min_range_filter() const { return min_range_filter_; }
    float  max_range_filter() const { return max_range_filter_; }

   private:
    // One scan of the trail and what was made of it.
    struct Scan
    {
        std::shared_ptr<const LaserScanFrame> frame;
        FramePose                             pose;
        SceneResourceId                       id;
        std::shared_ptr<SceneEntity>          entity;   // built when first submitted
    };

    void               ensure_subscription();
    void               trim_unlocked(size_t room_for);
    void               rebuild_entity(Scan& scan);
    static const char* render_style_name(RenderStyle style);
    static const char* color_mode_name(ColorMode mode);

    SubscribeRetry        subscribe_retry_;
    std::string           subscribed_topic_;
    bool                  use_message_stamp_{true};
    RenderStyle           render_style_{RenderStyle::Points};
    ColorMode             color_mode_{ColorMode::Flat};
    int                   trail_size_{1};
    float                 min_range_filter_{0.0f};
    float                 max_range_filter_{100.0f};
    std::array<char, 256> topic_input_{};

    mutable std::mutex scans_mutex_;   // scans_, spare_keys_
    std::deque<Scan>   scans_;         // oldest first
    // Scene keys of dropped scans, taken by new ones: the renderer then reuses
    // the buffers instead of allocating some for every scan.
    std::vector<SceneResourceId> spare_keys_;

    // Settings the scans' entities were built with.
    RenderStyle built_style_{RenderStyle::Points};
    ColorMode   built_color_mode_{ColorMode::Flat};

#ifdef SPECTRA_USE_ROS2
    rclcpp::Node::SharedPtr                                      node_;
    rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr subscription_;
#endif
};

}   // namespace spectra::adapters::ros2
