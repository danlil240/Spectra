#pragma once

#include <memory>
#include <string>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// geometry_msgs/PolygonStamped, for example a footprint, as a closed outline.
class PolygonDisplay : public MessageDisplay<geometry_msgs::msg::PolygonStamped, adapt_polygon>
{
   public:
    std::string type_id() const override { return "polygon"; }
    std::string display_name() const override { return "Polygon"; }
    std::string icon() const override { return "PG"; }

   protected:
    void        on_frame(const MessageFrame& frame) override;
    void        submit(SceneManager&             scene,
                       const MessageFrame&       frame,
                       const spectra::Transform& frame_pose) override;
    std::string describe(const MessageFrame& frame) const override;
    void        draw_settings() override;
    void        write_config(ConfigWriter& out) const override;
    void        read_config(const ConfigReader& in) override;

   private:
    float          width_{2.5f};   // pixels
    spectra::Color color_{0.2f, 0.9f, 0.6f, 1.0f};

    SceneResourceId              id_{next_scene_key(), 0};
    std::shared_ptr<SceneEntity> entity_;
    spectra::vec3                origin_{};
};

}   // namespace spectra::adapters::ros2
