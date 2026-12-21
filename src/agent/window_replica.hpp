#pragma once

// A spectra-window's figures are live replicas of the backend's: what the
// backend sends (STATE_OPS, documents) is applied to the built figures where
// they are, and a figure that cannot take a change is built again from the
// window's cache on its own; the others stay as they are (their pan, zoom,
// selection, data tips and undo steps).
//
// The window holds for each figure the backend's state (its cache) and the
// built figure, which shows the cache with this window's unanswered changes
// on top (WindowOps::shadow()).  A change moves the built figure from the
// shadow before it to the shadow after it:
//  - property changes in place (ipc::update_figure());
//  - structure ops it does not show yet (another window's) as they are
//    (ipc::apply_ops(), OpsMode::Lenient), then the properties;
//  - a whole document of the structure it shows, in place, with its samples.
// The figure is checked against the shadow after (its axes and series by node
// ID, owner and place); one that does not match is built again from the
// cache: build_again().
//
// Ops that take series or axes out of a built figure destroy them: the
// StructureHooks let the window drop what points into them first.  A series
// taken out also reaches its axes' series-removed callback (the renderer,
// data tips, the inspector), as a local delete does.
//
// src/agent/main.cpp and the tests' window harnesses use these, so that they
// take the backend's messages the same way.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"

namespace spectra
{
class Figure;
}   // namespace spectra

namespace spectra::agent
{

class WindowOps;

struct StructureHooks
{
    // Ops that take series (Remove, Move) or axes (Layout: @p layout true)
    // out of built figure @p figure of IPC id @p figure_id are about to
    // reach it: drop what points into what they may destroy.
    std::function<void(uint64_t figure_id, Figure& figure, bool layout)> before;
    // They did (or some of them did, when one failed).
    std::function<void(uint64_t figure_id, Figure& figure, bool layout)> after;
};

// True when @p figure has the axes and series of FigureDoc @p doc: the same
// grid, the axes in document order with the same node IDs, cells and twins,
// the series with the same node IDs on the same axes in the same order.  No
// node ID is given (the figure is not captured).
bool figure_shows(const Figure& figure, std::span<const uint8_t> doc);

// Applies @p ops to built figure @p live (IPC id @p figure_id), which shows
// document @p before, so that it shows @p after (before with the ops, in the
// window's order): the ops as they are, then the properties that differ.
// False when it does not get there (the ops do not apply to @p before or
// @p live, or the result is not @p after's structure): build the figure
// again.  @p hooks (may be null) run around ops that take series or axes out.
bool apply_live(Figure&                        live,
                uint64_t                       figure_id,
                std::span<const ipc::SeriesOp> ops,
                std::span<const uint8_t>       before,
                std::span<const uint8_t>       after,
                const StructureHooks*          hooks = nullptr);

// A STATE_OPS for figure p.figure_id: into its @p cache (nullptr: the window
// has none) through ops.receive(), and into its built figure @p live
// (nullptr: not built) as WindowOps::Received says.  True when the figure
// must be built again from the cache.
bool receive_ops(WindowOps&                  ops,
                 const ipc::StateOpsPayload& p,
                 ipc::WindowId               self,
                 ipc::FigureDocument*        cache,
                 Figure*                     live,
                 const StructureHooks*       hooks = nullptr);

struct DocumentTaken
{
    bool rebuild  = false;   // build the figure again from the cache
    bool map_fits = true;    // a kept-samples document's series map fit (else logged)
};

// A document event for figure e.document.figure_id into its @p cache and,
// where it can, its built figure @p live (nullptr: not built).  @p cached is
// false when the window had no cache of the figure (the caller made @p cache
// empty for a Full; other events then do nothing).  New properties move the
// figure from its shadow before to its shadow after (@p ops: this window's
// unanswered edits stay on top; nullptr: none); a Full document of the
// structure the figure shows updates it in place, with all its samples.
DocumentTaken take_document(ipc::FigureDocument&           cache,
                            bool                           cached,
                            ipc::DocumentReceiver::Event&& e,
                            Figure*                        live,
                            const WindowOps*               ops);

// Figure @p figure_id built again from its @p cache, with this window's
// unanswered property edits on top (after ops.rebuilt(figure_id), which
// leaves the structure changes of its unanswered requests to their answers).
// nullptr when the cache does not build (logged; @p ops unchanged).  The
// caller puts it in place of the old figure and drops what pointed into
// that one.
std::unique_ptr<Figure> build_again(uint64_t                   figure_id,
                                    const ipc::FigureDocument& cache,
                                    WindowOps&                 ops);

}   // namespace spectra::agent
