#pragma once

// Px4Timeline — flight modes and events of a loaded ULog, as plain data.
//
// Built once per loaded log by build_px4_timeline() (no ImGui, no figures);
// add_timeline() (px4_log_plots.hpp) draws it on the plots as bands and vertical lines.

#include "adapters/px4/logs/px4_ulog.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::px4
{

// One stretch of constant vehicle_status.nav_state.
struct Px4ModeSpan
{
    double      t0{0.0};   // seconds, the same clock as the plotted fields
    double      t1{0.0};
    int         nav_state{0};
    std::string name;   // "Position", or "mode N" for a value without a name
};

enum class Px4EventKind
{
    Armed,
    Disarmed,
    FailsafeOn,
    FailsafeOff,
    ParameterChange,
    Message   // a logged message of level warning or worse
};

struct Px4Event
{
    double       t{0.0};
    double       t1{0.0};   // equals t: events are instants
    Px4EventKind kind{Px4EventKind::Message};
    std::string  text;
    int          level{-1};   // syslog level of a Message (0 EMERG .. 7 DEBUG); -1 otherwise
};

// A stretch the logger could not write (the storage was too slow).
struct Px4Dropout
{
    double t0{0.0};
    double t1{0.0};
};

struct Px4Timeline
{
    std::vector<Px4ModeSpan> spans;      // ordered, non-overlapping, merged
    std::vector<Px4Event>    events;     // ordered by t
    std::vector<Px4Dropout>  dropouts;   // the ones drawn, ordered by t0

    bool empty() const { return spans.empty() && events.empty() && dropouts.empty(); }
};

// Every dropout `reader` recorded, ordered by time.
std::vector<Px4Dropout> px4_dropouts(const ULogReader& reader);

// The dropouts worth drawing from `all` (ordered): ones less than 0.1 s apart
// are one, then the `max_count` longest are kept, in order.  A log can hold
// thousands, and each is one band on every plot.
std::vector<Px4Dropout> px4_select_dropouts(const std::vector<Px4Dropout>& all,
                                            size_t                         max_count = 50);

// The indices i where a line through samples at `t` (seconds) must break before
// sample i, because data is missing there:
//  - a topic logged at a steady rate was silent for more than 0.5 s and 5 usual
//    intervals (the rule of live plots);
//  - or dropouts fill at least half of the time since the sample before, and
//    that is more than 2 usual intervals.
// A topic logged on change is silent for long without a gap, so for it only
// dropouts count.
std::vector<size_t> px4_line_breaks(std::span<const double>        t,
                                    const std::vector<Px4Dropout>& dropouts);

// Puts a NaN sample in the middle of each of these gaps.
void px4_break_at_gaps(std::vector<double>&           t,
                       std::vector<double>&           v,
                       const std::vector<Px4Dropout>& dropouts);

// Parameter changes are capped (earliest kept) so a noisy log cannot put
// thousands of lines on every plot.
constexpr size_t kPx4TimelineMaxEventsPerKind = 200;

// Logged messages are drawn as one line each on every plot, so far fewer are
// kept: see px4_select_message_events().
constexpr size_t kPx4TimelineMaxMessages = 30;

// Syslog level of the least severe message that still becomes an event
// (4 = WARNING).
constexpr int kPx4MessageMaxLevel = 4;

// Picks the message events worth drawing from `messages` (kind Message,
// ordered by t, `level` set): drops every level above kPx4MessageMaxLevel,
// merges runs of consecutive identical messages, and all warnings that differ only
// in their numbers, into the first one (its text gets " (xN)"), then keeps at most `max_count`, the
// most severe first and the earliest among equals.  The result is ordered by t.
std::vector<Px4Event> px4_select_message_events(const std::vector<Px4Event>& messages,
                                                size_t max_count = kPx4TimelineMaxMessages);

// ---------------------------------------------------------------------------
// Flight-mode band geometry
// ---------------------------------------------------------------------------

// Four-corner rectangle of a band: the samples at x = t0 and x = t1 both carry
// the same [lower, upper] Y extent.
struct Px4BandRect
{
    float x[2];
    float lower[2];
    float upper[2];
};

// Y extent a band gets for the visible Y range [y_lo, y_hi]: the range plus one
// full span of margin on each side (a pan or zoom between two updates never
// shows a gap), finite and non-degenerate for any input.
struct Px4BandExtent
{
    float lower;
    float upper;
};
Px4BandExtent px4_band_extent(double y_lo, double y_hi);

// The rectangle of a band over [t0, t1] (swapped when t1 < t0) covering the
// visible Y range [y_lo, y_hi].
Px4BandRect px4_band_rect(double t0, double t1, double y_lo, double y_hi);

// True when a band currently spanning [cur_lo, cur_hi] no longer covers the
// visible range [y_lo, y_hi], or is so much taller than it that float precision
// suffers; the shell then rebuilds it.
bool px4_band_needs_update(double cur_lo, double cur_hi, double y_lo, double y_hi);

// ---------------------------------------------------------------------------
// Shared X range of linked subplots
// ---------------------------------------------------------------------------

// One logged subplot as seen by px4_shared_x_ranges().
struct Px4SubplotX
{
    bool   has_data{false};   // holds at least one sample
    bool   fitted{false};     // was auto-fitted in this pass (a series was just built)
    double lo{0.0};           // its X range now
    double hi{1.0};
    bool   primary{false};   // holds samples of the primary log, not only a comparison log
};

struct Px4XRange
{
    double lo{0.0};
    double hi{1.0};
};

// The X range every linked subplot must show after a pass that auto-fitted some of them.
// Result [i] is the range to set on subplot i, or nothing when it keeps its own.
//  - Subplots with data that were not fitted keep the view the user has (first one is the
//    anchor); fitted subplots and subplots without data take it.
//  - With no such subplot, the fitted subplots with data share the union of their ranges, and
//    the subplots without data take it as well.  Only the subplots holding the primary log
//    count when there are any, so a comparison log of another length does not squash the
//    primary flight (QA S7-06).
//  - Without any subplot holding data nothing changes (an empty plot keeps its range).
std::vector<std::optional<Px4XRange>> px4_shared_x_ranges(const std::vector<Px4SubplotX>& subplots);

// ---------------------------------------------------------------------------
// Time span of the logged data
// ---------------------------------------------------------------------------

struct Px4TimeSpan
{
    double first_s{0.0};   // first data timestamp, seconds since boot
    double last_s{0.0};    // last data timestamp
    // Length of the logged data (last minus first), never negative.
    double duration_s() const { return last_s > first_s ? last_s - first_s : 0.0; }
};

// First and last data timestamp over every topic of `reader`.  A row stamped 0 (not yet timed)
// is not the first sample of a log, so it is skipped when looking for the first timestamp.
// Samples from before logging started (latched topics) do not count either.
// Nothing when the reader is closed or holds no data.
std::optional<Px4TimeSpan> px4_log_time_span(const ULogReader& reader);

// Name of a PX4 vehicle_status.nav_state; "mode N" for an unknown value.
std::string px4_nav_state_name(int nav_state);

// A flag of failsafe_flags or a GPS check in plain words: "gcs_connection_lost" is "GCS connection
// lost", and battery_warning at 2 is "battery critical".
std::string px4_flag_name(std::string_view field, double value = 0.0);

// Slot of the data palette (Series::set_auto_color_index) for a mode / event.
// The renderer resolves it against the active theme, so no colour is stored.
int px4_mode_color_slot(int nav_state);
int px4_event_color_slot(Px4EventKind kind);

// Label of a logged message event: "<LEVEL>: <message>" with the message trimmed,
// each run of blanks (tabs, line breaks) shown as one space, other control
// characters dropped, and a level the message already starts with
// ("WARN  [ekf2] ...") not repeated.
std::string px4_message_event_text(std::string_view level, std::string_view message);

// Modes from vehicle_status.nav_state (the last span ends at the log end),
// arming and failsafe changes from vehicle_status, parameter changes and a
// few logged warnings and events (px4_messages()), and the longest dropouts.  A failsafe names the
// cause PX4 gives in its message, or else the failsafe_flags that went up in the second before it.
// A log without vehicle_status has no spans and no arming / failsafe events.  Never fails: a
// missing piece is just absent.
Px4Timeline build_px4_timeline(const ULogReader& reader);

// ---------------------------------------------------------------------------
// Time origin: what X = 0 means on the log's plots.
// ---------------------------------------------------------------------------

enum class TimeOrigin
{
    Boot,       // seconds since boot, as logged
    LogStart,   // seconds since the first data timestamp of the log
    Arming,     // seconds since the first arming
    Utc         // UTC seconds of day, from the first valid GPS sample
};

// Plotted X = boot seconds - origin_offset_s(...).  Boot is 0; LogStart is the
// log's first data timestamp; Arming is the first Armed event of `timeline`;
// Utc maps boot time to UTC seconds of day through the first GPS sample with
// a valid UTC time (vehicle_gps_position, else sensor_gps).  Nothing when the
// log cannot provide the origin.
std::optional<double> origin_offset_s(const ULogReader&  reader,
                                      const Px4Timeline& timeline,
                                      TimeOrigin         origin);

// UTC in microseconds since 1970 at `boot_s`, from the same GPS sample; nothing without one.
std::optional<int64_t> utc_at_us(const ULogReader& reader, double boot_s);

// "Boot", "Log start", "Arming", "UTC" (menu text) and the X axis label
// ("Time since arming (s)").
const char* time_origin_name(TimeOrigin origin);
const char* time_origin_axis_label(TimeOrigin origin);
// Stable identifier for the saved session ("boot", "log_start", "arming",
// "utc"); an unknown text parses to Boot.
const char* time_origin_key(TimeOrigin origin);
TimeOrigin  time_origin_from_key(const std::string& key);

}   // namespace spectra::px4
