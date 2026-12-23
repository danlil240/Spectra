#pragma once

// A window's structure changes sent to the backend as operations by node ID
// (REQ_APPLY_OPS), and the backend's answers (STATE_OPS, RESP_ERR).
//
// The UI names every series its operations take out of an axes or put into
// one (series_ops::Host::removed / added), as they happen:
//  - a series leaves (delete, cut, moved out, replaced, an undo of a paste):
//    Remove, when the backend has it;
//  - a series comes in: a new one (paste, duplicate, plot, copy, moved in
//    from another figure) gets a node ID of this window's and a Create; one
//    this window removed comes back (undo, a replacement such as a plot-kind
//    change) with a Create; one moved between axes of its figure turns its
//    Remove of this step into a Move, which keeps its data in the backend.
// Axes structure and property edits are found, not named: bridge() compares
// each built figure with its shadow().  A changed 2D layout (subplots added,
// moved to other cells or taken away, twins made or released, and their
// undo) is one Layout op; new axes get node IDs of this window's.  Series on
// axes the layout drops leave first (Remove); series on its new axes that
// the backend does not have come after it (Create), and so do the ones it
// had on a dropped axes and the figure shows elsewhere.  Then a Set for
// every saved property that differs.  added() brings the layout up to date
// first, so a series moved into a new subplot follows its axes.
// What does not fit in one message, figures with 3D axes (their layout) and
// annotations the UI adds stay in this window, as before: the next rebuild
// from the cache drops them.
//
// The window changes its own figure at once and keeps that change until the
// backend answers.  Every STATE_OPS goes to the window's cache.  Its own
// answered ops are in the built figure already; another window's structure
// ops, or its own after a rebuild of the figure from the cache dropped them,
// the caller applies to the built figure as they are
// (agent/window_replica.hpp).  Property changes from elsewhere (others' Set
// ops, a client's properties) are applied in place by the caller, which
// moves the figure from the shadow before the change to the shadow after it:
// this window's unanswered edits stay on top.  Only a figure that cannot be
// brought there is built again from the cache, and so is one whose request
// the backend refused (its state).

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"

namespace spectra
{
class Figure;
class Series;
}   // namespace spectra

namespace spectra::agent
{

class WindowOps
{
   public:
    // The backend's id of this window: the top bits of the node IDs it gives
    // new series (doc::NODE_COUNTER_BITS).  0 (unset) or an id too large
    // for those bits: new series stay local.
    void set_client(ipc::WindowId self) { client_ = self; }

    // @p series of figure @p figure_id (IPC id), whose backend state is
    // @p cache, is leaving its axes.  Queues a Remove when the backend has
    // the series (its node ID is in cache's document) or will have it (a
    // Create this window queued or sent); a series only this window has
    // stays local.  Call before the series is destroyed.
    void removed(uint64_t figure_id, const Series& series, const ipc::FigureDocument* cache);

    // @p series was just put into its axes in @p figure, at place @p index
    // among them (not counting series this step removes); @p moved for a
    // move between axes of the figure (series_ops::Host::added).
    //  - node ID 0 (new): gets one of this window's, and a Create;
    //  - a Remove of it is queued (this step took it out): a Move when
    //    @p moved, else a Create after the Remove (a replacement);
    //  - this window removed it earlier and the backend has not created it
    //    again (an undo): a Create;
    //  - else nothing (the backend has it, or never will).
    // An op that cannot be made (no axes ID, too large) leaves the series
    // local and drops the queued Remove it pairs with, so the backend keeps
    // the series it replaces.  With the backend state @p cache, the figure's
    // axes layout goes first (layout()), so the series' axes may be new.
    void added(uint64_t                   figure_id,
               Figure&                    figure,
               Series&                    series,
               bool                       moved,
               size_t                     index,
               const ipc::FigureDocument* cache = nullptr);

    // The document figure @p figure_id shows as far as this window knows:
    // its backend state @p cache with the ops of this window's unanswered
    // requests (in the order sent; one that no longer applies is left out; of
    // one sent before the last rebuild() only its Set ops, which the caller
    // applies again to the rebuilt figure), then the queued ones.
    std::vector<uint8_t> shadow(uint64_t figure_id, const ipc::FigureDocument& cache) const;

    // shadow() as a document: with the samples when @p samples (the cache's
    // with the ops on them; else none), and without the ops queued since the
    // last mark() when @p marked_only (the document an undo step's own ops
    // apply to).
    ipc::FigureDocument shadow_document(uint64_t                   figure_id,
                                        const ipc::FigureDocument& cache,
                                        bool                       samples,
                                        bool                       marked_only) const;

    // Undo steps (agent/window_undo.hpp): the ops queued for figure
    // @p figure_id since the last mark(), in order; mark() gives the ops
    // queued so far to a step (or to none).  take() empties the queue and
    // the mark.
    std::vector<ipc::SeriesOp> unmarked(uint64_t figure_id) const;
    void                       mark() { marked_ = queued_.size(); }

