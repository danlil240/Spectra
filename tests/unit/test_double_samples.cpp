// Samples that a float cannot hold keep their exact values in files, in the
// windows' copies of a figure and in the append request.

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <span>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "agent/window_replica.hpp"
#include <spectra/axes3d.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_shapes3d.hpp>

#include "core/series_columns.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
#include "ipc/figure_ops.hpp"
#include "ui/accessibility/accessible_summary.hpp"
#include "ui/app/commands/plugin_export_commands.hpp"
#include "ui/commands/plot_kind.hpp"
#include "ui/commands/series_clipboard.hpp"
#include "ui/commands/series_combine.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/workspace/figure_serializer.hpp"

using namespace spectra;

namespace
{

constexpr double EPOCH = 1'700'000'000.0;
constexpr double NaN   = std::numeric_limits<double>::quiet_NaN();

struct Points
{
    std::vector<double> x, y;
    double              x_offset = 0.0, y_offset = 0.0;

    bool operator==(const Points& o) const
    {
        const auto same = [](const std::vector<double>& a, const std::vector<double>& b)
        {
            return std::equal(a.begin(),
                              a.end(),
                              b.begin(),
                              b.end(),
                              [](double p, double q)
                              { return p == q || (std::isnan(p) && std::isnan(q)); });
        };
        return same(x, o.x) && same(y, o.y) && x_offset == o.x_offset && y_offset == o.y_offset;
    }
};

// The samples as stored, and the offsets.
template <class S>
Points points_of(const S& s)
{
    Points p;
    p.x_offset = s.x_offset();
    p.y_offset = s.y_offset();
    for (size_t i = 0; i < s.point_count(); ++i)
    {
        p.x.push_back(s.x_at(i));
        p.y.push_back(s.y_at(i));
    }
    return p;
}

Points points_of(const Series& s)
{
    if (auto* c = dynamic_cast<const ChunkedLineSeries*>(&s))
        return points_of(*c);
    if (auto* l = dynamic_cast<const LineSeries*>(&s))
        return points_of(*l);
    return points_of(dynamic_cast<const ScatterSeries&>(s));
}

const Series& series(const Figure& fig, size_t i)
{
    return *fig.axes()[0]->series()[i];
}

// Seconds since 1970, 24 hours after the first sample, at 1 kHz.
double day_later(int i)
{
    return EPOCH + 86'400.0 + i * 1e-3;
}

// One series of each type that keeps doubles, in every way they come about.
void add_all(Axes& ax)
{
    std::vector<double> t, v;
    for (int i = 0; i < 100; ++i)
    {
        t.push_back(day_later(i));
        v.push_back(i == 7 ? NaN : std::sin(0.1 * i));
    }
    t.front() = EPOCH;
    ax.line(t, v);   // offset chosen from the range
    ax.scatter(t, v);

    auto& streamed = ax.line();   // offset picked by the first append
    auto& dots     = ax.scatter();
    for (size_t i = 0; i < t.size(); ++i)
    {
        streamed.append(t[i], v[i]);
        dots.append(t[i], 5000.0 + v[i]);
    }

    auto& chunked = ax.chunked_line();   // chunks of floats, then of doubles
    chunked.set_chunk_size(16);
    for (int i = 0; i < 40; ++i)
        chunked.append(static_cast<float>(i), 0.5f);
    for (int i = 0; i < 40; ++i)
        chunked.append(40.0 + i * 0.1, 0.1 * i);

    ax.line(std::vector<float>{1.f, 2.f, 3.f}, std::vector<float>{4.f, 5.f, 6.f});
}

uint32_t file_version(const std::string& bytes)
{
    uint32_t v = 0;
    std::memcpy(&v, bytes.data() + 4, sizeof(v));
    return v;
}

std::string saved(const Figure& fig)
{
    std::ostringstream out(std::ios::binary);
    EXPECT_TRUE(FigureSerializer::save(out, fig));
    return out.str();
}

// A line of doubles of @p n points.
std::vector<uint8_t> line_buffer(const std::vector<double>& x, const std::vector<double>& y)
{
    LineSeries s(x, y);
    return doc::encode_samples(s).front();
}

// The backend's store and one window that shows figure `id`.
struct Store
{
    daemon::FigureStore     store;
    daemon::WindowFeed      feed{store};
    uint64_t                id = store.create_figure("f");
    ipc::DocumentReceiver   receiver;
    ipc::FigureDocument     cache;
    std::unique_ptr<Figure> window;

