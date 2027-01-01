#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <functional>
    #include <memory>
    #include <optional>
    #include <string>
    #include <utility>
    #include <vector>
    #include <spectra/figure.hpp>
    #include <spectra/fwd.hpp>

    #include "annotation.hpp"
    #include "axis_mapping.hpp"
    #include "compare_readout.hpp"
    #include "core/live_objects.hpp"
    #include "crosshair.hpp"
    #include "cursor_overlay.hpp"
    #include "data_marker.hpp"
    #include "marker_actions.hpp"
    #include "measure_math.hpp"
    #include "ui/input/input.hpp"
    #include "legend_interaction.hpp"
    #include "offview_hint.hpp"
    #include "nearest_search.hpp"
    #include "time_cursors.hpp"
    #include "ui/commands/undo_manager.hpp"
    #include "ui/input/region_select.hpp"
    #include "tooltip.hpp"
    #include "ui/viewmodel/alive_token.hpp"
    #include "ui/workspace/overlay_snapshot.hpp"

struct ImFont;
struct ImDrawList;

namespace spectra::ui
{
struct ThemeColors;
}   // namespace spectra::ui

namespace spectra
{

// Orchestrates all data-interaction features:
//   - Nearest-point spatial query
//   - Rich hover tooltip
//   - Crosshair overlay
//   - Persistent data markers (click to pin, right-click to remove)
class DataInteraction
{
   public:
    DataInteraction() = default;

    // Set fonts for tooltip/legend/region rendering
    void set_fonts(ImFont* body, ImFont* heading, ImFont* icon = nullptr);

    // Inject ThemeManager into all overlay sub-objects.
    void set_theme_manager(ui::ThemeManager* tm);

    // Let long searches for the sample under the pointer run on a worker thread;
    // see NearestSearch::set_background().  No sample is reported meanwhile.
    void set_background_search(std::function<void()> wake,
                               std::size_t           effort = NearestSearch::EFFORT)
    {
        search_.set_background(wake, effort);
        tool_search_.set_background(std::move(wake), effort);
    }
    // True while the sample under the pointer is not known yet.
    bool search_pending() const { return search_pending_; }
    // True when another update() would tell more: draw a frame.
    bool wants_frame() const
    {
        return search_.wants_frame() || tool_search_.wants_frame() || compare_.wants_frame()
               || offview_.wants_frame() || cursor_overlay_.wants_frame();
    }

    // measure::snap_to_data(), without a search that takes long: nothing is found
    // while snap_pending(), unless @p now.
    measure::SnapPoint snap_to_data(const Axes& axes,
                                    double      x,
                                    double      y,
                                    double      radius_px,
                                    bool        now);
    bool               snap_pending() const { return snap_pending_; }

    // Main update: run nearest-point query and update internal state.
    // Call once per frame after input handling.  @p pointed is the figure
    // under the pointer when it is another pane's than the active @p figure.
    void update(const CursorReadout& cursor, Figure& figure, Figure* pointed = nullptr);

    // Draw all overlays (tooltip, crosshair, markers).
    // Pass current_figure when available so overlay rendering does not depend
    // on stale cached figure pointers.
    // When dl is non-null, all overlay primitives are drawn into that draw list
    // instead of GetForegroundDrawList(), enabling proper z-ordering behind menus.
    void draw_overlays(float       window_width,
                       float       window_height,
                       Figure*     current_figure = nullptr,
                       ImDrawList* dl             = nullptr);

    // The overlays of @p figure that stay without the pointer: hints for data
    // out of view, data tips with their deltas, annotations and the region
    // selection.
    // draw_overlays() draws the active figure's; split panes draw theirs here.
    void draw_pinned_overlays(Figure& figure, ImDrawList* dl);

    // Draw legend overlay for a specific figure (for split-mode panes).
    // Respects figure.legend().visible.
    void draw_legend_for_figure(Figure& figure);

