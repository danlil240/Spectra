// Older .spectra files keep loading.  tests/data/spectra/ holds files saved by
// earlier writers; each test loads one and compares the figure it gives with
// the figure that wrote it, through the document state.
//
// Both files are test::build_fixture_figure() saved as version 7, the format
// of every release so far and the last before the document state:
// - v7_all_types.spectra by DISABLED_WriteFixture at 8cbc3092 (without the
//   sample variety), the last version 7 writer, which saves every series type;
// - v7_v0.5.3_all_types.spectra by release 0.5.3.
// v8_all_types.spectra is the fixture with the sample variety, saved as
// version 8 (the document state) by DISABLED_WriteFixture; it must load
// exactly.

#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <streambuf>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/colormap.hpp>
#include <spectra/axes3d.hpp>
#include <string>

#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "doc_fixture.hpp"
#include "ui/workspace/figure_serializer.hpp"

namespace
{
std::atomic<size_t> g_bytes{0};
std::atomic<size_t> g_most{std::numeric_limits<size_t>::max()};
}   // namespace

// Not inlined: GCC would see free() on a pointer from operator new and warn.
#if defined(__GNUC__)
    #define NOT_INLINED __attribute__((noinline))
#else
    #define NOT_INLINED
#endif

// Counts what is allocated, and fails once when that is more than g_most.
NOT_INLINED void* operator new(std::size_t n)
{
    if (g_bytes.fetch_add(n, std::memory_order_relaxed) + n <= g_most)
        if (void* p = std::malloc(n ? n : 1))
            return p;
    g_most = std::numeric_limits<size_t>::max();
    throw std::bad_alloc();
}
NOT_INLINED void* operator new(std::size_t n, const std::nothrow_t&) noexcept
{
    g_bytes.fetch_add(n, std::memory_order_relaxed);
    return std::malloc(n ? n : 1);
}
NOT_INLINED void operator delete(void* p, const std::nothrow_t&) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p) noexcept
{
    std::free(p);
}
NOT_INLINED void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}

using namespace spectra;
using namespace spectra::doc;

namespace
{

std::string fixture_path(const char* name)
{
    return std::string(SPECTRA_SOURCE_DIR) + "/tests/data/spectra/" + name;
}

}   // namespace

// Writes the fixture, with test::add_sample_variety(), using the writer of
// this build, to $SPECTRA_FIXTURE_OUT.
TEST(DocImport, DISABLED_WriteFixture)
{
    const char* out = std::getenv("SPECTRA_FIXTURE_OUT");
    ASSERT_NE(out, nullptr);
    Figure fig;
    test::build_fixture_figure(fig);
    test::add_sample_variety(fig);
    ASSERT_TRUE(FigureSerializer::save(out, fig));
}

namespace
{

// Loads @p name and compares it with the fixture figure, allowing for what
// version 7 stores as fixed that was automatic.
using Adjust = std::function<void(fb::FigureDocT& want, const fb::FigureDocT& got)>;

// @p not_written: series types the writer skipped.  @p adjust: what else the
// writer lost, set in @p want from @p got.
void check_version7_file(const char*                     name,
                         const std::set<fb::SeriesKind>& not_written = {},
                         const Adjust&                   adjust      = {})
{
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(fixture_path(name), loaded));
    Figure built;
    test::build_fixture_figure(built);
    const fb::FigureDocT got  = capture_document(loaded);
    fb::FigureDocT       want = capture_document(built);

    // Samples, in the same order; the chunked line in one buffer.
    constexpr size_t BLOCK        = size_t{1} << 20;
    const auto       got_samples  = test::samples_of(loaded, BLOCK);
    auto             want_samples = test::samples_of(built, BLOCK);
    ASSERT_EQ(want_samples.size(), want.series.size());
    for (size_t i = want.series.size(); i-- > 0;)
        if (not_written.contains(want.series[i]->kind.type))
        {
            want.series.erase(want.series.begin() + static_cast<std::ptrdiff_t>(i));
            want_samples.erase(want_samples.begin() + static_cast<std::ptrdiff_t>(i));
        }