    Store() { store.add_axes(id); }

    uint32_t add(const std::string& type)
    {
        uint32_t index = 0;
        store.add_series_with_diff(id, "s", type, 0, index);
        return index;
    }
    void take(const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
            if (auto event = receiver.receive(m))
            {
                const auto taken = agent::take_document(cache,
                                                        window != nullptr,
                                                        std::move(*event),
                                                        window.get(),
                                                        nullptr);
                if (!window || taken.rebuild)
                    window = ipc::build_figure(cache);
                ASSERT_TRUE(window);
            }
    }
    void show() { take(ipc::document_messages(feed.documents({id})[0], 1, 1, 1)); }
    void publish(std::vector<ipc::DiffOp> ops)
    {
        ipc::StateDiffPayload diff, rest;
        diff.ops = std::move(ops);
        for (auto& u : feed.window_updates(diff, 1, rest, [](uint64_t) { return true; }))
            take(u.messages);
    }
    void expect_same(const char* what)
    {
        SCOPED_TRACE(what);
        const Figure& own = *store.live_figure(id);
        ASSERT_TRUE(window);
        const auto rebuilt = ipc::build_figure(cache);
        ASSERT_TRUE(rebuilt);
        for (size_t i = 0; i < own.axes()[0]->series().size(); ++i)
        {
            EXPECT_TRUE(points_of(series(own, i)) == points_of(series(*window, i))) << i;
            EXPECT_TRUE(points_of(series(own, i)) == points_of(series(*rebuilt, i))) << i;
        }
    }
};

}   // namespace

TEST(DoubleSamples, BuffersKeepEveryValueAndTheOffsets)
{
    Figure src;
    add_all(src.subplot(1, 1, 1));
    Figure     dst;
    const auto doc = doc::capture_document(src);
    ASSERT_TRUE(doc::build_document(doc, dst));
    for (size_t i = 0; i < src.axes()[0]->series().size(); ++i)
    {
        auto& to = *dst.axes()[0]->series()[i];
        for (const auto& b : doc::encode_samples(series(src, i), 24))
            ASSERT_TRUE(doc::apply_samples(b, to));
        EXPECT_TRUE(points_of(series(src, i)) == points_of(to)) << i;
    }
}

TEST(DoubleSamples, ValuesThatFitAFloatStayFloats)
{
    const std::vector<double> whole = {1.0, 2.0, 0.5, NaN};
    const std::vector<double> tenth = {0.1, 0.2, 0.3, 0.4};
    // Each axis on its own.
    const auto d = doc::decode<doc::fb::SeriesDataT>(line_buffer(whole, tenth));
    ASSERT_TRUE(d);
    const auto* l = d->samples.AsLineData();
    ASSERT_TRUE(l);
    EXPECT_EQ(l->x.size(), 4u);
    EXPECT_TRUE(l->x64.empty());
    EXPECT_TRUE(l->y.empty());
    EXPECT_EQ(l->y64, tenth);

    // Each block of a chunked line on its own.
    ChunkedLineSeries c;
    for (int i = 0; i < 4; ++i)
        c.append(static_cast<float>(i), 0.0f);
    for (int i = 0; i < 4; ++i)
        c.append(4.1 + i, 0.0);
    const auto blocks = doc::encode_samples(c, 4);
    ASSERT_EQ(blocks.size(), 2u);
    EXPECT_FALSE(
        doc::decode<doc::fb::SeriesDataT>(blocks[0])->samples.AsChunkedLineData()->x.empty());
    EXPECT_EQ(doc::decode<doc::fb::SeriesDataT>(blocks[1])->samples.AsChunkedLineData()->x64.size(),
              4u);
}

