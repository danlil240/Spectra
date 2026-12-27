#pragma once

// Document state: one value type per node (flatc's object API, from
// src/doc/schema/doc_state.fbs), its property table, and the one mapping
// between those values and the C++ classes that hold them today.

#include <cstdint>
#include <flatbuffers/flatbuffers.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "doc/generated/doc_state_props.hpp"

namespace spectra
{
class Axes;
class Axes3D;
class Figure;
class Series;
class TextAnnotation;
class LineSeries;
class ScatterSeries;
class ChunkedLineSeries;
class ImageSeries;
class ContourSeries;
class BandSeries;
class BoxPlotSeries;
class ViolinSeries;
class HistogramSeries;
class BarSeries;
class StateSeries;
class StemSeries;
class ShapeSeries;
class CustomSeries;
class LineSeries3D;
class ScatterSeries3D;
class SurfaceSeries;
class MeshSeries;
class ShapeSeries3D;
}   // namespace spectra

namespace spectra::doc
{

// In @p buf, a finished buffer whose root is the doc_state.fbs table named
// @p root_table ("spectra.doc.fb.FigureDoc"), marks the type of every union
// that has no value as absent.  Returns false, changing nothing, when such a
// type sits in a vtable that a table of another type shares (the builder
// shares equal vtables): build without DedupVtables then.  Throws
// std::invalid_argument for a @p root_table the schema does not have.
bool drop_empty_union_types(std::span<uint8_t> buf, std::string_view root_table);

// Whether every union in @p buf, a verified buffer of table @p root_table, that
// names a type also has its value.  FlatBuffers' verifier accepts one without:
// reading it would go through a null pointer.
bool unions_have_values(std::span<const uint8_t> buf, std::string_view root_table);

// The FlatBuffers bytes of @p state: what files store and messages carry.
// Every scalar is written, defaults too, so the bytes do not depend on the
// schema's defaults: a default changed later cannot change what a saved file
// means.  Only a field the writer did not know reads as its default.  The
// type of a union without a value is left out (drop_empty_union_types): it
// can only be NONE, and verifiers that check unions strictly (Rust's) refuse
// a type without its value.
template <class State>
std::vector<uint8_t> encode(const State& state)
{
    const auto pack = [&state](bool dedup_vtables)
    {
        flatbuffers::FlatBufferBuilder fbb;
        fbb.ForceDefaults(true);
        fbb.DedupVtables(dedup_vtables);
        fbb.Finish(State::TableType::Pack(fbb, &state));
        const uint8_t* p = fbb.GetBufferPointer();
        return std::vector<uint8_t>(p, p + fbb.GetSize());
    };
    const char*          root = State::TableType::GetFullyQualifiedName();
    std::vector<uint8_t> out  = pack(true);
    if (!drop_empty_union_types(out, root))
    {
        // A vtable shared by tables of different types: each its own.
        out = pack(false);
        drop_empty_union_types(out, root);
    }
    return out;
}

// The state in @p bytes, or nothing when they are not a valid buffer of it.
template <class State>
std::optional<State> decode(std::span<const uint8_t> bytes)
{
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!verifier.VerifyBuffer<typename State::TableType>(nullptr)
        || !unions_have_values(bytes, State::TableType::GetFullyQualifiedName()))
        return std::nullopt;
    State out;
    flatbuffers::GetRoot<typename State::TableType>(bytes.data())->UnPackTo(&out);
    return out;
}

// ─── Mapping ─────────────────────────────────────────────────────────────────
// capture() reads every schema property of an object; apply() sets them all.
// Generated from the schema (generated/doc_state_mapping.cpp) but for the
// fields it marks manual, which src/doc/*_state.cpp map.  The generated tests
// (doc_state_tests.inc) fail when either misses one.

fb::FigureStateT     capture(const Figure& figure);
void                 apply(const fb::FigureStateT& state, Figure& figure);
fb::AxesStateT       capture(const Axes& axes);
void                 apply(const fb::AxesStateT& state, Axes& axes);
fb::Axes3DStateT     capture(const Axes3D& axes);
void                 apply(const fb::Axes3DStateT& state, Axes3D& axes);
fb::AnnotationStateT capture(const TextAnnotation& annotation);
void                 apply(const fb::AnnotationStateT& state, TextAnnotation& annotation);

