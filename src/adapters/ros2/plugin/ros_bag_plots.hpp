#pragma once

// RosBagPlots — fields of the open bag as line series in one window's
// figures.
//
// While a bag is open, a field of one of its topics is plotted from the
// recording, not from live DDS data: the line is added empty, a
// BagSeriesLoader reads the whole field on its worker thread, and tick()
// fills the line once it is read (X = seconds from the bag start), shows the
// whole recording and stops the axes following live data.  XY and computed
// lines work the same way, once all their fields are read.  The line does not
// follow the playhead, and keeps its data when the bag is closed.
//
// Lines are found again by Series::instance_id() in the figures tick() is
// given; one that is gone by then is skipped.  A bag closed or replaced
// before its data arrives drops what was asked of it.
//
// Threading: app thread.  The loader's worker only reads the bag.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "bag_series_loader.hpp"
#include "ros_plot_spec.hpp"

namespace spectra
{
class Axes;
class Figure;
class LineSeries;
}   // namespace spectra

namespace spectra::adapters::ros2
{

class RosCore;
class RosPluginBag;

class RosBagPlots
{
   public:
    // Both must outlive this.
    RosBagPlots(RosCore& core, RosPluginBag& bag);
    // Stops and joins the loader; another window may read what is pending.
    ~RosBagPlots();

    RosBagPlots(const RosBagPlots&)            = delete;
    RosBagPlots& operator=(const RosBagPlots&) = delete;

    // The type of `topic` in the open bag; empty when no bag is open or the
    // bag does not have it.
    std::string topic_type(const std::string& topic) const;

    // The topics of the open bag; none when no bag is open.
    std::vector<BagTopicInfo> topics() const;
    // Changes whenever a bag is opened or closed.
    uint64_t generation() const;

    // The open bag has every topic `spec` reads.
    bool has(const RosPlotSpec& spec) const;

    // Adds `spec` to `ax` as an empty line and queues reading its fields.
    // Null with `error` set when the bag does not have a topic or its type
    // has no such numeric field.
    LineSeries* plot(const RosPlotSpec& spec, Axes& ax, std::string& error);

    // Fills `line` of `ax` instead of adding one: a plot that waited for a
    // topic the bag turned out to have.
    bool fill(LineSeries& line, Axes& ax, const RosPlotSpec& spec, std::string& error);

    // `instance` is no line of the bag any more; it keeps its data.
    void release(uint64_t instance);

    // What a line of the open bag shows; null for any other line.
    const RosPlotSpec* spec_of(const LineSeries& line) const;

    // The lines of the open bag in `figures` are read again, placed by `source`.
    void set_time_source(TimeSource source, std::span<Figure* const> figures);

    // Once per main-loop pass: fills the lines whose field was read, in
    // `figures`.  True when a line was filled (it needs a redraw).  A field
    // the loader could not read is reported in `error` when given; the first line that lacks
    // messages of the bag, in RosPluginBag::warn().
    bool tick(std::span<Figure* const> figures, std::string* error = nullptr);

    // `ax` has a line of the open bag: its X is time in the recording.
    bool shows_bag(const Axes& ax) const;

    // What to write over `ax` while a line of it waits for its data ("Loading 42 %");
    // empty when none does.
    std::string loading_text(const Axes& ax) const;

    // Lines waiting for their data, and whether the loader is still reading.
    size_t pending_count() const { return pending_.size(); }
    bool   busy() const;

   private:
    struct Pending
    {
        uint64_t                      instance = 0;   // Series::instance_id()
        RosPlotSpec                   spec;
        std::vector<BagSeriesRequest> requests;   // spec.fields()
        std::vector<BagSeriesResult>  results;    // in their order
        std::vector<bool>             done;
    };

    // Reads the lines of `figures` that another window had asked for.
    void take_unread(std::span<Figure* const> figures);
    // Drops what was asked of a bag that is no longer the open one.
    void forget_old_bag();
    // The bag has numeric `field` (empty: becomes the default one) of `topic`.
    bool        check(const std::string& topic, std::string& field, std::string& error);
    void        request(uint64_t instance, const RosPlotSpec& spec);
    static void show(LineSeries& line, Axes& ax, const Pending& read);

    RosCore&                         core_;
    RosPluginBag&                    bag_;
    std::unique_ptr<BagSeriesLoader> loader_;   // made on the first plot
    std::vector<Pending>             pending_;
    std::vector<BagSeriesRequest>    unsent_;   // for the loader, all at once in tick()
    uint64_t                         bag_generation_ = 0;
    bool                             warned_         = false;   // of the open bag
};

}   // namespace spectra::adapters::ros2
