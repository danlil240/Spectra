#pragma once

// TfListener — the /tf and /tf_static subscriptions of one node, feeding one
// TfBuffer.  A process keeps one and shares it: the TF Tree panel of every
// window and the 3D scene read the same buffer.
//
// Thread-safety: the subscription callbacks run on the executor thread and
// write through TfBuffer, which locks itself.  check_publishers() may run on
// any thread between set_node() calls; the rest is called on the app thread.

#include <atomic>
#include <memory>

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
    #include <tf2_msgs/msg/tf_message.hpp>
#endif

#include "callback_gate.hpp"
#include "tf/tf_buffer.hpp"

namespace spectra::adapters::ros2
{

class TfListener
{
   public:
    TfListener() = default;
    ~TfListener();

    TfListener(const TfListener&)            = delete;
    TfListener& operator=(const TfListener&) = delete;
    TfListener(TfListener&&)                 = delete;
    TfListener& operator=(TfListener&&)      = delete;

#ifdef SPECTRA_USE_ROS2
    // The node the subscriptions are created on.  Call before start().
    void                    set_node(rclcpp::Node::SharedPtr node);
    rclcpp::Node::SharedPtr node() const { return node_; }
#endif

    // Create the /tf and /tf_static subscriptions.  No-op when already started
    // or when no node is set.
    void start();
    // Drop the subscriptions; the buffer keeps its frames and gets no more
    // from them once this returned.
    void stop();
    // Forget the frames.  Static ones are published once: they are asked for
    // again when started, and kept when not.
    void clear();

    // Both subscriptions ask for reliable delivery, which a best effort
    // publisher cannot serve.  check_publishers() looks for one (it queries
    // the ROS graph, so not on the app thread); update() then subscribes
    // again if needed.
    void check_publishers();
    void update();
    bool is_started() const { return started_.load(std::memory_order_acquire); }

    TfBuffer&       buffer() { return buffer_; }
    const TfBuffer& buffer() const { return buffer_; }

   private:
#ifdef SPECTRA_USE_ROS2
    using Subscription = rclcpp::Subscription<tf2_msgs::msg::TFMessage>::SharedPtr;
    Subscription subscribe(bool is_static);

    rclcpp::Node::SharedPtr node_;
    Subscription            sub_tf_;
    Subscription            sub_tf_static_;
#endif
    // One per subscription: the callbacks of the two could overlap.
    std::shared_ptr<CallbackGate> gate_tf_;
    std::shared_ptr<CallbackGate> gate_tf_static_;

    // What the publishers need, and what the subscriptions use now.
    std::atomic<bool> want_best_effort_tf_{false};
    std::atomic<bool> want_best_effort_static_{false};
    bool              best_effort_tf_{false};
    bool              best_effort_static_{false};

    std::atomic<bool> started_{false};
    TfBuffer          buffer_;
};

}   // namespace spectra::adapters::ros2