    // Queues @p ops (an undo or redo of this window's, or a structure edit's
    // ops, applied to the figure by the caller) for figure @p figure_id as
    // they are, and marks them when @p marks (else they are unmarked() until
    // the next mark(), with the ops queued before them).
    void queue(uint64_t figure_id, std::span<const ipc::SeriesOp> ops, bool marks = true);

    // A node ID of this window's free in @p figure, or 0 (no usable client).
    uint64_t new_node_id(const Figure& figure);

    // Queues the ops that bring the shadow() to built figure @p figure: its
    // axes layout (layout()), then a Set for every saved property it shows
    // differently (ipc::property_ops()).  Call after the UI ran, before
    // take().  Returns the number of ops queued.
    size_t bridge(uint64_t figure_id, Figure& figure, const ipc::FigureDocument& cache);

    // Queues the Layout op that brings document @p base (a shadow()) to the
    // 2D axes of @p figure, with the series ops it needs (see the top of this
    // file); axes with node ID 0 get one of this window's first.  Nothing
    // when the layout is the same, the figure has 3D axes, or no node ID can
    // be given.  @p adding (a series added() handles) and series whose Remove
    // of this step is queued (their added() comes) are left to added().
    // Returns the number of ops queued.
    size_t layout(uint64_t                 figure_id,
                  Figure&                  figure,
                  std::span<const uint8_t> base,
                  const Series*            adding = nullptr);

    // The queued operations as requests, one per figure in the order the
    // figures were first named, each with its ops in order; the queue empties.
    // A Points op that names the points it overwrites goes in a request of
    // its own: a stream may have dropped them, and the refusal must not take
    // the user's other changes along.
    // Send each, then call sent() with its request id.
    std::vector<ipc::ReqApplyOpsPayload> take();
    void sent(ipc::RequestId request, const ipc::ReqApplyOpsPayload& payload);

    // What the built figure needs after a STATE_OPS (receive()).
    enum class Received
    {
        // Nothing but properties: the caller moves the built figure from the
        // shadow() before receive() to the one after it.  Also this window's
        // own answer, whose ops the figure shows already.
        InPlace,
        // Structure ops the built figure does not show (another window's, or
        // this window's from a request sent before the figure's last
        // rebuilt()): the caller applies them to it, then moves it to the
        // shadow() after (agent/window_replica.hpp).
        ApplyLive,
        // The cache did not take the ops (logged; the backend's mistake):
        // build the figure again from the cache.
        CacheFailed,
    };

    // A STATE_OPS for figure p.figure_id: applies it to @p cache (nullptr when
    // the window does not have the figure: nothing to do; the request is
    // answered all the same) and answers this window's request when
    // p.window_id is @p self.
    Received receive(const ipc::StateOpsPayload& p, ipc::WindowId self, ipc::FigureDocument* cache);

    // The window built its figures again from the cache (all of them, or
    // only figure @p figure_id): they no longer show the changes of the
    // requests not answered yet.
    void rebuilt();
    void rebuilt(uint64_t figure_id);

    // A RESP_ERR @p code for @p request: true when the request was one of
    // these and its figure (in @p figure when given) must be built again
    // from the cache (the series it removed are no longer this window's to
    // create again).  403 is a figure that takes no requests (drawn by its
    // app): its property edits stay in this window from now on (bridge()
    // skips it) and only a request that changed structure builds it again.
    bool refused(ipc::RequestId request, uint32_t code, uint64_t* figure = nullptr);

    // Figure @p figure_id takes no requests (refused with 403): its property
    // edits stay in this window.
    bool is_local(uint64_t figure_id) const { return local_figures_.contains(figure_id); }

    size_t queued() const { return queued_.size(); }
    size_t pending() const { return pending_.size(); }

   private:
    ipc::WindowId                                   client_  = 0;
    uint64_t                                        counter_ = 0;   // last given, low bits
    std::vector<std::pair<uint64_t, ipc::SeriesOp>> queued_;        // figure, op
    size_t                                          marked_ = 0;    // queued_[0, marked_) marked
    // Series this window deleted: an undo of one sends a Create.
    std::unordered_set<uint64_t> deleted_;
    // Figures the backend takes no requests for (refused with 403).
    std::unordered_set<uint64_t> local_figures_;
    // Requests not answered yet, by request id.
    struct Pending
    {
        uint64_t                   figure = 0;
        std::vector<uint64_t>      removed;         // its Remove ops' series
        std::vector<uint64_t>      created;         // its Create ops' series
        std::vector<ipc::SeriesOp> ops;             // all of them, for shadow()
        bool                       stale = false;   // a rebuilt() of its figure came after it
    };
    std::unordered_map<ipc::RequestId, Pending> pending_;
};

}   // namespace spectra::agent
