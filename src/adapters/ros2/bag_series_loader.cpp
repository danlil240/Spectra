// BagSeriesLoader — implementation.
//
// See bag_series_loader.hpp for the threading and cancellation contract.

#include "bag_series_loader.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>

#include "cdr_field_decoder.hpp"

namespace spectra::adapters::ros2
{

namespace
{

// Everything the worker needs to decode the requested fields of one topic.
struct TopicWork
{
    std::shared_ptr<const MessageSchema> schema;
    std::unique_ptr<CdrMessageDecoder>   decoder;
    std::vector<std::string>             decodable;      // paths the decoder can read
    std::vector<size_t>                  result_index;   // accessor k -> result index
    std::vector<FieldAccessor>           accessors;      // requested fields, then the stamp
    std::vector<double>                  values;         // scratch, one per accessor
    int                                  stamp_sec_index{-1};
    int                                  stamp_nsec_index{-1};
    uint64_t                             count{0};   // messages the bag should have
    uint64_t                             read{0};
    uint64_t                             failed{0};   // could not be decoded
};

// What is wrong when messages are missing: `error` when all are, else `warning`.
void report_missing(const TopicWork& work, const std::string& type, BagSeriesResult& result)
{
    const std::string& topic = result.request.topic;
    if (work.read == 0 && work.count > 0)
        result.error = "none of its messages could be read: the bag is damaged";
    else if (work.read > 0 && work.failed == work.read)
        result.error = "its messages do not fit the installed definition of " + type;
    else if (work.read < work.count)
        result.warning =
            std::format("Only {} of {} messages of {} could be read: the bag is damaged",
                        work.read,
                        work.count,
                        topic);
    else if (work.failed > 0)
        result.warning = std::format("{} of {} messages of {} could not be decoded",
                                     work.failed,
                                     work.read,
                                     topic);
}

}   // namespace

BagSeriesLoader::BagSeriesLoader(MessageIntrospector& intr) : intr_(intr) {}

BagSeriesLoader::~BagSeriesLoader()
{
    cancel();
}

void BagSeriesLoader::set_read_hook(ReadHook hook)
{
    std::lock_guard<std::mutex> lk(mutex_);
    read_hook_ = std::move(hook);
}

void BagSeriesLoader::request(const std::string& bag_path, std::vector<BagSeriesRequest> requests)
{
    std::vector<BagSeriesRequest> unique;
    unique.reserve(requests.size());
    for (auto& r : requests)
    {
        if (r.topic.empty() || r.field_path.empty())
            continue;
        if (std::find(unique.begin(), unique.end(), r) != unique.end())
            continue;
        unique.push_back(std::move(r));
    }
    if (unique.empty())
        return;

    // A request_cancel() that is still pending finishes first.
    if (cancel_.load())
        cancel();

    std::thread finished;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        for (const auto& r : unique)
            log_.push_back(r);
        jobs_.push_back(Job{bag_path, std::move(unique)});
        if (busy_)
            return;   // the running worker takes the new job when it is done
        busy_    = true;
        finished = std::move(worker_);
    }

    // The previous worker has already left its loop; reaping it takes no time.
    if (finished.joinable())
        finished.join();

    try
    {
        std::thread                 started(&BagSeriesLoader::run_worker, this);
        std::lock_guard<std::mutex> lk(mutex_);
        worker_ = std::move(started);
    }
    catch (...)
    {
        std::lock_guard<std::mutex> lk(mutex_);
        jobs_.clear();
        busy_ = false;
        cv_.notify_all();
    }
}

void BagSeriesLoader::request_cancel()
{
    cancel_.store(true);
}

void BagSeriesLoader::cancel()
{
    cancel_.store(true);

    std::thread worker;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        worker = std::move(worker_);
    }
    // The worker takes mutex_ to publish, so it is joined without it.
    if (worker.joinable())
        worker.join();

    {
        std::lock_guard<std::mutex> lk(mutex_);
        jobs_.clear();
        results_.clear();
        busy_ = false;
    }
    cancel_.store(false);
    cv_.notify_all();
}

