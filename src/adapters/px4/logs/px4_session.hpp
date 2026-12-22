#pragma once

// Px4Session — what spectra-px4 remembers between launches (and what a layout
// preset holds): the subplot groups of the active figure, the Link X flag, the
// live history window and the last opened log.
//
// Only keys and display settings are stored, never samples.  A field is
// identified by topic name + multi_id + field path ("q[2]", "pos.x"), so a
// session written for one flight resolves against the next log by name.
//
// Format: UTF-8 JSON, `version` 1.  Writes go through a temporary file and a
// rename.  No exception crosses this API: failures return false with a message.

#include "adapters/px4/logs/px4_plot_groups.hpp"
#include "adapters/px4/logs/px4_timeline.hpp"

#include <string>
#include <vector>

namespace spectra::px4
{

struct Px4Session
{
    static constexpr int kVersion = 1;

    int                       version{kVersion};
    std::string               last_file;   // empty in a preset
    std::vector<SubplotGroup> groups;
    bool                      link_x{true};
    bool                      show_flight_modes{true};
    bool                      show_events{true};
    double                    history_window_s{60.0};
    TimeOrigin                time_origin{TimeOrigin::Boot};   // X = 0 of the log plots
    // MAVLink connection string last used, and what the link may send.  Empty in
    // a preset.
    std::string link;
    bool        send_heartbeat{false};
    bool        rate_requests{true};
    // The comparison log (second flight) and its own X = 0.  Empty when none
    // was open; a field's `log_id` says which of the two it is read from.
    std::string comparison_file;
    TimeOrigin  comparison_time_origin{TimeOrigin::Boot};
    double      comparison_manual_offset_s{0.0};
    // The panels were put beside the plots once; the user's docking counts since.
    bool panels_placed{false};

    // Writes the session to `path` (parent directories are created).  Returns
    // false and fills `error` on failure.
    bool save(const std::string& path, std::string& error) const;

    // Reads a session.  On any failure (missing file, invalid JSON, unknown
    // version) returns false, fills `error` and leaves this object empty.
    bool load(const std::string& path, std::string& error);

    // The same, from / to JSON text.
    std::string to_json_text() const;
    bool        from_json_text(const std::string& text, std::string& error);

    // <config dir>/px4_session.json.
    static std::string default_path();
    // <config dir>/presets, the folder of layout presets.
    static std::string default_presets_dir();
};

}   // namespace spectra::px4
