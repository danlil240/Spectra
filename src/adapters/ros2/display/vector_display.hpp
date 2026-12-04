#pragma once

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <utility>

#include "display/message_display.hpp"
#include "display/pose_shape.hpp"

namespace spectra::adapters::ros2
{

// An arrow at the origin of the message's frame whose length follows a vector.
struct VectorArrow
{
    const char*    name;           // "Linear"
    const char*    key;            // of its settings
    const char*    unit;           // of the vector
    float          scale{1.0f};    // metres per unit
    float          width{0.04f};   // of the shaft, metres
    spectra::Color color{};
    bool           visible{true};

    void draw_settings();
    void write_config(ConfigWriter& out) const;
    void read_config(const ConfigReader& in);
    // False for a vector too short to have a direction.
    bool apply(SceneEntity& entity, const spectra::vec3& vector) const;
};

// Two vectors at the origin of a frame.
template <typename MsgT, auto Adapt>
class VectorPairDisplay : public MessageDisplay<MsgT, Adapt>
{
   protected:
    VectorPairDisplay(VectorArrow linear, VectorArrow angular) : arrows_{linear, angular} {}

    void submit(SceneManager&             scene,
                const MessageFrame&       frame,
                const spectra::Transform& frame_pose) override
    {
        for (size_t i = 0; i < 2; ++i)
        {
            SceneEntity entity =
                this->make_entity(frame, this->type_id(), std::string(" ") + arrows_[i].key);
            entity.transform = frame_pose;
            if (arrows_[i].apply(entity, vector(frame, i)))
                scene.add_entity(std::move(entity));
        }
    }
    std::string describe(const MessageFrame& frame) const override
    {
        return std::format("{:.2f} {}, {:.2f} {}",
                           spectra::vec3_length(vector(frame, 0)),
                           arrows_[0].unit,
                           spectra::vec3_length(vector(frame, 1)),
                           arrows_[1].unit);
    }
    void draw_settings() override
    {
        for (auto& arrow : arrows_)
            arrow.draw_settings();
    }
    void write_config(ConfigWriter& out) const override
    {
        for (const auto& arrow : arrows_)
            arrow.write_config(out);
    }
    void read_config(const ConfigReader& in) override
    {
        for (auto& arrow : arrows_)
            arrow.read_config(in);
    }

   private:
    static const spectra::vec3& vector(const MessageFrame& frame, size_t index)
    {
        const auto& pair = static_cast<const VectorPairFrame&>(frame);
        return index == 0 ? pair.linear : pair.angular;
    }

    std::array<VectorArrow, 2> arrows_;
};

class TwistDisplay : public VectorPairDisplay<geometry_msgs::msg::TwistStamped, adapt_twist>
{
   public:
    TwistDisplay()
        : VectorPairDisplay(
              {"Linear", "linear", "m/s", 1.0f, 0.04f, {0.3f, 0.85f, 0.35f, 1.0f}},
              {"Angular", "angular", "rad/s", 1.0f, 0.04f, {0.95f, 0.75f, 0.2f, 1.0f}})
    {
    }

    std::string type_id() const override { return "twist"; }
    std::string display_name() const override { return "Twist"; }
    std::string icon() const override { return "TW"; }
};

class WrenchDisplay : public VectorPairDisplay<geometry_msgs::msg::WrenchStamped, adapt_wrench>
{
   public:
    WrenchDisplay()
        : VectorPairDisplay({"Force", "force", "N", 0.1f, 0.04f, {0.9f, 0.3f, 0.3f, 1.0f}},
                            {"Torque", "torque", "Nm", 0.1f, 0.04f, {0.4f, 0.55f, 1.0f, 1.0f}})
    {
    }

    std::string type_id() const override { return "wrench"; }
    std::string display_name() const override { return "Wrench"; }
    std::string icon() const override { return "WR"; }
};

}   // namespace spectra::adapters::ros2
