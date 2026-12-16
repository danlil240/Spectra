#pragma once

// The plot layout of a PX4 log view: subplot groups and the log fields they
// show.  Presets (px4_presets.hpp) and session files (px4_session.hpp) are
// lists of these groups.  No ImGui; the series and axes pointers only
// identify what a view drew last.

#include <spectra/axes.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "adapters/px4/logs/px4_plot_kinds.hpp"

namespace spectra::px4
{

// ---------------------------------------------------------------------------
// SeriesKey — identity of a plotted field: log, topic, instance and field
// path.  "q" with array_idx 2 and "q[2]" with array_idx -1 are the same key.
// `log_id` is 0 for the primary log (and for live fields), 1 for the comparison
// log; the same field of the two logs has two keys.
// ---------------------------------------------------------------------------

struct SeriesKey
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    uint8_t     log_id{0};

    std::string path() const
    {
        return array_idx >= 0 ? field + "[" + std::to_string(array_idx) + "]" : field;
    }
    bool operator==(const SeriesKey& o) const
    {
        return log_id == o.log_id && multi_id == o.multi_id && topic == o.topic
               && path() == o.path();
    }
};

// ---------------------------------------------------------------------------
// AutoPlotField — one field within a subplot group.
// ---------------------------------------------------------------------------

// Another place a field may be read from: topics are renamed between PX4
// versions (vehicle_gps_position / sensor_gps).  See resolve_preset_fields().
struct FieldAlternative
{
    std::string topic;
    std::string field;
    uint8_t     multi_id{0};
    // The source named no instance: resolve_preset_fields() picks the best one.
    bool auto_instance{false};
    // Scale of this source when it differs from the field's (a field PX4 renamed
    // and changed units: roll_body in rad became the derived roll_deg).
    std::optional<float> scale{};
};

struct AutoPlotField
{
    std::string topic;
    std::string field;
    int         array_idx{-1};
    uint8_t     multi_id{0};
    // `multi_id` was not given (a preset naming no instance): the first
    // resolve_preset_fields() replaces it with the best instance of the topic.
    // A session or saved preset always gives one, which is then honoured.
    bool        auto_instance{false};
    uint8_t     log_id{0};   // 0 primary log, 1 comparison log (see SeriesKey)
    std::string label;
    float       scale{1.0f};   // applied to the extracted values (unit conversion)
    bool        live{false};   // samples come from the plot manager's live feed
    // Drawn against the subplot's right (twin) Y axis.
    bool right_axis{false};
    // Only in a preset that has not met a log yet: the other sources of this
    // field; the first one the log holds is used and the list is then emptied.
    std::vector<FieldAlternative> alternatives;

    std::vector<double> times;
    std::vector<float>  values;

    SeriesKey key() const { return {topic, field, array_idx, multi_id, log_id}; }
};

// ---------------------------------------------------------------------------
// SubplotGroup — the fields shown in one subplot.  Auto Plot presets, fields
// added by double-click / drop and live fields are all groups; the shell
// draws exactly the groups it holds.
// ---------------------------------------------------------------------------

struct SubplotGroup
{
    // Identity of a group that was split while its live fields wait for a
    // bridge: the log part and the deferred live part share it, so the live
    // fields rejoin the same subplot.  0 = none.
    uint64_t                   id{0};
    std::string                title;
    std::string                ylabel;
    std::string                ylabel_right;   // label of the twin Y axis (right_axis fields)
    std::vector<AutoPlotField> fields;

    // What the subplot shows (see px4_plot_kinds.hpp).  The other kinds than Time draw data
    // derived from `fields`, without the flight-mode bands and event markers.  Spectrum and
    // Trajectory take no part in the shared time axis and the time origin; Spectrogram does.
    SubplotKind kind{SubplotKind::Time};
    // X axis label of a Trajectory group; empty = "East [m]".  Unused by the other kinds.
    std::string xlabel;
    // Spectrum: the part of the log it is computed from, in the fields' own (log) time in
    // seconds; range_to <= range_from means the whole log.
    double range_from{0.0};
    double range_to{0.0};
    bool   has_range() const { return range_to > range_from; }

    // The lines of a Spectrum / Trajectory group, computed when the group is built or its
    // fields change (not every frame), and the series that show them.
    struct DerivedLine
    {
        std::string         label;
        std::vector<double> x;
        std::vector<float>  y;
    };
    std::vector<DerivedLine> derived;
    // Spectrogram: the image, and the time offset it was last drawn with.
    SpectrogramImage                    image;
    double                              image_offset{0.0};
    std::vector<const spectra::Series*> derived_series;
    const spectra::Axes*                derived_axes{nullptr};
    bool                                derived_dirty{true};
    // Trajectory: the box of the track, and the limits last set to show it to scale.
    spectra::AxisLimits track_x{}, track_y{};
    spectra::AxisLimits scaled_x{}, scaled_y{};

    // Title / labels / grid are applied when the group is created or its field
    // list changes (style_dirty), not every frame, so edits made to the axes
    // afterwards survive.
    bool                 style_dirty{true};
    const spectra::Axes* styled_axes{nullptr};
};

}   // namespace spectra::px4

namespace spectra::adapters::px4
{
using namespace spectra::px4;
}
