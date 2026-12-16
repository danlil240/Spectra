#include "tf/tf_listener.hpp"

#include "messages/tf_adapter.hpp"

namespace spectra::adapters::ros2
{

TfListener::~TfListener()
{
    stop();
}

#ifdef SPECTRA_USE_ROS2
void TfListener::set_node(rclcpp::Node::SharedPtr node)
{
    node_ = std::move(node);
}
#endif

void TfListener::start()
{
    if (started_.load(std::memory_order_acquire))
        return;

#ifdef SPECTRA_USE_ROS2
    if (!node_)
        return;

    sub_tf_ = node_->create_subscription<tf2_msgs::msg::TFMessage>(
        "/tf",
        rclcpp::QoS(rclcpp::KeepLast(100)),
        [this](const tf2_msgs::msg::TFMessage::ConstSharedPtr msg) { on_tf_message(*msg, false); });

    rclcpp::QoS static_qos(rclcpp::KeepLast(100));
    static_qos.transient_local();
    sub_tf_static_ = node_->create_subscription<tf2_msgs::msg::TFMessage>(
        "/tf_static",
        static_qos,
        [this](const tf2_msgs::msg::TFMessage::ConstSharedPtr msg) { on_tf_message(*msg, true); });
#endif

    started_.store(true, std::memory_order_release);
}

void TfListener::stop()
{
    if (!started_.load(std::memory_order_acquire))
        return;

    started_.store(false, std::memory_order_release);

#ifdef SPECTRA_USE_ROS2
    sub_tf_.reset();
    sub_tf_static_.reset();
#endif
}

#ifdef SPECTRA_USE_ROS2
void TfListener::on_tf_message(const tf2_msgs::msg::TFMessage& msg, bool is_static)
{
    for (const auto& transform : msg.transforms)
        buffer_.inject_transform(adapt_tf_transform(transform, is_static));
}
#endif

}   // namespace spectra::adapters::ros2
