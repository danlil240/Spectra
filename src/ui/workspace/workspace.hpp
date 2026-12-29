#pragma once

#include <cstdint>
#include <memory>
#include <spectra/fwd.hpp>
#include <spectra/marked_range.hpp>
#include <spectra/series.hpp>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "overlay_snapshot.hpp"

namespace spectra
{

class Figure;

// Serializable workspace state: captures all figures, series configurations,
// panel states, zoom levels, and theme for save/load.
// Format: JSON text file with .spectra extension.
struct WorkspaceData
{
    // File format version for migration support
    static constexpr uint32_t FORMAT_VERSION = 4;
    // Version of the layout-only extension (the "layout_only" / "layout_version"
    // keys).  Layout files keep FORMAT_VERSION, so older builds still open
    // them as ordinary workspaces.
    static constexpr uint32_t LAYOUT_VERSION = 1;

    struct AxisState
    {
        double      x_min = 0.0, x_max = 1.0;
        double      y_min = 0.0, y_max = 1.0;
        bool        auto_fit     = true;   // the limits are the ones that show all data
        bool        grid_visible = true;
        std::string x_label;
        std::string y_label;
        std::string title;
        bool        is_3d = false;   // v4: true if this axes is an Axes3D
        // Optional keys (absent in older files: defaults = linear, numeric).
        int  x_scale    = 0;   // ScaleType
        int  y_scale    = 0;
        bool x_datetime = false;
        bool y_datetime = false;
        bool keep_y     = false;   // Axes::keep_y_fitted()
        // Optional plot-style keys (absent: the defaults below).
        bool minor_grid  = true;
        bool minor_ticks = false;
        bool despine     = false;
        bool axes_shown  = true;
        bool ticks_in    = false;
        int  bar_mode    = 0;   // BarMode (0 grouped)
    };

    // v4: 3D axes state (one per 3D axes, indexed parallel to AxisState)
    struct Axes3DState
    {
        size_t      axes_index = 0;   // Index into FigureState::axes
        float       z_min = 0.0f, z_max = 1.0f;
        std::string z_label;
        std::string camera_state;            // Camera::serialize() JSON
        int         grid_planes       = 1;   // Axes3D::GridPlane bitmask
        bool        show_bounding_box = true;
        bool        lighting_enabled  = true;
        bool        equal_aspect      = false;
        float       light_dir_x = 1.0f, light_dir_y = 1.0f, light_dir_z = 1.0f;
        int         light_mode = 0;      // spectra::LightMode
        float       fog        = 0.0f;   // Axes3D::fog()
    };

    struct SeriesState
    {
        std::string name;
        std::string type;   // "line", "scatter", "line3d", "scatter3d", "surface", "mesh"
        float       color_r = 1.0f, color_g = 1.0f, color_b = 1.0f, color_a = 1.0f;
        // Where the colour comes from: "auto" (data-palette slot color_index),
        // "letter" (format letter color_letter, e.g. "r") or "rgb" (explicit).
        // Empty in files written before it existed: the colour is left alone.
        std::string color_source;
        int         color_index = -1;
        std::string color_letter;
        float       line_width  = 2.0f;
        float       marker_size = 6.0f;
        bool        visible     = true;
        // Data is NOT saved (too large); only metadata
        size_t point_count = 0;
        // Series-level opacity (for legend interaction fade)
        float opacity = 1.0f;
        // Plot style (line style + marker style)
        int line_style   = 1;   // LineStyle enum value (default Solid)
        int marker_style = 0;   // MarkerStyle enum value (default None)
        // v3: dash pattern
        std::vector<float> dash_pattern;
        // v4: 3D series fields
        int   colormap_type = 0;   // ColormapType enum
        float ambient       = 0.0f;
        float specular      = 0.0f;
        float shininess     = 0.0f;
        // Bar category names (optional "categories" key; empty = none).
        std::vector<std::string> categories;
        // Index of the owning axes in the figure's axes list (optional
        // "axes_index" key; -1 in files written before it existed).
        int axes_index = -1;
        // Data binding URI (optional "binding" key; see data_binding.hpp).
        // Layout files store this instead of the data.
        std::string binding;
        // A reference line or band (not in the file).
        bool reference = false;
        // Line series: DrawStyle / DenseLineMode (optional keys, default 0).
        int draw_style = 0;
        int dense_mode = 0;
        // Series::value_limits() (optional keys "warning_low", ...).
        ValueLimits limits;
        // Series::time_shift() (optional key).
        double time_shift = 0.0;
    };

