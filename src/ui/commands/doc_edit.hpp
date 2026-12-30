#pragma once

// One entry point for a property edit of a figure, in either process: an
// edit is a transaction of Set ops by node ID, and its undo step holds their
// inverse, never callbacks a caller wrote.
//
// edit() captures the figure's document, runs the change and finds it as Set
// ops (ipc::property_ops() against the document before).  Only the change's
// own properties are in them: what changed before the edit without a push
// (auto-zoom, a drag) is not, so its undo leaves that alone.  The step is
// made by the UndoManager's edit hook, which the process installs:
//  - the in-process app (OpsUndo, ui/commands/ops_undo.hpp): the step flips
//    the ops on the figure by its FigureId;
//  - a window process (agent::WindowUndo): the ops are queued for the
//    backend at once (the bridge does not find them again), and the step
//    flips them there as ops;
//  - no hook, or a figure the hook does not know (headless use, tests): the
//    step flips the ops on the figure by pointer, as the callbacks it
//    replaces did; the figure must outlive the step.
//
// `change` writes document properties of nodes that exist, on the UI thread
// that owns the figure: no structure, no samples, no state outside the
// document (that is not undone).  A structure change in it is a programming
// error: it is logged, and the step holds only the property changes of the
// nodes that were there before (nothing is pushed when they do not invert).
//
// Series or axes added, removed or moved, a changed series type and edited
// samples go through edit_structure() below instead.
//
// A gesture (a drag, a colour picker) is one edit: the caller puts the
// property back where the gesture started and calls edit() once at its end
// with a change that sets the final value.  Groups (UndoManager::begin_group)
// work as for any push.

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ipc/message.hpp"

