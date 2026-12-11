#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "display_plugin.hpp"
#include "subscribe_retry.hpp"
#include "messages/image_adapter.hpp"
#include "scene/scene_manager.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
    #include <sensor_msgs/msg/compressed_image.hpp>
    #include <sensor_msgs/msg/image.hpp>
#endif

namespace spectra::adapters::ros2
{

class ImageDisplay : public DisplayPlugin
{
   public:
    enum class Mode
    {
        Panel2D,
        Billboard3D,
        PanelAndBillboard,
    };

    enum class EncodingOverride
    {
        Auto,
        Rgb8,
        Bgr8,
        Mono8,
        Jpeg,
        Png,
    };

    ImageDisplay();

    std::string type_id() const override { return "image"; }
    std::string display_name() const override { return "Image"; }
    std::string icon() const override { return "IM"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;
    void draw_auxiliary_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"sensor_msgs/msg/Image", "sensor_msgs/msg/CompressedImage"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void                              ingest_image_frame(ImageFrame frame);
    void                              clear_playback() override;
    std::shared_ptr<const ImageFrame> latest_frame() const;

   private:
    void               ensure_subscription();
    void               decode_latest_message();
    void               rebuild_entity(const ImageFrame& frame, SceneResourceId id);
    static const char* mode_name(Mode mode);
    static const char* encoding_override_name(EncodingOverride mode);

    SubscribeRetry subscribe_retry_;
    std::string    subscribed_topic_;
    Mode           mode_{Mode::Panel2D};
    bool           panel_visible_{true};
    unsigned       preview_max_dim_{48};   // no effect; kept for saved configurations

    mutable std::mutex                frame_mutex_;   // guards the members up to pose_
    EncodingOverride                  encoding_override_{EncodingOverride::Auto};
    bool                              use_message_stamp_{true};
    std::shared_ptr<const ImageFrame> latest_frame_;
    SceneResourceId                   image_id_{next_scene_key(), 0};
    FramePose                         pose_;

    std::shared_ptr<const ImageFrame> built_frame_;
    Mode                              built_mode_{Mode::Panel2D};
    std::string                       built_topic_;
    std::shared_ptr<SceneEntity>      entity_;

#ifdef SPECTRA_USE_ROS2
    rclcpp::Node::SharedPtr                                            node_;
    rclcpp::Subscription<sensor_msgs::msg::Image>::SharedPtr           image_subscription_;
    rclcpp::Subscription<sensor_msgs::msg::CompressedImage>::SharedPtr compressed_subscription_;

    // The last message, for another encoding override; under frame_mutex_.
    sensor_msgs::msg::Image::ConstSharedPtr           raw_image_;
    sensor_msgs::msg::CompressedImage::ConstSharedPtr raw_compressed_;
    std::string                                       raw_topic_;
#endif
};

}   // namespace spectra::adapters::ros2
