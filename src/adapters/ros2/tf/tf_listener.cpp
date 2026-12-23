#include "tf/tf_listener.hpp"

#include <algorithm>

#include "messages/tf_adapter.hpp"
#ifdef SPECTRA_USE_ROS2
    #include "publisher_qos.hpp"
#endif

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

    best_effort_tf_     = want_best_effort_tf_.load(std::memory_order_relaxed);
    best_effort_static_ = want_best_effort_static_.load(std::memory_order_relaxed);
    sub_tf_             = subscribe(false);
    sub_tf_static_      = subscribe(true);
#endif

    started_.store(true, std::memory_order_release);
}

void TfListener::stop()
{
    if (!started_.load(std::memory_order_acquire))
        return;

    started_.store(false, std::memory_order_release);

#ifdef SPECTRA_USE_ROS2
    for (auto* gate : {&gate_tf_, &gate_tf_static_})
    {
        if (!*gate)
            continue;
        (*gate)->close();
        (*gate)->wait_for_current();
        gate->reset();
    }
    sub_tf_.reset();
    sub_tf_static_.reset();
#endif
}

void TfListener::clear()
{
    if (!is_started())
    {
        buffer_.clear_dynamic();
        return;
    }
    stop();
    buffer_.clear();
    start();
}

void TfListener::check_publishers()
{
#ifdef SPECTRA_USE_ROS2
    if (!node_)
        return;
    const auto check = [this](const char* topic, std::atomic<bool>& best_effort)
    {
        const auto offered = offered_by_publishers(*node_, topic);
        if (!offered.empty())
            best_effort.store(
                std::ranges::any_of(offered, [](const TopicQos& qos) { return !qos.reliable; }),
                std::memory_order_relaxed);
    };
    check("/tf", want_best_effort_tf_);
    check("/tf_static", want_best_effort_static_);
#endif
}

void TfListener::update()
{
    if (!is_started()
        || (best_effort_tf_ == want_best_effort_tf_.load(std::memory_order_relaxed)
            && best_effort_static_ == want_best_effort_static_.load(std::memory_order_relaxed)))
        return;
    stop();
    start();
}

#ifdef SPECTRA_USE_ROS2
TfListener::Subscription TfListener::subscribe(bool is_static)
{
    auto& gate = is_static ? gate_tf_static_ : gate_tf_;
    gate       = std::make_shared<CallbackGate>();
    const TopicQos want{.reliable        = !(is_static ? best_effort_static_ : best_effort_tf_),
                        .transient_local = is_static};
    return node_->create_subscription<tf2_msgs::msg::TFMessage>(
        is_static ? "/tf_static" : "/tf",
        make_qos(want, 100),
        [this, is_static, gate](const tf2_msgs::msg::TFMessage::ConstSharedPtr msg)
        {
            call_through_gate(
                *gate,
                [&]
                {
                    for (const auto& transform : msg->transforms)
                        buffer_.inject_transform(adapt_tf_transform(transform, is_static));
                });
        });
}
#endif

}   // namespace spectra::adapters::ros2