    // Nearest-point result from the last update
    const NearestPointResult& nearest_point() const { return nearest_; }
    // The nearest point to a screen position, found now (a right-click acts
    // on the line under it, also when no pointer move reached the plot since
    // the pointer came off a window).
    const NearestPointResult& nearest_point_at(double screen_x, double screen_y)
    {
        refresh_pointer_state(screen_x, screen_y);
        return nearest_;
    }

    // Status-bar X/Y/Z of the 3D pick of the last update(): the scatter / line
    // point or surface / mesh vertex the 3D tooltip shows.  False when the
    // cursor is over no 3D data.
    bool readout_3d(double& x, double& y, double& z) const
    {
        if (!nearest_.found || !nearest_.is_3d || nearest_.distance_px > tooltip_.snap_radius_3d())
            return false;
        x = nearest_.data_x;
        y = nearest_.data_y;
        z = nearest_.data_z;
        return true;
    }
    size_t last_query_points_examined() const { return last_query_points_examined_; }

    // Crosshair control
    bool  crosshair_active() const { return crosshair_.enabled(); }
    float crosshair_opacity() const { return crosshair_.opacity(); }
    // Cursor readout of the last update() (what the overlays were drawn for).
    const CursorReadout& last_cursor() const { return last_cursor_; }
    // Where the crosshair is drawn: on the sample the hover tooltip reads
    // while it reads one (so both show the same X and Y, S3-18), else at the
    // pointer.  The compare-at-X readout (when shown instead of the tooltip)
    // reads at the pointer, so it keeps it there.
    CursorReadout crosshair_cursor() const;
    // Screen-space viewport of the axes under the cursor at the last update().
    const Rect& active_viewport() const { return active_viewport_; }
    void        toggle_crosshair() { crosshair_.toggle(); }
    void        set_crosshair(bool e) { crosshair_.set_enabled(e); }
    // 2D axes under the cursor at the last update() (nullptr when none).
    const Axes* active_axes() const { return active_axes_; }

    // 3D spike lines: while a point of a 3D series is hovered, dashed guides
    // run from it to the three back panes of the box (Plotly-style).  On by
    // default.
    bool spikes3d_active() const { return spikes3d_enabled_; }
    void set_spikes3d(bool e) { spikes3d_enabled_ = e; }
    void toggle_spikes3d() { spikes3d_enabled_ = !spikes3d_enabled_; }
    // True when the last draw_overlays() drew 3D spike lines.
    bool spikes3d_drawn() const { return spikes3d_drawn_; }

    // Compare-at-X readout (shown with the crosshair): every visible series'
    // value at the cursor X in one tooltip, replacing the single-point tooltip.
    bool               compare_enabled() const { return compare_.enabled(); }
    void               set_compare_enabled(bool e) { compare_.set_enabled(e); }
    probe::ProbeMode   compare_mode() const { return compare_.mode(); }
    void               set_compare_mode(probe::ProbeMode m) { compare_.set_mode(m); }
    probe::CompareSort compare_sort() const { return compare_.sort(); }
    void               set_compare_sort(probe::CompareSort s) { compare_.set_sort(s); }
    // Hide the compare readout while a tool uses the crosshair for its own
    // purpose (Measure turns the crosshair on and draws its own labels).
    void set_compare_suppressed(bool s) { compare_suppressed_ = s; }
    // True when the last draw_overlays() showed the compare readout.
    bool compare_readout_drawn() const { return compare_drawn_; }

    // Tooltip control
    bool tooltip_active() const { return tooltip_.enabled(); }
    // The hover tooltip, crosshair, a legend row or the region is fading in or
    // out: keep drawing frames (S5-12).
    bool fading() const
    {
        return tooltip_.animating() || crosshair_.animating() || legend_.animating()
               || region_.animating();
    }
    void set_tooltip(bool e) { tooltip_.set_enabled(e); }