    // Version 7 stored these automatic values as fixed ones, so they load as
    // set: the 3D axes' x and y limits, the image's extent, and the contour's
    // levels and colour range.
    ASSERT_EQ(got.axes.size(), want.axes.size());
    ASSERT_EQ(got.series.size(), want.series.size());
    for (size_t i = 0; i < want.axes.size(); ++i)
        if (auto* w = want.axes[i]->axes.AsAxes3DState())
        {
            const auto* g = got.axes[i]->axes.AsAxes3DState();
            ASSERT_TRUE(g && g->x_limits && g->y_limits);
            w->x_limits = std::make_unique<fb::Limits>(*g->x_limits);
            w->y_limits = std::make_unique<fb::Limits>(*g->y_limits);
        }
    for (size_t i = 0; i < want.series.size(); ++i)
    {
        if (auto* w = want.series[i]->kind.AsImageState())
        {
            const auto* g = got.series[i]->kind.AsImageState();
            ASSERT_TRUE(g && g->extent);
            w->extent = std::make_unique<fb::Extent>(*g->extent);
        }
        if (auto* w = want.series[i]->kind.AsContourState())
        {
            const auto* g = got.series[i]->kind.AsContourState();
            ASSERT_TRUE(g && g->colormap_range && !g->levels.empty());
            w->level_count    = g->level_count;
            w->levels         = g->levels;
            w->colormap_range = std::make_unique<fb::Range>(*g->colormap_range);
        }
    }
    if (adjust)
        adjust(want, got);
    test::expect_same_doc(got, want);

    // Version 7 stored a contour's node coordinates always, so they load as
    // explicit.
    ASSERT_EQ(got_samples.size(), want_samples.size());
    for (size_t i = 0; i < want_samples.size(); ++i)
        for (size_t k = 0; k < want_samples[i].size() && k < got_samples[i].size(); ++k)
            if (auto* w = want_samples[i][k].samples.AsContourData())
                if (const auto* g = got_samples[i][k].samples.AsContourData())
                {
                    EXPECT_TRUE(w->x_coords.empty() && !g->x_coords.empty());
                    w->x_coords = g->x_coords;
                    w->y_coords = g->y_coords;
                }
    test::expect_same_samples(got_samples, want_samples);
}

}   // namespace

TEST(DocImport, Version7FileLoads)
{
    check_version7_file("v7_all_types.spectra");
}

TEST(DocImport, Version7FileFromRelease053Loads)
{
    // Release 0.5.3 did not save these series types, colorbar labels or grid
    // cells (the 3D axes moves up to the next free cell).  It saved the label
    // size of its day, 14 px, the default then.  Its loader keeps saved
    // limits that differ from the autoscale as fixed: without the skipped
    // series the first axes' y range is narrower, so it loads as set.
    check_version7_file("v7_v0.5.3_all_types.spectra",
                        {fb::SeriesKind::StemState,
                         fb::SeriesKind::ChunkedLineState,
                         fb::SeriesKind::ShapesState,
                         fb::SeriesKind::CustomState,
                         fb::SeriesKind::Shapes3DState},
                        [](fb::FigureDocT& want, const fb::FigureDocT& got)
                        {
                            for (size_t i = 0; i < want.axes.size(); ++i)
                            {
                                auto&       w = *want.axes[i];
                                const auto& g = *got.axes[i];
                                if (auto* a = w.axes.AsAxesState())
                                {
                                    a->label_size     = 14.0f;
                                    a->colorbar_label = "";
                                }
                                if (auto* a = w.axes.AsAxes3DState())
                                {
                                    a->label_size = 14.0f;
                                    w.cell        = 2;
                                }
                                if (i == 0)
                                {
                                    const auto* ga = g.axes.AsAxesState();
                                    ASSERT_TRUE(ga && ga->y_limits);
                                    w.axes.AsAxesState()->y_limits =
                                        std::make_unique<fb::Limits>(*ga->y_limits);
                                }
                            }
                        });
}

