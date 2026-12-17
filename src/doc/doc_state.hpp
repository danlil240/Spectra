#pragma once

// Document state: one value type per node (flatc's object API, from
// src/doc/schema/doc_state.fbs), its property table, and the one hand mapping
// between those values and the C++ classes that hold them today.

#include <cstdint>
#include <flatbuffers/flatbuffers.h>
#include <functional>
#include <optional>
#include <span>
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

// The FlatBuffers bytes of @p state: what files store and messages carry.
// Every scalar is written, defaults too, so the bytes do not depend on the
// schema's defaults: a default changed later cannot change what a saved file
// means.  Only a field the writer did not know reads as its default.
template <class State>
std::vector<uint8_t> encode(const State& state)
{
    flatbuffers::FlatBufferBuilder fbb;
    fbb.ForceDefaults(true);
    fbb.Finish(State::TableType::Pack(fbb, &state));
    const uint8_t* p = fbb.GetBufferPointer();
    return {p, p + fbb.GetSize()};
}

// The state in @p bytes, or nothing when they are not a valid buffer of it.
template <class State>
std::optional<State> decode(std::span<const uint8_t> bytes)
{
    flatbuffers::Verifier verifier(bytes.data(), bytes.size());
    if (!verifier.VerifyBuffer<typename State::TableType>(nullptr))
        return std::nullopt;
    State out;
    flatbuffers::GetRoot<typename State::TableType>(bytes.data())->UnPackTo(&out);
    return out;
}

// ─── Hand mapping ────────────────────────────────────────────────────────────
// capture() reads every schema property of an object; apply() sets them all.
// The generated tests (doc_state_tests.inc) fail when either misses one.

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

// ─── Whole figure ────────────────────────────────────────────────────────────

// The figure's state, its axes (by grid cell, each 2D axes followed by its
// twin) with their annotations, and every series in draw order.  No samples.
fb::FigureDocT capture_document(const Figure& figure);

// Gives series @p index of the document (its position in FigureDoc.series)
// its samples.  False stops apply_document().
using SeriesFill = std::function<bool(size_t index, Series& series)>;

// Builds the axes, annotations and series of @p doc in @p figure, which should
// have none, and sets every property.  Each new series gets its samples from
// @p fill before its properties are set; without @p fill it has none.  A
// series of a type this build does not know (from a newer writer) is skipped.
// False when @p doc is malformed (a cell outside the grid, an index that
// points nowhere) or @p fill fails; the figure is then partly built.
bool apply_document(const fb::FigureDocT& doc, Figure& figure, const SeriesFill& fill = {});

}   // namespace spectra::doc
