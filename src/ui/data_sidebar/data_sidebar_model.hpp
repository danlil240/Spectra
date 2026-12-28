// data_sidebar_model.hpp — headless state of the Data sidebar.
//
// Holds the registered DataProviders, a snapshot of their sources, the search
// query, expansion and selection state, and flattens all of it into the list
// of visible rows the sidebar draws.  Keyboard navigation (up / down / left /
// right / enter) and the "plot field" action live here so they can be tested
// without ImGui.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <spectra/fwd.hpp>

#include "core/live_objects.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/data_sidebar/data_provider.hpp"

namespace spectra::ui::data_sidebar
{

// Generic drag payload for fields whose provider has no native drop target.
inline constexpr const char* DATA_FIELD_DRAG_TYPE = "SPECTRA_DATA_FIELD";

// A drag of several fields has one of these for each, one after the other.
struct DataFieldDragPayload
{
    uint32_t provider_index = 0;
    uint32_t reserved       = 0;
    uint64_t source_key     = 0;
    uint64_t field_key      = 0;
};

// A field over another one of the same source, and the payload of such a drag.
struct XyFields
{
    uint64_t provider_index = 0;
    uint64_t source_key     = 0;
    uint64_t x              = 0;
    uint64_t y              = 0;
};
inline constexpr const char* XY_FIELDS_DRAG_TYPE = "SPECTRA_XY_FIELDS";

// Case-insensitive match of a search query against a field: every
// whitespace-separated term must occur in "source/group/name".  An empty query
// matches everything.
bool field_matches_query(std::string_view source_name,
                         const DataField& field,
                         std::string_view query);

enum class RowKind
{
    Provider,
    Source,
    Group,
    Field,
    Empty,   // placeholder under a provider without sources (shows its hint)
};

struct DataRow
{
    RowKind     kind     = RowKind::Field;
    int         depth    = 0;
    size_t      provider = 0;
    size_t      source   = 0;   // index into sources(provider)
    size_t      field    = 0;   // Field: index into fields; Group: first field
    std::string id;             // stable identity (expansion / selection)
    std::string label;
    std::string detail;
    size_t      count    = 0;   // containers: (matching) fields beneath
    bool        expanded = false;
};

// The status line ("Plotted temp_c (50000 rows)") is a short-lived notice
// (QA S2-17): it shows at full strength for STATUS_HOLD_S seconds (an error
// for STATUS_ERROR_HOLD_S), then fades out over STATUS_FADE_S.  Its row
// stays reserved, so the tree below does not move.
inline constexpr double STATUS_HOLD_S       = 4.0;
inline constexpr double STATUS_ERROR_HOLD_S = 8.0;
inline constexpr double STATUS_FADE_S       = 1.0;
inline float            status_alpha(double age_s, bool error)
{
    const double hold = error ? STATUS_ERROR_HOLD_S : STATUS_HOLD_S;
    if (age_s <= hold)
        return 1.0f;
    if (age_s >= hold + STATUS_FADE_S)
        return 0.0f;
    return static_cast<float>(1.0 - (age_s - hold) / STATUS_FADE_S);
}

class DataSidebarModel
{
   public:
    using TargetFn = std::function<PlotTarget()>;

    DataSidebarModel()                                   = default;
    ~DataSidebarModel()                                  = default;
    DataSidebarModel(const DataSidebarModel&)            = delete;
    DataSidebarModel& operator=(const DataSidebarModel&) = delete;

    // ─── Providers ───────────────────────────────────────────────────────

    DataProvider* add_provider(std::unique_ptr<DataProvider> provider);
    // Removes and destroys @p provider with its rows (and the selection when
    // it was one of them).  False when it is not one of this model's.
    bool          remove_provider(DataProvider* provider);
    size_t        provider_count() const { return providers_.size(); }
    DataProvider* provider(size_t index) const;
    DataProvider* find_provider(std::string_view id) const;

    // Where Plot / double-click / Enter put a field (the active plot).
    void set_target_provider(TargetFn fn) { target_fn_ = std::move(fn); }

