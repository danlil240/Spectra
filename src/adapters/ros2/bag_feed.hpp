#pragma once

// BagFeed — the messages of a bag up to a playhead, read ahead on a thread of its own.
//
// The consumer names its topics and moves the feed to a time.  Going on from where the feed
// stands gives the messages in between, in order.  Going back, far ahead, or to other topics
// is a jump: the feed starts over at that time with what the consumer needs to know there,
// which is the last message of every topic, and more of it for topics with a history.
//
// Only the named topics are read.  move_to() never reads the file itself; with a time
// budget it does not wait for the reader either.
//
// Threading: everything but the reader's thread belongs to one consumer thread.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bag_reader.hpp"

namespace spectra::adapters::ros2
{

struct BagFeedTopic
{
    // Values of history_ns besides a time before the playhead:
    static constexpr int64_t LAST = 0;                                     // only the last message
    static constexpr int64_t ALL  = std::numeric_limits<int64_t>::max();   // from the start
    // The whole bag, also after the playhead, before all others.  Handed out with one jump;
    // the feed forgets the topic then.
    static constexpr int64_t WHOLE = -1;

    std::string name;
    int64_t     history_ns{LAST};

    bool operator==(const BagFeedTopic&) const = default;
};

class BagFeed
{
   public:
    BagFeed() = default;
    ~BagFeed() { close(); }

    BagFeed(const BagFeed&)            = delete;
    BagFeed& operator=(const BagFeed&) = delete;

    // Takes a reader that has a bag open.
    void open(BagReader&& reader);
    // Waits for the message that is being read.
    void close();
    bool is_open() const { return open_; }

    // What the next move_to() reads; a topic twice counts once, with its longer history.
    // Topics that the bag does not have are left out.
    void                             set_topics(std::vector<BagFeedTopic> topics);
    const std::vector<BagFeedTopic>& topics() const { return topics_; }

    // A step ahead that is longer than this is a jump.
    void set_jump_ns(int64_t ns) { jump_ns_ = ns; }

    // How much is read ahead of the consumer.
    void set_queue_bytes(size_t bytes);

    static constexpr std::chrono::nanoseconds NO_LIMIT = std::chrono::nanoseconds::max();

    using Restart = std::function<void()>;
    // False ends this move_to(); the next one goes on after the message.
    using Deliver = std::function<bool(BagMessage&& message)>;

    // Hands out the messages up to `to_ns`.  `restart` runs when a jump arrives, before its
    // first message: what was handed out before does not count any more.
    // True when all are out.  False when the budget is used up or the reader is not that
    // far; call again, also with another time.  A jump under way is finished first.
    bool move_to(int64_t                  to_ns,
                 std::chrono::nanoseconds budget,
                 const Restart&           restart,
                 const Deliver&           deliver);

    // The time that what was handed out so far stands for.
    int64_t position_ns() const { return at_ns_; }
    // A topic with history WHOLE has not been handed out in full yet.
    bool wants_whole() const;
    // Everything of the last jump is out.
    bool arrived() const { return started_ && !loading_; }

    // The next move_to() starts over.
    void reset() { started_ = false; }

    // Counters (tests and diagnostics).
    uint64_t messages_read() const { return messages_read_.load(std::memory_order_relaxed); }
    uint64_t jumps() const { return jumps_; }
    uint64_t open_count() const { return open_count_; }

   private:
    struct Item
    {
        BagMessage message;
        bool       arrived{false};   // no message: all of a jump is out
    };

    struct Request
    {
        std::vector<BagFeedTopic> topics;
        int64_t                   at_ns{0};
    };

    void jump_to(int64_t to_ns);

    // Reader's thread.
    void run();
    void read(const Request& request, uint64_t generation);
    // Reads [from, to] of `names`; `take` returns false to stop.  False when stopped.
    bool pass(const std::vector<std::string>&          names,
              int64_t                                  from_ns,
              int64_t                                  to_ns,
              uint64_t                                 generation,
              const std::function<bool(BagMessage&&)>& take);
    bool push(Item&& item, uint64_t generation);
    bool outdated(uint64_t generation) const
    {
        return wanted_generation_.load(std::memory_order_relaxed) != generation;
    }

    BagReader   reader_;   // the reader's thread while it runs
    BagMetadata metadata_;
    std::thread thread_;
    bool        open_{false};
    uint64_t    open_count_{0};

    // Consumer.
    std::vector<BagFeedTopic> topics_;
    int64_t                   jump_ns_{10'000'000'000};
    int64_t                   at_ns_{0};
    int64_t                   target_ns_{0};     // of the jump under way
    bool                      started_{false};   // topics_ are being read
    bool                      loading_{false};   // a jump is under way
    bool                      handing_{false};   // and its first messages are out
    uint64_t                  jumps_{0};

    // Shared.
    std::mutex              mutex_;
    std::condition_variable changed_;
    std::deque<Item>        queue_;
    size_t                  queued_bytes_{0};
    size_t                  queue_limit_{64u * 1024 * 1024};
    bool                    arrived_queued_{false};
    bool                    full_{false};     // the reader waits for room for its next message
    bool                    at_end_{false};   // nothing more comes for this request
    bool                    stop_{false};
    Request                 request_;
    std::atomic<uint64_t>   wanted_generation_{0};
    std::atomic<uint64_t>   messages_read_{0};
};

}   // namespace spectra::adapters::ros2
