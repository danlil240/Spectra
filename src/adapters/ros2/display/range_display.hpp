#pragma once

#include <string>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// sensor_msgs/Range: a cone from the sensor along +X to the measured distance.
class RangeDisplay : public MessageDisplay<sensor_msgs::msg::Range, adapt_range>
{
   public:
    std::string type_id() const override { return "range"; }
    std::string display_name() const override { return "Range"; }
    std::string icon() const override { return "RG"; }

   protected:
    void        submit(SceneManager&             scene,
                       const MessageFrame&       frame,
                       const spectra::Transform& frame_pose) override;
    std::string describe(const MessageFrame& frame) const override;
    void        draw_settings() override;
    void        write_config(ConfigWriter& out) const override;
    void        read_config(const ConfigReader& in) override;

   private:
    spectra::Color color_{0.95f, 0.8f, 0.25f, 0.4f};
};

}   // namespace spectra::adapters::ros2