TEST(DoubleSamples, RejectsAxesOfDifferentLengths)
{
    doc::fb::SeriesDataT d;
    doc::fb::LineDataT   l;
    l.x64 = {0.1, 0.2, 0.3};
    l.y   = {1.f, 2.f};
    d.samples.Set(l);
    EXPECT_FALSE(doc::client_samples_ok(doc::encode(d)));
    LineSeries s;
    EXPECT_FALSE(doc::append_points(doc::encode(d), s));
    EXPECT_EQ(s.point_count(), 0u);

    doc::fb::ChunkedLineDataT c;
    c.x64 = l.x64;
    c.y   = l.y;
    d.samples.Set(c);
    ChunkedLineSeries cs;
    EXPECT_FALSE(doc::apply_samples(doc::encode(d), cs));
}

TEST(DoubleSamples, PendingSeriesTakesThemAtCommit)
{
    const std::vector<double> x = {EPOCH, day_later(1), day_later(2)};
    const std::vector<double> y = {0.1, 0.2, 0.3};
    LineSeries                src(x, y);
    LineSeries                dst;
    dst.set_thread_safe(true);
    ASSERT_TRUE(doc::apply_samples(doc::encode_samples(src).front(), dst));
    ASSERT_TRUE(doc::append_points(doc::encode_points(src, 1, 2), dst));
    ASSERT_TRUE(dst.commit_pending());
    Points want = points_of(src);
    want.x.insert(want.x.end(), {want.x[1], want.x[2]});
    want.y.insert(want.y.end(), {want.y[1], want.y[2]});
    EXPECT_TRUE(points_of(dst) == want);
}

TEST(DoubleSamples, AnEditedPointAndItsUndoAreExact)
{
    const std::vector<double> x = {EPOCH, day_later(1), day_later(2)};
    for (const bool scatter : {false, true})
    {
        std::unique_ptr<Series> s;
        if (scatter)
            s = std::make_unique<ScatterSeries>(x, x);
        else
            s = std::make_unique<LineSeries>(x, x);
        const Points              before = points_of(*s);
        const auto                old    = doc::encode_points(*s, 1, 1);
        std::unique_ptr<Series>   other;
        const std::vector<double> v = {0.1, 0.2};
        if (scatter)
            other = std::make_unique<ScatterSeries>(v, v);
        else
            other = std::make_unique<LineSeries>(v, v);
        ASSERT_TRUE(doc::apply_points(doc::encode_points(*other, 0, 1), 1, *s));
        EXPECT_EQ(points_of(*s).x[1], 0.1);
        ASSERT_TRUE(doc::apply_points(old, 1, *s));
        EXPECT_TRUE(points_of(*s) == before);
    }
}

