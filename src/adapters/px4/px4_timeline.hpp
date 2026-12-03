#pragma once

// Px4Timeline — flight modes and events of a loaded ULog, as plain data.
//
// Built once per loaded log by build_px4_timeline() (no ImGui, no figures);
// Px4AppShell draws it on the plots as bands and vertical lines.

#include "ulog_reader.hpp"

#include <optional>
#include <string>
#include <vector>

namespace spectra::adapters::px4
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
    Dropout,   // a span: [t, t1]
    Message    // a logged message of level warning or worse
};

struct Px4Event
{
    double       t{0.0};
    double       t1{0.0};   // end of a Dropout span; equals t for every other kind
    Px4EventKind kind{Px4EventKind::Message};
    std::string  text;
};

struct Px4Timeline
{
    std::vector<Px4ModeSpan> spans;    // ordered, non-overlapping, merged
    std::vector<Px4Event>    events;   // ordered by t

    bool empty() const { return spans.empty() && events.empty(); }
};

// Parameter changes and logged messages are capped (earliest kept) so a noisy
// log cannot put thousands of lines on every plot.
constexpr size_t kPx4TimelineMaxEventsPerKind = 200;

// Name of a PX4 vehicle_status.nav_state; "mode N" for an unknown value.
std::string px4_nav_state_name(int nav_state);

// Slot of the data palette (Series::set_auto_color_index) for a mode / event.
// The renderer resolves it against the active theme, so no colour is stored.
int px4_mode_color_slot(int nav_state);
int px4_event_color_slot(Px4EventKind kind);

// Modes from vehicle_status.nav_state (the last span ends at the log end),
// arming and failsafe changes from vehicle_status, parameter changes, dropouts
// and logged warnings.  A log without vehicle_status has no spans and no
// arming / failsafe events.  Never fails: a missing piece is just absent.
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

// "Boot", "Log start", "Arming", "UTC" (menu text) and the X axis label
// ("Time since arming [s]").
const char* time_origin_name(TimeOrigin origin);
const char* time_origin_axis_label(TimeOrigin origin);
// Stable identifier for the saved session ("boot", "log_start", "arming",
// "utc"); an unknown text parses to Boot.
const char* time_origin_key(TimeOrigin origin);
TimeOrigin  time_origin_from_key(const std::string& key);

}   // namespace spectra::adapters::px4
