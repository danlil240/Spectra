#pragma once

// Px4PlotManager — maps ULog topics + MAVLink telemetry to Spectra plot series.
//
// Owns LineSeries instances for each subscribed field, feeds them with data
// from either a ULogReader (offline log analysis) or Px4Bridge (real-time).
//
// Usage:
//   Px4PlotManager mgr;
//   mgr.load_ulog(reader);       // offline mode
//   mgr.add_field("vehicle_attitude", "roll");
//
//   // or real-time:
//   mgr.set_bridge(&bridge);
//   mgr.add_live_field("ATTITUDE", "roll");
//   mgr.poll();                  // per-frame update

#include "px4_bridge.hpp"
#include "ulog_reader.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spectra
{
class LineSeries;
class Axes;
}   // namespace spectra

namespace spectra::logs
{
class ULogLogReader;
}

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// PlotField — one plotted field.
// ---------------------------------------------------------------------------

struct PlotField
{
    std::string topic;           // ULog message name or MAVLink channel name
    std::string field;           // field name within the message
    int         array_idx{-1};   // >=0 for array element, -1 for scalar
    uint8_t     multi_id{0};

    // Display config.
    std::string label;   // series label (auto-generated if empty)
    bool        visible{true};

    // Data (filled by manager).
    std::vector<double> times;   // seconds; double keeps full precision for boot-time stamps
    std::vector<float>  values;
};

// ---------------------------------------------------------------------------
// Px4PlotManager
// ---------------------------------------------------------------------------

class Px4PlotManager
{
   public:
    Px4PlotManager();
    ~Px4PlotManager();

    // ------------------------------------------------------------------
    // Offline mode: load from a ULogReader
    // ------------------------------------------------------------------

    // Load all topic data from a parsed ULog file.
    // After loading, use add_field() to select which fields to plot.
    void load_ulog(const ULogReader& reader);

    // Clear all loaded data and fields.
    void clear();

    // ------------------------------------------------------------------
    // Real-time mode: set a Px4Bridge
    // ------------------------------------------------------------------

    void             set_bridge(Px4Bridge* bridge) { bridge_ = bridge; }
    const Px4Bridge* bridge() const { return bridge_; }

    // Poll the bridge for new data (call once per frame).
    void poll();

    // Set the time window for real-time display (seconds).
    void   set_time_window(double seconds) { time_window_s_ = seconds; }
    double time_window() const { return time_window_s_; }

    // ------------------------------------------------------------------
    // Field management
    // ------------------------------------------------------------------

    // Add a field to plot.  `field` is a field path as listed by topic_fields()
    // ("roll", "q[2]", "pos.x"); array_idx >= 0 appends "[array_idx]" to it.
    // Returns the index of the added field, or of the existing entry when the
    // same (topic, field, array_idx, multi_id) is already plotted.
    size_t add_field(const std::string& topic,
                     const std::string& field,
                     int                array_idx = -1,
                     uint8_t            multi_id  = 0);

    // Add a live field from MAVLink telemetry.
    size_t add_live_field(const std::string& channel, const std::string& field);

    // Remove a field by index.
    void remove_field(size_t index);

    // Remove all fields for a given topic.
    void remove_topic(const std::string& topic);

    // ------------------------------------------------------------------
    // Accessors
    // ------------------------------------------------------------------

    const std::vector<PlotField>& fields() const { return fields_; }
    size_t                        field_count() const { return fields_.size(); }
    uint64_t                      revision() const { return revision_; }

    // Get all available topics from the loaded ULog or bridge.  Further
    // instances of a multi-instance ULog topic appear as "name[1]", "name[2]"
    // (see split_topic_key()).
    std::vector<std::string> available_topics() const;

    // Get all field paths of a topic ("roll", "q[0]", "pos.x"); the ULog
    // timestamp, padding and char fields are omitted.  `multi_id` selects the
    // ULog instance and is ignored for live channels.
    std::vector<std::string> topic_fields(const std::string& topic, uint8_t multi_id = 0) const;

    // Splits an available_topics() entry "name[3]" into {"name", 3}; a plain
    // name gives {name, 0}.
    static std::pair<std::string, uint8_t> split_topic_key(const std::string& key);

    // Extract one ULog field's samples (time in seconds as double).  Returns
    // false when no log is loaded or the field does not exist.
    bool extract_ulog_field(const std::string&   topic,
                            const std::string&   field,
                            int                  array_idx,
                            uint8_t              multi_id,
                            std::vector<double>& times,
                            std::vector<float>&  values) const;

    bool is_live_mode() const { return bridge_ != nullptr; }
    bool has_ulog_data() const { return ulog_ != nullptr; }

   private:
    void bump_revision() { ++revision_; }
    void refresh_ulog_field(PlotField& f);
    bool refresh_live_field(PlotField& f);

    const ULogReader*                    ulog_{nullptr};
    std::unique_ptr<logs::ULogLogReader> index_;   // field index over *ulog_
    Px4Bridge*                           bridge_{nullptr};

    std::vector<PlotField> fields_;
    double                 time_window_s_{30.0};
    uint64_t               revision_{0};

    // Live mode: track last-seen timestamps per channel.
    std::unordered_map<std::string, uint64_t> last_seen_ts_;
};

}   // namespace spectra::adapters::px4