TEST(DoubleSamples, FilesKeepThem)
{
    Figure src;
    add_all(src.subplot(1, 1, 1));
    const std::string  bytes = saved(src);
    std::istringstream in(bytes, std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    ASSERT_EQ(dst.axes()[0]->series().size(), src.axes()[0]->series().size());
    for (size_t i = 0; i < src.axes()[0]->series().size(); ++i)
        EXPECT_TRUE(points_of(series(src, i)) == points_of(series(dst, i))) << i;
}

// Release 0.6.0 reads version 8 and would show a series of doubles as empty: it
// must refuse the file.  It still opens a file without any.
TEST(DoubleSamples, OnlyAFileWithDoublesHasTheNewVersion)
{
    Figure doubles;
    add_all(doubles.subplot(1, 1, 1));
    EXPECT_EQ(file_version(saved(doubles)), 9u);

    Figure floats;
    floats.subplot(1, 1, 1).line(std::vector<double>{1.0, 2.0}, std::vector<double>{0.5, 0.25});
    EXPECT_EQ(file_version(saved(floats)), 8u);
}

namespace
{
// Metres: a float holds the northing to half a metre only.
constexpr double NORTH = 5'250'000.0;

using Doubles = std::vector<double>;

Doubles copy_of(const SampleChunk& c)
{
    Doubles out;
    for (size_t i = 0; i < c.size(); ++i)
        out.push_back(c[i]);
    return out;
}

// Every number of a 3D series.
std::vector<Doubles> numbers_of(const Series& s)
{
    if (auto* l = dynamic_cast<const LineSeries3D*>(&s))
        return {copy_of(l->x_samples()), copy_of(l->y_samples()), copy_of(l->z_samples())};
    if (auto* p = dynamic_cast<const ScatterSeries3D*>(&s))
        return {copy_of(p->x_samples()), copy_of(p->y_samples()), copy_of(p->z_samples())};
    if (auto* f = dynamic_cast<const SurfaceSeries*>(&s))
        return {copy_of(f->x_grid_samples()),
                copy_of(f->y_grid_samples()),
                copy_of(f->z_samples())};
    if (auto* m = dynamic_cast<const MeshSeries*>(&s))
        return {copy_of(m->vertex_samples())};
    std::vector<Doubles> out;
    for (const ShapeDef3D& d : dynamic_cast<const ShapeSeries3D&>(s).shapes())
        out.emplace_back(std::begin(d.params), std::end(d.params));
    return out;
}

void add_all_3d(Axes3D& ax)
{
    const Doubles x{0.1, 0.2, 0.3};
    const Doubles y{NORTH + 0.01, NORTH + 0.02, NORTH + 0.03};
    const Doubles z{1.0, 2.0, 3.0};
    ax.line3d(x, y, z);
    ax.scatter3d(y, z, x);
    ax.surface(x, y, Doubles{1, 2, 3, 4, 5, 6, 7, 8, 9.1});
    ax.mesh(
        Doubles{0, NORTH + 0.01, 0, 0, 0, 1, 1, NORTH + 0.01, 0, 0, 0, 1, 0, NORTH + 1, 0, 0, 0, 1},
        std::vector<uint32_t>{0, 1, 2});
    ax.shapes3d().sphere(0.0, NORTH + 0.01, 0.0, 0.1).box(0.0, 0.0, 0.0, 1.0, 2.0, 3.0);
}
}   // namespace

TEST(DoubleSamples, FilesAndBuffersKeep3DOnes)
{
    Figure src;
    add_all_3d(src.subplot3d(1, 1, 1));
    const std::string bytes = saved(src);
    // Older releases show the floats beside them, so they may open the file.
    EXPECT_EQ(file_version(bytes), 8u);
    std::istringstream in(bytes, std::ios::binary);
    Figure             dst;
    ASSERT_TRUE(FigureSerializer::load(in, dst));
    const auto& from = src.all_axes()[0]->series();
    const auto& to   = dst.all_axes()[0]->series();
    ASSERT_EQ(to.size(), from.size());
    for (size_t i = 0; i < from.size(); ++i)
        EXPECT_EQ(numbers_of(*to[i]), numbers_of(*from[i])) << i;

    // A save in the background writes a copy taken before.
    LineSeries3D     line(Doubles{0.1}, Doubles{NORTH + 0.01}, Doubles{1.0});
    const auto       before = numbers_of(line);
    doc::SamplesCopy copy(line);
    LineSeries3D     restored;
    line.set_point_y(0, 0.0);
    EXPECT_TRUE(copy.write([&](std::span<const uint8_t> bytes)
                           { return doc::apply_samples(bytes, restored); }));
    EXPECT_EQ(numbers_of(restored), before);
}

TEST(DoubleSamples, A3DBufferHasFloatsForOldReadersAndLoadsWithoutDoubles)
{
    Figure fig;
    add_all_3d(fig.subplot3d(1, 1, 1));
    const auto& series = fig.all_axes()[0]->series();
    auto        line   = doc::decode<doc::fb::SeriesDataT>(doc::encode_samples(*series[0]).front());
    auto*       l      = line->samples.AsLine3DData();
    ASSERT_TRUE(l);
    EXPECT_EQ(l->y[0], static_cast<float>(NORTH + 0.01));
    EXPECT_EQ(l->y64[0], NORTH + 0.01);
    EXPECT_TRUE(l->z64.empty());   // floats hold it

    // As a release before the doubles writes it.
    l->x64.clear();
    l->y64.clear();
    LineSeries3D old;
    ASSERT_TRUE(doc::apply_samples(doc::encode(*line), old));
    EXPECT_EQ(numbers_of(old)[1], Doubles(l->y.begin(), l->y.end()));

    auto  surface = doc::decode<doc::fb::SeriesDataT>(doc::encode_samples(*series[2]).front());
    auto* s       = surface->samples.AsSurfaceData();
    ASSERT_TRUE(s);
    EXPECT_FALSE(s->z64.empty());
    s->x_grid64.clear();
    s->y_grid64.clear();
    s->z64.clear();
    SurfaceSeries old_surface;
    ASSERT_TRUE(doc::apply_samples(doc::encode(*surface), old_surface));
    EXPECT_EQ(old_surface.z_values().back(), 9.1f);
    EXPECT_TRUE(old_surface.z_samples().doubles().empty());

    // Doubles that do not match the grid are refused.
    s->z64 = {1.0, 2.0};
    EXPECT_FALSE(doc::apply_samples(doc::encode(*surface), old_surface));
}

TEST(DoubleSamples, PointsOfA3DSeriesAreExact)
{
    const Doubles x{0.1, 0.2, 0.3};
    const Doubles y{NORTH + 0.01, NORTH + 0.02, NORTH + 0.03};
    LineSeries3D  s(x, y, x);
    const auto    whole = doc::encode_samples(s).front();
    const auto    part  = doc::encode_points(s, 1, 2);
    EXPECT_TRUE(doc::same_points(part, doc::points_slice(whole, 1, 2)));
    EXPECT_EQ(doc::find_points(s, part, 2), std::optional<size_t>(1));

    s.set_point_y(1, NORTH + 0.5);
    s.set_point_y(2, NORTH + 0.6);
    EXPECT_EQ(doc::find_points(s, part, 2), std::nullopt);
    ASSERT_TRUE(doc::apply_points(part, 1, s, false));
    EXPECT_EQ(numbers_of(s)[1], y);

    // Written into a buffer, its floats stay the same numbers.
    LineSeries3D edited(x, y, x);
    edited.set_point_y(0, NORTH + 7.01);
    auto bytes = whole;
    ASSERT_TRUE(doc::rewrite_points(bytes, 0, doc::encode_points(edited, 0, 1)));
    EXPECT_EQ(bytes, doc::encode_samples(edited).front());
}

TEST(DoubleSamples, WindowsGetThem)
{
    Store          b;
    const uint32_t line = b.add("line"), dots = b.add("scatter");
    b.show();

    std::vector<double> x, y;
    for (int i = 0; i < 50; ++i)
    {
        x.push_back(i == 0 ? EPOCH : day_later(i));
        y.push_back(0.1 * i);
    }
    ASSERT_TRUE(b.store.set_series_samples(b.id, line, line_buffer(x, y)));
    ScatterSeries sc(x, y);
    ASSERT_TRUE(b.store.set_series_samples(b.id, dots, doc::encode_samples(sc).front()));
    ipc::DiffOp none;
    none.figure_id = b.id;
    b.publish({none});
    b.expect_same("replaced");

    for (int k = 0; k < 200; ++k)
        b.publish({b.store.append_series_data(b.id, line, {k + 0.1, k + 0.2, k + 0.3, k + 0.4}),
                   b.store.append_series_data(b.id, dots, {k + 0.1, k + 0.2})});
    b.expect_same("appended");
    const auto p = points_of(series(*b.window, 0));
    EXPECT_EQ(p.x.back(), 199.3);
    EXPECT_EQ(p.y.back(), 199.4);

    for (int k = 0; k < 50; ++k)
        b.publish({b.store.append_series_data(b.id, line, {k + 0.1, k + 0.2}, 20),
                   b.store.append_series_data(b.id, dots, {k + 0.1, k + 0.2}, 20)});
    b.expect_same("rolling");
    EXPECT_EQ(points_of(series(*b.window, 0)).x.size(), 20u);
    EXPECT_EQ(points_of(series(*b.window, 1)).x.size(), 20u);
}

TEST(DoubleSamples, WindowsGetThoseOf3DStreams)
{
    daemon::FigureStore store;
    const uint64_t      id = store.create_figure("f");
    store.add_axes(id, 0, 1, 0, 1, true);
    daemon::WindowFeed      feed{store};
    ipc::DocumentReceiver   receiver;
    ipc::FigureDocument     cache;
    std::unique_ptr<Figure> window;
    const auto              take = [&](const std::vector<ipc::Message>& messages)
    {
        for (const auto& m : messages)
            if (auto event = receiver.receive(m))
            {
                const bool shown = window != nullptr;
                if (agent::take_document(cache, shown, std::move(*event), window.get(), nullptr)
                        .rebuild
                    || !shown)
                    window = ipc::build_figure(cache);
            }
    };
    uint32_t line = 0, dots = 0;
    store.add_series_with_diff(id, "l", "line3d", 0, line);
    store.add_series_with_diff(id, "s", "scatter3d", 0, dots);
    take(ipc::document_messages(feed.documents({id})[0], 1, 1, 1));

    for (int k = 0; k < 30; ++k)
    {
        const Doubles         point{0.1 * k, NORTH + 0.01 * k, 1.0 * k};
        ipc::StateDiffPayload diff, rest;
        diff.ops = {store.append_series_data(id, line, point),
                    store.append_series_data(id, dots, point, 20)};
        for (auto& u : feed.window_updates(diff, 1, rest, [](uint64_t) { return true; }))
            take(u.messages);
    }
    ASSERT_TRUE(window);
    const auto& own    = store.live_figure(id)->all_axes()[0]->series();
    const auto& shown  = window->all_axes()[0]->series();
    const auto  l      = numbers_of(*own[0]);
    const auto  newest = numbers_of(*own[1]);
    ASSERT_EQ(l[1].size(), 30u);
    ASSERT_EQ(newest[1].size(), 20u);
    EXPECT_EQ(l[1].back(), NORTH + 0.01 * 29);
    EXPECT_EQ(newest[1].front(), NORTH + 0.01 * 10);
    for (size_t i = 0; i < 2; ++i)
        EXPECT_EQ(numbers_of(*shown[i]), numbers_of(*own[i])) << i;
}

// Topics publish absolute doubles, usually seconds since 1970.
TEST(DoubleSamples, RetainedTopicSamplesAreExact)
{
    Store          b;
    const uint32_t line = b.add("line");
    b.show();
    b.publish({b.store.set_series_points(b.id, line, {day_later(1), 0.1, day_later(2), 0.2})});
    b.publish({b.store.append_series_data(b.id, line, {day_later(3), 0.3}, 4096)});
    b.expect_same("topic");
    const auto p = points_of(series(*b.window, 0));
    ASSERT_EQ(p.x.size(), 3u);
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(p.x_offset + p.x[i], day_later(i + 1));
}

// 16 bytes a point: a line that fits a message as floats may not as doubles.
TEST(DoubleSamples, ALongSeriesComesInSeveralMessages)
{
    const size_t        n = ipc::DOCUMENT_POINT_BLOCK * 2 + 3;
    std::vector<double> x(n), y(n);
    for (size_t i = 0; i < n; ++i)
    {
        x[i] = 0.1 * static_cast<double>(i);
        y[i] = x[i];
    }
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  sc = ax.scatter(x, y);
    sc.color_values(std::vector<float>(n, 1.0f));
    const auto d = ipc::capture_figure_document(fig, 1);
    ASSERT_TRUE(d);
    ASSERT_EQ(d->samples.size(), 3u);
    for (const auto& s : d->samples)
        EXPECT_LT(s.data.size() + 1024, ipc::MAX_PAYLOAD_SIZE);
    const auto  copy = ipc::build_figure(*d);
    const auto& got  = dynamic_cast<const ScatterSeries&>(series(*copy, 0));
    ASSERT_EQ(got.point_count(), n);
    EXPECT_EQ(got.color_values_data().size(), n);
    for (const size_t i : {size_t{0}, n / 2, n - 1})
        EXPECT_EQ(got.x_at(i), sc.x_at(i));
}

// Its ops carry the same buffers: all of them reach the series again.
TEST(DoubleSamples, OpsApplyEveryBufferOfALongSeries)
{
    const auto expect_points = [](const Series& s, double edited)
    {
        const auto p = points_of(s);
        ASSERT_EQ(p.x.size(), 10u);
        for (size_t i = 0; i < 10; ++i)
        {
            EXPECT_EQ(p.x_offset + p.x[i], day_later(static_cast<int>(i)));
            EXPECT_EQ(p.y_offset + p.y[i], i == 1 ? edited : 0.1 * static_cast<double>(i));
        }
    };
    std::vector<double> x(10), y(10);
    for (size_t i = 0; i < 10; ++i)
    {
        x[i] = day_later(static_cast<int>(i));
        y[i] = 0.1 * static_cast<double>(i);
    }
    for (const bool scatter : {false, true})
    {
        SCOPED_TRACE(scatter ? "scatter" : "line");
        Figure  fig;
        auto&   ax = fig.subplot(1, 1, 1);
        Series& s =
            scatter ? static_cast<Series&>(ax.scatter(x, y)) : static_cast<Series&>(ax.line(x, y));
        auto d = ipc::capture_figure_document(fig, 1);
        ASSERT_TRUE(d);
        const auto blocks = doc::encode_point_blocks(s, 4);
        ASSERT_EQ(blocks.size(), 3u);

        // A series deleted and made again (an undo's Create).
        ipc::SeriesOp create;
        ASSERT_TRUE(ipc::create_op_for(fig, s, create));
        create.samples = blocks;
        ipc::SeriesOp remove;
        remove.kind   = ipc::SeriesOp::Kind::Remove;
        remove.series = s.node_id();
        ASSERT_TRUE(ipc::apply_ops(fig, std::vector{remove, create}, ipc::OpsMode::Strict));
        expect_points(series(fig, 0), 0.1);

        // Its samples replaced.
        ipc::SeriesOp samples;
        samples.kind    = ipc::SeriesOp::Kind::Samples;
        samples.series  = remove.series;
        samples.samples = blocks;
        ASSERT_TRUE(ipc::apply_ops(fig, std::span(&samples, 1), ipc::OpsMode::Strict));
        expect_points(series(fig, 0), 0.1);

        // A point of the first buffer rewritten, in the document.
        ipc::SeriesOp points;
        points.kind   = ipc::SeriesOp::Kind::Points;
        points.series = remove.series;
        points.index  = 1;
        {
            Figure  other;
            auto&   oax = other.subplot(1, 1, 1);
            Series& o   = scatter ? static_cast<Series&>(oax.scatter(x, y))
                                  : static_cast<Series&>(oax.line(x, y));
            if (auto* l = dynamic_cast<LineSeries*>(&o))
                l->set_point_y(1, 7.0f);
            else
                dynamic_cast<ScatterSeries&>(o).set_point_y(1, 7.0f);
            points.samples = {doc::encode_points(o, 1, 1)};
        }
        ASSERT_TRUE(ipc::apply_ops(*d, std::vector{samples, points}));
        const auto built = ipc::build_figure(*d);
        ASSERT_TRUE(built);
        expect_points(series(*built, 0), points_of(series(*built, 0)).y_offset + 7.0);
        std::vector<ipc::SeriesOp> inverse;
        ASSERT_TRUE(ipc::invert_ops(*d, std::span(&points, 1), inverse));
        EXPECT_EQ(inverse[0].samples, points.samples);
    }
}

TEST(DoubleSamples, AppendRequestPicksItsType)
{
    ipc::ReqAppendDataPayload p;
    p.figure_id  = 1;
    p.data       = {1.0, 0.5, 2.0, 0.25};
    const auto f = ipc::encode_req_append_data(p);
    EXPECT_EQ(ipc::decode_req_append_data(f)->data, p.data);
    p.data       = {1.1, 0.5, 2.0, 0.25};
    const auto d = ipc::encode_req_append_data(p);
    EXPECT_EQ(ipc::decode_req_append_data(d)->data, p.data);
    EXPECT_GE(d.size(), f.size() + 16);
}

// ─── The app's own copies ───────────────────────────────────────────────────

TEST(DoubleSamples, CopyPasteAndPlotAsKeepThem)
{
    Figure src;
    add_all(src.subplot(1, 1, 1));
    for (const size_t i : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{5}})
    {
        const Series& from = series(src, i);
        Figure        dst;
        Series*       pasted =
            SeriesClipboard::paste_to(dst.subplot(1, 1, 1), SeriesClipboard::snapshot(from));
        ASSERT_TRUE(pasted);
        EXPECT_TRUE(points_of(from) == points_of(*pasted)) << i;

        const bool line = dynamic_cast<const LineSeries*>(&from) != nullptr;
        const auto snap = snapshot_as(from, line ? PlotKind::Scatter : PlotKind::Line);
        ASSERT_TRUE(snap);
        Series* other = SeriesClipboard::paste_to(dst.subplot(1, 1, 1), *snap);
        ASSERT_TRUE(other);
        EXPECT_TRUE(points_of(from) == points_of(*other)) << i;
    }
}

