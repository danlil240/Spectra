#pragma once

// View history: the Back / Forward list of view states of a figure.
//
// Every completed view change (drag pan, a wheel-zoom burst, box zoom,
// auto-fit / home, keyboard pan / zoom, axis-range edits in the Inspector)
// is one entry holding the limits of every axes it moved (the axes and its
// linked peers) before and after.  3D camera moves (orbit, pan, zoom, view
// presets and the view cube, fit) are entries too, holding the camera and
// the three ranges of the 3D axes.  Back restores an entry's "before" state,
// Forward re-applies its "after" state, and a new change drops the entries
// ahead of the cursor, like a browser history.
//
// Relation to Ctrl+Z: InputHandler also puts the entries on the undo stack,
// consecutive ones (nothing else pushed, undone or redone in between) as one
// step: Ctrl+Z returns to the view from before that run of navigation, even
// after Back / Forward inside it, and the next Ctrl+Z undoes the edit before
// it; Ctrl+Y re-applies the run's last view.  The cursor is kept in step.
// Back / Forward walk the entries one at a time: they are navigation, not
// edits, and push nothing onto the undo stack.

#include <chrono>
#include <cstddef>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/camera.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/live_objects.hpp"

namespace spectra
{

// Limits of one 2D axes, or (axes3d set, axes nullptr) the camera and
// ranges of one 3D axes.
struct AxesView
{
    LivePtr<Axes> axes{};
    AxisLimits    x{};
    AxisLimits    y{};

    LivePtr<Axes3D> axes3d{};
    AxisLimits      z{};
    Camera          camera{};
    // InputHandler's automatic-orthographic mark (a preset view that returns
    // to perspective on orbit).
    bool auto_ortho = false;

    // 2D: how the limits came about.  Restoring an automatic dimension leaves
    // it automatic (it goes on scaling to new data; x / y are what it showed),
    // and a live plot that followed its newest data follows again.
    bool auto_x    = false;
    bool auto_y    = false;
    bool following = false;
    // Axes::keep_y_fitted(): y is where that puts it.
    bool keep_y = false;
    // In another figure than the step, and changed by it.
    bool elsewhere = false;
};

// The view of @p ax now.
AxesView axes_view_of(Axes& ax);

// Limits of a set of axes (no duplicates).
using ViewState = std::vector<AxesView>;

// The entry for @p ax, or nullptr.
const AxesView* find_axes_view(const ViewState& state, const Axes* ax);
const AxesView* find_axes3d_view(const ViewState& state, const Axes3D* ax);

// What Home returns a 2D axes to: the view it started with.
struct HomeView
{
    AxisLimits x, y;
    // It started automatic (x / y are what it showed), or following live data.
    bool auto_x    = false;
    bool auto_y    = false;
    bool following = false;
};

// Fit @p ax to its data at once (an axis that runs backwards stays so), or give
// it @p home back; returns its view.
AxesView fit_view(Axes& ax, const HomeView* home = nullptr);

// Set (or add) @p ax's limits in @p state, as fixed ones.
void set_axes_view(ViewState& state, Axes* ax, AxisLimits x, AxisLimits y);

// True when @p ax is one of @p fig's 2D axes or the twinx() twin (right Y
// axis) of one.  Compares addresses only.
bool figure_has_2d_axes(const Figure& fig, const Axes* ax);

// True when both states hold the same axes with identical limits.
bool same_view(const ViewState& a, const ViewState& b);

// Set (or add) a 2D view in @p state.
void set_axes_view(ViewState& state, const AxesView& view);

// Give the 2D axes of @p state their limits, automatic or fixed as they were.
// The caller has checked that they are alive.
void restore_2d_views(const ViewState& state);

// Both Y axes of a plot (twinx) just got their ranges from @p state: the left
// one's change must not move the right one again (Axes::sync_twin_y).
void mark_twins_synced(const ViewState& state);

// Set every axes of @p state that still belongs to @p fig to its limits, and
// every 3D axes to its camera and ranges (stale pointers of removed axes are
// skipped).  Returns the count applied.
size_t apply_view_state(Figure& fig, const ViewState& state);

struct ViewHistoryEntry
{
    std::string                           label;
    ViewState                             before;
    ViewState                             after;
    std::string                           coalesce_key;
    std::chrono::steady_clock::time_point updated{};
};

class ViewHistory
{
   public:
    using Clock                         = std::chrono::steady_clock;
    static constexpr size_t MAX_ENTRIES = 100;

