#include "bag_feed.hpp"

#include <algorithm>
#include <utility>

namespace spectra::adapters::ros2
{

void BagFeed::open(BagReader&& reader)
{
    close();
    std::swap(reader_, reader);
    metadata_ = reader_.metadata();
    open_     = true;
    ++open_count_;
}

void BagFeed::close()
{
    if (thread_.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            stop_ = true;
            ++wanted_generation_;
        }
        changed_.notify_all();
        thread_.join();
        stop_ = false;
    }
    if (open_)
        reader_.close();
    open_     = false;
    metadata_ = {};
    topics_.clear();
    queue_.clear();
    queued_bytes_   = 0;
    arrived_queued_ = false;
    full_           = false;
    at_end_         = false;
    at_ns_          = 0;
    started_        = false;
    loading_        = false;
    handing_        = false;
}

void BagFeed::set_queue_bytes(size_t bytes)
{
    std::lock_guard<std::mutex> lk(mutex_);
    queue_limit_ = bytes;
}

void BagFeed::set_topics(std::vector<BagFeedTopic> topics)
{
    std::erase_if(topics,
                  [this](const BagFeedTopic& wanted)
                  {
                      return std::none_of(metadata_.topics.begin(),
                                          metadata_.topics.end(),
                                          [&](const BagTopicInfo& info)
                                          { return info.name == wanted.name; });
                  });
    std::sort(topics.begin(),
              topics.end(),
              [](const BagFeedTopic& a, const BagFeedTopic& b)
              { return a.name != b.name ? a.name < b.name : a.history_ns > b.history_ns; });
    topics.erase(
        std::unique(topics.begin(),
                    topics.end(),
                    [](const BagFeedTopic& a, const BagFeedTopic& b) { return a.name == b.name; }),
        topics.end());
    if (topics == topics_)
        return;
    topics_  = std::move(topics);
    started_ = false;
}

bool BagFeed::wants_whole() const
{
    return std::any_of(topics_.begin(),
                       topics_.end(),
                       [](const BagFeedTopic& t) { return t.history_ns == BagFeedTopic::WHOLE; });
}

void BagFeed::jump_to(int64_t to_ns)
{
    ++jumps_;
    target_ns_ = to_ns;
    started_   = true;
    loading_   = true;
    handing_   = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        queue_.clear();
        queued_bytes_   = 0;
        arrived_queued_ = false;
        full_           = false;
        at_end_         = false;
        request_        = {topics_, to_ns};
        ++wanted_generation_;
    }
    changed_.notify_all();
    if (!thread_.joinable())
        thread_ = std::thread(&BagFeed::run, this);
}

bool BagFeed::move_to(int64_t                  to_ns,
                      std::chrono::nanoseconds budget,
                      const Restart&           restart,
                      const Deliver&           deliver)
{
    if (!open_)
        return true;
    if (topics_.empty())
    {
        if (!started_)
        {
            started_ = true;
            loading_ = false;
            restart();
        }
        at_ns_ = to_ns;
        return true;
    }

    const bool wait  = budget == NO_LIMIT;
    const auto start = std::chrono::steady_clock::now();
    if (!started_)
        jump_to(to_ns);
    while (true)
    {
        if (!loading_ && (to_ns < at_ns_ || to_ns - at_ns_ > jump_ns_))
            jump_to(to_ns);
        const int64_t until = loading_ ? target_ns_ : to_ns;

        Item item;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            // A jump is shown when all of it is here, or as much as is read ahead: in between
            // the old picture is better than half of the new one.
            const auto ready = [&]
            {
                if (loading_ && !handing_)
                    return arrived_queued_ || full_;
                return !queue_.empty() || at_end_;
            };
            if (wait)
                changed_.wait(lk, ready);
            else if (!ready())
                return false;

            if (queue_.empty() || (!loading_ && queue_.front().message.timestamp_ns > until))
            {
                at_ns_ = to_ns;
                return true;
            }
            item = std::move(queue_.front());
            queue_.pop_front();
            queued_bytes_ -= item.message.serialized_data.size();
        }
        changed_.notify_all();

        if (loading_ && !handing_)
        {
            handing_ = true;
            at_ns_   = target_ns_;
            restart();
        }
        if (item.arrived)
        {
            loading_ = false;
            std::erase_if(topics_,
                          [](const BagFeedTopic& t)
                          { return t.history_ns == BagFeedTopic::WHOLE; });
            continue;
        }
        if (!loading_)
            at_ns_ = std::max(at_ns_, item.message.timestamp_ns);
        if (!deliver(std::move(item.message)))
            return false;
        if (!wait && std::chrono::steady_clock::now() - start >= budget)
            return false;
    }
}

// ---------------------------------------------------------------------------
// Reader's thread
// ---------------------------------------------------------------------------

