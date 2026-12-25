#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <functional>
    #include <spectra/axes.hpp>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <vector>

    #include "core/live_objects.hpp"
    #include "ui/commands/doc_edit.hpp"
    #include "ui/commands/plot_kind.hpp"
    #include "ui/data/series_statistics.hpp"
    #include "ui/input/selection_context.hpp"
    #include "ui/overlay/inspector_undo.hpp"
    #include "ui/viewmodel/figure_view_model.hpp"

struct ImFont;

namespace spectra
{
class CommandRegistry;
class InputHandler;
class PluginManager;
class UndoManager;
}   // namespace spectra

namespace spectra::ui
{

class ToastQueue;

class Inspector
{
   public:
    Inspector() = default;

    void                    set_context(const SelectionContext& ctx);
    const SelectionContext& context() const { return ctx_; }

    // Set the active FigureViewModel (for sub-ViewModel access)
    void             set_figure_view_model(FigureViewModel* vm) { figure_vm_ = vm; }
    FigureViewModel* figure_view_model() const { return figure_vm_; }

    // Draw the inspector content within the given rect.
    // Call between ImGui::Begin/End of the inspector window.
    void draw(Figure& figure);

    // Call once per frame after the panels: when draw() did not run this
    // frame (the inspector hidden mid-drag, or showing the data editor), an
    // edit still open is recorded now that its widget is gone.
    void end_frame(Figure& figure);

    // Set fonts (called once after font loading)
    void set_fonts(ImFont* body, ImFont* heading, ImFont* title);

    // Series clipboard (not owned)
    void             set_series_clipboard(SeriesClipboard* sc) { clipboard_ = sc; }
    SeriesClipboard* series_clipboard() const { return clipboard_; }

    // Deferred series removal callback (set by ImGuiIntegration)
    using DeferRemovalFn = std::function<void(AxesBase*, Series*)>;
    void set_defer_series_removal(DeferRemovalFn fn) { defer_removal_ = std::move(fn); }
    // The user deleted a series with a row button (series_ops::Host::removed;
    // never `moved`).  The `added` hook is no longer called: undo makes the
    // series again by node ID through the undo manager's hook.
    using SeriesRemovedFn = std::function<void(AxesBase&, Series&, bool moved)>;
    using SeriesAddedFn   = std::function<void(AxesBase&, Series&, bool moved, size_t index)>;
    void set_series_structure_hooks(SeriesRemovedFn removed, SeriesAddedFn added)
    {
        on_series_deleted_  = std::move(removed);
        on_series_restored_ = std::move(added);
    }
    // The Paste button: the clipboard into @p target as one undo step
    // (series_ops::add_series()).  Unset, it pastes without undo.
    void set_paste_series(std::function<void(AxesBase& target)> fn)
    {
        paste_series_ = std::move(fn);
    }

    // Add a dashed reference line to @p ax at y = @p value (horizontal) or
    // x = @p value, undoable (one step by node ID) when an undo manager is set
    // and the inspector has drawn a figure.  The REFERENCE LINES section's
    // "+ Horizontal" / "+ Vertical" buttons.
    Series& add_reference_line(Axes& ax, bool horizontal, double value);

    // Undo history for property edits (not owned; may be null).
    void         set_undo_manager(UndoManager* um) { undo_mgr_ = um; }
    UndoManager* undo_manager() const { return undo_mgr_; }
    // How a new figure looks (Settings > Plot Defaults), applied on top of the
    // built-in style by "Reset to Defaults".
    void set_new_figure_style(std::function<void(Figure&)> fn)
    {
        new_figure_style_ = std::move(fn);
    }
    // Command registry (not owned): the Style picker runs style.<name> so the
    // change is undoable like the palette command.
    void set_command_registry(CommandRegistry* cr) { command_registry_ = cr; }

    // Toasts for edits that need a word of explanation (log scale hiding
    // non-positive points).  Not owned; may be null.
    void set_toast_queue(ToastQueue* toasts) { toasts_ = toasts; }
    // Figures alive right now: undo steps of inspector edits resolve their
    // target through it, so a step is a no-op once its series / axes / figure
    // is gone.  Without it the figure being drawn is searched.
    void                 set_live_figures(LiveFiguresFn fn) { live_figures_ = std::move(fn); }
    const LiveFiguresFn& live_figures() const { return live_figures_; }
    // Input handler (not owned): lets 3D camera controls keep auto_ortho in sync.
    void set_input_handler(InputHandler* ih) { input_handler_ = ih; }

