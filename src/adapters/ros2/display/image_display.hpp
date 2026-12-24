#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "display_plugin.hpp"
#include "display_subscription.hpp"
#include "messages/image_adapter.hpp"
#include "scene/scene_manager.hpp"
#include "ui/window_dock_place.hpp"

#include <sensor_msgs/msg/compressed_image.hpp>
#include <sensor_msgs/msg/image.hpp>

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
    bool shows_window() const override
    {
        return enabled_ && panel_visible_ && mode_ != Mode::Billboard3D;
    }

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"sensor_msgs/msg/Image", "sensor_msgs/msg/CompressedImage"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void ingest_image_frame(ImageFrame frame);
    // Decodes and shows a message, with the settings of this display.
    void                              ingest_message(const std::string&                             topic,
                                                     const sensor_msgs::msg::Image::ConstSharedPtr& message);
    void                              ingest_message(const std::string&                                       topic,
                                                     const sensor_msgs::msg::CompressedImage::ConstSharedPtr& message);
    void                              clear_playback() override;
    std::shared_ptr<const ImageFrame> latest_frame() const;

   private:
    void               ensure_subscription();
    void               decode_latest_message();
    void               rebuild_entity(const ImageFrame& frame, SceneResourceId id);
    static const char* mode_name(Mode mode);
    static const char* encoding_override_name(EncodingOverride mode);

    Mode mode_{Mode::Panel2D};
    bool panel_visible_{true};
    int  preview_max_dim_{48};   // no effect; kept for saved configurations

    // Where the image window floats, in the main window: x, y, width, height.  Placed there
    // once, then it follows the user.
    std::optional<std::array<int, 4>> window_place_;
    bool                              window_placed_{false};
#ifdef SPECTRA_USE_IMGUI
    // Where it is docked, or shall be after a restart.
    std::optional<WindowDockPlace> dock_place_;
    std::optional<int>             dock_attempts_;   // set while it is being docked
#endif

    mutable std::mutex                frame_mutex_;   // guards the members up to pose_
    EncodingOverride                  encoding_override_{EncodingOverride::Auto};
    bool                              use_message_stamp_{true};
    DepthScale                        depth_scale_;
    std::shared_ptr<const ImageFrame> latest_frame_;
    SceneResourceId                   image_id_{next_scene_key(), 0};
    FramePose                         pose_;

    std::shared_ptr<const ImageFrame> built_frame_;
    Mode                              built_mode_{Mode::Panel2D};
    std::string                       built_topic_;
    std::shared_ptr<SceneEntity>      entity_;

    // The last message, for another encoding override; under frame_mutex_.
    sensor_msgs::msg::Image::ConstSharedPtr           raw_image_;
    sensor_msgs::msg::CompressedImage::ConstSharedPtr raw_compressed_;
    std::string                                       raw_topic_;

    DisplaySubscription subscription_{true};   // last: its callback uses the rest
};

}   // namespace spectra::adapters::ros2
