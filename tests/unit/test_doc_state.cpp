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
#include "doc_compare.hpp"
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

TEST(DocState, EncodeWritesDefaults)
{
    const std::vector<uint8_t> bytes = encode(fb::FigureStateT{});
    // flatc's tables derive from flatbuffers::Table privately.
    const auto* root = reinterpret_cast<const flatbuffers::Table*>(
        flatbuffers::GetRoot<fb::FigureState>(bytes.data()));
    EXPECT_TRUE(root->CheckField(fb::FigureState::VT_WIDTH));
    EXPECT_TRUE(root->CheckField(fb::FigureState::VT_CONSTRAINED_LAYOUT));
    // An absent table or struct stays absent: it means "automatic".
    EXPECT_FALSE(root->CheckField(fb::FigureState::VT_BACKGROUND));
}

TEST(DocState, DecodeRejectsGarbage)
{
    const std::vector<uint8_t> bytes = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(decode<fb::AxesStateT>(bytes).has_value());
    EXPECT_FALSE(decode<fb::AxesStateT>({}).has_value());
}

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
    test::expect_same_doc(*back, want);

    Figure dst;
    ASSERT_TRUE(apply_document(*back, dst));
    test::expect_same_doc(capture_document(dst), want);
}

TEST(DocDocument, FillsSamplesBeforeProperties)
{
    Figure src;
    test::build_fixture_figure(src);
    const fb::FigureDocT doc = capture_document(src);

    // The histogram's data setter picks its own bin count; the saved one wins.
    std::vector<size_t> filled;
    Figure              dst;
    ASSERT_TRUE(apply_document(doc,
                               dst,
                               [&](size_t index, Series& s)
                               {
                                   filled.push_back(index);
                                   if (auto* h = dynamic_cast<HistogramSeries*>(&s))
                                       h->set_data(test::fixture_ramp(50, 1.0f), 25);
                                   return true;
                               }));
    ASSERT_EQ(filled.size(), doc.series.size());
    for (size_t i = 0; i < filled.size(); ++i)
        EXPECT_EQ(filled[i], i);
    test::expect_same_doc(capture_document(dst), doc);

    Figure failed;
    EXPECT_FALSE(apply_document(doc, failed, [](size_t, Series&) { return false; }));
}

TEST(DocDocument, SkipsSeriesOfUnknownType)
{
    Figure src;
    test::build_fixture_figure(src);
    fb::FigureDocT doc = capture_document(src);
    doc.series.front()->kind.Reset();   // as a newer type reads here
    Figure dst;
    ASSERT_TRUE(apply_document(doc, dst));
    EXPECT_EQ(capture_document(dst).series.size(), doc.series.size() - 1);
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