void BagFeed::run()
{
    uint64_t done = 0;
    while (true)
    {
        Request  request;
        uint64_t generation = 0;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            changed_.wait(lk, [&] { return stop_ || outdated(done); });
            if (stop_)
                return;
            generation = wanted_generation_;
            request    = request_;
        }
        read(request, generation);
        done = generation;
    }
}

bool BagFeed::push(Item&& item, uint64_t generation)
{
    const size_t bytes = item.message.serialized_data.size();
    {
        std::unique_lock<std::mutex> lk(mutex_);
        const auto                   may_go_on = [&]
        { return outdated(generation) || queue_.empty() || queued_bytes_ + bytes <= queue_limit_; };
        if (!may_go_on())
        {
            // The consumer of a jump may wait for all of it: it has to begin now.
            full_ = true;
            changed_.notify_all();
            changed_.wait(lk, may_go_on);
            full_ = false;
        }
        if (outdated(generation))
            return false;
        queued_bytes_ += bytes;
        arrived_queued_ = arrived_queued_ || item.arrived;
        queue_.push_back(std::move(item));
    }
    changed_.notify_all();
    return true;
}

bool BagFeed::pass(const std::vector<std::string>&          names,
                   int64_t                                  from_ns,
                   int64_t                                  to_ns,
                   uint64_t                                 generation,
                   const std::function<bool(BagMessage&&)>& take)
{
    // No name would mean every topic to the reader.
    if (names.empty() || from_ns > to_ns)
        return !outdated(generation);
    reader_.set_topic_filter(names);
    if (!reader_.seek(from_ns))
        return !outdated(generation);
    BagMessage message;
    while (!outdated(generation) && reader_.has_next() && reader_.read_next(message))
    {
        messages_read_.fetch_add(1, std::memory_order_relaxed);
        if (message.timestamp_ns > to_ns)
            break;
        if (message.timestamp_ns >= from_ns && !take(std::move(message)))
            return false;
    }
    return !outdated(generation);
}

void BagFeed::read(const Request& request, uint64_t generation)
{
    constexpr int64_t FOREVER = std::numeric_limits<int64_t>::max();
    const int64_t     begin   = metadata_.start_time_ns;
    const int64_t     at      = request.at_ns;

    std::vector<std::string>                                    whole, played, missing;
    std::map<int64_t, std::vector<std::string>, std::greater<>> with_history;
    for (const BagFeedTopic& topic : request.topics)
    {
        if (topic.history_ns == BagFeedTopic::WHOLE)
        {
            whole.push_back(topic.name);
            continue;
        }
        played.push_back(topic.name);
        if (topic.history_ns == BagFeedTopic::LAST)
            missing.push_back(topic.name);
        else
            with_history[topic.history_ns].push_back(topic.name);
    }

    const auto hand_out = [&](BagMessage&& message)
    { return push(Item{std::move(message), false}, generation); };

    if (!pass(whole, begin, FOREVER, generation, hand_out))
        return;

    for (const auto& [history, names] : with_history)
    {
        const int64_t            from   = at - begin > history ? at - history : begin;
        std::vector<std::string> silent = names;
        const bool               ok     = pass(names,
                             from,
                             at,
                             generation,
                             [&](BagMessage&& message)
                             {
                                 std::erase(silent, message.topic);
                                 return hand_out(std::move(message));
                             });
        if (!ok)
            return;
        if (from > begin)
            missing.insert(missing.end(), silent.begin(), silent.end());
    }

    // The last message of the others: a short look back finds it for most; the few that are
    // left are looked for further back, where only their own messages are read.
    std::map<std::string, BagMessage> last;
    int64_t                           to   = at;
    int64_t                           back = 250'000'000;
    while (!missing.empty() && to >= begin)
    {
        const int64_t from = to - begin > back ? to - back : begin;
        if (!pass(missing,
                  from,
                  to,
                  generation,
                  [&](BagMessage&& message)
                  {
                      last[message.topic] = std::move(message);
                      return true;
                  }))
            return;
        std::erase_if(missing, [&](const std::string& name) { return last.contains(name); });
        to = from - 1;
        back *= 8;
    }
    std::vector<BagMessage> found;
    for (auto& [name, message] : last)
        found.push_back(std::move(message));
    std::sort(found.begin(),
              found.end(),
              [](const BagMessage& a, const BagMessage& b)
              { return a.timestamp_ns < b.timestamp_ns; });
    for (BagMessage& message : found)
    {
        if (!hand_out(std::move(message)))
            return;
    }
    if (!push(Item{{}, true}, generation))
        return;

    if (!pass(played, at + 1, FOREVER, generation, hand_out))
        return;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!outdated(generation))
            at_end_ = true;
    }
    changed_.notify_all();
}

}   // namespace spectra::adapters::ros2