namespace spectra
{

class AxesBase;
class Figure;
class Series;
class UndoManager;

// Series::data_revision() of a figure's series by node ID.
using DataRevisions = std::unordered_map<uint64_t, uint64_t>;
DataRevisions data_revisions(const Figure& fig, std::span<const Series* const> skip = {});

// The figure's data revisions on both sides of a structure step.  A flip that
// finds a series at `here` leaves it at `there`: its samples are those it had.
struct StepRevisions
{
    DataRevisions here;    // where the step was made or last flipped to
    DataRevisions there;   // where its flip leads
};

// What a structure change tells edit_structure() about what it did.  The
// samples the step needs are those of the series it names here and with
// keep_samples(): call keep_samples() before changing or destroying a
// series' samples.
struct StructureChange
{
    // Series it took out of their axes that the axes still list until the
    // end of the frame (series_ops::Host::remove defers the removal): gone.
    std::vector<const Series*> leaving;
    // Series whose samples it replaced in place (a transform's overwrite):
    // a Samples op each (the series keeps its object and node ID).
    std::vector<const Series*> resampled;
    // Points it rewrote in place (the data editor): a Points op each.
    std::vector<ipc::PointsEdit> points;
};

// What an edit hook gets (UndoManager::set_edit_hook()).
struct DocEdit
{
    Figure&                    figure;
    ipc::FigureDocument        before;    // its document before the change (no samples but below)
    std::vector<ipc::SeriesOp> ops;       // the change: before -> the figure now
    std::vector<ipc::SeriesOp> inverse;   // what undoes it on `before`
    // An edit_structure(): `before` has the samples of the series the change
    // named (StructureChange, keep_samples()), `ops` and `inverse` are
    // empty, and the hook finds them (structure_edit_ops()), naming the new
    // nodes with IDs of its own.  It may leave the action without callbacks
    // when nothing changed.
    const StructureChange* structure = nullptr;
    // Set by a hook that has the figure but cannot make its step: the edit
    // is not undoable (no step by pointer is made instead).
    mutable bool refused = false;
    // An edit_structure() step dropped after the hook made part of it (or
    // its process queued ops for it): the hook forgets what it kept for the
    // step (a window marks the ops queued, which reach the backend in no
    // step) and returns.  `figure` is one of the step's figures.
    bool dropped = false;
    // An edit_structure(): the data revisions before the change.
    DataRevisions revisions = {};
};

// Runs @p change on @p fig, records it as Set ops by node ID and pushes one
// undo step named @p label (owned by @p owner, see UndoAction::owner) that
// holds their inverse.  Returns true when a step was pushed: false when
// nothing changed, the change does not invert, or @p mgr is null (the change
// still runs).
bool edit(UndoManager*                 mgr,
          Figure&                      fig,
          std::string                  label,
          const std::function<void()>& change,
          const void*                  owner = nullptr);

// One property of one node, as a Set op names it: (node table, axes, series,
// annotation, property ID).
using PropKey  = std::tuple<uint8_t, uint64_t, uint64_t, uint32_t, uint16_t>;
using PropKeys = std::set<PropKey>;

// Adds the property of every Set op in @p ops to @p keys.
void add_prop_keys(std::span<const ipc::SeriesOp> ops, PropKeys& keys);

// edit() of a property change made already: @p before is
// ipc::encode_figure_doc(fig) from before it.  For a gesture whose first
// write happens before the caller knows it is one (a slider dragged across
// frames): encode the document at its first write, record at its end.  False
// as for edit(), and when @p before is empty.
//
// @p only: when set, the step holds only these properties.  A gesture spans
// frames, and another window's ops can change the figure meanwhile; the
// gesture collects the properties its own writes changed (add_prop_keys()),
// so those remote changes are not made part of its step.
bool record_edit(UndoManager*         mgr,
                 Figure&              fig,
                 std::vector<uint8_t> before,
                 std::string          label,
                 const void*          owner = nullptr,
                 const PropKeys*      only  = nullptr);

// One entry point for a structure change (series or axes added, removed or
// moved, a series' kind or samples changed), as edit() is for properties:
// runs @p change on @p figures and pushes one undo step named @p label that
// holds, per figure, the inverse of the ops that bring the figure's document
// before the change (with the samples of the series it names) to the figure
// after it (ipc::structure_ops(): Remove, Layout, Create/Move in the final
// order, Samples/Points, then Set).  A change may span several figures (a move between figures).
// The edit hook makes each figure's step as for edit() (in-process OpsUndo
// flips the ops by FigureId at the frame end; a window queues them for the
// backend, without the ops its series_ops host queued already, and names
// new nodes with its own IDs); without one, the step flips the ops on the
// figures by pointer.  New nodes get node IDs first.  Returns true when a
// step was pushed: false when nothing changed, the change does not invert
// (logged), a figure's samples do not fit in messages, or @p mgr is null
// (the change still runs).
bool edit_structure(UndoManager*                                 mgr,
                    std::span<Figure* const>                     figures,
                    std::string                                  label,
                    const std::function<void(StructureChange&)>& change,
                    const void*                                  owner = nullptr);

inline bool edit_structure(UndoManager*                                 mgr,
                           Figure&                                      fig,
                           std::string                                  label,
                           const std::function<void(StructureChange&)>& change,
                           const void*                                  owner = nullptr)
{
    Figure* const one = &fig;
    return edit_structure(mgr, std::span(&one, 1), std::move(label), change, owner);
}

// An edit_structure() called from inside another's change, on figures that
// one has, runs its change only: the outer step holds it (and what it tells).
//
// The document before keeps no samples but those of the series the change
// names: keep_samples() ones (as they were then) and `leaving` ones (as they
// are after the change).  A series the change destroys at once or whose
// samples it changes must be kept first, or its step does not invert.

// Inside an edit_structure() change: the step's document before keeps the
// samples @p series has now (a series of one of its figures since before the
// change; nothing otherwise, or once kept already).  Call it before the
// change destroys the series or changes its samples.
void keep_samples(const Series& series);

// The same for points [first, first + count) alone: all a change needs that
// rewrites just them and tells them (StructureChange::points, the same
// range), however long the series is.  Its samples are kept when it has no
// such points (another type).
void keep_points(const Series& series, size_t first, size_t count);

// edit_structure() of a change made already: @p befores are the documents
// (with samples) of @p figs before it, and @p revisions (may be empty) their
// data revisions then, in the same order.
bool record_structure(UndoManager*                     mgr,
                      std::span<Figure* const>         figs,
                      std::vector<ipc::FigureDocument> befores,
                      std::string                      label,
                      const StructureChange&           told      = {},
                      const void*                      owner     = nullptr,
                      std::vector<DataRevisions>       revisions = {});

// Gives every axes and series of @p fig with node ID 0 (but @p skip) one
// from @p new_id, or, when it is empty, the next of the figure's own
// (Figure::node_id_mark()).  False when @p new_id gives 0.
bool name_nodes(Figure&                                 fig,
                std::span<const Series* const>          skip,
                const std::function<uint64_t(Figure&)>& new_id = {});

// The ops of structure edit @p e (ipc::structure_ops() from e.before to the
// figure now) and their inverse on e.before.  A Create in @p ops has no
// samples: the ops are not to be applied.  False, with the reason in @p why,
// when they cannot be found or do not invert.
bool structure_edit_ops(const DocEdit&              e,
                        std::vector<ipc::SeriesOp>& ops,
                        std::vector<ipc::SeriesOp>& inverse,
                        std::string*                why = nullptr);

// False, with the reason in @p why, when an inverse op of a structure edit
// makes a series again without samples: the edit took it out without
// keep_samples(), and its undo would bring it back empty.
bool restores_samples(std::span<const ipc::SeriesOp> inverse, std::string* why = nullptr);

// True when @p ops touch samples only by Points ops, each series' ranges apart
// from one another: their inverse needs those points, not whole series.
bool points_alone(std::span<const ipc::SeriesOp> ops);

// Adds the points that Points op @p op rewrites to @p before, as @p fig has
// them.  False when the series is not there or does not reach that far.
bool keep_op_points(const Figure& fig, const ipc::SeriesOp& op, ipc::FigureDocument& before);

// The flip of a step of ops on @p fig (undo and redo alike): the ops that
// still apply to the figure as it is now are applied, and their inverse
// replaces @p ops.  False, with the reason in @p why, when they do not invert
// (@p ops empties: the step does nothing from then on) or do not apply (the
// figure and @p ops stay).  Structure ops destroy series and axes: flip them
// where nothing in the UI points into the figure.  The axes a Layout op
// takes away go to @p dropped when given (else they are destroyed).  Only the
// series whose samples it changes get a new data revision, or the one they
// had on that side when @p revisions knows it.
//
// A Points op applies only while its points are the ones the step left there:
// in a stream that dropped samples since, or a series given other data, they
// are other samples, and stay as they are.
bool flip_ops(Figure&                                 fig,
              std::vector<ipc::SeriesOp>&             ops,
              std::string*                            why       = nullptr,
              std::vector<std::unique_ptr<AxesBase>>* dropped   = nullptr,
              StepRevisions*                          revisions = nullptr);

}   // namespace spectra