// What every series has.
fb::SeriesStateT capture(const Series& series);
void             apply(const fb::SeriesStateT& state, Series& series);

// What each series type adds (one pair per member of SeriesKind).
#define SPECTRA_DOC_DECLARE_KIND(State, Class) \
    fb::State##T capture(const Class& series); \
    void         apply(const fb::State##T& state, Class& series);
SPECTRA_DOC_SERIES_KIND(SPECTRA_DOC_DECLARE_KIND)
#undef SPECTRA_DOC_DECLARE_KIND

// The type-specific state of any series (empty for a type the schema lacks),
// and setting it: false when @p kind is not the series' type.
fb::SeriesKindUnion capture_kind(const Series& series);
bool                apply_kind(const fb::SeriesKindUnion& kind, Series& series);

// ─── Samples ─────────────────────────────────────────────────────────────────

// The samples of @p series and its double offsets as fb::SeriesData buffers:
// one, or for a ChunkedLineSeries one per @p block_points points.  Shape
// series give one with the offsets only.  Empty when a series other than a
// chunked line holds more than a buffer can (about 2 GB of samples), or is
// of a type this code does not know.
std::vector<std::vector<uint8_t>> encode_samples(const Series& series,
                                                 size_t        block_points = size_t{1} << 20);

// Whether encode_samples() writes doubles for some samples of @p series: those of
// a line or scatter that a float cannot hold exactly.
bool samples_need_doubles(const Series& series);

// Gives @p series, a new one of the same type, the samples in @p bytes (one
// encode_samples() buffer; for a chunked line each buffer appends).  False
// when the bytes are not a valid buffer, are for another type, or their sizes
// disagree (the series is then unchanged), or when a box plot or violin series
// already has data.  @p check_only: only says whether it would apply.
bool apply_samples(std::span<const uint8_t> bytes, Series& series, bool check_only = false);

// Replaces the samples of @p series, keeping the object: the first of
// @p buffers (encode_samples() buffers) replaces them, the rest append, as
// for a new series.  False when there are none, one does not verify or does
// not apply (the series may then hold some of them), or the series is a box
// plot or violin that has data (theirs only add up).  @p check_only: only
// says whether it would apply, writing nothing.
bool replace_samples(std::span<const std::vector<uint8_t>> buffers,
                     Series&                               series,
                     bool                                  check_only = false);

// Points [first, first + count) of @p series, a line, scatter, 3D line or 3D
// scatter (not a chunked line), as one fb::SeriesData buffer of its type
// holding their x, y (and z) only.  Empty for another type, or when the
// range reaches past the series' last point.
std::vector<uint8_t> encode_points(const Series& series, size_t first, size_t count);

// The points of a line or scatter in buffers of at most @p block_points points:
// the first is for apply_samples() and has a scatter's colour values, the rest
// are for append_points().  Empty for another type or no points.
std::vector<std::vector<uint8_t>> encode_point_blocks(const Series& series, size_t block_points);

// Appends the points of buffer @p bytes to @p series, a line or scatter (2D or
// 3D) of the buffer's type.  Its offsets stay: the points are relative to them.  False,
// the series unchanged, when the buffer does not verify, is of another type, or
// its x, y (and z) differ in length.
bool append_points(std::span<const uint8_t> bytes, Series& series);

// Gives @p series the next of the buffers that hold one series' samples (after
// apply_samples() of the first): a chunked line, line or scatter appends it,
// another type takes it as apply_samples() does.
bool append_samples(std::span<const uint8_t> bytes, Series& series);

// The number of points of an encode_points() buffer, or nothing when it does
// not verify, is of another type, or its arrays differ in length.
std::optional<size_t> points_in(std::span<const uint8_t> bytes);

// Gives the points of @p series from @p first on the x, y (and z) of
// encode_points() buffer @p bytes, in place (the point count stays).  False,
// the series unchanged, when points_in() refuses the buffer, it is not of the
// series' type, or it reaches past the series' last point.  @p check_only:
// only says whether it would apply.
bool apply_points(std::span<const uint8_t> bytes,
                  size_t                   first,
                  Series&                  series,
                  bool                     check_only = false);

// Points [first, first + count) of a line's or scatter's samples buffer (2D or
// 3D), as encode_points() gives them.  Empty when the buffer is of another
// type or the range reaches past its last point.
std::vector<uint8_t> points_slice(std::span<const uint8_t> bytes, size_t first, size_t count);

// Whether two encode_points() buffers are of one type and hold the same
// points (NaN equals NaN).
bool same_points(std::span<const uint8_t> a, std::span<const uint8_t> b);

// Where line or scatter @p series holds the points of encode_points() buffer
// @p points: from @p first on, else the nearest place before it (a stream
// drops points at the front, so a point only moves down).  Nothing when it
// does not hold them, or the buffer is of another type.
std::optional<size_t> find_points(const Series&            series,
                                  std::span<const uint8_t> points,
                                  size_t                   first);

// Writes encode_points() buffer @p points over the points from @p first on of
// samples buffer @p bytes, in place.  False, the bytes unchanged, when the
// types differ, the range reaches past the last point, or an axis would need
// the other number type (encode the series again).
bool rewrite_points(std::span<uint8_t> bytes, size_t first, std::span<const uint8_t> points);

// The samples type of an fb::SeriesData buffer, or fb::SeriesSamples::NONE
// when the bytes do not verify or hold no samples.
fb::SeriesSamples samples_type_of(std::span<const uint8_t> bytes);

// True when @p bytes are a well-formed samples buffer (they may still not fit
// a given series).
bool verify_samples(std::span<const uint8_t> bytes);

// True when a client's samples buffer is well formed, holds samples of some
// type (an origin travels in an empty LineData / ScatterData), and the point
// arrays of a line or scatter (2D or 3D) have one length.  Per-point colours
// and sizes may differ in length (they are set on their own).  Documents a
// figure's owner writes are not held to it.
bool client_samples_ok(std::span<const uint8_t> bytes);

// ─── Whole figure ────────────────────────────────────────────────────────────

// A node ID's top bits name the client that made the node (0 = the figure's
// owner: a file, the backend); the low NODE_COUNTER_BITS count.
inline constexpr int NODE_COUNTER_BITS = 40;

// The figure's state, its axes (by grid cell, each 2D axes followed by its
// twin) with their annotations, and every series in draw order.  No samples.
// First gives a node ID to every axes and series that has none or repeats one
// met earlier in that order (client 0, after the largest such ID and the
// figure's Figure::node_id_mark(), which it moves up): the only change it
// makes, so two captures racing on a figure with new nodes race.  The ID of a
// removed node is not given again while the figure lives; the mark is not in
// the document (only the owner gives client 0's IDs, windows give their own),
// so a figure built from one starts after its largest ID.
fb::FigureDocT capture_document(const Figure& figure);

// The series of @p figure in the order of capture_document()'s
// FigureDoc.series, for pairing each entry with its samples.
std::vector<const Series*> document_series(const Figure& figure);

// Gives series @p index of the document (its position in FigureDoc.series)
// its samples.  False stops apply_document().
using SeriesFill = std::function<bool(size_t index, Series& series)>;

// Builds the axes, annotations and series of @p doc in @p figure, which should
// have none, and sets every property.  Each new series gets its properties,
// then its samples from @p fill, then its properties again: some properties
// shape how samples are stored (a chunked line's chunk size and memory
// budget), and some data setters reset properties (a histogram's bins, an
// image's extent).  Without @p fill a series has no samples.  A
// series of a type this build does not know (from a newer writer) is skipped.
// False when @p doc is malformed (a cell outside the grid, an index that
// points nowhere) or @p fill fails; the figure is then partly built.
bool apply_document(const fb::FigureDocT& doc, Figure& figure, const SeriesFill& fill = {});

// apply_document() in steps, for samples that arrive one buffer at a time:
// Most rows or columns of a grid that a file or a message may ask for.
inline constexpr int MAX_GRID_SIDE = 256;

// build_document() builds the tree and sets every property once.  It returns
// the new series by document position (nullptr for a type this build does not
// know), or nothing when @p doc is malformed.  Give the series their samples,
// then call finish_document() to set their properties again.
std::optional<std::vector<Series*>> build_document(const fb::FigureDocT& doc, Figure& figure);
void finish_document(const fb::FigureDocT& doc, std::span<Series* const> series);

// One series, for an operation that creates it (src/ipc/figure_ops.hpp).
// capture_series_entry() gives its entry as in FigureDoc.series, with axes 0
// (the caller places it) and its node ID as it is.  new_document_series()
// makes the series of @p entry, empty and without properties, with the
// entry's node ID; nullptr for a type this build does not know.  Add it to
// its axes, call apply_series_entry(), give it its samples, then call
// apply_series_entry() again (as build_document() and finish_document()).
fb::SeriesEntryT        capture_series_entry(const Series& series);
std::unique_ptr<Series> new_document_series(const fb::SeriesEntryT& entry);
void                    apply_series_entry(const fb::SeriesEntryT& entry, Series& series);

// Gives @p figure, built from @p previous, the properties that differ between
// @p previous and @p next.  Every other property of the figure stays as it is
// (a window's own pan or zoom).  False, with the figure unchanged, when the two
// documents differ in structure (grid, axes, series or their types): build the
// figure again from @p next.
bool update_document(const fb::FigureDocT& previous, const fb::FigureDocT& next, Figure& figure);

// True when the two documents have the same grid, axes and series (types and
// order): update_document() can go from one to the other.
bool same_structure(const fb::FigureDocT& a, const fb::FigureDocT& b);

// ─── Properties by ID ───────────────────────────────────────────────────────
// Set the properties @p props (property IDs of the node's table,
// doc_state_props.hpp) of a node from @p state, a buffer of that table which
// may hold only them; the node's other properties keep their values.  False,
// with the node unchanged, when the buffer does not verify or an ID is not
// one of the table's.  set_kind_properties() takes the series type's own
// table (LineState, BarState, ...).

bool set_properties(Figure&                   figure,
                    std::span<const uint16_t> props,
                    std::span<const uint8_t>  state);
bool set_properties(Axes& axes, std::span<const uint16_t> props, std::span<const uint8_t> state);
bool set_properties(Axes3D& axes, std::span<const uint16_t> props, std::span<const uint8_t> state);
bool set_properties(TextAnnotation&           annotation,
                    std::span<const uint16_t> props,
                    std::span<const uint8_t>  state);
bool set_properties(Series&                   series,
                    std::span<const uint16_t> props,
                    std::span<const uint8_t>  state);
bool set_kind_properties(Series&                   series,
                         std::span<const uint16_t> props,
                         std::span<const uint8_t>  state);

// A value for named_property(); monostate makes the property absent, which
// for a number, bool or enum is its default.
using PropertyValue =
    std::variant<std::monostate, bool, int64_t, double, std::string_view, fb::Color>;

struct NamedProperty
{
    uint16_t             id = 0;
    std::vector<uint8_t> state;   // a buffer of the table that holds it
};

// Property @p name of node table @p table ("AxesState") with @p value, for
// set_properties(): numbers, bools, strings, enums (by name or number) and
// colours.  Nothing, and the reason in @p why, when the table has no such
// property or the value does not fit its type or range.
std::optional<NamedProperty> named_property(std::string_view     table,
                                            std::string_view     name,
                                            const PropertyValue& value,
                                            std::string*         why = nullptr);

// The name of the series type's own table: "LineState", "BarState", ...
const char* kind_table_name(const Series& series);

// encode_samples() one buffer at a time: @p write gets each buffer, which
// lives only during the call.  False when a buffer cannot be made (as
// encode_samples() returning nothing) or @p write returns false.
bool write_samples(const Series&                                        series,
                   const std::function<bool(std::span<const uint8_t>)>& write,
                   size_t block_points = size_t{1} << 20);

// The samples of a series as they are now, for another thread to write while
// the series goes on changing.  The types that get large (lines, scatters,
// images, contours and 3D series) share their samples with the series until it
// changes them (data::Column, detail::SharedValues); any other type is encoded
// here.  Destroy it on the thread of the series, once the
// other one is done with it.
class SamplesCopy
{
   public:
    explicit SamplesCopy(const Series& series);

    // samples_need_doubles() and write_samples() of the series.
    bool needs_doubles() const;
    bool write(const std::function<bool(std::span<const uint8_t>)>& write,
               size_t block_points = size_t{1} << 20) const;

   private:
    struct Points;
    std::shared_ptr<const Points>         points_;    // of a line or scatter
    std::function<std::vector<uint8_t>()> encode_;    // makes the buffer of an image or 3D series
    std::vector<std::vector<uint8_t>>     encoded_;   // otherwise
};

}   // namespace spectra::doc