    // Context menu "Plot in New Subplot / New Figure" (QA S2-16).  The host
    // makes the new subplot or figure, calls `plot` with it and wraps the
    // whole as one undo step; without a placer those items are not offered.
    enum class PlotPlace
    {
        NewSubplot,
        NewFigure,
    };
    using PlotFn  = std::function<PlotResult(const PlotTarget&)>;
    using PlaceFn = std::function<PlotResult(PlotPlace, const PlotFn& plot)>;
    void set_placer(PlaceFn fn) { place_fn_ = std::move(fn); }
    bool has_placer() const { return static_cast<bool>(place_fn_); }
    // Runs `plot` with the new subplot or figure (needs a placer).
    PlotResult plot_in(PlotPlace place, const PlotFn& plot);
    // Plot field row `row` into a new subplot or figure.
    PlotResult plot_row_in(size_t row, PlotPlace place);
    // For the placer: the plot the fields were dropped on, whose figure gets the new
    // subplot.  Without axes the active figure does.
    const PlotTarget& place_near() const { return place_near_; }
    // The field of the row and those of the same name of the other sources, in one plot.
    PlotResult plot_same_fields(size_t row, PlotPlace place);

    // Re-list every provider's sources and rebuild the rows.
    void                           refresh();
    const std::vector<DataSource>& sources(size_t provider) const;

    // ─── Search ──────────────────────────────────────────────────────────

    void               set_query(std::string query);
    const std::string& query() const { return query_; }
    bool               filtering() const;
    // Fields matching the query (all fields when not filtering).
    size_t match_count() const { return match_count_; }
    size_t field_count() const { return field_count_; }
    size_t source_count() const { return source_count_; }

    // ─── Rows ────────────────────────────────────────────────────────────

    const std::vector<DataRow>& rows() const { return rows_; }
    // Containers default to expanded (providers, sources) or collapsed
    // (groups).  While filtering every container is shown expanded.
    void set_expanded(const std::string& row_id, bool expanded);
    void toggle_expanded(size_t row);

    // ─── Selection / keyboard ────────────────────────────────────────────

    // Index into rows(), -1 for none.
    int  selected() const { return selected_; }
    void select(size_t row);
    void clear_selection();
    // Move by `delta` rows (clamped), skipping placeholder rows.
    void move_selection(int delta);
    // Right: expand, or step into the first child.  Left: collapse, or step
    // to the parent.
    void expand_selected();
    void collapse_selected();
    // Enter: plot a field, toggle a container.
    PlotResult activate_selected();

    // ── Several fields ───────────────────────────────────────────────────
    // Ctrl, Shift and Ctrl+A select more fields next to selected(), which stays the
    // row the keys move.  select() goes back to one.  Fields that cannot be plotted
    // are left out, and one that is not shown any more is not selected either.

    // Ctrl+click: take field row `row` in, or out again.
    void toggle_field(size_t row);
    // Shift+click: the fields from the row last clicked to `row`, `add` to the ones
    // selected before or instead of them.
    void extend_selection_to(size_t row, bool add = false);
    // Shift+Up / Down: the same with the field `delta` fields further.
    void extend_selection(int delta);
    // Ctrl+A: the fields shown of the file of selected().  False when none is shown.
    bool select_file_fields();
    bool is_selected(size_t row) const;
    // The field rows selected, from the top; empty with a container selected.
    std::vector<size_t> selected_fields() const;
    size_t              selected_field_count() const;

    // ─── Actions ─────────────────────────────────────────────────────────

    // Plot a field row into the target from the TargetFn (or `target`).
    PlotResult plot_row(size_t row);
    PlotResult plot_row(size_t row, const PlotTarget& target);
    PlotResult plot_field(size_t            provider,
                          uint64_t          source_key,
                          uint64_t          field_key,
                          const PlotTarget& target);
    // Host hooks around every plot_field(): `before` runs first, `after`
    // with the result.  The app uses them to make the plotted series one
    // undo step (ui/commands/series_ops.hpp).
    void set_plot_observer(std::function<void()>                  before,
                           std::function<void(const PlotResult&)> after)
    {
        before_plot_ = std::move(before);
        after_plot_  = std::move(after);
    }
    // Field menu "Plot as" (S2-38): plot the field, then draw the new series
    // as `kind` through the host's converter (which returns the new series,
    // or null with the reason; the line then stays).
    using PlotAsConverter =
        std::function<Series*(Axes* target, Series* line, PlotKind kind, std::string* why)>;
    void       set_plot_as_converter(PlotAsConverter fn) { plot_as_ = std::move(fn); }
    bool       can_plot_as() const { return static_cast<bool>(plot_as_); }
    PlotResult plot_row_as(size_t row, PlotKind kind);
    // Plot a dropped generic payload into `target`.
    PlotResult plot_payload(const DataFieldDragPayload& payload, const PlotTarget& target);

