#pragma once

// CallbackThread — runs the callbacks of one display's subscription.
//
// Converting a large cloud or a compressed picture takes many milliseconds.  On the thread
// that spins the node that would hold up TF, the log and services; on one thread for all
// displays, the other displays.

#include <atomic>
#include <chrono>
#include <thread>

#include <rclcpp/rclcpp.hpp>

#include "ros_error.hpp"

namespace spectra::adapters::ros2
{

class CallbackThread
{
   public:
    explicit CallbackThread(rclcpp::Node& node)
        // false: not for the executor that spins the node.
        : group_(node.create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive, false))
    {
        executor_.add_callback_group(group_, node.get_node_base_interface());
        thread_ = std::thread([this] { run(); });
    }
    ~CallbackThread() { stop(); }

    CallbackThread(const CallbackThread&)            = delete;
    CallbackThread& operator=(const CallbackThread&) = delete;

    // Subscriptions made with this group are served here.
    const rclcpp::CallbackGroup::SharedPtr& group() const { return group_; }

    // Waits for the callback that runs now; none starts after it.  Not to be called from a
    // callback, nor while holding a lock that one takes.
    void stop()
    {
        if (!thread_.joinable())
            return;
        stop_.store(true, std::memory_order_release);
        executor_.cancel();   // ends the wait for a message
        thread_.join();
    }

   private:
    void run()
    {
        while (rclcpp::ok() && !stop_.load(std::memory_order_acquire))
        {
            // The timeout is for a cancel() that comes just before the wait.
            if (!errors_.guard("ROS display thread",
                               [this] { executor_.spin_once(std::chrono::milliseconds(50)); }))
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    rclcpp::CallbackGroup::SharedPtr          group_;
    rclcpp::executors::SingleThreadedExecutor executor_;
    RosErrorSink                              errors_;
    std::atomic<bool>                         stop_{false};
    std::thread                               thread_;
};

}   // namespace spectra::adapters::ros2