    // True while something else has the pointer, such as a panel that lies over the axes or hides
    // the part they scrolled into: update() then treats the cursor as off the figure.
    void set_hover_suppressed(bool s) { hover_suppressed_ = s; }

    // Marker / data label control
    // data_x/data_y are absolute data coordinates (series offsets included).
    void add_marker(double        data_x,
                    double        data_y,
                    const Series* series,
                    size_t        index,
                    const Axes*   axes = nullptr);
    void remove_marker(size_t idx);
    void clear_markers();
    void insert_marker(size_t idx, DataMarker m) { markers_.insert(idx, std::move(m)); }
    // The values of the tips as the series have them now.  update() does it on every frame.
    void                           refresh_markers() { markers_.refresh_from_series(); }
    const std::vector<DataMarker>& markers() const { return markers_.markers(); }
    // @p series moved from @p from to @p to (left <-> right Y axis): its data
    // tips follow it.
    void retarget_series_axes(const Series* series, const Axes* from, const Axes* to)
    {
        markers_.retarget_series_axes(series, from, to);
    }

    // Toggle a data label (datatip) on a point: adds if absent, removes if present.
    // Returns true if a label was added.
    bool toggle_data_label(float         data_x,
                           float         data_y,
                           const Series* series,
                           size_t        index,
                           const Axes*   axes        = nullptr,
                           float         dy_dx       = 0.0f,
                           bool          dy_dx_valid = false)
    {
        return markers_.toggle_or_add(data_x, data_y, series, index, axes, dy_dx, dy_dx_valid);
    }

    // Handle mouse click for marker placement/removal.
    // Returns true if the click was consumed by the data interaction layer.
    bool on_mouse_click(int button, double screen_x, double screen_y);

    // Pan-mode click behavior: datatip marker operations only (selects no series).
    // Left click on a tip selects it (Shift: add to / remove from the
    // selection; clicking the only selected tip removes it), on a sample pins
    // a new, selected tip, on empty canvas clears the selection, of series too.
    bool on_mouse_click_datatip_only(int button, double screen_x, double screen_y, int mods = 0);
    // That click was the first of a double-click: undo the data tip it pinned
    // or removed.  False when it did neither.
    bool take_back_click_tip();

    // Data tip drag along its series (Pan tool).  begin returns false when
    // no 2D tip is under the pointer.  end with moved == false is a click.
    bool begin_marker_drag(double screen_x, double screen_y);
    void update_marker_drag(double screen_x, double screen_y);
    void end_marker_drag(double screen_x, double screen_y, bool moved, int mods);
    void cancel_marker_drag();   // put the tip back where the drag started
    bool is_marker_dragging() const { return drag_marker_ >= 0; }

    // Step every selected 2D tip of the current figure @p delta samples along
    // its series.  Returns true when any tip is selected (the key is consumed
    // even at the end of the series).
    // With @p to_extremum the tips jump to the next peak / trough instead.
    bool step_selected_markers(int delta, bool to_extremum = false);
    // Keyboard data tip: pin a tip on @p series (when it is a visible line or
    // scatter series of @p axes, else on the first such series) at the sample
    // nearest @p x, and select it so the arrow keys step it.  A tip already on
    // that sample is selected instead.  False when there is no such series.
    bool add_tip_near_x(Axes& axes, const Series* series, double x);
    // Position of the first selected 2D tip of @p axes; false when none.
    bool selected_tip_position(const Axes& axes, double& x, double& y) const;
    // Deselect all tips; true when something was selected.
    bool   clear_marker_selection() { return markers_.clear_selection(); }
    size_t selected_marker_count() const { return markers_.selected_count(); }
    void   set_reference_marker(const std::vector<size_t>& rows, size_t idx)
    {
        markers_.set_reference(rows, idx);
    }

    // ── The cursors A and B (Cursors tool, see time_cursors.hpp) ─────────
    // Each figure has its own, and they stay when another tool is picked.

