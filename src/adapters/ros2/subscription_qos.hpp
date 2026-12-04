#pragma once

// Which QoS a shared subscription asks for, from what the publishers offer.
//
// A subscription must not ask for more than any of its publishers offers, or DDS never
// matches the two and no message arrives.  Within that limit it asks for as much as
// possible: reliable delivery, and transient-local durability, without which a late
// subscriber never gets the last message of a latched topic (/map, /robot_description).

#include <span>

namespace spectra::adapters::ros2
{

// The same two properties describe an offer (publisher) and a request (subscription).
struct TopicQos
{
    bool reliable{false};
    bool transient_local{false};

    friend bool operator==(const TopicQos&, const TopicQos&) = default;
};

// The strongest request every publisher in `offered` satisfies.  With no publisher yet:
// best effort + volatile, which any publisher satisfies.
inline TopicQos choose_subscription_qos(std::span<const TopicQos> offered)
{
    if (offered.empty())
        return {};
    TopicQos want{true, true};
    for (const TopicQos& pub : offered)
    {
        want.reliable        = want.reliable && pub.reliable;
        want.transient_local = want.transient_local && pub.transient_local;
    }
    return want;
}

// True when a subscription made with `current` has to be made again: a publisher does not
// match it, or every publisher is latched and the subscription cannot receive what they
// kept.  Merely being able to ask for more reliability is not worth the interruption.
inline bool subscription_qos_outdated(const TopicQos& current, std::span<const TopicQos> offered)
{
    if (offered.empty())
        return false;
    const TopicQos want = choose_subscription_qos(offered);
    return (current.reliable && !want.reliable)
           || (current.transient_local != want.transient_local);
}

}   // namespace spectra::adapters::ros2
