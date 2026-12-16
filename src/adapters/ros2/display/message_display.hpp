#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>
#include <rosidl_runtime_cpp/traits.hpp>

#include "display/config_blob.hpp"
#include "display/display_qos.hpp"
#include "display/display_plugin.hpp"
#include "display/serialized_message.hpp"
#include "display/subscribe_retry.hpp"
#include "messages/geometry_adapters.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

// Base of the displays that show one message type at the pose of its frame.
// It takes care of the topic, the subscription, bag playback, the transform,
// the status and the settings they share; a display converts the message (in
// messages/geometry_adapters) and draws it.  Derive from MessageDisplay below.
//
// Messages are converted on the executor thread and handed over through an
// inbox that the callback co-owns; everything else runs on the UI thread.
class MessageDisplayBase : public DisplayPlugin
{
   public:
    void on_enable(const DisplayContext& context) final;
    void on_disable() final;
    void on_destroy() final;
    void on_update(float dt) final;
    void submit_renderables(SceneManager& scene) final;
    void draw_inspector_ui() final;

    void                     set_topic(const std::string& topic) final;
    std::vector<std::string> compatible_message_types() const final { return {message_type()}; }

    void ingest_playback_message(const std::string&       topic,
                                 const std::string&       type,
                                 std::span<const uint8_t> cdr) final;
    void clear_playback() final;

    std::string serialize_config_blob() const final;
    void        deserialize_config_blob(const std::string& blob) final;

    // As if the message had arrived; null is ignored.
    void ingest_frame(MessageFramePtr frame) { inbox_->push(std::move(frame)); }

   protected:
    struct Inbox
    {
        explicit Inbox(size_t limit) : capacity(limit) {}
        void push(MessageFramePtr frame);

        std::mutex                  mutex;
        std::deque<MessageFramePtr> frames;
        const size_t                capacity;
    };

    // `history`: messages that on_frame() wants to see between two frames.
    explicit MessageDisplayBase(size_t history);

    virtual std::string                         message_type() const = 0;
    virtual rclcpp::SubscriptionBase::SharedPtr create_subscription(
        rclcpp::Node&          node,
        const rclcpp::QoS&     qos,
        std::shared_ptr<Inbox> inbox) const                            = 0;
    virtual MessageFramePtr decode(std::span<const uint8_t> cdr) const = 0;

    // Every message once, in order, before it is drawn.
    virtual void on_frame(const MessageFrame& /*frame*/) {}
    // Forget what on_frame() collected.
    virtual void on_clear() {}
    // `frame_pose` is the pose of the message's frame in the fixed frame.
    virtual void submit(SceneManager&             scene,
                        const MessageFrame&       frame,
                        const spectra::Transform& frame_pose) = 0;
    // The status line of a message without a problem.
    virtual std::string describe(const MessageFrame& frame) const = 0;

    virtual void draw_settings() {}
    virtual void write_config(ConfigWriter&) const {}
    virtual void read_config(const ConfigReader&) {}

    // The fields that all entities of a message share.
    SceneEntity make_entity(const MessageFrame& frame,
                            const std::string&  type,
                            const std::string&  label_suffix = "") const;

   private:
    void ensure_subscription();
    void clear();

    const size_t           history_;
    std::shared_ptr<Inbox> inbox_;
    MessageFramePtr        latest_;
    FramePose              pose_;
    SubscribeRetry         subscribe_retry_;
    std::string            subscription_status_;
    bool                   use_message_stamp_{true};

    rclcpp::Node::SharedPtr             node_;
    rclcpp::SubscriptionBase::SharedPtr subscription_;
    DisplayQos                          subscription_qos_;
};

// Adapt: MessageFramePtr(const MsgT&, const std::string& topic).
template <typename MsgT, auto Adapt>
class MessageDisplay : public MessageDisplayBase
{
   protected:
    explicit MessageDisplay(size_t history = 1) : MessageDisplayBase(history) {}

    std::string message_type() const final { return rosidl_generator_traits::name<MsgT>(); }

    rclcpp::SubscriptionBase::SharedPtr create_subscription(
        rclcpp::Node&          node,
        const rclcpp::QoS&     qos,
        std::shared_ptr<Inbox> inbox) const final
    {
        return node.create_subscription<MsgT>(
            topic_,
            qos,
            [inbox = std::move(inbox), topic = topic_](const typename MsgT::ConstSharedPtr msg)
            { inbox->push(Adapt(*msg, topic)); });
    }

    MessageFramePtr decode(std::span<const uint8_t> cdr) const final
    {
        MsgT message;
        return deserialize_cdr(cdr, message) ? Adapt(message, topic_) : nullptr;
    }
};

}   // namespace spectra::adapters::ros2