// ─── Version 8 ───────────────────────────────────────────────────────────────

namespace
{

void expect_same_figure(const Figure& got, const Figure& want)
{
    constexpr size_t BLOCK = size_t{1} << 20;
    test::expect_same_doc(capture_document(got), capture_document(want));
    test::expect_same_samples(test::samples_of(got, BLOCK), test::samples_of(want, BLOCK));
}

void build_full_fixture(Figure& fig)
{
    test::build_fixture_figure(fig);
    test::add_sample_variety(fig);
}

}   // namespace

TEST(DocImport, Version8FileLoads)
{
    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(fixture_path("v8_all_types.spectra"), loaded));
    Figure built;
    build_full_fixture(built);
    expect_same_figure(loaded, built);
}

TEST(DocImport, Version8RoundTripsThroughAStream)
{
    Figure src;
    build_full_fixture(src);
    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    expect_same_figure(dst, src);
}

// Figure-level state is applied when the document is read, before the
// samples: shared axes and a style sheet must survive the samples arriving.
TEST(DocImport, Version8KeepsSharedAxesAndStyle)
{
    Figure src;
    ASSERT_TRUE(src.apply_style("paper"));
    const auto x = test::fixture_ramp(8, 1.0f);
    src.subplot(2, 1, 1).line(x, test::fixture_ramp(8, 2.0f)).label("a");
    src.subplot(2, 1, 2).line(x, test::fixture_ramp(8, -1.0f, 5.0f)).label("b");
    src.subplot(2, 1, 2).xlim(-1.0, 20.0);
    src.share_x(ShareAxes::All);
    src.share_y(ShareAxes::Col);

    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    expect_same_figure(dst, src);
    EXPECT_EQ(dst.style_name(), "paper");
    EXPECT_EQ(dst.share_x(), ShareAxes::All);
    EXPECT_EQ(dst.share_y(), ShareAxes::Col);
}

