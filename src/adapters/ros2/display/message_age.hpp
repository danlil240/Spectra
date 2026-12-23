#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

namespace spectra::adapters::ros2
{

// Tells a topic that fell silent from one that is slow: messages are overdue
// after five of their usual intervals, and never before two seconds.
class MessageAge
{
   public:
    static constexpr int64_t kLeastSilenceNs = 2'000'000'000;
    static constexpr int64_t kIntervals      = 5;
    // One message, or two, say nothing about a rate.
    static constexpr int kLeastMessages = 3;

    void arrived(int64_t now_ns)
    {
        if (messages_ > 0)
        {
            const int64_t gap = std::max<int64_t>(now_ns - last_ns_, 0);
            interval_ns_      = messages_ == 1 ? gap : (3 * interval_ns_ + gap) / 4;
        }
        last_ns_  = now_ns;
        messages_ = std::min(messages_ + 1, kLeastMessages);
    }

    // Seconds since the last message when the next one is overdue.
    std::optional<double> silent_for(int64_t now_ns) const
    {
        const int64_t age = now_ns - last_ns_;
        if (messages_ < kLeastMessages
            || age <= std::max(kLeastSilenceNs, kIntervals * interval_ns_))
            return std::nullopt;
        return static_cast<double>(age) * 1e-9;
    }

   private:
    int     messages_{0};
    int64_t last_ns_{0};
    int64_t interval_ns_{0};
};

}   // namespace spectra::adapters::ros2
