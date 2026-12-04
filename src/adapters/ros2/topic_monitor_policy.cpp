#include "topic_monitor_policy.hpp"

#include <algorithm>

#include "large_message_types.hpp"

namespace spectra::adapters::ros2
{

bool TopicMonitorPolicy::wants_monitor(const std::string& topic, const Entry& entry) const
{
    return !entry.type.empty() && !entry.failed
           && (!is_large_message_type(entry.type) || is_requested(topic));
}

TopicMonitorPolicy::Changes TopicMonitorPolicy::update(double                          now_s,
                                                       std::span<const MonitoredTopic> shown)
{
    Changes changes;

    for (size_t i = 0; i < shown.size(); ++i)
    {
        Entry& e = entries_[shown[i].topic];
        if (!e.on_screen)
            e.shown_since_s = now_s;
        if (e.type != shown[i].type)
        {
            e.type   = shown[i].type;
            e.failed = false;
            if (e.monitored)   // with the old type
            {
                e.monitored = false;
                --monitored_count_;
                changes.stop.push_back(shown[i].topic);
            }
        }
        // A topic listed twice keeps its first, more important, position.
        if (!e.on_screen || e.last_shown_s != now_s || i < e.order)
            e.order = i;
        e.on_screen    = true;
        e.last_shown_s = now_s;
    }

    std::vector<std::string> candidates;
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        const std::string& topic = it->first;
        Entry&             e     = it->second;

        const double off_screen_s = now_s - e.last_shown_s;
        if (off_screen_s > config_.shown_timeout_s)
            e.on_screen = false;
        e.limited = false;

        const bool wanted = wants_monitor(topic, e);
        if (e.monitored && (!wanted || (!e.on_screen && off_screen_s > config_.grace_s)))
        {
            e.monitored = false;
            --monitored_count_;
            changes.stop.push_back(topic);
        }
        if (!e.monitored && !e.on_screen && !e.failed)
        {
            it = entries_.erase(it);
            continue;
        }
        // Shown in this very update: on_screen still holds for a row that just left.
        if (!e.monitored && wanted && e.last_shown_s == now_s
            && now_s - e.shown_since_s >= config_.dwell_s)
            candidates.push_back(topic);
        ++it;
    }

    std::sort(candidates.begin(),
              candidates.end(),
              [this](const std::string& a, const std::string& b)
              {
                  const bool ra = is_requested(a);
                  const bool rb = is_requested(b);
                  return ra != rb ? ra : entries_.at(a).order < entries_.at(b).order;
              });

    for (const std::string& topic : candidates)
    {
        Entry& e = entries_.at(topic);
        if (changes.start.size() >= config_.max_starts_per_update)
            break;   // the rest starts in the next updates
        if (monitored_count_ >= config_.max_monitors && !evict_for(topic, changes))
        {
            e.limited = true;
            continue;
        }
        e.monitored = true;
        ++monitored_count_;
        changes.start.push_back({topic, e.type});
    }
    return changes;
}

bool TopicMonitorPolicy::evict_for(const std::string& candidate, Changes& changes)
{
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it)
    {
        if (!it->second.monitored || it->second.on_screen)
            continue;
        if (victim == entries_.end() || it->second.last_shown_s < victim->second.last_shown_s)
            victim = it;
    }
    if (victim == entries_.end() && is_requested(candidate))
    {
        for (auto it = entries_.begin(); it != entries_.end(); ++it)
        {
            if (!it->second.monitored || is_requested(it->first))
                continue;
            // Not one that this very update starts.
            const bool just_started =
                std::any_of(changes.start.begin(),
                            changes.start.end(),
                            [&](const MonitoredTopic& t) { return t.topic == it->first; });
            if (just_started)
                continue;
            if (victim == entries_.end() || it->second.order > victim->second.order)
                victim = it;
        }
    }
    if (victim == entries_.end())
        return false;

    victim->second.monitored = false;
    --monitored_count_;
    changes.stop.push_back(victim->first);
    return true;
}

void TopicMonitorPolicy::start_failed(const std::string& topic)
{
    const auto it = entries_.find(topic);
    if (it == entries_.end())
        return;
    it->second.failed = true;
    if (it->second.monitored)
    {
        it->second.monitored = false;
        --monitored_count_;
    }
}

bool TopicMonitorPolicy::forget(const std::string& topic)
{
    const auto it = entries_.find(topic);
    if (it == entries_.end())
        return false;
    const bool was_monitored = it->second.monitored;
    if (was_monitored)
        --monitored_count_;
    entries_.erase(it);
    return was_monitored;
}

void TopicMonitorPolicy::set_requested(const std::string& topic, bool requested)
{
    if (requested)
        requested_.insert(topic);
    else
        requested_.erase(topic);
}

bool TopicMonitorPolicy::is_monitored(const std::string& topic) const
{
    const auto it = entries_.find(topic);
    return it != entries_.end() && it->second.monitored;
}

TopicRateState TopicMonitorPolicy::state(const std::string& topic,
                                         const std::string& type,
                                         bool               subscribed) const
{
    if (subscribed || is_monitored(topic))
        return TopicRateState::Measured;
    if (is_large_message_type(type) && !is_requested(topic))
        return TopicRateState::LargeType;
    const auto it = entries_.find(topic);
    if (it != entries_.end() && it->second.limited)
        return TopicRateState::LimitReached;
    return TopicRateState::NotMeasured;
}

}   // namespace spectra::adapters::ros2
