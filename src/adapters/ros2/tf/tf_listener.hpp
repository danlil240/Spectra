#pragma once

// TfListener — the /tf and /tf_static subscriptions of one node, feeding one
// TfBuffer.  A process keeps one and shares it: the TF Tree panel of every
// window and the 3D scene read the same buffer.
//
// Thread-safety: the subscription callbacks run on the executor thread and
// write through TfBuffer, which locks itself.  start() and stop() are called
// on the app thread.

#include <atomic>

#ifdef SPECTRA_USE_ROS2
    #include <rclcpp/rclcpp.hpp>
    #include <tf2_msgs/msg/tf_message.hpp>
#endif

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
    // Drop the subscriptions; the buffer keeps its frames.
    void stop();
    bool is_started() const { return started_.load(std::memory_order_acquire); }

    TfBuffer&       buffer() { return buffer_; }
    const TfBuffer& buffer() const { return buffer_; }

   private:
#ifdef SPECTRA_USE_ROS2
    void on_tf_message(const tf2_msgs::msg::TFMessage& msg, bool is_static);

    rclcpp::Node::SharedPtr                                   node_;
    rclcpp::Subscription<tf2_msgs::msg::TFMessage>::SharedPtr sub_tf_;
    rclcpp::Subscription<tf2_msgs::msg::TFMessage>::SharedPtr sub_tf_static_;
#endif

    std::atomic<bool> started_{false};
    TfBuffer          buffer_;
};

}   // namespace spectra::adapters::ros2
