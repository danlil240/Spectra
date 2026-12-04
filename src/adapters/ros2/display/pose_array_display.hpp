#pragma once

#include <memory>
#include <string>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// geometry_msgs/PoseArray, for example the particles of a localization filter.
class PoseArrayDisplay : public MessageDisplay<geometry_msgs::msg::PoseArray, adapt_pose_array>
{
   public:
    std::string type_id() const override { return "pose_array"; }
    std::string display_name() const override { return "Pose Array"; }
    std::string icon() const override { return "PA"; }

   protected:
    void        on_frame(const MessageFrame&) override { changed_ = true; }
    void        submit(SceneManager&             scene,
                       const MessageFrame&       frame,
                       const spectra::Transform& frame_pose) override;
    std::string describe(const MessageFrame& frame) const override;
    void        draw_settings() override;
    void        write_config(ConfigWriter& out) const override;
    void        read_config(const ConfigReader& in) override;

   private:
    void rebuild(const PoseArrayFrame& frame);

    float          length_{0.3f};
    spectra::Color color_{0.45f, 0.85f, 0.45f, 1.0f};

    bool                         changed_{true};
    spectra::vec3                origin_{};
    SceneResourceId              shafts_id_{next_scene_key(), 0};
    SceneResourceId              heads_id_{next_scene_key(), 0};
    std::shared_ptr<SceneEntity> shafts_;
    std::shared_ptr<SceneEntity> heads_;
};

}   // namespace spectra::adapters::ros2
