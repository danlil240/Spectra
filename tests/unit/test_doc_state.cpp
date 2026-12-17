// Round trips of every document-state property.  The tests themselves are
// generated from src/doc/schema/doc_state.fbs (doc_state_tests.inc); this file
// gives them a C++ object to map to and from.

#include <gtest/gtest.h>
#include <set>
#include <string>
#include <spectra/annotation.hpp>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"
#include "doc_fixture.hpp"

using namespace spectra;
using namespace spectra::doc;

namespace
{

// A new C++ object of the node type of state S, kept alive by its owner.
template <class S>
struct Fresh;

template <>
struct Fresh<fb::FigureStateT>
{
    Figure object;
};

template <>
struct Fresh<fb::AxesStateT>
{
    Figure figure;
    Axes&  object = figure.subplot(1, 1, 1);
};

template <>
struct Fresh<fb::Axes3DStateT>
{
    Figure  figure;
    Axes3D& object = figure.subplot3d(1, 1, 1);
};

template <>
struct Fresh<fb::AnnotationStateT>
{
    TextAnnotation object{0.0f, 0.0f, ""};
};

// What every series has, on a line series.
template <>
struct Fresh<fb::SeriesStateT>
{
    std::unique_ptr<LineSeries> owner  = std::make_unique<LineSeries>();
    Series&                     object = *owner;
};

template <class T>
std::unique_ptr<T> new_series()
{
    return std::make_unique<T>();
}

template <>
std::unique_ptr<CustomSeries> new_series<CustomSeries>()
{
    return std::make_unique<CustomSeries>("plugin_type");
}

template <class T>
struct FreshSeries
{
    std::unique_ptr<T> owner  = new_series<T>();
    T&                 object = *owner;
};

#define SPECTRA_FRESH_KIND(State, Class)            \
    template <>                                     \
    struct Fresh<fb::State##T> : FreshSeries<Class> \
    {                                               \
    };
SPECTRA_DOC_SERIES_KIND(SPECTRA_FRESH_KIND)
#undef SPECTRA_FRESH_KIND

template <class S>
void expect_same(const S& got, const S& want, const char* path)
{
    const auto d = diff(want, got);
    EXPECT_TRUE(d.empty()) << path << " changed: " << prop_names<S>(d);
}

template <class S>
S through_file(const S& s)
{
    const std::vector<uint8_t> bytes = encode(s);
    std::optional<S>           back  = decode<S>(bytes);
    EXPECT_TRUE(back.has_value()) << "encoded state does not verify";
    return back ? std::move(*back) : S{};
}

template <class S>
S through_object(const S& s)
{
    Fresh<S> fresh;
    apply(s, fresh.object);
    return capture(fresh.object);
}

template <class S>
void check_defaults()
{
    Fresh<S> fresh;
    expect_same(capture(fresh.object), S{}, "a new object");
}

template <class S>
void check_state(const S& s)
{
    expect_same(through_file(s), s, "the file encoding");
    expect_same(through_object(s), s, "the mapping to the C++ object");
}

// Every property set, then every property back to its default: the paths that
// clear or reset a value run with something to clear.
template <class S>
void check_reset(const S& s)
{
    Fresh<S> fresh;
    apply(s, fresh.object);
    apply(S{}, fresh.object);
    expect_same(capture(fresh.object), S{}, "a reset to the defaults");
}

template <class S, class P>
void check_property(const S& s, P prop)
{
    // The sample must differ from the default in this property alone, or the
    // round trips below would prove nothing about it.
    ASSERT_EQ(diff(S{}, s), std::vector<P>{prop});
    check_state(s);
}

}   // namespace

TEST(DocState, DecodeRejectsGarbage)
{
    const std::vector<uint8_t> bytes = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(decode<fb::AxesStateT>(bytes).has_value());
    EXPECT_FALSE(decode<fb::AxesStateT>({}).has_value());
}

// ─── Whole figures ───────────────────────────────────────────────────────────

