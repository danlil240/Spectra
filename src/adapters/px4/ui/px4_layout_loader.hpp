#pragma once

// Px4LayoutLoader — reads the samples of a preset's subplots on a worker thread, so that a long
// log does not hold the window (see px4_plan_layout()).

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/ui/px4_log_plots.hpp"

namespace spectra::px4
{

// Keeps a log readable while a loader reads it.  Its owner calls close() before the log goes.
class Px4LogLease
{
   public:
    // Waits for the field being read; loaders read nothing more after it.
    void close()
    {
        closed_ = true;
        std::unique_lock wait(reading_);
    }

   private:
    friend class Px4LayoutLoader;
    std::atomic<bool> closed_{false};
    std::shared_mutex reading_;
};

class Px4LayoutLoader
{
   public:
    struct Log
    {
        Px4LogFields                 fields;
        std::shared_ptr<Px4LogLease> lease;
    };
    struct Ready
    {
        size_t       group{0};
        Px4GroupData data;
    };

    // Starts reading `groups` (from px4_plan_layout()).  `wake` runs on the worker thread after
    // each group and at the end.
    Px4LayoutLoader(std::vector<SubplotGroup> groups,
                    Log                       log,
                    std::optional<Log>        comparison,
                    std::function<void()>     wake = {});
    // Cancels, and waits for the field being read.
    ~Px4LayoutLoader();
    Px4LayoutLoader(const Px4LayoutLoader&)            = delete;
    Px4LayoutLoader& operator=(const Px4LayoutLoader&) = delete;

    const std::vector<SubplotGroup>& groups() const { return groups_; }
    // The next group that has been read, if any.
    std::optional<Ready> take();
    // Nothing more will come from take().
    bool finished();
    void cancel() { cancel_ = true; }
    void wait() { worker_.wait(); }

   private:
    void run();

    const std::vector<SubplotGroup> groups_;
    Log                             log_;
    std::optional<Log>              comparison_;
    std::function<void()>           wake_;
    std::atomic<bool>               cancel_{false};
    std::mutex                      mutex_;
    std::vector<Ready>              ready_;    // in the order they were read
    std::future<void>               worker_;   // last: ends before the rest goes
};

}   // namespace spectra::px4