bool BagSeriesLoader::busy() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return busy_;
}

void BagSeriesLoader::wait_idle()
{
    std::unique_lock<std::mutex> lk(mutex_);
    cv_.wait(lk, [this] { return !busy_; });
}

std::vector<BagSeriesResult> BagSeriesLoader::take_results()
{
    std::vector<BagSeriesResult> out;
    std::lock_guard<std::mutex>  lk(mutex_);
    out.swap(results_);
    return out;
}

std::vector<BagSeriesRequest> BagSeriesLoader::request_log() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return log_;
}

double BagSeriesLoader::progress() const
{
    const uint64_t total = job_total_.load();
    if (total == 0)
        return 0.0;
    return std::min(1.0, static_cast<double>(job_read_.load()) / static_cast<double>(total));
}

void BagSeriesLoader::run_worker()
{
    for (;;)
    {
        Job job;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (cancel_.load())
                jobs_.clear();
            if (jobs_.empty())
            {
                busy_ = false;
                cv_.notify_all();
                return;
            }
            job = std::move(jobs_.front());
            jobs_.pop_front();
            // One pass over the bag for everything that waits for it.
            while (!jobs_.empty() && jobs_.front().bag_path == job.bag_path)
            {
                for (BagSeriesRequest& r : jobs_.front().requests)
                {
                    if (std::find(job.requests.begin(), job.requests.end(), r)
                        == job.requests.end())
                        job.requests.push_back(std::move(r));
                }
                jobs_.pop_front();
            }
        }

        std::vector<BagSeriesResult> results;
        bool                         completed = false;
        try
        {
            completed = run_job(job, results);
        }
        catch (...)
        {
            for (auto& res : results)
            {
                res.x.clear();
                res.y.clear();
                res.error = "decoding failed unexpectedly";
            }
            completed = !cancel_.load();
        }

        std::lock_guard<std::mutex> lk(mutex_);
        if (completed && !cancel_.load())
        {
            for (auto& res : results)
                results_.push_back(std::move(res));
        }
    }
}