    // The cursors that cross the plots of @p figure: its own, else those of a
    // figure with a linked x axis; nullptr when there are none.
    const CursorPair* cursors_of(const Figure& figure) const;
    // The range between them, with the plots of @p figure it holds for.
    std::optional<CursorRange> cursor_range(const Figure& figure) const;
    // Removes them.  False when there were none.
    bool clear_cursors(const Figure& figure);
    // A press at a screen position on @p axes: takes the cursor whose line is there, else
    // puts one there (A, then B, then the one used last).  A cursor goes to the sample
    // within @p reach_px, unless @p free.
    void press_cursor(const Figure& figure,
                      const Axes&   axes,
                      double        screen_x,
                      double        screen_y,
                      double        reach_px,
                      bool          free);
    void drag_cursor(double screen_x, double screen_y, bool free);
    void end_cursor_drag(double screen_x, double screen_y, bool free);
    void cancel_cursor_drag();   // put them back as they were
    bool is_cursor_dragging() const { return cursor_drag_.has_value(); }
    // The cursor whose line is within @p reach_px of a screen position on @p axes.
    std::optional<CursorId> cursor_at(const Figure& figure,
                                      const Axes&   axes,
                                      double        screen_x,
                                      double        reach_px) const;
    // Move the cursor used last @p steps samples along its curve (with Shift ten times as
    // far), or to the next peak or trough.  False when @p figure has no cursors.
    bool step_cursor(const Figure& figure, int steps, bool to_extremum = false);
    // Put cursor A at @p x of @p axes; with @p series, on that curve.  Keys move it then.
    void put_cursor_a(const Figure& figure, const Axes& axes, double x, const Series* series);
    // Put a cursor that @p figure shows at exactly @p x; the keys move it then.  False when
    // it has none, or @p x is not on its axis.
    bool set_cursor(const Figure& figure, CursorId id, double x);
    // Which one keys move is shown while the Cursors tool is on.
    void set_cursors_editing(bool on) { cursors_editing_ = on; }
    // True once after a new cursor was put down.
    bool take_cursor_placed() { return std::exchange(cursor_placed_, false); }

    // A line at @p x in the plots with the x axis of @p axes, for a row of the Data
    // Table; nullptr takes it away.
    void mark_x(const Axes* axes, double x);

    // Boxed multi-line readout (measure tool, tip deltas) centred above @p x, @p y.
    static void draw_measurement_label(ImDrawList*                     dl,
                                       float                           x,
                                       float                           y,
                                       const std::vector<std::string>& lines,
                                       const ui::ThemeColors&          colors);

    // Select-mode click behavior: series selection callbacks only (no datatip marker mutations).
    bool on_mouse_click_series_only(double screen_x, double screen_y);

    // Region selection (ROI tool — analysis rectangle)
    void                    begin_region_select(double screen_x, double screen_y);
    void                    update_region_drag(double screen_x, double screen_y);
    void                    finish_region_select();
    void                    dismiss_region_select();
    bool                    is_region_dragging() const { return region_.is_dragging(); }
    bool                    has_region_selection() const { return region_.has_selection(); }
    const RegionStatistics& region_statistics() const { return region_.statistics(); }
    // The x range of the ROI and its plot; nothing without a selection.
    struct RegionRange
    {
        const Axes* axes  = nullptr;
        double      x_min = 0.0;
        double      x_max = 0.0;
    };
    std::optional<RegionRange> region_range() const;
    // The buttons for the x range of the ROI.
    using RegionActionCallback = std::function<void(RegionSelect::Action, const RegionRange&)>;
    void set_region_action_callback(RegionActionCallback cb);

    // A data tip that a press here takes.
    bool has_tip_at(double screen_x, double screen_y) const
    {
        return marker_at(screen_x, screen_y) >= 0;
    }
    void set_region_zoom_callback(RegionSelect::ZoomCallback cb)
    {
        region_.set_zoom_callback(std::move(cb));
    }

