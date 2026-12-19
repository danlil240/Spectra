#pragma once

// A window's structure changes sent to the backend as operations by node ID
// (REQ_APPLY_OPS), and the backend's answers (STATE_OPS, RESP_ERR).
//
// Phase 2a step 2 sends two changes, both named by the UI as they happen:
//  - the user deleted a series (delete, cut: series_ops::remove_series(),
//    the inspector's row buttons): Remove;
//  - an undo created such a series again, with its node ID: Create.
// Everything else the user changes (paste, move, plot kind, properties)
// stays in this window, as before: the next rebuild from the cache drops it.
//
// The window changes its own figure at once and keeps that change until the
// backend answers.  Every STATE_OPS goes to the window's cache.  The built
// figure is not changed in place (the UI holds pointers into it): its own
// ops are there already; another window's ops, or its own after a rebuild
// from the cache dropped them, build it again.  A refused request also
// builds it again from the cache, the backend's state.

#include <cstdint>
#include <optional>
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
    // The user deleted @p series of figure @p figure_id (IPC id), whose
    // backend state is @p cache.  Queues a Remove when the backend has the
    // series (its node ID is in cache's document) or will have it (a Create
    // this window queued or sent); a series only this window has (pasted,
    // ID 0) stays local.  Call before the series is destroyed.
    void deleted(uint64_t figure_id, const Series& series, const ipc::FigureDocument* cache);

    // An undo created @p series of @p figure again, with its node ID.  Queues
    // a Create (ipc::create_op_for()) when this window deleted that series
    // and the backend has not created it again since.
    void restored(uint64_t figure_id, const Figure& figure, const Series& series);

    // The queued operations as requests, one per figure in the order the
    // figures were first named, each with its ops in order; the queue empties.
    // Send each, then call sent() with its request id.
    std::vector<ipc::ReqApplyOpsPayload> take();
    void sent(ipc::RequestId request, const ipc::ReqApplyOpsPayload& payload);

    // A STATE_OPS for figure p.figure_id: applies it to @p cache (nullptr when
    // the window does not have the figure: nothing to do; the request is
    // answered all the same) and answers this window's request when
    // p.window_id is @p self.  True when the figures must be built again from
    // the cache: the ops came from another window or from a request sent
    // before the last rebuild(), or the cache did not take them (logged; the
    // backend's mistake).
    bool receive(const ipc::StateOpsPayload& p, ipc::WindowId self, ipc::FigureDocument* cache);

    // The window built its figures again from the cache: they no longer show
    // the changes of the requests not answered yet.
    void rebuilt();

    // A RESP_ERR for @p request: true when the request was one of these (the
    // figures must be built again from the cache; the series it removed are
    // no longer this window's to create again).
    bool refused(ipc::RequestId request);

    size_t queued() const { return queued_.size(); }
    size_t pending() const { return pending_.size(); }

   private:
    std::vector<std::pair<uint64_t, ipc::SeriesOp>> queued_;   // figure, op
    // Series this window deleted: an undo of one sends a Create.
    std::unordered_set<uint64_t> deleted_;
    // Requests not answered yet, by request id.
    struct Pending
    {
        uint64_t              figure = 0;
        std::vector<uint64_t> removed;         // its Remove ops' series
        std::vector<uint64_t> created;         // its Create ops' series
        bool                  stale = false;   // a rebuild() came after it
    };
    std::unordered_map<ipc::RequestId, Pending> pending_;
};

}   // namespace spectra::agent
