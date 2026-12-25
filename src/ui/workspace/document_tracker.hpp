#pragma once

// document_tracker.hpp — "has this window changed since it was saved?"
//
// A window's figures are fingerprinted (figure_fingerprint()) every frame.
// Changes the user makes are picked up by detect(); changes the program makes
// itself (on_frame animation callbacks, data streamed from a Python/IPC
// client, theme colours resolved while drawing) are folded into the saved
// baseline by absorb(), so a plot that only animates is never "modified".
// The frame loop brackets every program-driven region with detect() before
// and absorb() after it (see WindowRuntime::update()).

#include <cstdint>
#include <spectra/fwd.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spectra
{

// Hash of what a save would store and the user can edit: every property of the
// figure, its axes, annotations and series, and per series its data revision
// (Series::data_revision()), never the samples.  An undone change gives the
// value before it again.  View state (axis limits, camera; not
// the length of a live view) and the figure's size are not part of it.
uint64_t figure_fingerprint(const Figure& figure);

// The properties of one series, without its data revision.
uint64_t series_properties_fingerprint(const Series& series);

// Nothing is plotted or written in it: no series, title, axis label or note.
// Its settings alone (grid, subplots, ...) are not worth a question.
bool is_blank_figure(const Figure& figure);

// The fingerprint of every blank figure in a Snapshot, whose `structure` leaves
// them out: making, setting up or closing one is no change to save.  Data in it
// is, and so is emptying a figure that had some.
inline constexpr uint64_t k_blank_figure = 0;

class DocumentTracker
{
   public:
    struct Snapshot
    {
        std::vector<std::pair<FigureId, uint64_t>> figures;         // tab order
        uint64_t                                   structure = 0;   // tab set, order, titles

        // All figures are blank (or there is none).
        bool blank() const;
    };

    // Compares @p now with the baseline; parts that differ from their saved
    // state are modified (until mark_saved(), or until they match the saved
    // state again, e.g. after undo).  Returns true if anything changed.
    bool detect(const Snapshot& now);
    // Moves the baseline to @p now, so that detect() does not report what the
    // program changed.  Parts that are modified stay modified.
    void absorb(const Snapshot& now);
    // Everything in @p now is saved.
    void mark_saved(const Snapshot& now);
    // Marks the whole document modified (e.g. a change outside the fingerprint).
    void mark_modified() { forced_ = true; }

    bool is_modified() const;
    // True for every tracked figure after mark_modified().
    bool is_figure_modified(FigureId id) const;
    // True for the figures the last mark_saved() covered: those in the file.
    bool was_saved(FigureId id) const;
    // Number of modified figures (structure changes not counted).
    size_t modified_figure_count() const;

    // ─── Moving a figure to another window ───────────────────────────────
    // figure_fingerprint() does not depend on the window, so the state of a
    // figure moves along and undoing back to the saved state still clears it.
    struct Entry
    {
        uint64_t saved    = 0;   // as last saved (program changes absorbed)
        uint64_t baseline = 0;   // as last seen
        bool     modified = false;
        bool     added    = false;   // the user made it since the last save
        bool     unfiled  = false;   // moved here; no file of this window holds it
        bool     plotted  = false;   // first shown with a data file, which can be opened again

        bool unsaved() const
        {
            if (baseline == k_blank_figure)
                return modified && !plotted;
            return modified || added || unfiled;
        }
    };
    // Stops tracking a figure and returns its state (all clear if unknown).
    Entry take_figure(FigureId id);
    // Tracks a figure that came from another window; @p now is this window
    // with the figure in it.
    void put_figure(FigureId id, const Entry& entry, const Snapshot& now);
    // Figure @p id shows a data file and nothing else yet.
    void set_plotted(FigureId id, const Snapshot& now);
    // The figures in @p now are those of a file of their own: as first seen, or
    // changed since then.
    void set_filed(const Snapshot& now);
    // The file came along with figure @p id and holds no other figure here.
    void   set_saved_figure(FigureId id) { saved_ids_.assign(1, id); }
    size_t saved_figure_count() const { return saved_ids_.size(); }
    // mark_modified() is in effect.
    bool is_forced() const { return forced_; }

   private:
    std::unordered_map<FigureId, Entry> figures_;
    std::vector<FigureId>               saved_ids_;   // figures of the last mark_saved()
    Entry                               structure_;
    bool                                initialized_ = false;
    bool                                forced_      = false;
};

}   // namespace spectra