namespace
{

// Compares two documents node by node, naming what differs.
void expect_same_doc(const fb::FigureDocT& got, const fb::FigureDocT& want)
{
    ASSERT_TRUE(got.figure && want.figure);
    expect_same(*got.figure, *want.figure, "figure");
    EXPECT_EQ(got.grid_rows, want.grid_rows);
    EXPECT_EQ(got.grid_cols, want.grid_cols);
    ASSERT_EQ(got.axes.size(), want.axes.size());
    for (size_t i = 0; i < want.axes.size(); ++i)
    {
        const auto&       g     = *got.axes[i];
        const auto&       w     = *want.axes[i];
        const std::string where = "axes " + std::to_string(i);
        EXPECT_EQ(g.cell, w.cell) << where;
        EXPECT_EQ(g.twin_of, w.twin_of) << where;
        ASSERT_EQ(g.axes.type, w.axes.type) << where;
#define SPECTRA_CMP_AXES(State, Class)       \
    if (const auto* ws = w.axes.As##State()) \
        expect_same(*g.axes.As##State(), *ws, where.c_str());
        SPECTRA_DOC_AXES_KIND(SPECTRA_CMP_AXES)
#undef SPECTRA_CMP_AXES
        ASSERT_EQ(g.annotations.size(), w.annotations.size()) << where;
        for (size_t k = 0; k < w.annotations.size(); ++k)
            expect_same(*g.annotations[k], *w.annotations[k], (where + " annotation").c_str());
    }
    ASSERT_EQ(got.series.size(), want.series.size());
    for (size_t i = 0; i < want.series.size(); ++i)
    {
        const auto&       g     = *got.series[i];
        const auto&       w     = *want.series[i];
        const std::string where = "series " + std::to_string(i) + " (" + w.series->label + ")";
        EXPECT_EQ(g.axes, w.axes) << where;
        EXPECT_EQ(g.plugin_type, w.plugin_type) << where;
        expect_same(*g.series, *w.series, where.c_str());
        ASSERT_EQ(g.kind.type, w.kind.type) << where;
#define SPECTRA_CMP_KIND(State, Class)       \
    if (const auto* ws = w.kind.As##State()) \
        expect_same(*g.kind.As##State(), *ws, where.c_str());
        SPECTRA_DOC_SERIES_KIND(SPECTRA_CMP_KIND)
#undef SPECTRA_CMP_KIND
    }
}

}   // namespace

TEST(DocDocument, CapturesEverySeriesType)
{
    Figure fig;
    test::build_fixture_figure(fig);
    const fb::FigureDocT     doc = capture_document(fig);
    std::set<fb::SeriesKind> kinds;
    for (const auto& e : doc.series)
        kinds.insert(e->kind.type);
    std::set<fb::SeriesKind> every;
    for (auto k = static_cast<int>(fb::SeriesKind::MIN) + 1;
         k <= static_cast<int>(fb::SeriesKind::MAX);
         ++k)
        every.insert(static_cast<fb::SeriesKind>(k));
    EXPECT_EQ(kinds, every);
}

TEST(DocDocument, RoundTripsThroughBytesAndANewFigure)
{
    Figure src;
    test::build_fixture_figure(src);
    const fb::FigureDocT want = capture_document(src);

    std::optional<fb::FigureDocT> back = decode<fb::FigureDocT>(encode(want));
    ASSERT_TRUE(back.has_value());
    expect_same_doc(*back, want);

    Figure dst;
    ASSERT_TRUE(apply_document(*back, dst));
    expect_same_doc(capture_document(dst), want);
}

TEST(DocDocument, RejectsBadIndices)
{
    Figure src;
    test::build_fixture_figure(src);
    fb::FigureDocT doc      = capture_document(src);
    doc.series.back()->axes = static_cast<uint32_t>(doc.axes.size());
    Figure dst;
    EXPECT_FALSE(apply_document(doc, dst));

    fb::FigureDocT twin    = capture_document(src);
    twin.axes.back()->cell = twin.grid_rows * twin.grid_cols;
    Figure dst2;
    EXPECT_FALSE(apply_document(twin, dst2));
}

#include "doc/generated/doc_state_tests.inc"