    // 2D text annotation (Axes::text / Axes::annotate).  Stored in the
    // figure-level "text_annotations" array; files without it (v1-v4 and
    // older builds) load with has_text_annotations == false and apply()
    // then leaves the axes' annotations untouched.
    struct TextAnnotationState
    {
        size_t      axes_index = 0;
        double      x = 0.0, y = 0.0;
        std::string text;
        bool        has_color = false;   // false = theme text colour
        float       color_r = 0.0f, color_g = 0.0f, color_b = 0.0f, color_a = 1.0f;
        float       font_size = 0.0f;
        int         halign    = 0;   // TextAnnotation::HAlign
        int         valign    = 2;   // TextAnnotation::VAlign
        bool        has_arrow = false;
        double      arrow_x = 0.0, arrow_y = 0.0;
        bool        visible = true;
        // Box / halo / rotation (ipc::pack_annotation_style() layout;
        // optional "style" key, empty = plain text).
        std::vector<float> style;
    };

    // An event (Axes::marked_ranges()), in the optional figure-level "marked_ranges"
    // array; without the key apply() leaves the axes' own.
    struct MarkedRangeState
    {
        size_t      axes_index = 0;
        MarkedRange range;
    };

    struct FigureState
    {
        std::string                      title;
        uint32_t                         width       = 1280;
        uint32_t                         height      = 720;
        int                              grid_rows   = 1;
        int                              grid_cols   = 1;
        bool                             is_modified = false;
        std::string                      custom_tab_title;   // Tab title from FigureManager
        std::vector<AxisState>           axes;
        std::vector<SeriesState>         series;
        std::vector<Axes3DState>         axes_3d;   // v4: 3D axes state
        std::vector<TextAnnotationState> text_annotations;
        bool                             has_text_annotations = false;   // key present in file
        std::vector<MarkedRangeState>    marked_ranges;
        bool                             has_marked_ranges = false;   // key present in file
        // LegendPosition (optional "legend_position" key); -1 = not in the
        // file, so apply() keeps the figure's current position.
        int legend_position = -1;
        // Figure layout (optional keys; has_layout = false when the file has
        // none, so apply() keeps the figure's own).  Margins / gaps in pixels,
        // share modes are spectra::ShareAxes values.
        bool        has_layout         = false;
        float       margin_top         = 40.0f;
        float       margin_bottom      = 60.0f;
        float       margin_left        = 70.0f;
        float       margin_right       = 20.0f;
        float       subplot_hgap       = 40.0f;
        float       subplot_vgap       = 50.0f;
        float       min_subplot_height = 150.0f;
        bool        constrained_layout = true;
        int         share_x            = 0;
        int         share_y            = 0;
        std::string suptitle;
        // Built-in plot style (StyleSheet) name; empty = none (optional key).
        std::string plot_style;
        // Figure::time_zone(); empty = none (optional key).
        std::string time_zone;
    };

    struct PanelState
    {
        // Empty: the file does not say, and the window keeps its Inspector as it is.
        std::optional<bool> inspector_visible;
        float               inspector_width   = 320.0f;
        bool                nav_rail_expanded = false;
    };

    // Overlay state is stored as a plain-data OverlaySnapshot (shared with
    // the binary figure serializer).
    using InteractionState = OverlaySnapshot;

    uint32_t                 version             = FORMAT_VERSION;
    std::string              theme_name          = "night";
    FigureId                 active_figure_index = 0;
    PanelState               panels;
    InteractionState         interaction;
    std::vector<FigureState> figures;

