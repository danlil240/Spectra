#pragma once

// event_search.hpp — Find Events: where a condition over the curves of a figure holds,
// where a curve goes through a value, its peaks and the gaps in its data.  The samples are
// read on a worker thread, in copies that share their memory with the series.  No UI here.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <spectra/fwd.hpp>
#include <string>
#include <thread>
#include <vector>

#include "math/expression_points.hpp"
#include "ui/overlay/intervals.hpp"

namespace spectra
{
class AxisLinkManager;
}

namespace spectra::events
{

enum class Kind : std::uint8_t
{
    Condition,   // a formula over the curves is true
    Rises,       // a curve goes up through a value, until it is below again
    Falls,       // down through it, until it is above again
    Peaks,       // the tops of a curve above a value
    Gaps,        // no samples, or missing ones, for longer than a value
};

struct Query
{
    Kind        kind = Kind::Condition;
    std::string condition;
    // All kinds but Condition: the name of the curve in formulas.
    std::string           curve;
    std::optional<double> value;    // Gaps: none is 10 times the usual spacing
    std::optional<double> ignore;   // Rises, Falls, Peaks: smaller changes do not count;
                                    // none: noise_level()
    double shortest = 0.0;          // not Gaps: leave out shorter ones
    double join     = 0.0;          // Condition: ones closer than this are one

    bool operator==(const Query&) const = default;
};

struct Found
{
    // More would not be read by anybody: the search stops there.
    static constexpr std::size_t MOST = 100'000;

    bool                  asked = false;   // the query is complete
    std::string           problem;         // why there is nothing to search, for the user
    std::vector<Interval> hits;            // in the order of the samples
    bool                  more = false;    // only the first MOST ones

    std::uint64_t x_axes = 0;               // AxesBase::instance_id() of the plot they are on
    std::uint64_t y_axes = 0;               // of the plot or right Y axis of that curve; 0: none
    std::string   measured;                 // the curve, or the compared expression as it is
                                            // written, that Interval::peak is of; empty: none
    bool                  lowest = false;   // the peak is its lowest value
    std::optional<double> chosen;           // for Query::ignore, or the value of Gaps, when none
    std::optional<double> join_at;          // a Query::join for hits that noise cut into pieces
};

/// What one search reads.
struct Task
{
    Query                                    query;
    std::vector<ExpressionSeriesData>        series;     // samples only of those in `read`
    std::vector<double>                      y_offset;   // Series::y_offset(), of each
    std::vector<std::size_t>                 read;
    std::vector<std::shared_ptr<const void>> keep;   // the samples
    double                                   seconds_per_x = 1.0;
    // Condition: the expression that Interval::peak is of; empty: the first curve in `read`.
    std::string         compared;
    std::optional<bool> lowest;   // the peak of it is its lowest value
    Found               found;    // what is known before the search
};

/// Takes what @p query reads from @p figure.  Found::problem says when it cannot.
Task prepare(const Figure& figure, const Query& query, const AxisLinkManager* links);

/// On any thread.  Ends early, with any result, when @p stop is set.
Found search(const Task& task, const std::atomic<bool>& stop);

/// Both at once.
Found find(const Figure& figure, const Query& query, const AxisLinkManager* links = nullptr);

/// How much a curve changes from sample to sample by noise alone, at most a tenth of its
/// range: less than this is no real change.  Rounded to two digits, to be shown.
double noise_level(const data::SampleView& y);

/// Keeps the hits of one query up to date, with one search at a time.
class Finder
{
   public:
    using Clock = std::chrono::steady_clock;
    // Growing data is searched again this often at most, and not for more than a tenth
    // of the time.
    static constexpr std::chrono::milliseconds AGAIN{500};

    Finder() = default;
    ~Finder() { stop(); }
    Finder(const Finder&)            = delete;
    Finder& operator=(const Finder&) = delete;

    /// Search on a worker thread; @p wake is called on it when there is a result.
    /// Without this update() does the search itself.
    void set_background(std::function<void()> wake) { wake_ = std::move(wake); }

    /// Call this in every frame that needs the hits.
    void update(const Figure&          figure,
                const Query&           query,
                const AxisLinkManager* links,
                Clock::time_point      now = Clock::now());

    /// Of the last search that ended.  Never of another figure than the last one.
    [[nodiscard]] const Found& found() const { return found_; }
    /// found() is not that of the last update().
    [[nodiscard]] bool searching() const { return searching_; }
    /// update() would get further now.
    [[nodiscard]] bool wants_frame() const
    {
        return waiting_ || (job_ && job_->finished.load(std::memory_order_acquire));
    }
    /// Forgets the hits.  Waits for a running search to stop.
    void stop();

   private:
    struct Job
    {
        Task              task;
        Found             found;
        std::atomic<bool> stop{false};
        std::atomic<bool> finished{false};
        std::thread       thread;
    };

    void start(Task task, Clock::time_point now);
    void collect(Clock::time_point now);

    std::function<void()> wake_;
    std::unique_ptr<Job>  job_;
    Found                 found_;
    // What the last started search is of.
    std::uint64_t     figure_ = 0;
    Query             query_;
    std::uint64_t     data_ = 0;
    Clock::time_point started_;
    Clock::time_point next_;   // for changes of the data
    bool              searching_ = false;
    bool              waiting_   = false;
};

}   // namespace spectra::events