    // ── Several fields at once ───────────────────────────────────────────
    // Each is one undo step (set_undo_group()) and one status message.  When some of
    // the fields cannot be plotted the others are, and the message says why.
    using Fields = std::vector<DataFieldDragPayload>;
    Fields     fields_of(const std::vector<size_t>& rows) const;
    PlotResult plot_fields(const Fields& fields, const PlotTarget& target);
    PlotResult plot_fields_as(const Fields& fields, const PlotTarget& target, PlotKind kind);
    // All of them in one new subplot or figure (needs a placer).
    PlotResult plot_fields_in(const Fields& fields, PlotPlace place);
    // Whether they can go to a new subplot (a placer, DataProvider::plots_at_once()).
    bool can_plot_in_new_subplot(const Fields& fields) const;
    // Each in a new subplot of its own, in the figure of `near` (the active figure when
    // it has no axes).
    static constexpr size_t MAX_NEW_SUBPLOTS = 24;
    PlotResult              plot_fields_apart(const Fields& fields, const PlotTarget& near = {});

    // ── One field over another ───────────────────────────────────────────
    // The two selected fields, x the one selected first.  None when there are not two, or
    // their source cannot do it (DataProvider::can_plot_xy()).
    std::optional<XyFields> selected_xy() const;
    // "lat vs lon", with the topics when they are of two.
    std::string xy_text(const XyFields& fields) const;
    // In `target`, or in a new subplot of its figure when that has curves over the time.
    PlotResult plot_xy(const XyFields& fields, const PlotTarget& target);

    // Plot the ones that are not plotted; when all of them are, remove them.
    PlotResult toggle_fields(const Fields& fields);
    // Remove the ones that are plotted.
    PlotResult remove_fields(const Fields& fields);
    size_t     plotted_count(const Fields& fields) const;
    // Runs `change` as one undo step called `label`.
    using UndoGroupFn =
        std::function<void(const std::string& label, const std::function<void()>& change)>;
    void set_undo_group(UndoGroupFn fn) { undo_group_ = std::move(fn); }

    // ── Plotted fields ───────────────────────────────────────────────────
    // The sidebar marks the fields it plotted with their series colour, and
    // activating such a field again removes that series.  Both need the host:
    // `alive` says whether a series still exists (the user may have deleted
    // it), `remove` deletes one.  Without the hooks nothing is tracked.
    using SeriesAliveFn  = std::function<bool(const Series*)>;
    using SeriesRemoveFn = std::function<void(AxesBase* owner, Series* series)>;
    void set_series_hooks(SeriesAliveFn alive, SeriesRemoveFn remove);
    // Where a series is: its figure and its Series::node_id() in it.
    struct SeriesPlace
    {
        FigureId figure                               = INVALID_FIGURE_ID;
        uint64_t node                                 = 0;
        bool     operator==(const SeriesPlace&) const = default;
    };
    // Optional: only the curves of the figure on screen are marked and removed.  `shown` is
    // that figure, `place` says where a series is, and `at` gives the series (and its axes) at
    // a place: undo brings a removed one back as another object at the same place.
    using ShownFigureFn = std::function<FigureId()>;
    using SeriesPlaceFn = std::function<SeriesPlace(const Series*)>;
    using SeriesAtFn    = std::function<std::pair<AxesBase*, Series*>(const SeriesPlace&)>;
    void set_figure_hooks(ShownFigureFn shown, SeriesPlaceFn place, SeriesAtFn at);
    // Optional: the series (and its axes) on the current plot that carries
    // data binding `binding`, {nullptr, nullptr} when none.  With it a field
    // plotted another way (the CSV Column Picker) is marked and toggled like
    // one the sidebar plotted (DataProvider::field_binding()).
    using SeriesFindFn = std::function<std::pair<AxesBase*, Series*>(const std::string& binding)>;
    void set_series_finder(SeriesFindFn find) { series_find_ = std::move(find); }
    // The series this sidebar last plotted for a field in the figure on screen, null when
    // none is left there.  Call drop_dead_series() first (refresh() does).
    const Series* plotted_series(size_t provider, uint64_t source_key, uint64_t field_key) const;
    const Series* plotted_series(size_t row) const;
    void          drop_dead_series();
    // Track the series the finder knows for fields not tracked yet (refresh()
    // does this for every field).
    void adopt_found_series();
    // Plot the field of `row`, or remove its series when it is plotted.
    PlotResult toggle_row(size_t row);

