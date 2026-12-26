#pragma once

// Plot presets of PX4 logs: JSON files in the session file format
// (px4_session.hpp), so the same loader reads the built-in presets and the ones
// users save in <config dir>/presets.  The built-in ones are the files in
// presets/, embedded at build time; each names itself:
//
//   {"version": 1, "name": "GPS / EKF Health", "description": "...", "groups": [
//     {"title": "GPS", "ylabel": "m", "ylabel_right": "sats", "fields": [
//       {"any_of": [{"topic": "sensor_gps"}, {"topic": "vehicle_gps_position"}],
//        "field": "eph", "label": "eph"},
//       {"topic": "sensor_gps", "field": "satellites_used", "right_axis": true}]}]}
//
// A preset is a list of subplot groups; each field names {topic, field,
// multi_id, label?, scale?, right_axis?, steps?} and may give "any_of" alternatives for
// topics renamed between PX4 versions; an alternative may give its own "scale"
// (a field that changed units when it was renamed) and "label" (a source that
// means something else: a motor's command, or whatever drives output 1).
// A preset resolves against the primary log only.
//
// A field that ends in "*" stands for the fields of its topic that begin so and
// change in the log ("check_fail_*", or "*" for all): see expand_changing_fields().

#include "adapters/px4/logs/px4_log_fields.hpp"
#include "adapters/px4/logs/px4_plot_groups.hpp"

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace spectra::px4
{

struct BuiltinPreset
{
    std::string name;
    std::string description;   // menu tooltip
    std::string json;          // the whole file
};

// Flight Overview (the auto-plot), Attitude Tracking, Rate Tracking, Position
// Tracking, Vibration, Power, GPS / EKF Health, Failsafe / Arming.
std::span<const BuiltinPreset> builtin_presets();
const BuiltinPreset*           find_builtin_preset(std::string_view name);
// Name of the preset Auto Plot uses when a log is opened.
const char* default_preset_name();

// Names of the presets saved in `dir` (Px4Session::default_presets_dir()), one
// <name>.json file each, sorted.  Empty when the folder does not exist.
std::vector<std::string> list_preset_files(const std::string& dir);

// `name` as a file name: letters, digits, blanks and "-_." are kept, the rest
// becomes "_"; at most 64 bytes.  Empty when nothing is left.
std::string sanitize_preset_name(const std::string& name);

// Replaces every field of `groups` that ends in "*" by the fields it stands for: those of the
// topic (the first of its alternatives that is there) that begin like it and take more than one
// value in `log`, or in `comparison` when there is one.  A "*" in its label becomes the rest of
// the name in words.  A field that a group names itself, or got from another "*", is not
// repeated.  A group with more than kPx4FlagsPerPlot of them goes on in further groups, "Title
// (2)".  When nothing changes, or the log has no such topic, the field is gone, and for a whole
// topic ("*") `notes` says why.
inline constexpr size_t kPx4FlagsPerPlot = 4;
void                    expand_changing_fields(std::vector<SubplotGroup>& groups,
                                               const Px4LogFields&        log,
                                               const Px4LogFields*        comparison = nullptr,
                                               std::vector<std::string>*  notes      = nullptr);

// Does the log hold this field?  `path` is a field path ("roll", "q[2]").
using HasFieldFn =
    std::function<bool(const std::string& topic, uint8_t multi_id, const std::string& path)>;

// The ULog instance an unqualified reference to `topic` should read; see
// px4_choose_instance().
using BestInstanceFn = std::function<uint8_t(const std::string& topic)>;

// Settles every log field of `groups`: the first of its topic and alternatives
// that `has_field` accepts becomes its topic / field / multi_id (a label that
// was the default "topic.field" follows), and its alternatives are cleared.
// A source with `auto_instance` (it named no instance) reads the instance
// `best_instance` returns for its topic when that instance holds the field,
// else instance 0; a source that named one is looked up there only.  A
// field none of them satisfies is removed when `drop_missing`, else left as
// the first source.  Groups left empty are removed.  Live fields are not
// touched.  A field of the comparison log (log_id 1) is looked up with
// `has_field_comparison` (empty: with `has_field`).  Returns how many log
// fields were settled; `not_found` gets the names of the others.
size_t resolve_preset_fields(std::vector<SubplotGroup>& groups,
                             const HasFieldFn&          has_field,
                             bool                       drop_missing,
                             const HasFieldFn&          has_field_comparison     = {},
                             const BestInstanceFn&      best_instance            = {},
                             const BestInstanceFn&      best_instance_comparison = {},
                             std::vector<std::string>*  not_found                = nullptr);

// " (a, b, c and 4 more)", or nothing.
std::string px4_name_list(const std::vector<std::string>& names, size_t most = 3);

}   // namespace spectra::px4
