#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <algorithm>
    #include <chrono>
    #include <cstddef>
    #include <cstdint>
    #include <functional>
    #include <optional>
    #include <spectra/color.hpp>
    #include <spectra/figure.hpp>
    #include <spectra/series.hpp>
    #include <span>
    #include <string>
    #include <unordered_map>
    #include <utility>
    #include <vector>

    #include "core/legend_layout.hpp"
    #include "core/live_objects.hpp"
    #include "legend_solo.hpp"

struct ImFont;
struct ImVec2;

namespace spectra::ui
{
class ThemeManager;
struct ThemeColors;
}   // namespace spectra::ui

namespace spectra
{
namespace limits
{
class Monitor;
}

// Per-series animation state for legend interaction.
struct LegendSeriesState
{
    float opacity        = 1.0f;   // Current animated opacity (0=hidden, 1=visible)
    float target_opacity = 1.0f;   // Target opacity for animation
    bool  user_visible   = true;   // User-toggled visibility state
};

// Legend interaction: click-to-toggle series visibility with animated opacity,
// drag-to-reposition the legend box.
class LegendInteraction
{
   public:
    LegendInteraction() = default;

    // Set fonts for legend rendering
    void set_fonts(ImFont* body, ImFont* icon);

    // ─── Per-frame update ───────────────────────────────────────────────

    // Update animation states. Call once per frame.
    void update(float dt, Figure& figure);

    // ─── Drawing ────────────────────────────────────────────────────────

    // Draw the interactive legend overlay for the given axes.
    // figure_id disambiguates state across figures in split mode.
    // Returns true if the legend consumed a mouse event this frame.
    bool draw(AxesBase&           axes,
              const Rect&         viewport,
              size_t              axes_index,
              const LegendConfig& config,
              uintptr_t           figure_id,
              const FigureStyle*  figure_style = nullptr);

    // Drop all per-(figure, axes) state of a destroyed figure (drag offsets,
    // Best-corner hysteresis, overflow cells) and return its legend ImGui
    // window names to the pool for reuse.
    void forget_figure(uintptr_t figure_id);

    // Offset the user dragged the legend of (figure, axes) by; false (and
    // zeros) when it was never moved.  Saved with the figure.
    bool drag_offset(uintptr_t figure_id, size_t axes_index, float& dx, float& dy) const;
    void set_drag_offset(uintptr_t figure_id, size_t axes_index, float dx, float dy);

    // The corner the automatic legend of (figure, axes) is drawn in; None before
    // it was drawn.
    LegendPosition best_corner(uintptr_t figure_id, size_t axes_index) const;

    // Number of distinct legend ImGui windows ever named (pool size); bounded
    // by the number of legends visible at once, not by figures ever created.
    size_t legend_window_pool_size() const { return next_window_slot_; }

    // ImGui window name of the legend of (figure, axes) ("##legend_<slot>"),
    // or "" when that legend has not been drawn since the figure was forgotten.
    std::string window_name(uintptr_t figure_id, size_t axes_index) const;

    // ─── Queries ────────────────────────────────────────────────────────

    // A row is still fading after the last update(), or the time a legend stays in
    // its corner is over and it is due to look for a better one.
    bool animating() const
    {
        return rows_fading_ || (corner_due_ && std::chrono::steady_clock::now() >= *corner_due_);
    }

    // Series whose legend row the pointer was over at the last draw (its
    // instance ID, 0 when none).  Its axes' other visible series are dimmed
    // by the renderer while it is hovered (dimmed_series()).
    std::uint64_t              hovered_series_id() const { return hovered_series_id_; }
    std::vector<const Series*> dimmed_series(const Figure& figure) const;

    // Double-click solo state (double-click a row: only that series; again:
    // restore).
    LegendSolo&       solo() { return solo_; }
    const LegendSolo& solo() const { return solo_; }

    // ─── Selection ──────────────────────────────────────────────────────

    // Series selected on the canvas; their rows are drawn highlighted (a
    // tinted row and an accent bar at its left edge).  Set before draw().
    void set_selected_series(std::vector<const Series*> selected)
    {
        selected_series_ = std::move(selected);
    }
    bool is_selected(const Series* s) const
    {
        return std::find(selected_series_.begin(), selected_series_.end(), s)
               != selected_series_.end();
    }
    // Fill of a selected row and its left accent bar, from the theme.
    static Color selected_row_fill(const ui::ThemeColors& tc);
    static Color selected_row_bar(const ui::ThemeColors& tc);

    // ─── Right-click on a row ───────────────────────────────────────────

    // The legend row right-clicked since the last call (series == nullptr when
    // none).  Reading it clears it.  A request recorded in an earlier frame is
    // dropped once the series or axes it names is gone.  The legend never acts
    // on the click itself: the owner decides what a right-click on an entry
    // opens.
    struct ContextRequest
    {
        LivePtr<Series>   series = nullptr;
        LivePtr<AxesBase> axes   = nullptr;   // axes whose legend holds the row
    };
    // Marks the entries of series that went beyond their limits.  Null: none.
    void set_limit_monitor(const limits::Monitor* monitor) { limits_ = monitor; }