    // Axis range edited in the X / Y AXIS "Range" fields: @p ax already has
    // its new limits, @p old_x / @p old_y are the previous ones.  Calls of one
    // continuous edit (a drag) share @p edit_key.  ImGuiIntegration records
    // it in the view history and moves linked axes along.
    using AxesLimitsEditFn = std::function<
        void(Axes& ax, AxisLimits old_x, AxisLimits old_y, const std::string& edit_key)>;
    void set_on_axes_limits_edited(AxesLimitsEditFn fn) { on_limits_edited_ = std::move(fn); }

    // "Y Axis" field (Left / Right) of a 2D series in the Series tab: moves
    // @p s from @p owner to the other side (ImGuiIntegration, undoable).
    using SeriesYAxisFn = std::function<void(AxesBase* owner, Series& s, bool right)>;
    void set_on_series_y_axis(SeriesYAxisFn fn) { on_series_y_axis_ = std::move(fn); }
    // Series > Type switch (Line / Scatter / Bar, S2-38): ImGuiIntegration
    // replaces the series as one undo step.  Called after the frame's edits
    // are committed, so the replaced series' last frame is not an edit.
    using PlotAsFn = std::function<void(Series&, PlotKind)>;
    void set_plot_as_fn(PlotAsFn fn) { plot_as_fn_ = std::move(fn); }
    bool has_plot_as_fn() const { return static_cast<bool>(plot_as_fn_); }

   private:
    void draw_figure_properties(Figure& fig);
    void draw_legend_basics(LegendConfig& leg);
    // Legend show / position in the Axes tab (the legend is per figure).
    void draw_axes_legend_section(Figure& fig);
    bool draw_style_picker(Figure& fig);   // true when a style was applied
    void draw_axes_properties(Axes& ax, int index);
    void draw_axes3d_properties(Axes3D& ax, int index);

    // Axes picker shown above the Axes properties when the figure has several
    // axes (2D and 3D); changes ctx_ to the picked axes.
    void draw_axes_picker(Figure& fig);
    void draw_series_properties(Series& s, int index);
    void draw_series_type_field(Series& s);
    void draw_histogram_bins_field(HistogramSeries& hist);
    void draw_series_statistics(const Series& s);
    void draw_series_sparkline(const Series& s);

    // Draw axes-level statistics (aggregate across all series)
    void draw_axes_statistics(const Axes& ax);

    // Draw reference lines management (list + delete)
    void draw_reference_lines(Axes& ax);

    // Draw the series browser (list all series for quick selection)
    void draw_series_browser(Figure& fig);

    // Axis style fields (grid, ticks, text sizes / colours), with one undo
    // step per edit (a whole drag or colour-picker interaction).
    void draw_axis_style_fields(AxesBase& ax);

    // Runs @p change as one undoable edit() of the figure being drawn
    // (ui/commands/doc_edit.hpp); without one, only runs it.
    void edit_drawn(std::string label, const std::function<void()>& change);

    SelectionContext ctx_;
    FigureViewModel* figure_vm_ = nullptr;
    UndoManager*     undo_mgr_  = nullptr;

    // Axis style edit in progress: the style before its first change, pushed
    // as one undo step once no widget is active any more.
    struct AxisStyleEdit
    {
        LivePtr<AxesBase> axes = nullptr;
        AxisStyle         before;
        bool              open = false;
    };
    AxisStyleEdit axis_style_edit_;

    // Property edits in progress (see inspector_undo.hpp): the state before
    // the first change of an interaction, pushed as one undo step by
    // commit_pending_edits() once no widget is active.
    struct SeriesEdit
    {
        bool             open   = false;
        LivePtr<Series>  series = nullptr;   // resolved again by id before use
        std::uint64_t    id     = 0;
        SeriesStyleState before;
    };
    struct AxesEdit
    {
        bool           open = false;
        LivePtr<Axes>  axes = nullptr;
        AxesPropsState before;
    };
    struct FigureEdit
    {
        bool             open   = false;
        std::uint64_t    figure = 0;   // Figure::instance_id()
        FigurePropsState before;
    };
    SeriesEdit series_edit_;
    AxesEdit   axes_edit_;
    FigureEdit figure_edit_;
    // A property write of the figure being drawn with no hand-written before
    // state (3D axes, 3D / colormap / material series fields): the document is
    // encoded at the gesture's first write and recorded with record_edit() by
    // commit_pending_edits() once no widget is active.
    struct DocGesture
    {
        bool                 open   = false;
        std::uint64_t        figure = 0;   // Figure::instance_id()
        std::vector<uint8_t> before;
        std::string          label;
        PropKeys             touched;   // what the gesture's own writes changed
    };
    DocGesture    doc_edit_;
    bool          drawn_this_frame_ = false;   // draw() ran since the last end_frame()
    LiveFiguresFn live_figures_;
    // Series whose properties were shown last; still shown after a deselect.
    std::uint64_t last_series_id_ = 0;
    ToastQueue*   toasts_         = nullptr;

