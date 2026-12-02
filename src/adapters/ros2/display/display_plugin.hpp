#pragma once

#include <memory>
#include <string>
#include <vector>

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
#endif

namespace spectra::adapters::ros2
{

class SceneManager;
class TfBuffer;
class TopicDiscovery;

enum class DisplayStatus
{
    Disabled,
    Ok,
    Warn,
    Error,
};

struct DisplayContext
{
    std::string     fixed_frame;
    TfBuffer*       tf_buffer{nullptr};
    TopicDiscovery* topic_discovery{nullptr};
    bool            bag_mode{false};
    double          bag_playhead_sec{0.0};
    uint64_t        bag_lookup_time_ns{0};
#ifdef SPECTRA_USE_ROS2
    rclcpp::Node::SharedPtr node;
#endif
};

class DisplayPlugin
{
   public:
    virtual ~DisplayPlugin() = default;

    virtual std::string type_id() const      = 0;
    virtual std::string display_name() const = 0;
    virtual std::string icon() const         = 0;

    virtual void on_enable(const DisplayContext&) {}
    virtual void on_disable() {}
    virtual void on_destroy() {}
    virtual void on_update(float) {}
    virtual void submit_renderables(SceneManager&) {}
    virtual void draw_inspector_ui() = 0;
    virtual void draw_auxiliary_ui() {}

    virtual void                     set_topic(const std::string& topic) { topic_ = topic; }
    virtual std::string              topic() const { return topic_; }
    virtual std::vector<std::string> compatible_message_types() const = 0;

    virtual std::string serialize_config_blob() const                    = 0;
    virtual void        deserialize_config_blob(const std::string& blob) = 0;

    bool enabled() const { return enabled_; }
    void set_enabled(bool enabled) { enabled_ = enabled; }

    DisplayStatus      status() const { return status_; }
    const std::string& status_text() const { return status_text_; }

   protected:
    // A failed TF lookup is recorded while submitting renderables and must stay
    // visible across the next on_update(), which otherwise reports Ok.
    void set_transform_error(const std::string& source_frame,
                             const std::string& fixed_frame,
                             const std::string& error)
    {
        tf_error_ = "No transform from " + source_frame + " to " + fixed_frame + ": " + error;
        apply_transform_error();
    }
    void clear_transform_error() { tf_error_.clear(); }
    void apply_transform_error()
    {
        if (tf_error_.empty())
            return;
        status_      = DisplayStatus::Warn;
        status_text_ = tf_error_;
    }

    std::string   tf_error_;
    bool          enabled_{true};
    DisplayStatus status_{DisplayStatus::Disabled};
    std::string   status_text_{"Disabled"};
    std::string   topic_;
};

}   // namespace spectra::adapters::ros2
