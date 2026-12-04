#pragma once

// CallbackGate — lets one thread detach a callback that another thread runs.
//
// The delivering thread brackets each call with enter() / leave().  The detaching
// thread calls close(), then wait_for_current(): when that returns true, no call is
// running and none will start, so whatever the callback referenced may be freed.
//
// Calls of one gate must not overlap (one delivering thread at a time).  Hold the gate
// by shared_ptr on both sides, so a late enter() never touches freed memory.

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace spectra::adapters::ros2
{

class CallbackGate
{
   public:
    // False when the gate is closed: do not make the call, and do not leave().
    bool enter()
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!open_)
            return false;
        ++started_;
        thread_ = std::this_thread::get_id();
        return true;
    }

    void leave()
    {
        {
            std::lock_guard<std::mutex> lk(mutex_);
            ++finished_;
        }
        cv_.notify_all();
    }

    // No call starts after this returns.
    void close()
    {
        std::lock_guard<std::mutex> lk(mutex_);
        open_ = false;
    }

    // Wait for the calls already started.  Returns false, without waiting, when
    // called from inside one of them.
    bool wait_for_current()
    {
        std::unique_lock<std::mutex> lk(mutex_);
        if (started_ != finished_ && thread_ == std::this_thread::get_id())
            return false;
        // Wait on a snapshot so a steady message stream cannot starve the caller.
        const uint64_t target = started_;
        cv_.wait(lk, [this, target] { return finished_ >= target; });
        return true;
    }

   private:
    std::mutex              mutex_;
    std::condition_variable cv_;
    bool                    open_{true};
    uint64_t                started_{0};
    uint64_t                finished_{0};
    std::thread::id         thread_;
};

// Runs `fn` inside `gate` unless the gate is closed.  Leaves the gate on exceptions too.
template <typename Fn>
bool call_through_gate(CallbackGate& gate, Fn&& fn)
{
    if (!gate.enter())
        return false;
    struct Leave
    {
        CallbackGate& gate;
        ~Leave() { gate.leave(); }
    } leave{gate};
    fn();
    return true;
}

}   // namespace spectra::adapters::ros2