// Links made on single axes, as a flight log's presets and matplotlib's sharex= make them, have
// no share mode of the figure.
TEST(DocImport, Version8KeepsAxesThatShareWithEachOther)
{
    Figure     src;
    const auto x = test::fixture_ramp(8, 1.0f);
    for (int i = 1; i <= 4; ++i)
        src.subplot(4, 1, i).line(x, test::fixture_ramp(8, 1.0f));
    const auto axes = [](Figure& fig, size_t i) -> Axes& { return *fig.axes_mut()[i]; };
    axes(src, 0).twinx().line(x, test::fixture_ramp(8, 3.0f));
    axes(src, 2).sharex(axes(src, 0));
    axes(src, 3).sharey(axes(src, 1));

    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    expect_same_figure(dst, src);
    axes(dst, 2).xlim(2.0, 3.0);
    EXPECT_DOUBLE_EQ(axes(dst, 0).x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(axes(dst, 0).twin()->x_limits().min, 2.0);
    EXPECT_NE(axes(dst, 1).x_limits().min, 2.0);
    axes(dst, 3).ylim(4.0, 5.0);
    EXPECT_DOUBLE_EQ(axes(dst, 1).y_limits().min, 4.0);
    EXPECT_NE(axes(dst, 0).y_limits().min, 4.0);
}

// The live window of a streaming plot (Axes::presented_buffer) was in neither
// the document nor version 7 files: a saved live plot lost its time window.
TEST(DocImport, Version8KeepsTheLiveWindow)
{
    Figure src;
    Axes&  live = src.subplot(1, 3, 1);
    live.line(test::fixture_ramp(50, 0.1f), test::fixture_ramp(50, 1.0f)).label("live");
    live.presented_buffer(2.5f);
    live.ylim(-1.0, 60.0);   // a fixed y range stays with the window
    Axes& pinned = src.subplot(1, 3, 2);
    pinned.line(test::fixture_ramp(50, 0.1f), test::fixture_ramp(50, 1.0f)).label("pinned");
    pinned.presented_buffer(1.0f);
    pinned.set_presented_buffer_right_edge(3.0);
    // Panned: explicit x limits pause following but keep the window.
    Axes& panned = src.subplot(1, 3, 3);
    panned.line(test::fixture_ramp(50, 0.1f), test::fixture_ramp(50, 1.0f)).label("panned");
    panned.presented_buffer(2.0f);
    panned.xlim(1.0, 2.0);
    ASSERT_FALSE(panned.is_presented_buffer_following());

    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    expect_same_figure(dst, src);

    ASSERT_EQ(dst.axes().size(), 3u);
    const Axes& a = *dst.axes()[0];
    EXPECT_TRUE(a.is_presented_buffer_following());
    EXPECT_FLOAT_EQ(a.presented_buffer_seconds(), 2.5f);
    EXPECT_FALSE(a.presented_buffer_right_edge().has_value());
    ASSERT_TRUE(a.explicit_ylim().has_value());
    EXPECT_EQ(a.explicit_ylim()->max, 60.0);
    EXPECT_EQ(a.presented_buffer_head(), live.presented_buffer_head());

    const Axes& b = *dst.axes()[1];
    EXPECT_FLOAT_EQ(b.presented_buffer_seconds(), 1.0f);
    ASSERT_TRUE(b.presented_buffer_right_edge().has_value());
    EXPECT_EQ(*b.presented_buffer_right_edge(), 3.0);

    const Axes& c = *dst.axes()[2];
    EXPECT_TRUE(c.has_presented_buffer());
    EXPECT_FLOAT_EQ(c.presented_buffer_seconds(), 2.0f);
    EXPECT_FALSE(c.is_presented_buffer_following());
    ASSERT_TRUE(c.explicit_xlim().has_value());
    EXPECT_EQ(c.explicit_xlim()->min, 1.0);
    EXPECT_EQ(c.explicit_xlim()->max, 2.0);
}

// A twin shows its host's live window.  Files written before that saved a twin
// without one: loading it must not end the host's.
TEST(DocImport, ATwinWithoutALiveWindowKeepsTheHostsOne)
{
    Axes host;
    host.presented_buffer(2.0f);
    const auto saved_twin = capture(Axes{});
    Axes&      twin       = host.twinx();
    apply(saved_twin, twin);
    EXPECT_FLOAT_EQ(host.presented_buffer_seconds(), 2.0f);
    EXPECT_TRUE(twin.is_presented_buffer_following());
}

// Version 7 wrote scatter, 3D scatter and surface colormaps as one byte, so a
// user colormap (Colormap::from_colors) came back as Viridis.
TEST(DocImport, Version8KeepsUserColormaps)
{
    const std::vector<Color> stops{{1.0f, 0.0f, 0.0f, 1.0f},
                                   {0.0f, 1.0f, 0.0f, 0.5f},
                                   {0.0f, 0.0f, 1.0f, 1.0f}};
    const Colormap           user = Colormap::from_colors(stops).reversed(true);
    const auto               x    = test::fixture_ramp(9, 1.0f);

    Figure src;
    src.subplot(1, 2, 1).scatter(x, x).color_values(x).colormap(user);
    Axes3D& a3 = src.subplot3d(1, 2, 2);
    a3.scatter3d(x, x, x).color_values(x).colormap(user);
    const auto g = test::fixture_ramp(3, 1.0f);
    a3.surface(g, g, test::fixture_ramp(9, 0.5f)).colormap(user);

    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    std::istringstream in(out.str(), std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    expect_same_figure(dst, src);

    const auto series = document_series(dst);
    ASSERT_EQ(series.size(), 3u);
    const Colormap* got[] = {&dynamic_cast<const ScatterSeries*>(series[0])->cmap(),
                             &dynamic_cast<const ScatterSeries3D*>(series[1])->cmap(),
                             &dynamic_cast<const SurfaceSeries*>(series[2])->cmap()};
    for (const Colormap* cm : got)
    {
        EXPECT_TRUE(cm->is_custom());
        EXPECT_TRUE(cm->is_reversed());
        ASSERT_EQ(cm->custom_colors().size(), stops.size());
        for (size_t i = 0; i < stops.size(); ++i)
        {
            EXPECT_EQ(cm->custom_colors()[i].g, stops[i].g);
            EXPECT_EQ(cm->custom_colors()[i].a, stops[i].a);
        }
    }
}

namespace
{

// A hand-built version 8 file.
struct V8File
{
    std::string bytes;
    V8File()
    {
        put<uint32_t>(0x53504346);   // "SPCF"
        put<uint32_t>(8);
    }
    template <class T>
    void put(T v)
    {
        bytes.append(reinterpret_cast<const char*>(&v), sizeof v);
    }
    void chunk(uint16_t tag, std::string_view body, std::optional<uint32_t> len = {})
    {
        put<uint16_t>(tag);
        put<uint32_t>(len.value_or(static_cast<uint32_t>(body.size())));
        bytes.append(body);
    }
    void end() { chunk(0xFFFF, {}); }
    bool loads() const
    {
        std::istringstream in(bytes, std::ios::binary);
        Figure             fig;
        return FigureSerializer::load(in, fig);
    }
};

constexpr uint16_t TAG_DOCUMENT       = 0x0070;
constexpr uint16_t TAG_SERIES_SAMPLES = 0x0071;

std::string as_string(const std::vector<uint8_t>& v)
{
    return {reinterpret_cast<const char*>(v.data()), v.size()};
}

std::string samples_body(uint32_t index, const std::vector<uint8_t>& data)
{
    std::string s(reinterpret_cast<const char*>(&index), 4);
    return s + as_string(data);
}

}   // namespace

TEST(DocImport, Version8RejectsMalformedFiles)
{
    Figure src;
    src.subplot(1, 1, 1).line(std::vector<float>{1, 2}, std::vector<float>{3, 4});
    const std::string doc  = as_string(encode(capture_document(src)));
    const auto        data = encode_samples(*document_series(src)[0])[0];

    V8File good;
    good.chunk(TAG_DOCUMENT, doc);
    good.chunk(TAG_SERIES_SAMPLES, samples_body(0, data));
    good.end();
    EXPECT_TRUE(good.loads());

    // A series without its samples, and a file without its end marker.
    V8File no_samples;
    no_samples.chunk(TAG_DOCUMENT, doc);
    no_samples.end();
    EXPECT_FALSE(no_samples.loads());

    V8File no_end;
    no_end.chunk(TAG_DOCUMENT, doc);
    no_end.chunk(TAG_SERIES_SAMPLES, samples_body(0, data));
    EXPECT_FALSE(no_end.loads());

    V8File no_document;
    no_document.end();
    EXPECT_FALSE(no_document.loads());

    V8File samples_first;
    samples_first.chunk(TAG_SERIES_SAMPLES, samples_body(0, data));
    samples_first.chunk(TAG_DOCUMENT, doc);
    samples_first.end();
    EXPECT_FALSE(samples_first.loads());

    V8File bad_index;
    bad_index.chunk(TAG_DOCUMENT, doc);
    bad_index.chunk(TAG_SERIES_SAMPLES, samples_body(1, data));
    bad_index.end();
    EXPECT_FALSE(bad_index.loads());

    V8File two_documents;
    two_documents.chunk(TAG_DOCUMENT, doc);
    two_documents.chunk(TAG_DOCUMENT, doc);
    two_documents.end();
    EXPECT_FALSE(two_documents.loads());

    V8File garbage_document;
    garbage_document.chunk(TAG_DOCUMENT, "not a flatbuffer at all");
    garbage_document.end();
    EXPECT_FALSE(garbage_document.loads());

    // A length past the end of the stream: refused before allocating 4 GB.
    V8File huge;
    huge.chunk(TAG_DOCUMENT, doc, 0xFFFFFFF0u);
    EXPECT_FALSE(huge.loads());

    // A grid too large to lay out (it would size the axes list).
    fb::FigureDocT big = capture_document(src);
    big.grid_rows      = 1 << 20;
    big.grid_cols      = 1 << 20;
    V8File huge_grid;
    huge_grid.chunk(TAG_DOCUMENT, as_string(encode(big)));
    huge_grid.end();
    EXPECT_FALSE(huge_grid.loads());

    V8File newer;
    newer.bytes[4] = 9;   // version 9
    newer.chunk(TAG_DOCUMENT, doc);
    newer.end();
    EXPECT_FALSE(newer.loads());
}

// ─── File safety ─────────────────────────────────────────────────────────────

namespace
{

// Offsets of every chunk start in a .spectra stream, and the end marker's.
std::vector<size_t> chunk_starts(const std::string& bytes)
{
    std::vector<size_t> out;
    size_t              pos = 8;   // magic, version
    while (pos + 6 <= bytes.size())
    {
        out.push_back(pos);
        uint16_t tag = 0;
        uint32_t len = 0;
        std::memcpy(&tag, bytes.data() + pos, 2);
        std::memcpy(&len, bytes.data() + pos + 2, 4);
        if (tag == 0xFFFF)
            break;
        pos += 6 + len;
    }
    return out;
}

bool loads(const std::string& bytes)
{
    std::istringstream in(bytes, std::ios::binary);
    Figure             fig;
    return FigureSerializer::load(in, fig);
}

// A stream buffer that takes @p limit bytes, then fails.
class FailingBuf : public std::streambuf
{
   public:
    explicit FailingBuf(size_t limit) : left_(limit) {}

   protected:
    int_type overflow(int_type c) override
    {
        if (left_ == 0 || traits_type::eq_int_type(c, traits_type::eof()))
            return traits_type::eof();
        --left_;
        return c;
    }
    std::streamsize xsputn(const char*, std::streamsize n) override
    {
        const auto k = std::min<std::streamsize>(n, static_cast<std::streamsize>(left_));
        left_ -= static_cast<size_t>(k);
        return k;
    }

   private:
    size_t left_;
};

}   // namespace

// A file cut off anywhere before its end marker is refused.
TEST(DocImport, Version8RefusesTruncatedFiles)
{
    Figure src;
    build_full_fixture(src);
    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(out, src));
    const std::string bytes = out.str();
    ASSERT_TRUE(loads(bytes));

    const auto starts = chunk_starts(bytes);
    ASSERT_GT(starts.size(), 3u);
    ASSERT_EQ(starts.back() + 6, bytes.size());   // ends with the end marker
    for (size_t cut : starts)
    {
        EXPECT_FALSE(loads(bytes.substr(0, cut))) << "cut at chunk start " << cut;
        EXPECT_FALSE(loads(bytes.substr(0, cut + 3))) << "cut in chunk header " << cut;
    }
    // And inside a chunk body.
    for (size_t i = 0; i + 1 < starts.size(); ++i)
    {
        if (starts[i + 1] - starts[i] > 8)
        {
            EXPECT_FALSE(loads(bytes.substr(0, (starts[i] + starts[i + 1]) / 2)));
        }
    }
}

// Whatever a damaged file says about its lengths and counts, reading it ends
// and takes little memory.
TEST(DocImport, DamagedFilesAreReadWithinTheirSize)
{
    constexpr size_t LIMIT = size_t{128} << 20;
    for (const char* name :
         {"v7_all_types.spectra", "v7_v0.5.3_all_types.spectra", "v8_all_types.spectra"})
    {
        std::ifstream     in(fixture_path(name), std::ios::binary);
        const std::string good{std::istreambuf_iterator<char>(in),
                               std::istreambuf_iterator<char>()};
        ASSERT_GT(good.size(), 1000u);
        for (const uint32_t value : {0xFFFFFFFFu, 0x3FFFFFFFu, 0u})
        {
            for (size_t at = 8; at + 4 <= good.size(); ++at)
            {
                std::string bad = good;
                std::memcpy(bad.data() + at, &value, sizeof(value));
                g_bytes = 0;
                g_most  = LIMIT;
                loads(bad);
                g_most = std::numeric_limits<size_t>::max();
                EXPECT_LT(g_bytes, LIMIT)
                    << name << ": " << std::hex << value << std::dec << " at " << at;
            }
        }
    }
}

TEST(DocImport, SaveFailsWhenTheStreamFails)
{
    Figure src;
    build_full_fixture(src);
    std::ostringstream full(std::ios::binary);
    ASSERT_TRUE(FigureSerializer::save(full, src));
    const size_t size = full.str().size();
    for (size_t limit : {size_t{0}, size_t{4}, size / 3, size / 2, size - 1})
    {
        FailingBuf   buf(limit);
        std::ostream os(&buf);
        EXPECT_FALSE(FigureSerializer::save(os, src)) << "stream fails after " << limit;
    }
}

// Saving to a path writes beside it and renames: a failed save keeps the file.
TEST(DocImport, FailedSaveKeepsTheOldFile)
{
    namespace fs         = std::filesystem;
    const fs::path  dir  = fs::temp_directory_path() / "spectra_doc_import_save";
    const fs::path  path = dir / "kept.spectra";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    Figure first;
    first.subplot(1, 1, 1).line(std::vector<float>{1, 2}, std::vector<float>{3, 4}).label("first");
    ASSERT_TRUE(FigureSerializer::save(path.string(), first));
    EXPECT_FALSE(fs::exists(path.string() + ".tmp"));

    // The temporary file cannot be made (a folder has its name).
    fs::create_directories(path.string() + ".tmp");
    Figure second;
    second.subplot(1, 1, 1)
        .line(std::vector<float>{5, 6}, std::vector<float>{7, 8})
        .label("second");
    EXPECT_FALSE(FigureSerializer::save(path.string(), second));

    Figure loaded;
    ASSERT_TRUE(FigureSerializer::load(path.string(), loaded));
    expect_same_figure(loaded, first);

    fs::remove(path.string() + ".tmp", ec);
    ASSERT_TRUE(FigureSerializer::save(path.string(), second));
    Figure again;
    ASSERT_TRUE(FigureSerializer::load(path.string(), again));
    expect_same_figure(again, second);
    fs::remove_all(dir, ec);
}

// A figure file that does not load leaves the figure it was opened into as it
// was (File > Open Figure into the active figure).
TEST(DocImport, ReadCheckedRefusesADamagedFile)
{
    namespace fs         = std::filesystem;
    const fs::path  dir  = fs::temp_directory_path() / "spectra_doc_import_checked";
    const fs::path  good = dir / "good.spectra";
    const fs::path  bad  = dir / "bad.spectra";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    Figure src;
    build_full_fixture(src);
    ASSERT_TRUE(FigureSerializer::save(good.string(), src));
    std::string bytes;
    {
        std::ifstream f(good, std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    {
        std::ofstream f(bad, std::ios::binary);
        f << bytes.substr(0, bytes.size() / 2);
    }

    const auto checked = FigureSerializer::read_checked(good.string());
    ASSERT_TRUE(checked.has_value());
    EXPECT_EQ(*checked, bytes);
    EXPECT_FALSE(FigureSerializer::read_checked(bad.string()).has_value());
    EXPECT_FALSE(FigureSerializer::read_checked((dir / "missing.spectra").string()).has_value());
    fs::remove_all(dir, ec);
}
