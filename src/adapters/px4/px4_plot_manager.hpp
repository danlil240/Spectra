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
#include "px4_derived.hpp"
#include "ulog_reader.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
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
// Instances of a multi-instance topic
// ---------------------------------------------------------------------------

// One instance (multi_id) of a ULog topic as seen in the log.
struct Px4TopicInstance
{
    uint8_t multi_id{0};
    size_t  messages{0};
    // Share of samples whose `connected` field is set, in [0, 1]; negative when
    // the topic has no such field (only battery_status is asked).
    double connected_fraction{-1.0};
};

// The instance an unqualified reference to `topic` should read (auto-plot and
// presets that do not name one).  battery_status: an instance that is
// connected for most of its samples, if the field exists (an unconnected
// battery reads ~0 V); every topic, and battery_status without such an
// instance: the one with the most messages.  Ties go to the lowest id; 0 when
// `instances` is empty.
uint8_t px4_choose_instance(const std::string& topic, std::span<const Px4TopicInstance> instances);

// Default series label of a field: "topic.path", or "topic[N].path" for an
// instance other than 0.
std::string px4_default_field_label(const std::string& topic,
                                    const std::string& field_path,
                                    uint8_t            multi_id);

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

    // Live fields only (add_live_field): `times`/`values` hold the history
    // window; the same samples also wait in `pending_*` until the shell takes
    // them (take_live_delta), so it appends instead of re-setting whole arrays.
    bool                live{false};
    uint64_t            live_cursor{0};   // bridge channel sequence already drained
    std::vector<double> pending_times;
    std::vector<float>  pending_values;
    double              pending_keep_from{0.0};   // trim target for the series
};

// New live samples of one field since the last take_live_delta().
struct LiveDelta
{
    std::vector<double> times;
    std::vector<float>  values;
    bool                trim{false};   // true: drop series points with x < keep_from
    double              keep_from{0.0};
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

    void set_bridge(Px4Bridge* bridge)
    {
        bridge_ = bridge;
        if (bridge_)
            bridge_->set_history_window(time_window_s_);
    }
    const Px4Bridge* bridge() const { return bridge_; }

    // Drain the messages that arrived since the last poll (a per-field channel
    // cursor) and append the plotted live fields' new samples; samples older
    // than the history window are dropped.  Does nothing, and leaves
    // revision() alone, when nothing new arrived.  Call once per frame.
    void poll();

    // Hands the new samples of live field `index` to the caller (moved out,
    // so each sample is delivered once).  False for a non-live field.
    bool take_live_delta(size_t index, LiveDelta& out);

    // Forgets the pending samples of field `index` (the caller just built its
    // series from the full history).
    void discard_live_delta(size_t index);

    // X extent of the history held by the live fields; false when none has data.
    bool live_x_extent(double& lo, double& hi) const;

    // Samples appended to live fields since construction (tests, diagnostics).
    uint64_t live_samples_appended() const { return live_samples_appended_; }

    // History window of the live fields in seconds (default 60).  Also sets
    // how long the bridge keeps messages per channel.
    void set_time_window(double seconds)
    {
        time_window_s_ = seconds;
        if (bridge_)
            bridge_->set_history_window(seconds);
    }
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

    // The instances of `topic` the loaded ULog holds, ordered by id (empty for
    // a live source or an unknown topic).
    std::vector<Px4TopicInstance> topic_instances(const std::string& topic) const;
    // px4_choose_instance() over topic_instances(); 0 when there are none.
    uint8_t best_instance(const std::string& topic) const;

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

    // Does the loaded log hold this field?  True for a logged field, for a
    // derived signal whose inputs are in the log (px4_derived.hpp) and, for the
    // pseudo topic kFormulaTopic with the expression as `path`, for a formula
    // all of whose fields are in the log.
    bool has_ulog_field(const std::string& topic, uint8_t multi_id, const std::string& path) const;

    // Evaluates a user formula against the loaded log: times in seconds and
    // the values.  False with `error` set when the formula does not parse, a
    // field is missing or no sample is valid.
    bool evaluate_formula_text(const std::string&   text,
                               std::vector<double>& times,
                               std::vector<float>&  values,
                               std::string&         error) const;

    bool is_live_mode() const { return bridge_ != nullptr; }
    bool has_ulog_data() const { return ulog_ != nullptr; }

   private:
    void bump_revision() { ++revision_; }
    void refresh_ulog_field(PlotField& f);
    void append_live_samples(PlotField& f, const std::vector<TelemetryMessage>& msgs);

    const ULogReader*                    ulog_{nullptr};
    std::unique_ptr<logs::ULogLogReader> index_;   // field index over *ulog_
    Px4Bridge*                           bridge_{nullptr};

    std::vector<PlotField> fields_;
    double                 time_window_s_{60.0};
    uint64_t               revision_{0};
    uint64_t               live_samples_appended_{0};
};

}   // namespace spectra::adapters::px4
