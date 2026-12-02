#pragma once

#include <chrono>

namespace spectra::adapters::ros2
{

// Pending-subscription state shared by the topic displays.  A request stays
// pending until done() is called; while pending, due() fires at most once per
// period so a topic that appears later is still picked up.
class SubscribeRetry
{
   public:
    static constexpr std::chrono::milliseconds kPeriod{1000};

    // Ask for a (re)subscription; the next due() fires immediately.
    void request()
    {
        pending_      = true;
        next_attempt_ = {};
    }

    // True when an attempt should be made now.
    bool due()
    {
        if (!pending_)
            return false;
        const auto now = std::chrono::steady_clock::now();
        if (now < next_attempt_)
            return false;
        next_attempt_ = now + kPeriod;
        return true;
    }

    // The subscription exists; stop retrying.
    void done() { pending_ = false; }

   private:
    bool                                  pending_{false};
    std::chrono::steady_clock::time_point next_attempt_{};
};

}   // namespace spectra::adapters::ros2