    // Layout file (File > Save Layout): window layout, plots, styles and data
    // bindings, but no data and no per-user session state.  Optional keys:
    // absent in workspaces (layout_only = false, layout_version = 0).
    bool     layout_only    = false;
    uint32_t layout_version = 0;
    // Layouts: folders the bound CSV files were in when the layout was saved,
    // relative to the layout file ("data_dirs_rel"), or absolute where there is
    // no relative path ("data_dirs"; earlier versions wrote every folder there
    // too).  Optional keys.  CSV bindings store file names only; these let a
    // layout saved away from its data find it again.
    std::vector<std::string> data_dirs;
    std::vector<std::string> data_dirs_rel;
    // Workspaces: the data files that were open, absolute (optional key).
    std::vector<std::string> source_files;
    // Layouts: the logs its ulog:// and log:// bindings were read from, by
    // their paths from the layout's folder (absolute ones on another drive).
    // Optional key "data_logs".
    std::vector<std::string> data_logs;
    // The CSV files that are followed while they grow: absolute, in layouts as the
    // bindings call them.  Optional key.
    std::vector<std::string> followed_files;

    // Undo history metadata (not the actual actions — just count for UI display)
    size_t undo_count = 0;
    size_t redo_count = 0;

    // Dock/split view state (serialized JSON from DockSystem)
    std::string dock_state;

    // v3: Axis link groups (serialized JSON from AxisLinkManager)
    std::string axis_link_state;

    // v3: Data transform pipeline presets per-axes
    struct TransformState
    {
        FigureId figure_index = 0;
        size_t   axes_index   = 0;
        struct Step
        {
            int    type    = 0;     // DataTransform::Type enum value
            double param   = 0.0;   // Scale/offset/clamp parameter
            bool   enabled = true;
        };
        std::vector<Step> steps;
    };
    std::vector<TransformState> transforms;

    // v3: Shortcut overrides (user keybinding customizations)
    struct ShortcutOverride
    {
        std::string command_id;
        std::string shortcut_str;   // "" means unbound
        bool        removed = false;
    };
    std::vector<ShortcutOverride> shortcut_overrides;

    // v3: Timeline editor state
    struct TimelineState
    {
        float playhead   = 0.0f;
        float duration   = 10.0f;
        float fps        = 30.0f;
        int   loop_mode  = 0;   // 0=None, 1=Loop, 2=PingPong
        float loop_start = 0.0f;
        float loop_end   = 0.0f;
        bool  playing    = false;
    };
    TimelineState timeline;

    // v3: Plugin enabled/disabled state
    std::string plugin_state;

    // v3: Active data palette name
    std::string data_palette_name;

    // v4: Mode transition state (serialized JSON from ModeTransition)
    std::string mode_transition_state;

    // What each add-on stores in the file, by add-on name (addon_settings.hpp).
    std::map<std::string, std::string> addon_settings;

    // Last directory used for image/video export. Empty = use $HOME.
    std::string last_export_dir;
};

/// Result of workspace validation.
struct WorkspaceValidationResult
{
    bool                     valid    = true;    // False if data is structurally corrupt
    bool                     repaired = false;   // True if repairs were made
    std::vector<std::string> warnings;           // Non-fatal issues found
    std::vector<std::string> errors;             // Fatal issues
};

/// Validate the internal consistency of a WorkspaceData object.
/// Checks: version compatibility, non-negative dimensions, valid axis ranges,
/// series count consistent with axes, valid series types.
/// Repairs minor issues (clamps values) when possible.
WorkspaceValidationResult validate_workspace_data(WorkspaceData& data);

// Workspace save/load operations.
// All methods are static — no persistent state needed.
class Workspace
{
   public:
    // Save workspace state to a .spectra file. Returns true on success.
    static bool save(const std::string& path, const WorkspaceData& data);

    // Load workspace state from a .spectra file. Returns true on success.
    static bool load(const std::string& path, WorkspaceData& data);