    // Rectangle multi-select: select all series whose data intersects a screen-space rectangle.
    // Fires the on_rect_series_selected_ callback with all matching series.
    void select_series_in_rect(const BoxZoomRect& rect, Figure& figure);

    // Legend interaction
    LegendInteraction&       legend() { return legend_; }
    const LegendInteraction& legend() const { return legend_; }

    // Annotation management (Annotate tool)
    AnnotationManager&       annotations() { return annotations_; }
    const AnnotationManager& annotations() const { return annotations_; }

    // Handle mouse click in Annotate mode.
    // Returns true if the click was consumed (annotation placed/removed).
    bool on_mouse_click_annotate(int button, double screen_x, double screen_y);

    // Handle mouse drag for annotation repositioning.
    void begin_annotation_drag(double screen_x, double screen_y);
    void update_annotation_drag(double screen_x, double screen_y);
    void end_annotation_drag();
    bool is_annotation_dragging() const { return annotations_.is_dragging(); }

    // Set the axis link manager for shared cursor across subplots
    void             set_axis_link_manager(class AxisLinkManager* alm) { axis_link_mgr_ = alm; }
    AxisLinkManager* axis_link_manager() const { return axis_link_mgr_; }

    // Set optional UndoManager so marker & annotation edits support Ctrl+Z / Ctrl+Y.
    void set_undo_manager(class UndoManager* um);

    // The key that fits the active axes, for hints; empty: none is bound.
    void set_fit_key(std::function<std::string()> key) { fit_key_ = std::move(key); }

    // Undo steps that reach this object hold alive() and do nothing once it expired.
    std::weak_ptr<const void> alive() const { return alive_.watch(); }

    // How tip and annotation undo steps find the figure they were made on,
    // also after a tab switch: FigureLookup::id_of when the step is made,
    // FigureLookup::resolve when it runs (nullptr once the figure is closed).
    // Without a lookup a step acts only while its figure is the current one.
    void set_figure_lookup(FigureLookup lookup) { figure_lookup_ = std::move(lookup); }

    // The figure an undo step belongs to.  Node IDs are per figure (two
    // figures can share an axes ID), so a step must find its own figure.
    struct StepFigure
    {
        FigureId      id  = INVALID_FIGURE_ID;   // by the lookup
        const Figure* fig = nullptr;             // without one: compared, never dereferenced
    };
    StepFigure step_figure(const Figure* fig) const;
    // The live figure @p on names: by its ID with a lookup, else @p current
    // when it is that figure; nullptr when it is not there.
    Figure* resolve(const StepFigure& on, Figure* current) const;

    // Set snap radius for nearest-point detection (in pixels)
    void  set_snap_radius(float px);
    float snap_radius() const { return tooltip_.snap_radius(); }
    // How far from a sample a click still selects it or pins a tip.
    float select_radius() const;

    // Invalidate cached figure pointer (call when a figure is destroyed).
    // Scoped strictly to @p fig when non-null so closing one tab never wipes
    // pinned data markers or annotations belonging to other open tabs.
    void clear_figure_cache(Figure* fig = nullptr);

    // Objects can die between frames (undo, another window's ops): drop the
    // state that names a dead series/axes, so DataInteraction stays
    // consistent with live objects without a separate notification call.
    // update() and every event entry run it themselves.
    void drop_dead_targets();

    // Series selection callback: fired when user left-clicks near a series (toggles selection).
    // Args: (Figure*, Axes*, int axes_index, Series*, int series_index)
    using SeriesSelectedCallback = std::function<void(Figure*, Axes*, int, Series*, int)>;
    void set_on_series_selected(SeriesSelectedCallback cb) { on_series_selected_ = std::move(cb); }

    // Right-click series selection: fired when user right-clicks near a series (no toggle, always
    // selects).
    void set_on_series_right_click_selected(SeriesSelectedCallback cb)
    {
        on_series_rc_selected_ = std::move(cb);
    }

