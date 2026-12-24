#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "display/display_state.hpp"
#include "display/frame_pose.hpp"

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
#endif

namespace spectra::adapters::ros2
{

class MeshLibrary;
class SceneImageStore;
class SceneManager;
class TfBuffer;
class TopicDiscovery;

struct DisplayContext
{
    std::string      fixed_frame;
    TfBuffer*        tf_buffer{nullptr};
    TopicDiscovery*  topic_discovery{nullptr};
    SceneImageStore* images{nullptr};   // textures of image panels
    MeshLibrary*     meshes{nullptr};   // mesh files of robots and markers
    bool             bag_mode{false};
    double           bag_playhead_sec{0.0};
    uint64_t         bag_lookup_time_ns{0};
    // Open bag topics as (topic_name, message_type) so display selectors work in bag-only mode.
    std::vector<std::pair<std::string, std::string>> bag_topics;
#ifdef SPECTRA_USE_ROS2
    // What displays subscribe on.  Null while a bag is open: live messages would mix with
    // the recorded ones.
    rclcpp::Node::SharedPtr node;
    // Always the node, for what a bag may lack, like the description of the robot.
    rclcpp::Node::SharedPtr live_node;
#endif
};

// One entry of the Displays panel.
//
// Everything runs on the UI thread except the subscription callbacks of the
// topic displays, each on a thread of its own: what they share with the
// rest is atomic or guarded by the display's own mutex.  Displays subscribe
// through DisplaySubscription, which ends those callbacks before the display
// goes.
//
// A message display keeps its data in the message's frame together with a
// FramePose, resolves the pose on arrival (message_frame_context()) and in
// on_update(), and submits entities whose geometry it builds once per message.
class DisplayPlugin
{
   public:
    virtual ~DisplayPlugin() = default;

    virtual std::string type_id() const      = 0;
    virtual std::string display_name() const = 0;
    virtual std::string icon() const         = 0;

    // Called before on_enable() and then every frame with the current context.
    // A new fixed frame needs no new subscription: poses are resolved again.
    void update_context(const DisplayContext& context)
    {
        topic_discovery_ = context.topic_discovery;
        images_          = context.images;
        bag_mode_        = context.bag_mode;
        bag_time_ns_     = context.bag_lookup_time_ns;
        if (tf_buffer_ == context.tf_buffer && fixed_frame_ == context.fixed_frame
            && meshes_ == context.meshes)
            return;
        std::lock_guard<std::mutex> lock(context_mutex_);
        tf_buffer_   = context.tf_buffer;
        fixed_frame_ = context.fixed_frame;
        meshes_      = context.meshes;
    }

    virtual void on_enable(const DisplayContext&) {}
    virtual void on_disable() {}
    virtual void on_destroy() {}
    // Every frame while enabled, also when the 3D scene is hidden.
    virtual void on_update(float) {}
    // Only in frames that show the 3D scene.
    virtual void submit_renderables(SceneManager&) {}
    virtual void draw_inspector_ui() = 0;
    virtual void draw_auxiliary_ui() {}
    // draw_auxiliary_ui() shows a window: it needs frames while the app is at rest.
    virtual bool shows_window() const { return false; }

    virtual void                     set_topic(const std::string& topic) { topic_ = topic; }
    virtual std::string              topic() const { return topic_; }
    virtual std::vector<std::string> compatible_message_types() const = 0;

    // Bag playback: the topics to read, and their messages up to the playhead in
    // order.  clear_playback() comes before playback starts over.
    virtual std::vector<std::string> playback_topics() const { return {topic()}; }
    // How much of them before the playhead makes the picture, in nanoseconds, after a
    // jump of the playhead.  0: the last message of each; the largest number: all.
    virtual int64_t playback_history_ns() const { return 0; }
    virtual void    ingest_playback_message(const std::string& /*topic*/,
                                            const std::string& /*type*/,
                                            std::span<const uint8_t> /*cdr*/)
    {
    }
    virtual void clear_playback() {}

    virtual std::string serialize_config_blob() const                    = 0;
    virtual void        deserialize_config_blob(const std::string& blob) = 0;

    bool enabled() const { return enabled_; }
    void set_enabled(bool enabled) { enabled_ = enabled; }

    // The image store of the window that last refreshed the scene (UI thread).
    SceneImageStore* images() const { return images_; }
    // That window is closing: drop its store until the next update_context().
    void forget_images(const SceneImageStore* store)
    {
        if (images_ == store)
            images_ = nullptr;
    }

    // Changes while messages arrive.
    uint64_t messages() const { return messages_; }

    DisplayStatus      status() const { return status_; }
    const std::string& status_text() const { return status_text_; }

   protected:
    // What a subscription callback needs to resolve a FramePose.
    struct FrameContext
    {
        const TfBuffer* tf_buffer{nullptr};
        std::string     fixed_frame;
        MeshLibrary*    meshes{nullptr};
    };
    FrameContext message_frame_context() const
    {
        std::lock_guard<std::mutex> lock(context_mutex_);
        return {tf_buffer_, fixed_frame_, meshes_};
    }

    // The status of this update; a disabled display stays disabled.
    void show_state(DisplayFacts facts)
    {
        if (status_ == DisplayStatus::Disabled)
            return;
        messages_          = facts.messages;
        facts.bag_mode     = bag_mode_;
        DisplayState state = display_state(facts);
        status_            = state.status;
        status_text_       = std::move(state.text);
    }

    // Written by the UI thread only, which may read them without the lock.
    const TfBuffer*  tf_buffer_{nullptr};
    std::string      fixed_frame_;
    TopicDiscovery*  topic_discovery_{nullptr};
    SceneImageStore* images_{nullptr};
    MeshLibrary*     meshes_{nullptr};
    bool             bag_mode_{false};
    uint64_t         bag_time_ns_{0};   // the playhead, 0 when no bag is played

    bool          enabled_{true};
    DisplayStatus status_{DisplayStatus::Disabled};
    std::string   status_text_{"Disabled"};
    std::string   topic_;
    uint64_t      messages_{0};

   private:
    mutable std::mutex context_mutex_;
};

}   // namespace spectra::adapters::ros2