    struct PushResult
    {
        std::shared_ptr<ViewHistoryEntry> entry;   // nullptr: nothing changed
        bool                              coalesced = false;
    };

    // Record a change from @p before to @p after.  A change that moves
    // nothing is dropped.  With a non-empty @p coalesce_key equal to the
    // newest entry's (and the cursor at the end), the change is merged into
    // that entry instead: its "before" stays, its "after" becomes @p after.
    // A positive @p coalesce_window limits merging to changes that follow
    // the previous one within that time (a wheel burst); zero merges for as
    // long as the key matches (one Inspector drag).
    PushResult push(std::string       label,
                    ViewState         before,
                    ViewState         after,
                    std::string       coalesce_key    = {},
                    Clock::duration   coalesce_window = Clock::duration::zero(),
                    Clock::time_point now             = Clock::now());

    bool can_back() const { return cursor_ > 0; }
    bool can_forward() const { return cursor_ < entries_.size(); }

    // Step back / forward; returns the state to apply, or nullptr at an end.
    const ViewState* back();
    const ViewState* forward();

    // Undo / redo of @p entry from the undo stack: returns the state to apply
    // and moves the cursor across the entry when it is the adjacent one.
    const ViewState& undo_entry(const std::shared_ptr<ViewHistoryEntry>& entry);
    const ViewState& redo_entry(const std::shared_ptr<ViewHistoryEntry>& entry);

    // Undo / redo of @p run, consecutive entries pushed as one undo step.
    // Both return the states to apply, one after the other: an entry holds only
    // the axes it changed.  Undo moves the cursor before the run's first entry;
    // nothing to apply when it is already there or older (Ctrl+Z never moves
    // the view forward).  Redo moves it just after the run's last entry.
    using EntryRun = std::vector<std::shared_ptr<ViewHistoryEntry>>;
    std::vector<const ViewState*> undo_run(const EntryRun& run);
    std::vector<const ViewState*> redo_run(const EntryRun& run);

    // Labels of the entries Back / Forward would cross ("" at an end).
    std::string back_label() const;
    std::string forward_label() const;

    // Stop the newest entry from absorbing further changes (something else
    // happened since it was recorded).
    void seal_last()
    {
        if (!entries_.empty())
            entries_.back()->coalesce_key.clear();
    }

    // Newest entry (nullptr when empty).
    std::shared_ptr<ViewHistoryEntry> last_entry() const
    {
        return entries_.empty() ? nullptr : entries_.back();
    }

    size_t size() const { return entries_.size(); }
    size_t cursor() const { return cursor_; }
    void   clear();

   private:
    std::vector<std::shared_ptr<ViewHistoryEntry>> entries_;
    size_t                                         cursor_ = 0;   // entries applied
};

// One ViewHistory per figure, owned by the window's InputHandler.
class ViewHistoryStore
{
   public:
    // History of @p fig, created on first use.
    std::shared_ptr<ViewHistory> history(const Figure* fig);
    // History of @p fig, or nullptr when it has none yet.
    ViewHistory* find(const Figure* fig) const;
    // The figure whose history @p h is, or nullptr when it has none (the
    // figure is gone).
    const Figure* figure_of(const ViewHistory* h) const;
    // Drop @p fig's history (the figure is being destroyed).
    void   forget(const Figure* fig);
    void   clear() { histories_.clear(); }
    size_t size() const { return histories_.size(); }

   private:
    std::unordered_map<const Figure*, std::shared_ptr<ViewHistory>> histories_;
};

}   // namespace spectra