    ContextRequest take_context_request()
    {
        const ContextRequest r = context_request_;
        context_request_       = {};
        if ((r.series.id() == 0 || r.series.get() != nullptr)
            && (r.axes.id() == 0 || r.axes.get() != nullptr))
            return r;
        return {};
    }

    // ─── Configuration ──────────────────────────────────────────────────

    // Enable/disable legend dragging
    void set_draggable(bool d) { draggable_ = d; }
    bool draggable() const { return draggable_; }

    // Enable/disable click-to-toggle
    void set_toggleable(bool t) { toggleable_ = t; }
    bool toggleable() const { return toggleable_; }

    // Animation duration for opacity transitions (seconds)
    void  set_toggle_duration(float d) { toggle_duration_ = d; }
    float toggle_duration() const { return toggle_duration_; }

    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }

    // How a visibility change from the legend is made (a click shows / hides,
    // a double-click solos): the owner makes it one undoable edit.  Unset: the
    // change runs with ui::change_visibility_refit only.
    using VisibilityEdit =
        std::function<void(AxesBase* axes, std::string label, const std::function<void()>& change)>;
    // @p take_back undoes the last one, unless something else was edited since, and
    // returns whether it did: a double-click takes the edit of its first click back.
    void set_visibility_edit(VisibilityEdit fn, std::function<bool()> take_back = {})
    {
        visibility_edit_ = std::move(fn);
        take_back_edit_  = std::move(take_back);
    }

    // Ctrl+click on a row (Cmd on macOS): the owner selects its series alone, or with Shift
    // (@p add) adds it to the selection or takes it out.  Unset: a click like any other.
    using SelectSeries = std::function<void(AxesBase& axes, Series& series, bool add)>;
    void set_select_series(SelectSeries fn) { select_series_ = std::move(fn); }

    // A legend the user moved, once: the drag ended since the last call.  The
    // offsets are what drag_offset() was and is.  `pulled_in`: it was dragged out
    // of its strip beside the plot into it, and @p after counts from the plot's
    // top left corner; the owner makes that the position of the legend.
    struct Move
    {
        size_t axes_index = 0;
        float  from_dx = 0.0f, from_dy = 0.0f;
        float  to_dx = 0.0f, to_dy = 0.0f;
        bool   pulled_in = false;
    };
    std::optional<Move> take_move(uintptr_t figure_id)
    {
        if (!move_ || move_figure_ != figure_id)
            return std::nullopt;
        return std::exchange(move_, std::nullopt);
    }

    // ─── "+N more" cell (summarised legends) ────────────────────────────

    // State of the "+N more" cell drawn by the last draw() of a legend, for
    // hit-testing and tests.  Hovering the cell lists the hidden entries (with
    // colour keys); clicking it opens the full legend popup, whose rows toggle
    // series visibility like the legend's own rows.  The mouse wheel over
    // the legend scrolls the run of entries the box shows (`first`).
    struct OverflowCell
    {
        Rect        cell;                 // screen pixels
        int         shown  = 0;           // entries drawn in the legend box
        int         hidden = 0;           // entries summarised by the cell
        int         first  = 0;           // first entry drawn (mouse-wheel scroll offset)
        std::string text;                 // what the cell reads ("+24 more", up/down counts)
        std::string tooltip_first;        // first hidden label listed by the hover tooltip
        bool        hovered    = false;   // tooltip shown this frame
        bool        popup_open = false;   // full legend popup shown this frame
        int         popup_rows = 0;       // rows submitted to the popup list
        Rect        popup_list;           // screen rect of the popup's (scrolling) list
    };
    // nullptr when that legend has no "+N more" cell.
    const OverflowCell* overflow_cell(uintptr_t figure_id, size_t axes_index) const
    {
        auto it = overflow_cells_.find(make_offset_key(figure_id, axes_index));
        return it != overflow_cells_.end() ? &it->second : nullptr;
    }

   private:
    // Get or create state for a series (keyed by its instance ID)
    LegendSeriesState& get_state(const Series* s);

    // Per-axes legend position offset (from default position)
    struct LegendOffset
    {
        float dx = 0.0f;
        float dy = 0.0f;
    };

    // Composite key: (figure_id, axes_index) to prevent cross-figure state leaks
    using OffsetKey = uint64_t;
    static OffsetKey make_offset_key(uintptr_t fig_id, size_t ax_idx)
    {
        return (static_cast<uint64_t>(fig_id) << 16) ^ static_cast<uint64_t>(ax_idx);
    }
    LegendOffset& get_offset(uintptr_t figure_id, size_t axes_index);

