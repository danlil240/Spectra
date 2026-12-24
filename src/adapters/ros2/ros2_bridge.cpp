#include "ros2_bridge.hpp"

#include <chrono>
#include <cstdlib>

namespace spectra::adapters::ros2
{

Ros2Bridge::Ros2Bridge() = default;

Ros2Bridge::~Ros2Bridge()
{
    shutdown();
}

// ---------------------------------------------------------------------------
// init
// ---------------------------------------------------------------------------

bool Ros2Bridge::init(const std::string& node_name,
                      const std::string& node_namespace,
                      int                argc,
                      char**             argv)
{
    const BridgeState current = state_.load(std::memory_order_acquire);

    // Already initialised — idempotent if same name/ns.
    if (current == BridgeState::Initialized || current == BridgeState::Spinning)
    {
        return (node_name_ == node_name && node_namespace_ == node_namespace);
    }

    // Can re-init from Stopped.
    if (current != BridgeState::Uninitialized && current != BridgeState::Stopped)
    {
        return false;   // ShuttingDown — caller must wait
    }

    // Initialise rclcpp if needed (safe to call multiple times per docs).
    if (!rclcpp::ok())
    {
        rclcpp::init(argc, argv);
    }

    node_name_      = node_name;
    node_namespace_ = node_namespace;

    rclcpp::NodeOptions opts;
    opts.automatically_declare_parameters_from_overrides(true);
    if (use_sim_time_requested_)
        opts.append_parameter_override("use_sim_time", true);

    node_ = std::make_shared<rclcpp::Node>(node_name_, node_namespace_, opts);

    // use_sim_time is declared by the node's time source; make sure it exists and
    // read the effective value (it may also have come from --ros-args).
    if (!node_->has_parameter("use_sim_time"))
        node_->declare_parameter<bool>("use_sim_time", false);
    use_sim_time_ = node_->get_parameter("use_sim_time").as_bool();

    executor_ = std::make_unique<rclcpp::executors::SingleThreadedExecutor>();
    executor_->add_node(node_);
    hub_ = std::make_unique<TopicSubscriptionHub>(node_);
    hub_->set_error_handler(error_fn_);

    set_state(BridgeState::Initialized);
    return true;
}

// ---------------------------------------------------------------------------
// start_spin
// ---------------------------------------------------------------------------

bool Ros2Bridge::start_spin()
{
    if (state_.load(std::memory_order_acquire) != BridgeState::Initialized)
        return false;

    stop_requested_.store(false, std::memory_order_release);
    // Spinning before the thread exists, so a caller that subscribes right after
    // start_spin() returns never sees a bridge that is not ready yet.
    set_state(BridgeState::Spinning);
    spin_thread_ = std::thread(&Ros2Bridge::spin_thread_func, this);
    hub_->start();
    return true;
}

// ---------------------------------------------------------------------------
// stop_spin
// ---------------------------------------------------------------------------

void Ros2Bridge::stop_spin()
{
    // start_spin() launches the thread before state becomes Spinning; join whenever
    // a spin thread exists so shutdown() never tears down the executor underneath it.
    if (!spin_thread_.joinable())
        return;

    const BridgeState current = state_.load(std::memory_order_acquire);
    if (current == BridgeState::Spinning)
        set_state(BridgeState::ShuttingDown);

    stop_requested_.store(true, std::memory_order_release);

    if (hub_)
        hub_->stop();
    if (executor_)
        executor_->cancel();

    spin_thread_.join();
    stop_requested_.store(false, std::memory_order_release);

    // Node remains valid; subscriptions must be dropped before shutdown().
    if (current == BridgeState::Spinning || current == BridgeState::Initialized)
        set_state(BridgeState::Initialized);
}

// ---------------------------------------------------------------------------
// detach_node_from_executor
// ---------------------------------------------------------------------------

void Ros2Bridge::detach_node_from_executor()
{
    if (!executor_ || !node_)
        return;

    executor_->remove_node(node_);
}

// ---------------------------------------------------------------------------
// shutdown
// ---------------------------------------------------------------------------

void Ros2Bridge::shutdown()
{
    const BridgeState current = state_.load(std::memory_order_acquire);
    if (current == BridgeState::Uninitialized || current == BridgeState::Stopped)
        return;

    stop_spin();

    // Destroy subscriptions before removing the node from rclcpp.
    detach_node_from_executor();

    hub_.reset();
    executor_.reset();
    node_.reset();

    // Do not call rclcpp::shutdown() here — unit tests tear down one bridge per
    // case while keeping a shared process-wide rclcpp context (RclcppEnvironment).
    // The spectra-ros main() calls rclcpp::shutdown() after shell teardown.
    set_state(BridgeState::Stopped);
}

// ---------------------------------------------------------------------------
// spin_thread_func  (runs on background thread)
// ---------------------------------------------------------------------------

void Ros2Bridge::spin_thread_func()
{
    while (rclcpp::ok() && !stop_requested_.load(std::memory_order_acquire))
    {
        // An exception from a callback on the node (rosout, TF, services)
        // is reported and the executor keeps running.
        if (!errors_.guard("ROS executor",
                           [this] { executor_->spin_once(std::chrono::milliseconds(500)); }))
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // State transition to ShuttingDown/Stopped is handled by shutdown().
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

void Ros2Bridge::set_error_handler(RosErrorFn fn)
{
    error_fn_ = fn;
    errors_.set(fn);
    if (hub_)
        hub_->set_error_handler(std::move(fn));
}

void Ros2Bridge::set_state(BridgeState s)
{
    state_.store(s, std::memory_order_release);
    if (state_cb_)
        state_cb_(s);
}

int64_t Ros2Bridge::now_ns() const
{
    if (node_)
        return node_->get_clock()->now().nanoseconds();
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count());
}

double Ros2Bridge::now_seconds() const
{
    return static_cast<double>(now_ns()) * 1e-9;
}

int Ros2Bridge::domain_id() const
{
    const char* value = std::getenv("ROS_DOMAIN_ID");
    if (!value || value[0] == '\0')
        return 0;
    try
    {
        return std::stoi(value);
    }
    catch (...)
    {
        return 0;
    }
}

}   // namespace spectra::adapters::ros2
