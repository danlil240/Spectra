#include "display/display_subscription.hpp"

#include <algorithm>

#include "topic_discovery.hpp"

namespace spectra::adapters::ros2
{

namespace
{
int64_t steady_now_ns()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
}   // namespace

void DisplaySubscription::Feed::take(const std::function<void()>& show)
{
    {
        std::lock_guard<std::mutex> lock(mutex);
        age.arrived(steady_now_ns());
        ++messages;
    }
    std::string problem;
    try
    {
        show();
    }
    catch (const std::exception& ex)
    {
        problem = std::string("Message not shown: ") + ex.what();
        errors.report(topic, ex.what());
    }
    std::lock_guard<std::mutex> lock(mutex);
    failure = std::move(problem);
}

void DisplaySubscription::enable(rclcpp::Node::SharedPtr node)
{
    node_ = std::move(node);
    restart();
}

void DisplaySubscription::disable()
{
    close();
    node_.reset();
}

void DisplaySubscription::restart()
{
    close();
    retry_.request();
}

void DisplaySubscription::close()
{
    problem_    = "Waiting for topic";
    wrong_type_ = false;
    // Dropping the subscription would not stop a callback that already runs.
    if (feed_)
        feed_->thread.stop();
    subscription_.reset();
    feed_.reset();
}

std::optional<std::string> DisplaySubscription::due(const TopicDiscovery*           discovery,
                                                    const std::string&              topic,
                                                    const std::vector<std::string>& types)
{
    if (node_ && subscription_ && qos_.outdated(discovery, topic))
        retry_.request();
    if (!retry_.due())
        return std::nullopt;

    close();
    if (topic.empty())
    {
        problem_ = "No topic chosen";
        return std::nullopt;
    }
    problem_ = "Waiting for topic " + topic;
    if (!node_ || discovery == nullptr)
        return std::nullopt;

    TopicInfo info = discovery->topic(topic);
    if (info.name.empty() || info.types.empty())
        return std::nullopt;
    offered_                = std::move(info.publisher_qos);
    const std::string& type = info.types.front();
    if (std::find(types.begin(), types.end(), type) == types.end())
    {
        wrong_type_ = true;
        problem_    = "Incompatible topic type: " + type;
        return std::nullopt;
    }
    return type;
}

void DisplaySubscription::describe(DisplayFacts& facts) const
{
    facts.subscription_problem = problem_;
    facts.wrong_type           = wrong_type_;
    facts.silent_for           = silent_for();
    if (feed_)
    {
        std::lock_guard<std::mutex> lock(feed_->mutex);
        facts.message_problem = feed_->failure;
        facts.messages        = feed_->messages;
    }
}

std::optional<double> DisplaySubscription::silent_for() const
{
    // The last message of a latched topic holds until there is another one.
    if (!feed_ || qos_.latched())
        return std::nullopt;
    std::lock_guard<std::mutex> lock(feed_->mutex);
    return feed_->age.silent_for(steady_now_ns());
}

}   // namespace spectra::adapters::ros2
