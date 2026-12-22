// Samples that a float cannot hold keep their exact values in files, in the
// windows' copies of a figure and in the append request.

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <limits>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <sstream>
#include <string>
#include <vector>

#include "agent/window_replica.hpp"
#include "core/series_columns.hpp"
#include "daemon/figure_store.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/figure_document.hpp"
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
    Points p{.x_offset = s.x_offset(), .y_offset = s.y_offset()};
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
