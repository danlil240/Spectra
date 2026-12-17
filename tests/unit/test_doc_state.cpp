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

namespace
{

// Sample cases the fixture lacks, in the free cell and on the 3D axes.
void add_sample_variety(Figure& fig)
{
    const auto x = test::fixture_ramp(10, 1.0f);
    const auto y = test::fixture_ramp(10, 2.0f, -3.0f);
    Axes&      d = fig.subplot(2, 2, 3);
    d.line(x, y).x_offset(1.0e9).y_offset(-5.0);
    d.scatter(x, y).color_values(test::fixture_ramp(10, 0.1f));
    d.bar(x, y).x_offset(100.0);
    d.contour(test::fixture_ramp(12, 1.0f), 4, 3)
        .set_coordinates(std::vector<float>{0.0f, 1.0f, 3.0f, 7.0f},
                         std::vector<float>{0.0f, 0.5f, 2.0f});
    d.imshow({}, 0, 0).set_rgba(test::fixture_ramp(2 * 2 * 4, 0.05f), 2, 2, 4);
    auto& c = d.chunked_line();
    c.append_batch(x, y);
    c.x_offset(-2.0);

    auto* a3 = dynamic_cast<Axes3D*>(fig.all_axes()[3].get());
    ASSERT_NE(a3, nullptr);
    a3->scatter3d(x, y, x).color_values(y).sizes(test::fixture_ramp(10, 1.0f, 2.0f));
}

}   // namespace

TEST(DocSamples, RoundTripEverySeriesType)
{
    // Blocks of 4 points: the chunked lines come in several buffers.
    constexpr size_t BLOCK = 4;
    Figure           src;
    test::build_fixture_figure(src);
    add_sample_variety(src);

    const fb::FigureDocT                           doc = capture_document(src);
    std::vector<std::vector<std::vector<uint8_t>>> bytes;
    for (const Series* s : document_series(src))
        bytes.push_back(encode_samples(*s, BLOCK));
    ASSERT_EQ(bytes.size(), doc.series.size());

    Figure dst;
    ASSERT_TRUE(apply_document(doc, dst, test::fill_from(bytes)));
    test::expect_same_doc(capture_document(dst), doc);
    test::expect_same_samples(test::samples_of(dst, BLOCK), test::samples_of(src, BLOCK));

    // The samples are really there (not just equally empty).
    size_t buffers = 0;
    for (const auto& b : bytes)
        buffers += b.size();
    EXPECT_GT(buffers, bytes.size());   // the chunked lines split
}

TEST(DocSamples, HistogramKeepsItsBins)
{
    Figure src;
    src.subplot(1, 1, 1).histogram(test::fixture_ramp(50, 1.0f), 7);
    const auto bytes = encode_samples(*document_series(src)[0]);
    Figure     dst;
    ASSERT_TRUE(apply_document(capture_document(src), dst, test::fill_from({bytes})));
    auto* h = dynamic_cast<const HistogramSeries*>(document_series(dst)[0]);
    ASSERT_NE(h, nullptr);
    EXPECT_EQ(h->bins(), 7);
    EXPECT_EQ(h->raw_values().size(), 50u);
}

TEST(DocSamples, RejectsBadBuffers)
{
    Figure fig;
    Axes&  a = fig.subplot(1, 1, 1);
    auto&  l = a.line(std::vector<float>{1, 2}, std::vector<float>{3, 4});
    auto&  s = a.scatter(std::vector<float>{1}, std::vector<float>{2});
    auto&  b = a.band(std::vector<float>{1, 2}, std::vector<float>{0, 0}, std::vector<float>{1, 1});
    const std::vector<uint8_t> garbage = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(apply_samples(garbage, l));
    EXPECT_FALSE(apply_samples(encode_samples(l)[0], s));   // another type

    // Sizes that disagree leave the series as it was.
    flatbuffers::FlatBufferBuilder fbb;
    const std::vector<float>       three = {1, 2, 3};
    const std::vector<float>       two   = {1, 2};
    auto                           band  = fb::CreateBandData(fbb,
                                   fbb.CreateVector(three),
                                   fbb.CreateVector(two),
                                   fbb.CreateVector(three));
    fbb.Finish(fb::CreateSeriesData(fbb, 0.0, 0.0, fb::SeriesSamples::BandData, band.Union()));
    EXPECT_FALSE(apply_samples({fbb.GetBufferPointer(), fbb.GetSize()}, b));
    EXPECT_EQ(b.x_values().size(), 2u);

    // A mesh index past the last vertex.
    Axes3D&                        a3 = fig.subplot3d(1, 2, 2);
    std::vector<float>             v(18, 0.0f);
    std::vector<uint32_t>          i = {0, 1, 2};
    auto&                          m = a3.mesh(v, i);
    flatbuffers::FlatBufferBuilder mb;
    const std::vector<uint32_t>    bad = {0, 1, 3};
    auto mesh = fb::CreateMeshData(mb, mb.CreateVector(v), mb.CreateVector(bad));
    mb.Finish(fb::CreateSeriesData(mb, 0.0, 0.0, fb::SeriesSamples::MeshData, mesh.Union()));
    EXPECT_FALSE(apply_samples({mb.GetBufferPointer(), mb.GetSize()}, m));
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
