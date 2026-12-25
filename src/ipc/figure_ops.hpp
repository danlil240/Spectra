#pragma once

// Structure changes by node ID (SeriesOp, message.hpp) applied to the two
// forms a figure takes: its document (a window's cache, the backend's record
// of what the windows have) and a built Figure.
//
// The backend applies a window's REQ_APPLY_OPS to its Figure and to what it
// sent the windows; every window applies the STATE_OPS that follows to its
// cache and its Figure.  The same function on the same document gives every
// side the same result.

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "ipc/figure_document.hpp"
#include "ipc/message.hpp"

namespace spectra
{
class Axes;
class Figure;
class Series;
}   // namespace spectra

namespace spectra::ipc
{

// Applies @p ops in order to FigureDoc buffer @p doc and, when @p samples is
// not null, to the samples kept with it (FigureSamples.series_index follows
// the series; a created series' samples are added, the first one replacing;
// a moved series keeps its samples).  All or none: false, with both unchanged
// and the reason in @p error, when the buffer does not verify or an op does
// not apply to the document as the ops before it left it:
//  - Remove: no series has that ID.
//  - Move: no series has that ID, or no axes has `axes`.
//  - Create: the ID is 0 or a series or axes has it, no axes has `axes`, or
//    `entry` does not verify as a SeriesEntry of a known kind, or a samples
//    buffer does not verify (doc::verify_samples()).
//  - Set: an unknown node, no axes or series has that ID, an annotation that
//    is out of range or whose axes is 3D, a SeriesKind on a series whose kind
//    is empty, an ID that is not one of the node's table's, or a state that
//    does not verify.
//  - Layout: `entry` does not verify as a FigureDoc, a grid side outside
//    1..256, a 3D axes of the document or of the entry, an ID that is 0,
//    listed twice, or taken by an axes or series of the document, a host
//    outside the grid or twice in one cell, a twin_of that does not name a
//    host, two twins of one axes, an axes the document does not have, an
//    axes that changes between host and twin or to another host, or a series
//    on an axes the layout removes.
//  - Samples, Points: no series has that ID, or the buffers do not verify
//    (Samples: none; Points: not one doc::encode_points() buffer).  A Points
//    op rewrites the series' samples when @p samples keeps them (refused
//    when the points are not of its type or reach past its last point), and
//    changes nothing else; Samples replaces them.  A Points op with `was`
//    is refused when the points there are others.
bool apply_ops(std::vector<uint8_t>&       doc,
               std::vector<FigureSamples>* samples,
               std::span<const SeriesOp>   ops,
               std::string*                error = nullptr);

// On the document, its samples and its points (FigureDocument::points: a Points
// op on just those is checked against them and changes them).
bool apply_ops(FigureDocument& d, std::span<const SeriesOp> ops, std::string* error = nullptr);

// The ops that undo @p ops on document @p before (bytes and samples): applied
// after them, they give back @p before exactly.  Each op's inverse is found
// on the document as the ops before it leave it; the result lists them in
// reverse order.  False (reason in @p error) when an op does not apply, as
// apply_ops() refuses it.
//  - Remove: a Create of the series with its entry, samples, axes and place.
//  - Create: a Remove.
//  - Move: a Move back to its axes and place.
//  - Set: a Set of the same node and props with the node's values before.
//  - Layout: a Layout of the structure before; an axes it removed comes
//    back with its state and annotations.
//  - Samples: a Samples with the series' samples before; Points: a Points
//    with the points it overwrote (and `was`, the op's own).  Both refused
//    when @p before does not keep the series' samples (or those points).
bool invert_ops(const FigureDocument&     before,
                std::span<const SeriesOp> ops,
                std::vector<SeriesOp>&    inverse,
                std::string*              error = nullptr);

// The bytes of samples, points, entries and property values @p ops hold.
size_t ops_bytes(std::span<const SeriesOp> ops);

enum class OpsMode
{
    // All or none, refused as apply_ops() on a document refuses.
    Strict,
    // For a window's own Figure, which may already show an op (its own
    // change) or differ from the backend's (its local edits): an op already
    // in effect (removing a series it does not have, creating one it has,
    // moving one to the axes and place it has) is skipped; the others apply.
    // False when one of those does not (a series or an axes it does not
    // have, a bad entry or samples): build the figure again.
    Lenient,
};

// Applies @p ops to @p figure.  A created series gets its entry's properties
// and node ID, then its samples, then its properties again
// (doc::new_document_series()), at its place among its axes' series.  A
// series moved within its axes changes place; moved to another axes it is
// created there again from its own entry and samples, keeping its node ID.
// A Set op sets the properties on the node with its ID; refused the way a
// document's Set is refused (Strict), skipped when the node is not in the
// figure (Lenient).  A Layout op rearranges the figure's 2D axes as the op
// lists them: hosts to their cells (the grid set to the op's), new axes made
// with their state, annotations and node ID, twins made with twinx() or
// released; the axes it removes go to @p dropped (unshared) when given.
// Samples and Points ops change the series in place (doc::replace_samples(),
// doc::apply_points()): it keeps its object; a box plot or violin with data
// refuses Samples.
bool apply_ops(Figure&                             figure,
               std::span<const SeriesOp>           ops,
               OpsMode                             mode,
               std::string*                        error   = nullptr,
               std::vector<std::unique_ptr<Axes>>* dropped = nullptr);

// Gives each Points op of @p ops with `was` the index where its series in
// @p figure holds those points now: a stream that drops points at the front
// moves the others down.  An op whose points are not there keeps its index
// (apply_ops() refuses it).
void follow_points(const Figure& figure, std::span<SeriesOp> ops);

// The op that creates @p series again where it is in @p figure, with its
// node ID, properties and samples (the undo of a Remove).  False when the
// series or its axes has no node ID, or its samples do not fit in one
// message.  Without @p samples the op has none (StructureDiff).
bool create_op_for(const Figure& figure, const Series& series, SeriesOp& out, bool samples = true);

// The op that moves @p series to where it is now in @p figure (its axes and
// place), by node ID.  False when the series is not in the figure or it or its
// axes has no node ID.
bool move_op_for(const Figure& figure, const Series& series, SeriesOp& out);

// The Layout op that brings document @p base's 2D axes structure (grid, axes
// by node ID, cells, twins) to @p figure's: an axes base does not have goes
// with its state and annotations, the others by ID only.  False when the two
// have the same structure, when base does not decode, when either has a 3D
// axes, or when an axes of the figure has node ID 0 (the caller gives it one).
bool layout_op(const Figure& figure, std::span<const uint8_t> base, SeriesOp& out);

// The property changes that bring document @p base to @p figure: one Set op
// per node that differs, in Figure, then axes (with their annotations), then
// series (state, then kind) order.  Only PROP_SAVE properties are compared;
// the Figure's width and height are skipped.  A node base does not have (no
// ID) is skipped, and so is an axes' annotations when the counts differ.
// False when @p base does not decode as a FigureDoc.  A series in @p skip is
// not looked at (one taken out whose removal waits for the frame end).
bool property_ops(const Figure&                  figure,
                  std::span<const uint8_t>       base,
                  std::vector<SeriesOp>&         out,
                  std::span<const Series* const> skip = {});

// Points [first, first + count) of a series, rewritten in place.
struct PointsEdit
{
    const Series* series = nullptr;
    size_t        first  = 0;
    size_t        count  = 0;
};

// What structure_ops() is told about the change it finds.
struct StructureDiff
{
    // Series still listed by their axes that are gone (their removal waits
    // for the end of the frame): not in the figure for the diff.
    std::span<const Series* const> leaving;
    // Series whose samples may have changed in place: their samples are
    // compared with @p before's, and one that differs gets a Samples op.
    // Other series' samples are not looked at.
    std::span<const Series* const> resampled;
    // Points rewritten in place: a Points op each (not for a series with a
    // Samples op).
    std::span<const PointsEdit> points;
    // False: only the ops that undo the change are wanted, and a Create op
    // does not copy the samples of its series.
    bool created_samples = true;
};

// The ops that bring document @p before (with the samples of the series it
// removes, resamples or rewrites points of) to @p figure, in order: a
// Remove for each series it no longer shows, whose kind changed, or which
// is on an axes the layout drops; the Layout op of its 2D axes
// (layout_op()); then, in the figure's order, a Create for each series the
// document does not have and a Move for each one at another axes or place;
// then a Samples op for each StructureDiff::resampled series whose samples
// differ and a Points op for each StructureDiff::points; then the property
// changes (property_ops()).  Applied to @p before they give the figure's
// structure.  False (reason in @p error) when a node of the figure has node
// ID 0 (the caller names it first), the axes of a figure with 3D axes
// changed, a series' samples do not fit in a message, points are not of a
// line or scatter (2D or 3D) or reach past its last point, or the ops do
// not apply to @p before.
bool structure_ops(const Figure&          figure,
                   const FigureDocument&  before,
                   std::vector<SeriesOp>& out,
                   const StructureDiff&   diff  = {},
                   std::string*           error = nullptr);

}   // namespace spectra::ipc