    // Capture current application state into WorkspaceData.
    // figures: all open figures. active_index: currently active figure.
    static WorkspaceData capture(const std::vector<Figure*>& figures,
                                 size_t                      active_index,
                                 const std::string&          theme_name,
                                 std::optional<bool>         inspector_visible,
                                 float                       inspector_width,
                                 bool                        nav_rail_expanded);

    // Where the data file @p saved (WorkspaceData::source_files) is now: there,
    // or below the folder of @p workspace_path when both were moved together.
    // @p saved itself when it is nowhere.
    static std::string find_source_file(const std::string& saved,
                                        const std::string& workspace_path);

    // Records @p abs_dirs (deduplicated) as the layout's data folders, by
    // their paths relative to the folder of @p layout_path.
    static void set_layout_data_dirs(WorkspaceData&                  data,
                                     const std::vector<std::string>& abs_dirs,
                                     const std::string&              layout_path);
    // Records @p logs as the layout's data_logs, and gives their paths back.
    static void                     set_layout_logs(WorkspaceData&                  data,
                                                    const std::vector<std::string>& logs,
                                                    const std::string&              layout_path);
    static std::vector<std::string> layout_logs(const WorkspaceData& data,
                                                const std::string&   layout_path);
    // Where to look for a layout's CSV files, in order: next to the layout,
    // its relative data folders, its absolute ones, then @p extra_dirs
    // (working directory, recent data folders).  No duplicates, no empties.
    static std::vector<std::string> layout_search_dirs(const WorkspaceData&            data,
                                                       const std::string&              layout_path,
                                                       const std::vector<std::string>& extra_dirs);

    // Turn captured workspace state into a shareable layout: sets layout_only,
    // and drops what belongs to this session or user rather than to the
    // dashboard (point counts, data tips, undo counts, modified flags,
    // shortcut overrides, plugin state, last export directory).  Reference
    // lines and bands that name no data source are dropped too: only their
    // samples say what they show (the events and flight modes of a log).
    static void make_layout(WorkspaceData& data);

    // Build an empty figure for a layout figure: build_figure() plus axes
    // labels / titles and one empty, styled series per saved 2D line or
    // scatter series, carrying its data binding.  Other series types are not
    // rebuilt (their data cannot be bound yet).
    static std::unique_ptr<Figure> build_layout_figure(const WorkspaceData::FigureState& state);

    // Apply loaded workspace data to figures (restores axis limits, etc.).
    // For layout files the series are styled by build_layout_figure(), so
    // apply() leaves them alone.
    // Returns false if data is incompatible.
    static bool apply(const WorkspaceData& data, std::vector<Figure*>& figures);

    // Build an empty figure with the size and subplot layout (2D / 3D axes) of
    // a saved figure, for loading a workspace when no figure is open. Series
    // data is not stored in workspaces, so the axes start empty; apply() then
    // restores limits, labels and the rest.
    static std::unique_ptr<Figure> build_figure(const WorkspaceData::FigureState& state);

    // Get default workspace file path (in user config directory).
    static std::string default_path();

    // Auto-save path (for crash recovery).
    static std::string autosave_path();

    // Autosave: save workspace to autosave_path() if enough time has elapsed.
    // Returns true if an autosave was performed.
    // interval_seconds: minimum seconds between autosaves (default 60).
    static bool maybe_autosave(const WorkspaceData& data, float interval_seconds = 60.0f);

    // Check if an autosave file exists (for crash recovery prompt).
    static bool has_autosave();

    // Delete the autosave file.
    static void clear_autosave();

    // JSON form of save()/load() (also embedded in workspace documents,
    // workspace_document.hpp).
    static std::string serialize_json(const WorkspaceData& data);
    static bool        deserialize_json(const std::string& json, WorkspaceData& data);

   private:
    // Simple JSON value parser
    static std::string read_string_value(const std::string& json, const std::string& key);
    static double      read_number_value(const std::string& json,
                                         const std::string& key,
                                         double             default_val = 0.0);
    static bool        read_bool_value(const std::string& json,
                                       const std::string& key,
                                       bool               default_val = false);
};

}   // namespace spectra
