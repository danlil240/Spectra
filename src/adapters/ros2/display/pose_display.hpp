#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "display_plugin.hpp"
#include "display_subscription.hpp"
#include "messages/path_adapter.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

class PoseDisplay : public DisplayPlugin
{
   public:
    PoseDisplay();

    std::string type_id() const override { return "pose"; }
    std::string display_name() const override { return "Pose"; }
    std::string icon() const override { return "PS"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"geometry_msgs/msg/PoseStamped"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void                             ingest_pose_frame(PoseFrame frame);
    void                             clear_playback() override;
    std::shared_ptr<const PoseFrame> latest_frame() const;

   private:
    void ensure_subscription();

    std::atomic<bool>     use_message_stamp_{true};
    float                 shaft_length_{0.8f};
    float                 shaft_width_{0.08f};
    float                 head_length_{0.25f};
    float                 head_width_{0.16f};
    spectra::Color        color_{1.0f, 0.55f, 0.31f, 1.0f};

    mutable std::mutex               frame_mutex_;   // latest_frame_, pose_
    std::shared_ptr<const PoseFrame> latest_frame_;
    FramePose                        pose_;

    DisplaySubscription subscription_{true};   // last: its callback uses the rest
};

}   // namespace spectra::adapters::ros2
