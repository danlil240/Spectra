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
// StructureHooks tell the window which ones, so that it drops what points
// into them (and only that).  A series taken out also reaches its axes'
// series-removed callback (the renderer, data tips, the inspector), as a
// local delete does.
//
// src/agent/main.cpp and the tests' window harnesses use these, so that they
// take the backend's messages the same way.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <spectra/fwd.hpp>

#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"

namespace spectra
{
class Axes;
class Figure;
class FigureRegistry;
class Series;
struct UndoAction;
}   // namespace spectra

namespace spectra::agent
{

class WindowOps;

// What ops took out of a built figure.
struct Gone
{
    // The series no longer in it (a Remove, a Move to another axes, which
    // makes the series again, the series of the axes below), by the address
    // they had: keys to drop, never to read (most are destroyed already).
    std::vector<const Series*> series;
    // The axes a Layout took out: alive while the hook runs, destroyed after.
    std::vector<AxesBase*> axes;

    bool empty() const { return series.empty() && axes.empty(); }
};

struct StructureHooks
{
    // Ops took series or axes out of built figure @p figure (IPC id
    // @p figure_id): drop what points into them.  Not called when nothing
    // went.
    std::function<void(uint64_t figure_id, Figure& figure, const Gone& gone)> took_out;
};

// A callback undo step (UndoAction::by_ops false) may hold pointers into a
// figure's axes and series: true when it goes with @p figure losing some.
// It stays only when all its owners are other figures (@p other_figure true
// for a figure of the window's other than @p figure); a step of no owner
// or a plugin's cannot be told apart, and goes.  Steps made of ops stay.
bool goes_with(const UndoAction&                       action,
               const Figure&                           figure,
               const std::function<bool(const void*)>& other_figure);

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
// again.  @p hooks (may be null) hear what the ops took out of @p live.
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

struct ListChange
{
    std::vector<FigureId> added;   // built now, in list order
    std::vector<FigureId> gone;    // no longer in the list: the caller unregisters them
};

// Brings the window's figures to the backend's @p list.  @p ids and @p built
// are the window's figures, at the same positions: the registry's ID and the
// IPC id (0: registered empty, without a usable document).  A listed figure
// that is built stays the object it is; one of @p again, and one that is new,
// comes from @p build (nullptr: registered empty).  Figures of the registry
// that are not in @p ids (made in the window) are left alone.
ListChange follow_list(
    FigureRegistry&                                                                     registry,
    std::span<const ipc::SnapshotFigureState>                                           list,
    std::span<const uint64_t>                                                           again,
    const std::function<std::unique_ptr<Figure>(const ipc::SnapshotFigureState& snap)>& build,
    std::vector<FigureId>&                                                              ids,
    std::vector<uint64_t>&                                                              built);

}   // namespace spectra::agent
