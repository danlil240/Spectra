#pragma once

// Undoable "arranging" operations on series: add (paste, plot from the Data
// panel or the CSV picker), remove (cut, delete) and move between axes.
//
// Undo actions outlive the frame that pushed them, so nothing here keeps a
// pointer it dereferences blindly: an axes is named by its figure id plus its
// address and is looked up again (by address comparison only) before every
// use, and a series is used only while its owner still lists it.

#include <spectra/fwd.hpp>

#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ui/commands/series_clipboard.hpp"

namespace spectra
{

class UndoManager;

namespace ui
{
struct SelectionContext;
}

namespace series_ops
{

// An axes named by figure id and address.  resolve() returns the axes only
// while that figure is open and still owns an axes at that address.
struct AxesRef
{
    FigureId  figure = INVALID_FIGURE_ID;
    AxesBase* axes   = nullptr;
};

struct SeriesRef
{
    AxesRef owner;
    Series* series = nullptr;
};

// One logical series across undo steps.  Undoing a removal re-creates the
// series at a new address; every undo step that names the series shares this
// cell, so an older step ("Plot CSV columns") still finds the series after a
// newer one ("Cut series") was undone.
struct SeriesCell
{
    Series* live = nullptr;   // nullptr while the series is removed
};
using SeriesCells = std::unordered_map<const Series*, std::weak_ptr<SeriesCell>>;

// What the operations need from the application.
struct Host
{
    // Open figures of the window (their ids), and the figure of an id
    // (nullptr once closed).
    std::function<std::vector<FigureId>()> figure_ids;
    std::function<Figure*(FigureId)>       figure;
    // Removes `series` from `owner`.  The app defers this to the end of the
    // frame (on_frame callbacks may hold the series); tests remove at once.
    std::function<void(AxesBase* owner, Series* series)> remove;
    // Every series an operation takes out of an axes or puts into one, and
    // their undo and redo; a window attached to a backend sends these to it.
    // `removed`: `series` is about to leave `owner` (deleted, cut, moved
    // out, replaced, or an undo of its adding); the host may still hold it
    // until the end of the frame.  `added`: `series` was just put into
    // `owner` (pasted, plotted, moved in, a replacement, or an undo or redo
    // of its removal) with its node ID: the one it had, or 0 for a new
    // series, which the hook may give one.  `index` is its place among
    // `owner`'s series, not counting the series this step is removing.
    // `moved` marks both halves of a move between axes of one figure
    // (transfer_series() without copy, its undo and redo): the series keeps
    // its node ID.
    std::function<void(AxesBase& owner, Series& series, bool moved)>               removed;
    std::function<void(AxesBase& owner, Series& series, bool moved, size_t index)> added;
    UndoManager*                                                                   undo = nullptr;
    // Called when axes leave figure @p figure and are about to be destroyed
    // (a right axis left empty by y_axis_ops::move_to_side): nothing may keep
    // pointing at them (links, selection, data tips, the input handler).
    std::function<void(FigureId figure, AxesBase* axes)> axes_detached;
    // Live series -> its cell; shared by every copy of the host.
    std::shared_ptr<SeriesCells> cells = std::make_shared<SeriesCells>();
};

// The cell of a live series (shared by every undo step that names it): the
// one an earlier step made, or a new one.
std::shared_ptr<SeriesCell> cell_of(const Host& host, Series* series);

// True when `fig` owns an axes (2D, a 2D axes' twinx() twin, or 3D) at
// address `axes`.
bool figure_owns_axes(Figure& fig, const AxesBase* axes);
// True when `axes` lists a series at address `series`.
bool axes_owns_series(const AxesBase& axes, const Series* series);

// The axes behind `ref`, or nullptr when its figure is closed or no longer
// owns it.  Never dereferences ref.axes before finding it in the figure.
AxesBase* resolve(const Host& host, const AxesRef& ref);

// Find the open figure that owns `axes` (address comparison only).
AxesRef find_axes(const Host& host, const AxesBase* axes);

// True when a series of this type survives a snapshot / paste round trip
// (line and scatter, 2D and 3D; bars and histograms).  Other types are left
// where they are.
bool can_snapshot(const Series& series);

// The selected series that are still alive: every entry of the selection is
// checked against the open figures and its owner axes, stale entries (a
// series or axes removed since it was selected) are dropped.  Safe to call
// with a selection that holds dangling pointers.
std::vector<SeriesRef> live_selection(const Host& host, const ui::SelectionContext& sel);

// The visible series after @p current (before it with @p back) in the figure's
// plots, those of the right Y axis included, round and round.  Without a visible
// @p current, the first (last) one of the plot of @p start, else of the figure.
// nullptr when none is visible.
Series* next_series(Figure& fig, const Series* current, const AxesBase* start, bool back);

// Where a paste goes in `fig`: the axes of the selection, else the first of `then`
// the figure has, else its first axes.
AxesBase* paste_target(Figure&                          fig,
                       const ui::SelectionContext&      sel,
                       std::initializer_list<AxesBase*> then);

// The series drawn in the plot of `axes`, on its left and its right Y axis.
std::vector<const Series*> series_of_plot(const AxesBase& axes);

// The first palette slot none of `series` uses.
int unused_color_slot(const std::vector<const Series*>& series);

// Paste `snaps` into `target` as one undo step.  An empty target, or one
// whose view was auto-fitted, is fitted to the new data.  A series whose
// automatic colour or name the plot has already gets a free colour and a
// number ("a (2)").  Returns the new series (empty when the target is gone).
std::vector<Series*> add_series(const Host&                        host,
                                const AxesRef&                     target,
                                const std::vector<SeriesSnapshot>& snaps,
                                const std::string&                 description);

// Make series that were just created in `owner` (e.g. plotted from the Data
// panel) one undo step: undo removes them, redo puts them back.  Every one
// goes to Host::added; one of a type can_snapshot() refuses is not in the
// undo step.
void record_added(const Host&                 host,
                  const AxesRef&              owner,
                  const std::vector<Series*>& created,
                  const std::string&          description);

// Remove series as one undo step (undo restores them with their data and
// style), whatever their type.  A source view that was auto-fitted re-fits to
// what remains.  Returns the number removed; stale refs are skipped.
size_t remove_series(const Host&                   host,
                     const std::vector<SeriesRef>& series,
                     const std::string&            description);

// Shows / hides series of @p owner (@p change does it) as one undoable
// edit() of the figure that owns @p owner, keeping an auto-fitted 2D view
// fitted (ui::change_visibility_refit).  Without a figure or undo manager
// the change still runs.  True when a step was pushed.
bool change_visibility(const Host&                  host,
                       AxesBase*                    owner,
                       std::string                  label,
                       const std::function<void()>& change);

// The same for curves on several plots of figure @p fig: shows or hides all of
// @p series as one step.
bool set_visible(const Host&                 host,
                 Figure&                     fig,
                 const std::vector<Series*>& series,
                 bool                        visible,
                 std::string                 label);

// Replace series by new ones made from snapshots (Plot as > Scatter: the
// same data drawn another way), as one undo step.  Each new series takes the
// place of the one it replaces in its axes' list (legend order).  Returns the
// new series; stale refs and unsupported types are skipped.
struct Replacement
{
    SeriesRef      series;
    SeriesSnapshot with;
};
std::vector<Series*> replace_series(const Host&                     host,
                                    const std::vector<Replacement>& replacements,
                                    const std::string&              description);

// Move (`copy` false) or copy series into `target` as one undo step.  An automatic
// colour `target` has already is changed to a free one, and a copy is numbered as
// in add_series().
size_t transfer_series(const Host&                   host,
                       const std::vector<SeriesRef>& series,
                       const AxesRef&                target,
                       bool                          copy,
                       const std::string&            description);

// Move (`copy` false) or copy one 2D series into a new subplot added below
// the one it is on (subplot_ops add_subplot), as one undo step.  The new one
// shares the x axis of its source and has its x label, and its y label unless
// that names another series.  Undo puts the series back and takes the new
// subplot away again; redo restores both.
// Returns the new axes; nullptr for a stale ref, a 3D series or a figure
// with 3D axes.
Axes* transfer_to_new_subplot(const Host&        host,
                              const SeriesRef&   series,
                              bool               copy,
                              const std::string& description);

// Add a subplot below `near` in figure `figure` (subplot_ops add_subplot)
// and let `fill` put something in it, as one undo step whose undo also takes
// the subplot away again.  When `fill` returns false the subplot is removed
// at once.  Returns the new axes, or nullptr.
Axes* fill_new_subplot(const Host&                       host,
                       FigureId                          figure,
                       const Axes*                       near,
                       const std::string&                description,
                       const std::function<bool(Axes&)>& fill);

// Where a series can be moved or copied to: every axes of every open figure
// that plots the same dimension (2D into 2D, 3D into 3D), except its owner.
struct TransferTarget
{
    AxesRef ref;
    size_t  axes_index = 0;   // position among the figure's axes of that dimension
    size_t  axes_count = 1;   // how many such axes the figure has
};
std::vector<TransferTarget> transfer_targets(const Host& host, const SeriesRef& series);

// ImGui drag-and-drop payload of a legend entry dragged onto another plot.
inline constexpr const char* SERIES_DRAG_TYPE = "SPECTRA_SERIES";
struct SeriesDragPayload
{
    Series*   series = nullptr;
    AxesBase* owner  = nullptr;
};

// Per-axes series counts of every open figure; added_since() lists the
// series appended after the snapshot was taken (used around plot callbacks
// that create series themselves).
struct SeriesCounts
{
    std::vector<std::pair<AxesRef, size_t>> counts;
};
SeriesCounts           count_series(const Host& host);
std::vector<SeriesRef> added_since(const Host& host, const SeriesCounts& before);

// record_added() for everything added since `before`, grouped per axes into
// one undo step.  Returns the number of series recorded.
size_t record_added_since(const Host&         host,
                          const SeriesCounts& before,
                          const std::string&  description);

// Scope guard around code that creates series itself (CSV picker, Data
// panel): everything added while it lives becomes one undo step.
class AddedSeriesRecorder
{
   public:
    AddedSeriesRecorder(const Host& host, std::string description)
        : host_(host), description_(std::move(description)), before_(count_series(host))
    {
    }
    ~AddedSeriesRecorder() { record_added_since(host_, before_, description_); }
    AddedSeriesRecorder(const AddedSeriesRecorder&)            = delete;
    AddedSeriesRecorder& operator=(const AddedSeriesRecorder&) = delete;

   private:
    const Host&  host_;
    std::string  description_;
    SeriesCounts before_;
};

}   // namespace series_ops
}   // namespace spectra
