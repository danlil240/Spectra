// Round trips of every document-state property.  The tests themselves are
// generated from src/doc/schema/doc_state.fbs (doc_state_tests.inc); this file
// gives them a C++ object to map to and from.

#include <algorithm>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <typeindex>
#include <vector>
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
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>

#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "doc_fixture.hpp"
#include "ui/workspace/document_tracker.hpp"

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

// An annotation is seen through its axes.
template <>
struct Fresh<fb::AnnotationStateT>
{
    Figure          figure;
    TextAnnotation& object = figure.subplot(1, 1, 1).text(0.0f, 0.0f, "");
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

// ─── Unsaved changes ─────────────────────────────────────────────────────────
// Setting any saved property makes the document modified, but for the view
// (panning, zooming, orbiting), the figure's size (it follows the window) and
// shapes, which count through the series' data generation.

uint64_t fingerprint_of(const Fresh<fb::FigureStateT>& f)
{
    return figure_fingerprint(f.object);
}
uint64_t fingerprint_of(const Fresh<fb::AxesStateT>& f)
{
    return figure_fingerprint(f.figure);
}
uint64_t fingerprint_of(const Fresh<fb::Axes3DStateT>& f)
{
    return figure_fingerprint(f.figure);
}
template <class S>
uint64_t fingerprint_of(const Fresh<S>& f)
{
    return series_properties_fingerprint(f.object);
}

uint64_t fingerprint_of(const Fresh<fb::AnnotationStateT>& f)
{
    return figure_fingerprint(f.figure);
}

template <class S, class P>
bool counts_as_edit(P prop)
{
    const std::string name = prop_names<S>({prop});
    if constexpr (std::is_same_v<S, fb::FigureStateT>)
        return name != "width" && name != "height";
    if constexpr (std::is_same_v<S, fb::AxesStateT>)
        return name != "x_limits" && name != "y_limits" && name != "live_window_edge";
    if constexpr (std::is_same_v<S, fb::Axes3DStateT>)
        return name.find("_limits") == std::string::npos && name.find("camera_") != 0;
    return name != "shapes";
}

template <class S, class P>
void check_unsaved(const S& s, P prop)
{
    Fresh<S> fresh;
    apply(S{}, fresh.object);
    const uint64_t before = fingerprint_of(fresh);
    apply(s, fresh.object);
    EXPECT_EQ(fingerprint_of(fresh) != before, (counts_as_edit<S>(prop)))
        << prop_names<S>({prop}) << ": see figure_fingerprint()";
}

template <class S, class P>
void check_property(const S& s, P prop)
{
    // The sample must differ from the default in this property alone, or the
    // round trips below would prove nothing about it.
    ASSERT_EQ(diff(S{}, s), std::vector<P>{prop});
    check_state(s);
    check_unsaved(s, prop);

    // copy_props() moves this property alone (what IPC updates send).
    S copied;
    copy_props(copied, s, {prop});
    expect_same(copied, s, "copy_props()");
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

TEST(DocState, EncodeLeavesOutTheTypeOfAnEmptyUnion)
{
    fb::ScatterStateT         s;   // no colormap: the type's default map
    std::vector<uint8_t>      bytes = encode(s);
    const flatbuffers::Table* root  = reinterpret_cast<const flatbuffers::Table*>(
        flatbuffers::GetRoot<fb::ScatterState>(bytes.data()));
    EXPECT_FALSE(root->CheckField(fb::ScatterState::VT_COLORMAP_TYPE));
    EXPECT_FALSE(root->CheckField(fb::ScatterState::VT_COLORMAP));
    EXPECT_TRUE(root->CheckField(fb::ScatterState::VT_COLORMAP_REVERSED));

    fb::BuiltinColormapT builtin;
    builtin.type = fb::ColormapType::Plasma;
    s.colormap.Set(std::move(builtin));
    bytes = encode(s);
    root  = reinterpret_cast<const flatbuffers::Table*>(
        flatbuffers::GetRoot<fb::ScatterState>(bytes.data()));
    EXPECT_TRUE(root->CheckField(fb::ScatterState::VT_COLORMAP_TYPE));
    EXPECT_TRUE(root->CheckField(fb::ScatterState::VT_COLORMAP));
    const std::optional<fb::ScatterStateT> back = decode<fb::ScatterStateT>(bytes);
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(*back, s);
}

TEST(DocDocument, EncodeLeavesOutTheTypeOfEveryEmptyUnionInside)
{
    Figure             fig({640, 480});
    auto&              axes = fig.subplot(1, 1, 1);
    std::vector<float> x    = {0.0f, 1.0f, 2.0f};
    std::vector<float> y    = {2.0f, 3.0f, 4.0f};
    axes.scatter(x, y).colormap(ColormapType::Plasma);
    axes.scatter(x, y);
    const fb::FigureDocT want = capture_document(fig);

    const std::vector<uint8_t>    bytes = encode(want);
    std::optional<fb::FigureDocT> back  = decode<fb::FigureDocT>(bytes);
    ASSERT_TRUE(back.has_value());
    test::expect_same_doc(*back, want);

    // Through the vectors and unions: series -> SeriesEntry -> ScatterState.
    const auto* doc = flatbuffers::GetRoot<fb::FigureDoc>(bytes.data());
    ASSERT_EQ(doc->series()->size(), 2u);
    for (flatbuffers::uoffset_t i = 0; i < 2; ++i)
    {
        const fb::ScatterState* s = doc->series()->Get(i)->kind_as_ScatterState();
        ASSERT_NE(s, nullptr);
        const auto* t = reinterpret_cast<const flatbuffers::Table*>(s);
        EXPECT_EQ(t->CheckField(fb::ScatterState::VT_COLORMAP_TYPE), i == 0) << "series " << i;
    }
}

TEST(DocState, DropEmptyUnionTypesRejectsAnUnknownRoot)
{
    std::vector<uint8_t> bytes = encode(fb::ScatterStateT{});
    EXPECT_THROW(drop_empty_union_types(bytes, "spectra.doc.fb.NoSuchTable"),
                 std::invalid_argument);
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
    test::add_later_types(fig);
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
    test::add_later_types(src);
    const fb::FigureDocT want = capture_document(src);

    std::optional<fb::FigureDocT> back = decode<fb::FigureDocT>(encode(want));
    ASSERT_TRUE(back.has_value());
    test::expect_same_doc(*back, want);

    Figure dst;
    ASSERT_TRUE(apply_document(*back, dst));
    test::expect_same_doc(capture_document(dst), want);
}

TEST(DocSamples, RoundTripEverySeriesType)
{
    // Blocks of 4 points: the chunked lines come in several buffers.
    constexpr size_t BLOCK = 4;
    Figure           src;
    test::build_fixture_figure(src);
    test::add_sample_variety(src);
    test::add_later_types(src);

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

TEST(DocSamples, WriteSamplesGivesTheSameBuffers)
{
    constexpr size_t BLOCK = 4;
    Figure           fig;
    test::build_fixture_figure(fig);
    test::add_sample_variety(fig);
    test::add_later_types(fig);
    for (const Series* s : document_series(fig))
    {
        std::vector<std::vector<uint8_t>> written;
        ASSERT_TRUE(write_samples(
            *s,
            [&written](std::span<const uint8_t> b)
            {
                written.emplace_back(b.begin(), b.end());
                return true;
            },
            BLOCK));
        EXPECT_EQ(written, encode_samples(*s, BLOCK)) << s->label();
    }

    // A copy taken before the samples change still writes the old ones.
    Figure                                         changing;
    std::vector<std::vector<std::vector<uint8_t>>> before;
    std::vector<SamplesCopy>                       copies;
    test::build_fixture_figure(changing);
    test::add_sample_variety(changing);
    test::add_later_types(changing);
    for (const Series* s : document_series(changing))
    {
        before.push_back(encode_samples(*s, BLOCK));
        copies.emplace_back(*s);
        EXPECT_EQ(copies.back().needs_doubles(), samples_need_doubles(*s)) << s->label();
    }
    std::set<std::type_index> types;
    for (const Series* shown : document_series(changing))
    {
        auto*                    s = const_cast<Series*>(shown);
        const std::vector<float> other(6 * 6, 0.5f);
        if (auto* line = dynamic_cast<LineSeries*>(s))
            line->append(1e6f, 0.0f);
        else if (auto* dots = dynamic_cast<ScatterSeries*>(s))
            dots->append(1e6f, 0.0f);
        else if (auto* chunked = dynamic_cast<ChunkedLineSeries*>(s))
            chunked->erase_before(1e30f);
        else if (auto* states = dynamic_cast<StateSeries*>(s))
            states->append_state(1e6, "another state");
        else if (auto* image = dynamic_cast<ImageSeries*>(s))
            image->set_data(other, 6, 6);
        else if (auto* contour = dynamic_cast<ContourSeries*>(s))
            contour->set_data(other, 6, 6);
        else if (auto* line3 = dynamic_cast<LineSeries3D*>(s))
            line3->append(0.1, 0.1, 0.1);
        else if (auto* dots3 = dynamic_cast<ScatterSeries3D*>(s))
        {
            dots3->set_point_x(0, 0.1);
            dots3->trim_to_max_points(2);
            dots3->color_values({}).sizes({});
        }
        else if (auto* surface = dynamic_cast<SurfaceSeries*>(s))
            surface->set_data(std::span<const float>(other).first(6),
                              std::span<const float>(other).first(6),
                              other);
        else if (auto* mesh = dynamic_cast<MeshSeries*>(s))
        {
            mesh->set_vertices(other);
            mesh->set_indices(std::vector<uint32_t>{2, 1, 0});
        }
        else
            continue;
        const Series& series = *s;
        types.insert(typeid(series));
    }
    EXPECT_EQ(types.size(), 10u);
    for (size_t i = 0; i < copies.size(); ++i)
    {
        std::vector<std::vector<uint8_t>> written;
        ASSERT_TRUE(copies[i].write(
            [&written](std::span<const uint8_t> b)
            {
                written.emplace_back(b.begin(), b.end());
                return true;
            },
            BLOCK));
        EXPECT_EQ(written, before[i]) << i;
    }

    // A writer that stops stops the series.
    ChunkedLineSeries c;
    c.append_batch(test::fixture_ramp(10, 1.0f), test::fixture_ramp(10, 2.0f));
    int calls = 0;
    EXPECT_FALSE(write_samples(
        c,
        [&calls](std::span<const uint8_t>)
        {
            ++calls;
            return false;
        },
        BLOCK));
    EXPECT_EQ(calls, 1);
}

// Another thread writes the values of the moment of the copy while the series
// gets new ones; taking the copy copies no values.
TEST(DocSamples, ALentImageIsWrittenWhileTheSeriesChanges)
{
    const std::vector<float> old(64 * 64, 1.0f);
    ImageSeries              image(old, 64, 64);
    LineSeries3D             path(old, old, old);
    const float* const       pixels = image.data().data();
    const float* const       points = path.x_data().data();
    ImageSeries              image_read;
    LineSeries3D             path_read;
    {
        SamplesCopy image_copy(image);
        SamplesCopy path_copy(path);
        EXPECT_EQ(image.data().data(), pixels);
        EXPECT_EQ(path.x_data().data(), points);
        std::thread writer(
            [&]
            {
                const auto into = [](Series& s)
                { return [&s](std::span<const uint8_t> b) { return apply_samples(b, s); }; };
                EXPECT_TRUE(image_copy.write(into(image_read)));
                EXPECT_TRUE(path_copy.write(into(path_read)));
            });
        for (int i = 0; i < 20; ++i)
        {
            image.set_data(std::vector<float>(64 * 64, 2.0f), 64, 64);
            path.set_point_x(0, 2.0);
            path.append(3.0, 3.0, 3.0);
        }
        writer.join();
    }
    EXPECT_TRUE(std::ranges::equal(image_read.data(), old));
    EXPECT_TRUE(std::ranges::equal(path_read.x_data(), old));
    EXPECT_EQ(image.data()[0], 2.0f);
    EXPECT_EQ(path.point_count(), old.size() + 20);

    // With the copies gone, the series changes its own values in place.
    const float* const own = image.data().data();
    image.set_data(old, 64, 64);
    EXPECT_EQ(image.data().data(), own);
    // A copy of a series never shares them.
    const ImageSeries twin(image);
    EXPECT_NE(twin.data().data(), own);
    EXPECT_TRUE(std::ranges::equal(twin.data(), old));
}

TEST(DocDocument, BuildAndFinishMatchApplyDocument)
{
    constexpr size_t BLOCK = 4;
    Figure           src;
    test::build_fixture_figure(src);
    test::add_sample_variety(src);
    const fb::FigureDocT doc     = capture_document(src);
    const auto           samples = test::samples_of(src, BLOCK);

    Figure dst;
    auto   series = build_document(doc, dst);
    ASSERT_TRUE(series.has_value());
    ASSERT_EQ(series->size(), doc.series.size());
    const std::vector<const Series*> srcs = document_series(src);
    for (size_t i = 0; i < series->size(); ++i)
    {
        ASSERT_NE((*series)[i], nullptr);
        for (const auto& bytes : encode_samples(*srcs[i], BLOCK))
            ASSERT_TRUE(apply_samples(bytes, *(*series)[i]));
    }
    finish_document(doc, *series);

    test::expect_same_doc(capture_document(dst), doc);
    test::expect_same_samples(test::samples_of(dst, BLOCK), samples);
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

TEST(DocDocument, ShapesKeepTheirSeconds)
{
    constexpr double  T = 1'734'000'000.0;
    ShapeSeries       made;
    const std::vector px{T, T + 4.0, T + 2.0};
    const std::vector py{0.0, 0.0, 3.0};
    fb::ShapesStateT  state;
    ShapeSeries       read;
    made.rect(T + 1.0, 2.0, 10.0, 3.0).polygon(px, py).rect(1.0, 2.0, 10.0, 3.0);
    state = capture(made);
    ASSERT_EQ(state.shapes.size(), 3u);
    // Written twice only where floats are not enough.
    EXPECT_EQ(state.shapes[0]->params64.size(), 4u);
    EXPECT_EQ(state.shapes[1]->poly_x64, px);
    EXPECT_TRUE(state.shapes[1]->poly_y64.empty());
    EXPECT_TRUE(state.shapes[2]->params64.empty());
    apply(state, read);
    ASSERT_EQ(read.shapes().size(), 3u);
    EXPECT_EQ(read.shapes()[0].params[0], T + 1.0);
    EXPECT_EQ(read.shapes()[1].poly_x, px);
    EXPECT_EQ(read.shapes()[1].poly_y, py);
    EXPECT_EQ(read.shapes()[2].params[0], 1.0);
}

TEST(DocDocument, BoundsCountsFromOutside)
{
    // Each of these sizes an allocation: a file or message cannot ask for more
    // than the schema's range.
    constexpr int HUGE_INT = std::numeric_limits<int>::max();

    Figure fig;
    fig.subplot(1, 1, 1);
    HistogramSeries     h;
    fb::HistogramStateT hs;
    hs.bins = HUGE_INT;
    apply(hs, h);
    EXPECT_EQ(h.bins(), 1000000);

    ViolinSeries     v;
    fb::ViolinStateT vs;
    vs.resolution = HUGE_INT;
    apply(vs, v);
    EXPECT_EQ(v.resolution(), 100000);

    ContourSeries     c;
    fb::ContourStateT cs;
    cs.level_count = HUGE_INT;
    apply(cs, c);
    EXPECT_EQ(c.level_count(), 1000);

    SurfaceSeries     sf;
    fb::SurfaceStateT ss;
    ss.contour_levels = HUGE_INT;
    apply(ss, sf);
    EXPECT_EQ(sf.contour_levels(), 1000);

    ChunkedLineSeries     cl;
    fb::ChunkedLineStateT cls;
    cls.chunk_size = std::numeric_limits<uint64_t>::max();
    apply(cls, cl);
    EXPECT_EQ(cl.chunk_size(), size_t{1} << 24);

    ShapeSeries      sh;
    fb::ShapesStateT shs;
    auto             def = std::make_unique<fb::ShapeDefT>();
    def->segments        = HUGE_INT;
    shs.shapes.push_back(std::move(def));
    apply(shs, sh);
    ASSERT_EQ(sh.shapes().size(), 1u);
    EXPECT_EQ(sh.shapes()[0].segments, 65536);

    // A grid too large to lay out is refused.
    fb::FigureDocT doc = capture_document(fig);
    doc.grid_rows      = 100000;
    doc.grid_cols      = 100000;
    Figure dst;
    EXPECT_FALSE(apply_document(doc, dst));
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
