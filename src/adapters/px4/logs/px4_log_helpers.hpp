#pragma once

// Pure (ImGui-free) helpers shared by the PX4 panels so their logic can be
// unit tested without an ImGui context: parameter-table sorting and stable
// widget labels for rows whose display text changes every frame.

#include "adapters/px4/logs/px4_ulog.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spectra::px4
{

// Columns of the ULog Parameters table, in display order.
enum class ParamSortColumn
{
    Name  = 0,
    Type  = 1,
    Value = 2,
};

struct ParamSortKey
{
    ParamSortColumn column{ParamSortColumn::Name};
    bool            ascending{true};
};

// Numeric value of a parameter regardless of its stored type.
double parameter_numeric_value(const ULogParameter& param) noexcept;

// Display name of a parameter's type ("float" / "int32").
const char* parameter_type_name(const ULogParameter& param) noexcept;

// Returns row indices into `params` ordered by `keys` (primary key first).
// Values compare numerically; ties fall back to the original order, so the
// sort is stable.  An empty `keys` span yields the identity order.
std::vector<size_t> sorted_parameter_indices(std::span<const ULogParameter> params,
                                             std::span<const ParamSortKey>  keys);

// ImGui label "<display>###<id>": ImGui hashes only the part after "###",
// so the widget keeps its identity (hover, activation, open state) while the
// visible text changes.
std::string stable_label(std::string_view display, std::string_view id);

// Tree-node label for a live telemetry channel, e.g. "ATTITUDE (7 fields)", or
// with a rate >= 0 "ATTITUDE (7 fields, 49.9 Hz)".
std::string live_channel_label(std::string_view channel, size_t field_count, double rate_hz = -1.0);

// Selectable label for a live telemetry field, e.g. "roll = 0.1234 rad".
// `whole`: the field only holds whole numbers, shown without decimals.
std::string live_field_label(std::string_view field,
                             double           value,
                             std::string_view unit  = {},
                             bool             whole = false);

// ---------------------------------------------------------------------------
// Status bar line
// ---------------------------------------------------------------------------

// One piece of a status bar line ("Duration: 40.2 s").  Lower `priority` is kept first when the
// line is too wide.
struct StatusItem
{
    std::string text;
    int         priority{0};
};

// Joins `items` (in the order given, with `separator` between them) into the longest line that
// fits `max_width`, dropping whole items, lowest priority (highest number, then the later one)
// first, so no item is ever cut mid-word.  `measure` returns the drawn width of a string.  When
// even the most important item does not fit alone, its middle is replaced by "..." instead.
// Empty `items` give an empty line.
std::string fit_status_line(const std::vector<StatusItem>&                  items,
                            float                                           max_width,
                            const std::function<float(const std::string&)>& measure,
                            const std::string&                              separator = "  |  ");

// ---------------------------------------------------------------------------
// Drag and drop of topics / fields from the ULog and Live panels onto a plot.
// ---------------------------------------------------------------------------

inline constexpr const char* PX4_FIELD_DRAG_TYPE = "PX4_FIELD";

// Fixed-size ImGui payload (ImGui copies it by value).
struct Px4FieldDragPayload
{
    char    topic[128]{};
    char    field[128]{};   // empty for a whole topic
    int32_t array_idx{-1};
    uint8_t multi_id{0};
    bool    live{false};   // MAVLink channel (Live panel) rather than a ULog topic
    // Which open log a ULog field comes from: 0 primary, 1 comparison.  A
    // payload built before logs had ids is zero here, so it means the primary.
    uint8_t log_id{0};
    // Which panel the drag started in, for a host with several logs open (the
    // main app's log browser: its file id).  0 when the host has one log.
    uint32_t source_id{0};
};

// Payload for one field, or for a whole topic when `field` is empty.  Names
// longer than the buffers are truncated.
Px4FieldDragPayload make_field_drag_payload(std::string_view topic,
                                            std::string_view field,
                                            int              array_idx = -1,
                                            bool             live      = false,
                                            uint8_t          multi_id  = 0,
                                            uint8_t          log_id    = 0);

// Splits a topic_fields() key such as "q[2]" into {"q", 2}; plain keys give -1.
struct FieldKey
{
    std::string name;
    int         array_idx{-1};
};
FieldKey parse_field_key(std::string_view key);

// ---------------------------------------------------------------------------
// Topic tree of the ULog panel
// ---------------------------------------------------------------------------

// Mean rate of `samples` records between two timestamps; 0 when it has none.
double topic_rate_hz(size_t samples, uint64_t first_us, uint64_t last_us) noexcept;

// Tree-node label of a logged topic: "sensor_gyro[1] (12034, 200.0 Hz)"; the rate is left out
// when it is 0.
std::string log_topic_label(std::string_view topic_key, size_t samples, double rate_hz);

// ULog type of field `path` ("q[2]", "accel_vibration_metric") of message `topic` as its
// FORMAT declares it, without the array size ("float" for "float[4]"); empty when the
// field is not logged (a derived signal) or the message is unknown.
std::string log_field_type(const ULogReader&  reader,
                           const std::string& topic,
                           std::string_view   path);

// Hover text of a field row: "float, 33 samples, 1.0 Hz" and "min 0.012, max 0.456" (NaN
// samples are skipped).  `type` empty is shown as "derived".  `unit` follows the two
// values: a ULog file names none, a derived signal has one.
std::string log_field_summary(std::string_view        type,
                              std::span<const double> times,
                              std::span<const double> values,
                              std::string_view        unit = {});

// What the filter text leaves of a topic.
struct TopicMatch
{
    bool                shown{false};
    bool                by_field{false};   // only fields matched: the node opens to show them
    std::vector<size_t> fields;            // indices into the topic's fields
};

// Case-insensitive; every whitespace-separated word of `filter` must occur.  A topic whose
// name contains them is shown with all its fields; otherwise with the fields whose
// "topic.field" contains them.  An empty filter shows everything.
TopicMatch match_topic(std::string_view             topic_key,
                       std::span<const std::string> fields,
                       std::string_view             filter);

// ---------------------------------------------------------------------------
// Log messages of the ULog panel
// ---------------------------------------------------------------------------

// Severity filter: show messages at least this severe.
enum class LogSeverityFilter
{
    All     = 0,
    Info    = 1,   // without debug messages
    Warning = 2,
    Error   = 3,   // error, critical, alert, emergency
};

// Colour group of a message level as stored in the log ('0' emergency to '7' debug).
enum class LogSeverityTone
{
    Muted,    // debug
    Normal,   // info, notice and unknown levels
    Warning,
    Error,
};
LogSeverityTone log_severity_tone(uint8_t level) noexcept;

// A logged message as {the module that wrote it, in its brackets, the rest}: "[commander] Takeoff
// detected" is {"[commander]", "Takeoff detected"}.  Without a module the first is empty.
std::pair<std::string_view, std::string_view> split_log_module(std::string_view message);

// Indices of the messages that pass the severity filter and whose text contains `text`
// (case-insensitive), in log order.  A message with an unknown level passes every severity
// filter: it is better shown than lost.
std::vector<size_t> visible_log_messages(std::span<const ULogLogMessage> messages,
                                         LogSeverityFilter               severity,
                                         std::string_view                text);

// ---------------------------------------------------------------------------
// Parameters table model: defaults, in-flight changes, comparison log, filters
// and the QGroundControl .params text.
// ---------------------------------------------------------------------------

// Looks up the default recorded for a parameter name (nullptr when the log has
// none); `[&](const std::string& k) { return reader.parameter_default(k); }`.
using ParamDefaultLookup = std::function<const ULogParameterDefault*(const std::string&)>;

// The default a vehicle would load: the airframe default when the log has one,
// else the system default.
std::optional<double> parameter_default_value(const ULogParameterDefault& def) noexcept;

// One row of the Parameters table; `index` is the position in the log's
// parameters() (the table's row order is a list of such indices).
struct ParamRow
{
    size_t        index{0};
    ULogParameter param;   // value at the start of the log

    bool   has_default{false};
    double default_value{0.0};
    bool   non_default{false};   // has_default and the value differs from it

    bool     changed{false};   // the log recorded a change during the flight
    size_t   change_count{0};
    uint64_t first_change_us{0};   // log time of the first change (boot clock)
    double   final_value{0.0};     // value after the last change (= start value if none)

    bool   has_other{false};            // a comparison log is open and holds this parameter
    bool   missing_in_primary{false};   // parameter exists only in the comparison log
    double other_value{0.0};
    bool   differs_from_other{false};   // comparison open and (missing there or different)
};

// Builds one row per entry of `initial`.  `changes` are the logged mid-flight
// changes (ULogReader::changed_parameters()).  `other_initial` are the start
// values of the comparison log; `has_other_log` says whether there is one.
std::vector<ParamRow> build_parameter_rows(std::span<const ULogParameter> initial,
                                           std::span<const ULogParameter> changes,
                                           const ParamDefaultLookup&      defaults,
                                           bool                           has_other_log = false,
                                           std::span<const ULogParameter> other_initial = {});

struct ParamFilter
{
    bool        non_default_only{false};   // rows whose value differs from a known default
    bool        changed_only{false};       // rows changed during the flight
    bool        differences_only{false};   // comparison log: missing there or another value
    std::string text;                      // case-insensitive substring of the name

    bool operator==(const ParamFilter&) const = default;
};

bool parameter_row_visible(const ParamRow& row, const ParamFilter& filter);

// `order` (indices into `rows`) without the rows the filter hides.
std::vector<size_t> filter_parameter_order(std::span<const ParamRow> rows,
                                           std::span<const size_t>   order,
                                           const ParamFilter&        filter);

// "0.150000" for a float, "3" for an integer parameter.
std::string parameter_value_text(double value, bool is_float);

// "1.15.2", "1.16.0 beta 3" from a ver_sw_release record (0xMMmmpptt); empty for 0.
std::string px4_release_text(uint32_t ver_sw_release);

// "2026-03-01 12:00:15 UTC" from microseconds since 1970.
std::string utc_text(int64_t utc_us);

// The value of an information record; its size when it is binary data.
std::string info_value_text(const ULogInfoMessage& info);

// "12.340 s -> 0.5" (first change time minus `time_offset_s`, value after the
// last change), with " (3 changes)" when there were several; empty when the
// row did not change.
std::string parameter_change_text(const ParamRow& row,
                                  double          time_offset_s,
                                  bool            time_of_day = false);

// A time as the plots show it: "12.340 s", or "12:00:15.123" as the time of day.
std::string plot_time_text(double t, bool time_of_day);
// The same without the decimals of a whole second: "300 s".
std::string ruler_time_text(double t, bool time_of_day);

// QGroundControl parameter file: a comment header, then one line per parameter
// "<vehicle id>\t<component id>\t<name>\t<value>\t<MAV_PARAM_TYPE>" (9 = REAL32,
// 6 = INT32).  `source` (e.g. the log's file name) goes into the header.
std::string format_qgc_params(std::span<const ULogParameter> params, std::string_view source = {});

}   // namespace spectra::px4