    // Series deselection callback: fired when user left-clicks on canvas but NOT near any series.
    using SeriesDeselectedCallback = std::function<void()>;
    void set_on_series_deselected(SeriesDeselectedCallback cb)
    {
        on_series_deselected_ = std::move(cb);
    }

    // Point selection callback: fired when a concrete point is selected.
    // Args: (Figure*, Axes*, int axes_index, Series*, int series_index, size_t point_index)
    using PointSelectedCallback = std::function<void(Figure*, Axes*, int, Series*, int, size_t)>;
    void set_on_point_selected(PointSelectedCallback cb) { on_point_selected_ = std::move(cb); }

    // Rectangle multi-select callback: fired when a rectangle drag selects multiple series.
    // Args: vector of (Figure*, Axes*, axes_index, Series*, series_index) tuples
    struct RectSelectedEntry
    {
        Figure* figure       = nullptr;
        Axes*   axes         = nullptr;
        int     axes_index   = -1;
        Series* series       = nullptr;
        int     series_index = -1;
    };
    using RectSeriesSelectedCallback = std::function<void(const std::vector<RectSelectedEntry>&)>;
    void set_on_rect_series_selected(RectSeriesSelectedCallback cb)
    {
        on_rect_series_selected_ = std::move(cb);
    }

    // Programmatically select/highlight a point (used by Data Editor row selection).
    // Returns true when the point was valid for the provided series and a marker was placed.
    bool select_point(const Series* series, size_t point_index);

    // Capture all overlay state into a plain-data snapshot for serialization.
    // Resolves raw Axes* pointers to index within the given figure.
    OverlaySnapshot capture_overlay_snapshot(const Figure& figure) const;

    // Restore overlay state from a snapshot. Resolves axes indices back to
    // pointers using the given figure. Clears existing markers/annotations first.
    void restore_overlay_snapshot(const OverlaySnapshot& snapshot, Figure& figure);
    // Adds the snapshot's markers and annotations for @p figure, keeping those
    // of other figures (opening a multi-figure workspace).
    void append_overlay_snapshot(const OverlaySnapshot& snapshot, Figure& figure);

    // Hash of @p figure's markers and annotations as a save would write them:
    // part of the document fingerprint, so editing them marks it modified.
    uint64_t overlay_fingerprint(const Figure& figure) const;

    static bool marker_belongs_to(const DataMarker& m, const Figure& figure);
    static bool annotation_belongs_to(const Annotation& a, const Figure& figure);

   private:
    // Undo / redo of data tips and annotations.  They run later, when the
    // series or axes may be gone: they hold IDs (their figure, see
    // StepFigure; Series::instance_id(), Axes::node_id()), find them in that
    // figure and do nothing when they are not there.  `hint` is the list
    // index the object had.
    void restore_tip(const StepFigure& on, size_t hint, const DataMarker& snap, SeriesKey series);
    void take_tip(const StepFigure& on, size_t hint, const DataMarker& snap, SeriesKey series);
    void move_tip(const StepFigure& on,
                  size_t            hint,
                  SeriesKey         series,
                  std::uint64_t     from,
                  std::uint64_t     to);
    // The step for pinning (pin) or removing a tip: one of the two above each way.
    UndoAction         tip_step(std::string label, bool pin, size_t idx, const DataMarker& snap);
    void               remove_tip(size_t idx);   // with its undo step
    static const Axes* axes_by_node(const Figure& fig, std::uint64_t node);
    void               restore_annotation(const StepFigure& on,
                                          size_t            hint,
                                          Annotation        snap,
                                          std::uint64_t     axes_node);
    void               take_annotation(const StepFigure& on,
                                       size_t            hint,
                                       const Annotation& snap,
                                       std::uint64_t     axes_node);
    // Where an annotation is, for its undo steps.
    struct AnnotationPlace
    {
        StepFigure    figure;
        std::uint64_t axes_node = 0;
    };
    AnnotationPlace annotation_place(const Annotation& a);
    // One step from @p before to @p after (none: it was not there).
    void push_annotation_step(std::string               label,
                              const AnnotationPlace&    place,
                              size_t                    idx,
                              std::optional<Annotation> before,
                              std::optional<Annotation> after);