    // Type switch picked this frame: series instance id and the new kind.
    PlotAsFn      plot_as_fn_{};
    std::uint64_t plot_as_series_id_ = 0;
    PlotKind      plot_as_kind_      = PlotKind::Line;

    // Set by a series-list Cut / Delete: the row below moved under the
    // pointer, so its buttons ignore clicks until the pointer moves.
    bool  removal_guard_   = false;
    float removal_guard_x_ = 0.0f;
    float removal_guard_y_ = 0.0f;
    // Open an edit when the target's state changed while its widgets were drawn.
    void track_series_edit(Series& s, const SeriesStyleState& before);
    void track_axes_edit(Axes& ax, const AxesPropsState& before);
    void track_figure_edit(Figure& fig, const FigurePropsState& before);
    void doc_write(const char* label, const std::function<void()>& write);
    void commit_pending_edits(Figure& drawn);
    // "Scale" combo (Linear / Log) of the X AXIS / Y AXIS sections.
    void                           draw_scale_field(Axes& ax, bool x_axis);
    SeriesClipboard*               clipboard_        = nullptr;
    CommandRegistry*               command_registry_ = nullptr;
    InputHandler*                  input_handler_    = nullptr;
    DeferRemovalFn                 defer_removal_;
    SeriesRemovedFn                on_series_deleted_;
    SeriesAddedFn                  on_series_restored_;
    std::function<void(AxesBase&)> paste_series_;
    AxesLimitsEditFn               on_limits_edited_;
    std::function<void(Figure&)>   new_figure_style_;
    SeriesYAxisFn                  on_series_y_axis_;
    Figure*                        drawn_figure_ = nullptr;   // the figure draw() is drawing
    void                           draw_series_y_axis_field(Series& s);
    // RIGHT Y AXIS section of a 2D axes with a twinx() twin.
    void draw_right_y_axis_section(Axes& host);

    // Value field of the REFERENCE LINES section's add row.
    double ref_line_value_ = 0.0;

    // Axis range edit in progress (one key per drag / typed edit).
    bool     xlim_edit_active_   = false;
    bool     ylim_edit_active_   = false;
    bool     y2lim_edit_active_  = false;
    uint64_t limits_edit_serial_ = 0;

    // Collapsible section states
    bool sec_appearance_ = true;
    bool sec_plot_style_ = true;
    bool sec_margins_    = true;
    bool sec_legend_     = true;
    bool sec_axis_x_     = true;
    bool sec_axis_y_     = true;
    bool sec_axis_y2_    = true;
    bool sec_axis_z_     = true;
    bool sec_lighting_   = true;
    bool sec_camera_     = true;
    bool sec_grid_       = true;
    bool sec_style_      = true;
    bool sec_stats_      = true;
    bool sec_preview_    = true;   // Sparkline preview
    bool sec_axes_stats_ = true;   // Per-axes aggregate stats
    bool sec_ref_lines_  = true;   // Reference lines management
    bool sec_bars_       = true;   // Bar mode (axes with bar series)

    // Drag-reorder state (deferred to avoid mid-iteration mutation)
    struct PendingMove
    {
        LivePtr<AxesBase> axes = nullptr;
        int               from = -1;
        int               to   = -1;
    };
    PendingMove pending_move_;

    // Cached series statistics keyed by (series instance_id, change_generation)
    // so large series aren't copied and sorted every frame.
    struct CachedSeriesStats
    {
        uint64_t series_id   = 0;
        uint64_t generation  = 0;
        size_t   count       = 0;
        size_t   x_finite    = 0;
        size_t   y_finite    = 0;
        size_t   y_nonfinite = 0;
        double   xmin        = 0.0;
        double   xmax        = 0.0;
        double   x_mean      = 0.0;
        double   ymin        = 0.0;
        double   ymax        = 0.0;
        double   y_mean      = 0.0;
        double   y_median    = 0.0;
        double   y_std       = 0.0;
        double   y_rms       = 0.0;
        double   p05         = 0.0;
        double   p25         = 0.0;
        double   p75         = 0.0;
        double   p95         = 0.0;
    };
    CachedSeriesStats cached_series_stats_;

    // Samples of the Preview curve, kept the same way.
    struct CachedSparkline
    {
        uint64_t           series_id  = 0;
        uint64_t           generation = 0;
        std::vector<float> samples;
    };
    CachedSparkline cached_sparkline_;

    // Smallest distance between the bars whose Bar Width is shown.
    struct BarSpacing
    {
        uint64_t series_id  = 0;
        uint64_t generation = 0;
        float    spacing    = 1.0f;
    };
    BarSpacing bar_spacing_;

    AxesExtentCache axes_extent_;

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
    ImFont* font_title_   = nullptr;
};

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
