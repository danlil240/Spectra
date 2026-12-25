#pragma once

// BagSeriesLoader — decodes whole (topic, field) series out of a bag on a
// worker thread.
//
// A bag is complete data: a plotted field can be shown for the full recording
// at once instead of growing while the bag plays.  The loader reads the bag
// with its OWN BagReader (restricted to the requested topics), decodes the
// requested fields with the shared CDR decoder and returns plain vectors of
// seconds-from-bag-start and raw values.
//
// Threading
//   request(), cancel(), take_results() and the other public calls are made
//   from one thread (the UI thread).  The worker never touches ImGui or
//   Series; it only fills BagSeriesResult objects and publishes them
//   under a mutex.  The UI thread collects them with take_results() once per
//   frame.  The worker is joined by cancel() and the destructor.
//
// Cancellation
//   cancel() stops the reading, joins the worker and drops every result that
//   was not collected.  A job that is cancelled midway publishes nothing, so no
//   partial series is ever delivered.  request_cancel() only raises the flag
//   (non-blocking, callable from any thread, including the read hook).

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bag_reader.hpp"
#include "message_introspector.hpp"
#include "ros_time_source.hpp"

namespace spectra::adapters::ros2
{

// One series to decode: a numeric field of a topic, placed on the X axis by
// the given time source (Receive = bag record time, HeaderStamp / Auto = the
// message's header.stamp where it has one).
struct BagSeriesRequest
{
    std::string topic;
    std::string field_path;
    TimeSource  time_source{TimeSource::Receive};
};

inline bool operator==(const BagSeriesRequest& a, const BagSeriesRequest& b)
{
    return a.topic == b.topic && a.field_path == b.field_path && a.time_source == b.time_source;
}

// The decoded series.  `error` is empty on success; a failed request has empty
// x and y.
struct BagSeriesResult
{
    BagSeriesRequest    request;
    std::vector<double> x;   // seconds from the bag start
    std::vector<double> y;   // raw field values (no scale or offset); one NaN per run of them
    std::string         error;
    std::string         warning;   // a part of the messages is missing

    bool ok() const { return error.empty(); }
};

class BagSeriesLoader
{
   public:
    // Called on the worker thread after every message read, with the number of
    // messages read by the current job.  For tests and diagnostics: it lets a
    // test cancel at a fixed message instead of racing the worker.
    using ReadHook = std::function<void(uint64_t messages_read)>;

    // `intr` must outlive the loader.
    explicit BagSeriesLoader(MessageIntrospector& intr);

    // Cancels and joins the worker.
    ~BagSeriesLoader();

    BagSeriesLoader(const BagSeriesLoader&)            = delete;
    BagSeriesLoader& operator=(const BagSeriesLoader&) = delete;
    BagSeriesLoader(BagSeriesLoader&&)                 = delete;
    BagSeriesLoader& operator=(BagSeriesLoader&&)      = delete;

    // Queue `requests` against the bag at `bag_path`.  Duplicates inside one
    // call and empty topics / fields are dropped; with nothing left the call
    // does nothing.  Jobs run one after the other on a single worker; those that wait for
    // the same bag are read in one pass.
    void request(const std::string& bag_path, std::vector<BagSeriesRequest> requests);

    // Raise the cancel flag and return at once.  The worker stops at its next
    // message and drops the queue.
    void request_cancel();

    // Stop the worker, wait for it, and drop the queued jobs and every result
    // that was not taken.  The loader can be used again afterwards.
    void cancel();

    // True while a job is queued or running.
    bool busy() const;

    // Block until no job is queued or running (finished or cancelled).
    void wait_idle();

    // Results published since the last call, in job order.  UI thread, once per
    // frame.
    std::vector<BagSeriesResult> take_results();

    // Every request ever queued (after de-duplication), oldest first.
    std::vector<BagSeriesRequest> request_log() const;

    // Messages read by the worker since construction.
    uint64_t messages_read() const noexcept { return messages_read_.load(); }

    // Messages skipped because their bytes could not be decoded; the results say so too.
    uint64_t decode_failures() const noexcept { return decode_failures_.load(); }

    // Fraction [0, 1] of the current (or last) job's messages that were read.
    double progress() const;

    // Install the read hook; set it while the loader is idle.
    void set_read_hook(ReadHook hook);

   private:
    struct Job
    {
        std::string                   bag_path;
        std::vector<BagSeriesRequest> requests;
    };

    void run_worker();

    // Decode one job.  Returns false when it was cancelled (results unusable).
    bool run_job(const Job& job, std::vector<BagSeriesResult>& results);

    MessageIntrospector& intr_;

    mutable std::mutex            mutex_;
    std::condition_variable       cv_;
    std::deque<Job>               jobs_;
    std::vector<BagSeriesResult>  results_;
    std::vector<BagSeriesRequest> log_;
    std::thread                   worker_;
    bool                          busy_{false};
    ReadHook                      read_hook_;

    std::atomic<bool>     cancel_{false};
    std::atomic<uint64_t> messages_read_{0};
    std::atomic<uint64_t> decode_failures_{0};
    std::atomic<uint64_t> job_read_{0};
    std::atomic<uint64_t> job_total_{0};
};

}   // namespace spectra::adapters::ros2