    // The undo step of a legend the user dragged, and its place in the plot when
    // it came from outside.
    void legend_moved(Figure& figure, const LegendInteraction::Move& move);

    // Dispatch series/point callbacks from current nearest_ selection.
    // Returns true when dispatch succeeded.
    bool dispatch_series_selection_from_nearest();

    // Refresh cached cursor/axes/nearest-point state for an explicit screen position.
    // With @p search the nearest point is that of a click: always known.
    bool refresh_pointer_state(double screen_x, double screen_y, bool search = true);

    // Nearest-point query across all visible series in the axes under the cursor:
    // sets nearest_, to nothing while a long search runs.
    void find_nearest(const CursorReadout& cursor, Figure& figure, bool click = false);
    // The point to report of what the search found.
    NearestPointResult nearest_of(const NearestFound&  found,
                                  const CursorReadout& cursor,
                                  Figure&              figure) const;

    // Pin / unpin a datatip at the current nearest point (2D or 3D). Returns true if handled.
    bool try_toggle_datatip_at_nearest();

    // Click on 2D tip @p idx (select / Shift-toggle / remove the only selected).
    void click_marker(size_t idx, int mods);

    // Delta readout between the two selected tips of each axes.
    void draw_marker_deltas(Figure& figure, ImDrawList* dl);
    // Spike lines of the hovered 3D point (spikes3d_active()); true when drawn.
    bool draw_spikes_3d(ImDrawList* dl);
    // Plot areas whose view holds no data: arrows toward it and an "A to fit"
    // hint (QA S3-11).  Returns how many plot areas got the hint.
    int draw_offview_hints(Figure& figure, ImDrawList* dl);

   public:
    // Off-view search cache (tests read recomputes()).
    const offview::OffViewTracker& offview_tracker() const { return offview_; }
    int                            offview_hints_drawn() const { return offview_hints_drawn_; }

   private:
    offview::OffViewTracker offview_;
    int                     offview_hints_drawn_ = 0;

    // The last plain click pinned or removed a tip, as this undo revision.
    bool          click_changed_tip_ = false;
    std::uint64_t click_revision_    = 0;

    // Tip being dragged (-1: none) and the sample it started on.
    int           drag_marker_       = -1;
    std::uint64_t drag_start_sample_ = 0;   // DataMarker::sample()
    // Where the tip is dragged to while the sample there is searched.
    std::optional<std::pair<double, double>> drag_pending_;
    void drag_marker_to(double screen_x, double screen_y, bool now);

    // Screen <-> data mapping of the hovered 2D axes (through its axis scales).
    // The box at the hovered point would lie over the label of a data tip: one
    // sits on that point, or a key just moved it and the pointer still rests.
    bool hover_box_hidden_by_tip();

    // The data tip at a screen position on the active axes or its right Y axis,
    // or -1.
    int marker_at(double screen_x, double screen_y) const;

    // Where the pointer was when a key moved a tip.
    std::optional<std::pair<double, double>> tip_shown_at_;

    AxisMapping active_mapping() const
    {
        if (active_axes_)
            return AxisMapping(*active_axes_);
        return AxisMapping(active_viewport_, {xlim_min_, xlim_max_}, {ylim_min_, ylim_max_});
    }