// Twice the y at the same times.
SeriesTransformSpec doubled()
{
    SeriesTransformSpec spec;
    spec.suffix = "x2";
    spec.fn     = [](std::span<const double> x,
                 std::span<const double> y,
                 std::vector<double>&    rx,
                 std::vector<double>&    ry)
    {
        rx.assign(x.begin(), x.end());
        ry.assign(y.begin(), y.end());
        for (double& v : ry)
            v *= 2.0;
    };
    return spec;
}

TEST(DoubleSamples, ATransformKeepsTheTimesAndItsUndoTheSamples)
{
    for (const auto mode : {SeriesTransformMode::Copy, SeriesTransformMode::Overwrite})
    {
        Figure fig;
        add_all(fig.subplot(1, 1, 1));
        Axes&        ax     = *fig.axes()[0];
        Series*      target = ax.series_mut()[0].get();
        const Points before = points_of(*target);
        UndoManager  undo;
        const auto   result = apply_series_transform({{&ax, target}}, doubled(), mode, &undo);
        ASSERT_EQ(result.applied, 1u);
        const Series& out = mode == SeriesTransformMode::Copy ? *result.created.at(0) : *target;
        EXPECT_EQ(points_of(out).x, before.x);
        EXPECT_EQ(out.x_offset(), before.x_offset);
        EXPECT_DOUBLE_EQ(points_of(out).y[1] + points_of(out).y_offset,
                         2.0 * (before.y[1] + before.y_offset));
        undo.undo();
        EXPECT_TRUE(points_of(series(fig, 0)) == before);
    }
}