    // Payload for dragging a field row: the provider's native one, else a
    // DATA_FIELD_DRAG_TYPE DataFieldDragPayload.  Empty for other rows.
    DragPayload drag_payload(size_t row) const;
    // The same for several fields: always DATA_FIELD_DRAG_TYPE.
    static DragPayload drag_payload(const Fields& fields);

    PlotTarget current_target() const { return target_fn_ ? target_fn_() : PlotTarget{}; }

    // Last action's message.  status_serial() changes with every
    // set_status(), so the panel can time how long the message has shown.
    const std::string& status() const { return status_; }
    bool               status_is_error() const { return status_error_; }
    uint64_t           status_serial() const { return status_serial_; }
    void               set_status(std::string message, bool error);

   private:
    void rebuild_rows();
    bool is_expanded(const std::string& id, bool default_expanded) const;
    void select_first_field();
    void set_lead(size_t row);
    // One field is no selection of several.
    void drop_single_mark();
    // Fields that can be plotted, the only ones a selection of several has.
    bool   can_mark(size_t row) const;
    size_t row_of(const std::string& id) const;   // rows_.size() when not shown

    std::vector<std::unique_ptr<DataProvider>> providers_;
    std::function<void()>                      before_plot_;
    std::function<void(const PlotResult&)>     after_plot_;
    PlotAsConverter                            plot_as_;
    PlotKind                                   plot_as_kind_ = PlotKind::Line;
    std::vector<std::vector<DataSource>>       sources_;
    TargetFn                                   target_fn_;
    PlaceFn                                    place_fn_;
    PlotTarget                                 place_near_;
    UndoGroupFn                                undo_group_;

    std::string                           query_;
    std::unordered_map<std::string, bool> expanded_;
    std::vector<DataRow>                  rows_;
    int                                   selected_ = -1;
    std::string                           selected_id_;
    // Row ids of the selected fields when there are several, selected_id_ among them.
    std::unordered_set<std::string> marked_;
    std::string                     anchor_id_;   // where Shift+click starts

    size_t match_count_  = 0;
    size_t field_count_  = 0;
    size_t source_count_ = 0;

    std::string status_;
    bool        status_error_  = false;
    uint64_t    status_serial_ = 0;

    struct Plotted
    {
        size_t            provider   = 0;
        uint64_t          source_key = 0;
        uint64_t          field_key  = 0;
        LivePtr<Series>   series;
        LivePtr<AxesBase> owner;
        SeriesPlace       place;
        uint64_t          leaving = 0;   // instance_id() of the series being removed
    };
    // Also the series that are gone and may come back with undo (`place`): the newest ones.
    static constexpr size_t KEEP_AWAY = 64;
    std::vector<Plotted>    plotted_;
    SeriesAliveFn           series_alive_;
    SeriesRemoveFn          series_remove_;
    SeriesFindFn            series_find_;
    ShownFigureFn           shown_figure_;
    SeriesPlaceFn           series_place_;
    SeriesAtFn              series_at_;

    // `p` has a curve, in the figure on screen.
    bool is_shown(const Plotted& p) const;
    bool is_tracked(const Series* series) const;
    // Asks the host to take the curve of a field off the plot; false when it has none.
    bool remove_plotted(size_t provider, uint64_t source_key, uint64_t field_key);
    // Runs `plot` for each field, as one step, with one message.
    PlotResult plot_each(const Fields&                                                 fields,
                         const std::function<PlotResult(const DataFieldDragPayload&)>& plot);
    void       as_one_step(const std::string& label, const std::function<void()>& change) const;
    void       adopt_found_series(size_t provider, uint64_t source_key, uint64_t field_key);
};

}   // namespace spectra::ui::data_sidebar