    struct FigureCursors
    {
        const Figure* figure = nullptr;   // compared, never read
        CursorPair    pair;
    };
    std::vector<FigureCursors> cursors_;
    // Those that cross @p axes, else the own ones of @p figure (made when there are none).
    FigureCursors& cursors_for(const Figure& figure, const Axes& axes);
    // Whether @p pair can get a cursor in @p axes: it has none yet, or has them there.
    bool       fits(const Figure& figure, const CursorPair& pair, const Axes& axes) const;
    CursorPair mark_;   // of mark_x(): its a
    void       draw_mark(const Figure& figure, ImDrawList* dl) const;
    struct CursorDrag
    {
        const Figure*       owner = nullptr;   // of the pair
        AxesRef<const Axes> axes;              // the plot it was pressed in
        CursorPair          before;
        bool                fresh   = false;   // put down by this press
        bool                holding = false;   // took a line and has not moved it yet
        double              press_x = 0.0;
        double              offset  = 0.0;   // of the pointer from the line
        double              reach   = 0.0;
    };
    std::optional<CursorDrag> cursor_drag_;
    CursorOverlay             cursor_overlay_;
    bool                      cursors_editing_ = false;
    bool                      cursor_placed_   = false;
    FigureCursors*            cursors_owned_by(const Figure* figure);
    void                      move_cursor_to(double screen_x, double screen_y, bool free, bool now);

    NearestPointResult           nearest_;
    Tooltip                      tooltip_;
    Crosshair                    crosshair_;
    CompareReadout               compare_;
    bool                         compare_drawn_      = false;
    bool                         compare_suppressed_ = false;
    bool                         hover_suppressed_   = false;
    bool                         spikes3d_enabled_   = true;
    bool                         spikes3d_drawn_     = false;
    DataMarkerManager            markers_;
    AnnotationManager            annotations_;
    std::function<std::string()> fit_key_;
    AnnotationPlace              edited_place_;   // of the annotation whose text is open

    std::optional<Annotation> dragged_before_;   // the annotation a drag started on
    size_t                    dragged_index_ = 0;

    RegionSelect         region_;
    RegionActionCallback region_action_;
    LegendInteraction    legend_;

    // Axis link manager for shared cursor
    AxisLinkManager* axis_link_mgr_ = nullptr;
    UndoManager*     undo_mgr_      = nullptr;
    AliveToken       alive_;
    FigureLookup     figure_lookup_;   // see set_figure_lookup()

    ui::ThemeManager* theme_mgr_ = nullptr;

    // Series selection / deselection callbacks
    SeriesSelectedCallback     on_series_selected_;
    SeriesSelectedCallback     on_series_rc_selected_;
    SeriesDeselectedCallback   on_series_deselected_;
    PointSelectedCallback      on_point_selected_;
    RectSeriesSelectedCallback on_rect_series_selected_;

    // Cached state for drawing
    CursorReadout last_cursor_;
    Figure*       last_figure_ = nullptr;
    // The figure active_axes_ and nearest_ belong to; differs from
    // last_figure_ while the pointer is over an inactive split pane.
    Figure*               pointer_figure_ = nullptr;
    LivePtr<Axes>         active_axes_    = nullptr;
    LivePtr<const Axes3D> active_axes3d_  = nullptr;
    Rect                  active_viewport_;
    // Double precision for x: limits can sit at epoch scale (~1.7e9).
    double xlim_min_ = 0.0, xlim_max_ = 1.0;
    double ylim_min_ = 0.0, ylim_max_ = 1.0;

    // Region selection: remember which axes the ROI was started in
    // so it stays in the correct subplot when the cursor moves.
    LivePtr<Axes> region_axes_                = nullptr;
    size_t        last_query_points_examined_ = 0;

    NearestSearch              search_;
    std::vector<ShapeVertices> shape_vertices_;   // kept for it
    bool                       search_pending_ = false;
    // For the measure tool and a dragged tip.
    NearestSearch tool_search_;
    bool          snap_pending_ = false;
    bool          tool_asked_   = false;   // since the last update()
    // The last result (search_.answers() of it), before anything else set nearest_.
    std::uint64_t      nearest_answer_ = 0;
    NearestPointResult nearest_result_;
    // Where nearest_ is shown for.
    float nearest_x_ = 0.0f;
    float nearest_y_ = 0.0f;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