// Two 1 kHz streams of one clock, a day after their origins.
TEST(DoubleSamples, CombiningTwoLongStreamsKeepsEverySample)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    auto&  a  = ax.line();
    auto&  b  = ax.scatter();
    a.append(EPOCH, 0.0);
    b.append(EPOCH + 0.37, 0.0);
    for (int i = 0; i < 100; ++i)
    {
        const double t = EPOCH + 86'400.0 + i * 1e-3;
        a.append(t, 3.0 * i);
        b.append(t, 1.0 * i);
    }
    const std::vector<SeriesTransformTarget> both{{&ax, &a}, {&ax, &b}};
    SeriesTransformSpec                      spec;
    ASSERT_TRUE(make_combine_spec(both, SeriesCombineOp::Difference, spec));
    const auto result = apply_series_transform(both, spec, SeriesTransformMode::Copy, nullptr);
    ASSERT_EQ(result.created.size(), 1u);
    const Series& out = *result.created[0];
    const Points  p   = points_of(out);
    ASSERT_EQ(p.x.size(), 102u);   // both origins, then one sample per instant
    for (int i = 0; i < 100; ++i)
    {
        const size_t k = static_cast<size_t>(i) + 2;
        EXPECT_NEAR(p.x_offset + p.x[k], EPOCH + 86'400.0 + i * 1e-3, 1e-6);
        EXPECT_FLOAT_EQ(static_cast<float>(p.y[k]), 2.0f * static_cast<float>(i));
    }
}

TEST(DoubleSamples, ThePluginExportWritesThem)
{
    Figure fig;
    fig.subplot(1, 1, 1).line(std::vector<double>{EPOCH, EPOCH + 86'400.001, EPOCH + 86'400.002},
                              std::vector<double>{0.1, 0.5, 1.0 / 3.0});
    const std::string json = figure_to_export_json(fig);
    EXPECT_NE(json.find("1700086400.001"), std::string::npos) << json;
    EXPECT_NE(json.find("1700086400.002"), std::string::npos) << json;
    EXPECT_NE(json.find("0.3333333333333333"), std::string::npos) << json;
}

TEST(DoubleSamples, TheSummaryAddsTheOffset)
{
    LineSeries s;
    s.append(EPOCH, 5000.0);
    s.append(EPOCH + 1.0, NaN);
    s.append(EPOCH + 2.0, 5010.0);
    const std::string text = accessible_series_summary(s, 0);
    EXPECT_NE(text.find("5000"), std::string::npos) << text;
    EXPECT_NE(text.find("5010"), std::string::npos) << text;
}