    // Shared look of one legend row (legend box and full legend popup).
    struct RowStyle
    {
        ImFont*                font       = nullptr;
        float                  font_size  = 0.0f;
        float                  row_height = 0.0f;
        float                  label_w    = 0.0f;   // label budget before ellipsizing
        Color                  ink;                 // label colour
        const ui::ThemeColors* colors = nullptr;
    };
    // Swatch + gap (+ visibility eye) width in front of / after a row's label.
    float row_reserved_width() const;
    // One clickable entry row (swatch, label, eye) at screen position @p pos,
    // @p width wide.  Clicking toggles the series.  Returns true if clicked.
    bool draw_entry_row(Series&         s,
                        const ImVec2&   pos,
                        float           width,
                        const RowStyle& style,
                        const char*     id);
    // The "+N more" cell at @p pos, its hover tooltip and the full legend
    // popup it opens.  Returns true if it consumed a click.
    bool draw_overflow_cell(std::span<Series* const> entries,
                            int                      first,
                            int                      shown,
                            const ImVec2&            pos,
                            float                    width,
                            const RowStyle&          style,
                            const Rect&              legend_box,
                            uint64_t                 key);
    // Flip a series' visibility through the legend (animated dimming).
    void toggle_series(Series& s);

    // Series state keyed by Series::instance_id() (never reused); entries of
    // removed series are pruned by update()'s GC once the map grows.
    std::unordered_map<std::uint64_t, LegendSeriesState> series_states_;

    // Per-(figure, axes) drag offset
    std::unordered_map<OffsetKey, LegendOffset> legend_offsets_;

    // Last corner chosen for LegendPosition::Best, per (figure, axes) — gives
    // the auto-placement hysteresis so the legend doesn't jitter.
    std::unordered_map<OffsetKey, LegendPosition> best_corner_;
    // When that corner last changed (ImGui time), for the move rate limit.
    std::unordered_map<OffsetKey, double> best_corner_moved_at_;
    // What that corner was decided from (legend_layout::best_corner_inputs).
    std::unordered_map<OffsetKey, uint64_t> best_corner_inputs_;
    // When the first legend held by the rate limit may move.
    std::optional<std::chrono::steady_clock::time_point>        corner_due_;
    std::unordered_map<OffsetKey, legend_layout::StreamingData> streaming_;

    // "+N more" cell per (figure, axes), as drawn by the last draw().
    std::unordered_map<OffsetKey, OverflowCell> overflow_cells_;

    // Mouse-wheel scroll offset (in entries) of a summarised legend, per
    // (figure, axes); see legend_layout::scroll_offset.
    std::unordered_map<OffsetKey, float> scroll_offsets_;
    // Legend ImGui window name slot per (figure, axes).  ImGui never frees a
    // window, so naming windows by figure address leaked one per figure ever
    // shown; slots of forgotten figures are reused instead.
    struct WindowSlot
    {
        uintptr_t figure_id = 0;
        size_t    slot      = 0;
    };
    std::unordered_map<OffsetKey, WindowSlot> window_slots_;
    std::vector<size_t>                       free_window_slots_;
    size_t                                    next_window_slot_ = 0;
    // Returns the window slot of (figure, axes); `fresh` is set when the slot
    // was just (re)assigned, so stale ImGui window state must be reset.
    size_t window_slot(uintptr_t figure_id, size_t axes_index, bool& fresh);

    // Hover emphasis and double-click solo (series instance IDs; the axes
    // pointers live for one draw call only).
    std::uint64_t              hovered_this_frame_id_ = 0;   // set while drawing rows
    std::uint64_t              hovered_series_id_     = 0;   // last complete frame
    std::uint64_t              last_toggled_id_   = 0;   // first click of a possible double-click
    std::uint64_t              suppress_click_id_ = 0;   // second release of a double-click
    AxesBase*                  drawing_axes_      = nullptr;   // axes of the legend being drawn
    LegendSolo                 solo_;
    ContextRequest             context_request_;
    const limits::Monitor*     limits_ = nullptr;
    VisibilityEdit             visibility_edit_;
    std::function<bool()>      take_back_edit_;
    SelectSeries               select_series_;
    bool                       rows_fading_  = false;
    bool                       elide_middle_ = false;   // its names start alike
    std::vector<const Series*> selected_series_;

    // Drag state
    bool   dragging_        = false;
    float  drag_start_mx_   = 0.0f;
    float  drag_start_my_   = 0.0f;
    float  drag_start_x_    = 0.0f;   // corner of the card
    float  drag_start_y_    = 0.0f;
    float  drag_start_ox_   = 0.0f;
    float  drag_start_oy_   = 0.0f;
    size_t drag_axes_index_ = 0;
    // The dragged card left its strip: it is drawn in the plot, where it lands.
    bool                pulled_in_ = false;
    std::optional<Move> move_;
    uintptr_t           move_figure_ = 0;
    // The legend a drag belongs to: armed by a press on that legend, for as
    // long as that press lasts (ImGuiIO::MouseClickedTime identifies it).
    // Without it any press anywhere dragged the last pressed (or first)
    // legend from a stale start point (X1).
    bool      drag_armed_      = false;
    uintptr_t drag_figure_     = 0;
    double    drag_press_time_ = 0.0;

    // Fonts
    ImFont* font_body_ = nullptr;
    ImFont* font_icon_ = nullptr;

    // Configuration
    bool  draggable_       = true;
    bool  toggleable_      = true;
    float ui_scale_        = 1.0f;   // text scale of the axes being drawn
    float toggle_duration_ = 0.2f;

    ui::ThemeManager* theme_mgr_ = nullptr;
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
