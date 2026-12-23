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

class PathDisplay : public DisplayPlugin
{
   public:
    PathDisplay();

    std::string type_id() const override { return "path"; }
    std::string display_name() const override { return "Path"; }
    std::string icon() const override { return "PA"; }

    void on_enable(const DisplayContext& context) override;
    void on_disable() override;
    void on_destroy() override;
    void on_update(float dt) override;
    void submit_renderables(SceneManager& scene) override;
    void draw_inspector_ui() override;

    void                     set_topic(const std::string& topic) override;
    std::vector<std::string> compatible_message_types() const override
    {
        return {"nav_msgs/msg/Path"};
    }

    std::string serialize_config_blob() const override;
    void        deserialize_config_blob(const std::string& blob) override;

    void                             ingest_path_frame(PathFrame frame);
    void                             clear_playback() override;
    std::shared_ptr<const PathFrame> latest_frame() const;

   private:
    void ensure_subscription();
    void rebuild_entity(const PathFrame& frame);

    std::atomic<bool>     use_message_stamp_{true};
    float                 line_width_{2.0f};
    float                 alpha_{1.0f};
    spectra::Color        color_{0.31f, 0.78f, 1.0f, 1.0f};   // with alpha_
    bool                  show_pose_arrows_{false};

    mutable std::mutex               frame_mutex_;   // latest_frame_, pose_
    std::shared_ptr<const PathFrame> latest_frame_;
    FramePose                        pose_;

    // Kept between frames; a moving frame changes only its transform.
    SceneResourceId                  line_id_{next_scene_key(), 0};
    SceneResourceId                  arrows_id_{next_scene_key(), 0};
    std::shared_ptr<const PathFrame> built_frame_;
    std::string                      built_label_;
    std::shared_ptr<SceneEntity>     entity_;
    std::shared_ptr<SceneEntity>     arrows_;   // one cone per pose, "Pose Arrows"

    DisplaySubscription subscription_;   // last: its callback uses the rest
};

}   // namespace spectra::adapters::ros2