bool BagSeriesLoader::run_job(const Job& job, std::vector<BagSeriesResult>& results)
{
    results.clear();
    results.reserve(job.requests.size());
    for (const auto& req : job.requests)
    {
        BagSeriesResult res;
        res.request = req;
        results.push_back(std::move(res));
    }

    job_read_.store(0);
    job_total_.store(0);

    ReadHook hook;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        hook = read_hook_;
    }

    // The loader owns its reader: the player's reader keeps its own position.
    BagReader reader;
    if (!reader.open(job.bag_path))
    {
        const std::string why = "cannot open bag: " + reader.last_error();
        for (auto& res : results)
            res.error = why;
        return true;
    }
    const int64_t start_ns = reader.metadata().start_time_ns;

    // Pass 1: one decoder per topic, one accessor per valid request.
    std::unordered_map<std::string, TopicWork> work;
    std::vector<std::string>                   topics;
    uint64_t                                   total_messages = 0;

    for (size_t i = 0; i < results.size(); ++i)
    {
        BagSeriesResult& res  = results[i];
        const auto       info = reader.topic_info(res.request.topic);
        if (!info)
        {
            res.error = "topic '" + res.request.topic + "' is not in the bag";
            continue;
        }

        auto it = work.find(res.request.topic);
        if (it == work.end())
        {
            TopicWork tw;
            tw.schema = intr_.introspect(info->type);
            if (!tw.schema)
            {
                res.error = "unknown message type '" + info->type + "'";
                continue;
            }
            tw.decoder = CdrMessageDecoder::create(info->type);
            if (!tw.decoder)
            {
                res.error = "no type support for '" + info->type + "'";
                continue;
            }
            tw.decodable = cdr_decodable_paths(*tw.schema);
            tw.count     = info->message_count;
            it           = work.emplace(res.request.topic, std::move(tw)).first;
            topics.push_back(res.request.topic);
            total_messages += info->message_count;
        }

        TopicWork& tw = it->second;

        // "position[3]" is an element of the numeric field "position".
        const std::string plain_path = strip_field_path_indices(res.request.field_path);
        if (std::find(tw.decodable.begin(), tw.decodable.end(), plain_path) == tw.decodable.end())
        {
            res.error = "field '" + res.request.field_path + "' is not a numeric field of '"
                        + res.request.topic + "'";
            continue;
        }
        FieldAccessor acc = intr_.make_accessor(*tw.schema, res.request.field_path);
        if (!acc.valid())
        {
            res.error = "field '" + res.request.field_path + "' cannot be read";
            continue;
        }
        tw.accessors.push_back(std::move(acc));
        tw.result_index.push_back(i);
        res.x.reserve(static_cast<size_t>(info->message_count));
        res.y.reserve(static_cast<size_t>(info->message_count));
    }

    // Pass 2: the header stamp rides along as two more accessors per topic.
    for (auto& entry : work)
    {
        TopicWork& tw = entry.second;
        if (tw.accessors.empty())
            continue;
        const FieldAccessor sec  = intr_.make_accessor(*tw.schema, "header.stamp.sec");
        const FieldAccessor nsec = intr_.make_accessor(*tw.schema, "header.stamp.nanosec");
        if (sec.valid() && nsec.valid())
        {
            tw.stamp_sec_index = static_cast<int>(tw.accessors.size());
            tw.accessors.push_back(sec);
            tw.stamp_nsec_index = static_cast<int>(tw.accessors.size());
            tw.accessors.push_back(nsec);
        }
        tw.values.assign(tw.accessors.size(), 0.0);
    }

    // A topic whose requests all failed needs no reading.
    std::vector<std::string> read_topics;
    for (const auto& topic : topics)
    {
        if (!work[topic].result_index.empty())
            read_topics.push_back(topic);
    }
    if (read_topics.empty())
        return !cancel_.load();

    job_total_.store(total_messages);
    reader.set_topic_filter(read_topics);   // never empty here: empty would mean every topic

    BagMessage msg;
    uint64_t   read = 0;
    while (!cancel_.load() && reader.has_next())
    {
        if (!reader.read_next(msg))
            break;
        ++read;
        messages_read_.fetch_add(1);
        job_read_.store(read);
        if (hook)
            hook(read);

        auto it = work.find(msg.topic);
        if (it == work.end() || it->second.result_index.empty())
            continue;
        TopicWork& tw = it->second;
        ++tw.read;

        if (!decode_cdr_fields(*tw.decoder, msg.serialized_data, tw.accessors, tw.values))
        {
            decode_failures_.fetch_add(1);
            ++tw.failed;
            continue;
        }

        int64_t stamp_ns = 0;
        if (tw.stamp_sec_index >= 0)
        {
            const double sec  = tw.values[static_cast<size_t>(tw.stamp_sec_index)];
            const double nsec = tw.values[static_cast<size_t>(tw.stamp_nsec_index)];
            if (std::isfinite(sec) && std::isfinite(nsec))
                stamp_ns = static_cast<int64_t>(sec) * 1000000000LL + static_cast<int64_t>(nsec);
        }

        for (size_t k = 0; k < tw.result_index.size(); ++k)
        {
            const double     value = tw.values[k];
            BagSeriesResult& res   = results[tw.result_index[k]];
            if (std::isnan(value))
            {
                // One NaN breaks the line.  An element that this message does not have, as
                // when two nodes publish the topic with arrays of their own, is no sample.
                double element = 0.0;
                if (res.y.empty() || std::isnan(res.y.back())
                    || !tw.accessors[k].extract(tw.decoder->message(), element))
                    continue;
            }
            const int64_t t_ns =
                choose_sample_time_ns(res.request.time_source, stamp_ns, msg.timestamp_ns);
            res.x.push_back(static_cast<double>(t_ns - start_ns) * 1e-9);
            res.y.push_back(value);
        }
    }

    for (const auto& [topic, tw] : work)
    {
        for (const size_t index : tw.result_index)
            report_missing(tw, reader.topic_info(topic)->type, results[index]);
    }
    return !cancel_.load();
}

}   // namespace spectra::adapters::ros2
