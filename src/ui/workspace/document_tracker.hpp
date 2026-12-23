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
// figure, its axes, annotations and series, and per series its identity and
// data generation (Series::change_generation()), never the samples.  View
// state (axis limits, camera) and the figure's size are not part of it.
uint64_t figure_fingerprint(const Figure& figure);

// The properties of one series, without its identity and data generation.
uint64_t series_properties_fingerprint(const Series& series);

class DocumentTracker
{
   public:
    struct Snapshot
    {
        std::vector<std::pair<FigureId, uint64_t>> figures;         // tab order
        uint64_t                                   structure = 0;   // tab set, order, titles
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

   private:
    struct Entry
    {
        uint64_t saved    = 0;   // as last saved (program changes absorbed)
        uint64_t baseline = 0;   // as last seen
        bool     modified = false;
    };
    std::unordered_map<FigureId, Entry> figures_;
    std::vector<FigureId>               saved_ids_;
    Entry                               structure_;
    bool                                initialized_ = false;
    bool                                forced_      = false;
};

}   // namespace spectra
