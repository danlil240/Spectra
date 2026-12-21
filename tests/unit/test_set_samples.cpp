// REQ_SET_SAMPLES: a series takes the samples of a SeriesData buffer whole,
// with its double origins and the kind properties it already has; a box plot
// or violin rebuilds at its place.  The buffers come from the series' own
// encode_samples() or from a hand-built value; the window update carries them.

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_stats.hpp>

#include "daemon/figure_store.hpp"
#include "daemon/python_message_handler.hpp"
#include "daemon/window_feed.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"

#include "support/series_samples.hpp"

namespace doc = spectra::doc;
namespace fb  = doc::fb;
namespace ipc = spectra::ipc;

using spectra::daemon::FigureStore;
using spectra::daemon::SamplesChunkAssembler;
using spectra::daemon::WindowFeed;
using spectra::test::doc_of;
using spectra::test::samples_in;
using spectra::test::samples_of;
using spectra::test::series_data;

namespace
{

// Adds a series of @p type to axes 0 and returns its index.
uint32_t add_series(FigureStore& model, uint64_t figure_id, const std::string& type)
{
    uint32_t index = 0;
    model.add_series_with_diff(figure_id, "s", type, 0, index);
    return index;
}

// A copy of a span of floats (std::vector has no span constructor).
std::vector<float> floats(std::span<const float> s)
{
    return std::vector<float>(s.begin(), s.end());
}

}   // namespace

TEST(SetSamples, AddSeriesBuildsItsType)
{
    using KindCheck = std::function<bool(const fb::SeriesEntryT&)>;

    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const std::vector<std::pair<std::string, KindCheck>> kinds = {
        {"line", [](const auto& e) { return e.kind.AsLineState() != nullptr; }},
        {"scatter", [](const auto& e) { return e.kind.AsScatterState() != nullptr; }},
        {"bar", [](const auto& e) { return e.kind.AsBarState() != nullptr; }},
        {"histogram", [](const auto& e) { return e.kind.AsHistogramState() != nullptr; }},
        {"band", [](const auto& e) { return e.kind.AsBandState() != nullptr; }},
        {"stem", [](const auto& e) { return e.kind.AsStemState() != nullptr; }},
        {"box", [](const auto& e) { return e.kind.AsBoxPlotState() != nullptr; }},
        {"violin", [](const auto& e) { return e.kind.AsViolinState() != nullptr; }},
        {"image", [](const auto& e) { return e.kind.AsImageState() != nullptr; }},
        {"contour", [](const auto& e) { return e.kind.AsContourState() != nullptr; }},
        {"chunked_line", [](const auto& e) { return e.kind.AsChunkedLineState() != nullptr; }},
        {"shapes", [](const auto& e) { return e.kind.AsShapesState() != nullptr; }},
        {"custom:plugin_type",
         [](const auto& e)
         { return e.kind.AsCustomState() != nullptr && e.plugin_type == "plugin_type"; }},
    };
    for (size_t i = 0; i < kinds.size(); ++i)
    {
        add_series(model, fig, kinds[i].first);
        const auto d = doc_of(model, fig);
        ASSERT_TRUE(d);
        ASSERT_EQ(d->series.size(), i + 1) << kinds[i].first;
        EXPECT_TRUE(kinds[i].second(*d->series[i])) << kinds[i].first;
    }

    FigureStore    model3;
    const uint64_t fig3 = model3.create_figure("f");
    model3.add_axes(fig3, 0, 1, 0, 1, true);
    const std::vector<std::pair<std::string, KindCheck>> kinds3 = {
        {"line3d", [](const auto& e) { return e.kind.AsLine3DState() != nullptr; }},
        {"scatter3d", [](const auto& e) { return e.kind.AsScatter3DState() != nullptr; }},
        {"surface", [](const auto& e) { return e.kind.AsSurfaceState() != nullptr; }},
        {"mesh", [](const auto& e) { return e.kind.AsMeshState() != nullptr; }},
        {"shapes3d", [](const auto& e) { return e.kind.AsShapes3DState() != nullptr; }},
    };
    for (size_t i = 0; i < kinds3.size(); ++i)
    {
        uint32_t index = 0;
        model3.add_series_with_diff(fig3, "s", kinds3[i].first, 0, index);
        const auto d = doc_of(model3, fig3);
        ASSERT_TRUE(d);
        ASSERT_EQ(d->series.size(), i + 1) << kinds3[i].first;
        EXPECT_TRUE(kinds3[i].second(*d->series[i])) << kinds3[i].first;
    }

    // A 3D type on a 2D axes: a slot with no series.  It has no document
    // entry, yet takes a valid buffer of its type.
    FigureStore    unbuilt;
    const uint64_t fig_u = unbuilt.create_figure("f");
    unbuilt.add_axes(fig_u);
    const uint32_t idx = add_series(unbuilt, fig_u, "line3d");
    const auto     du  = doc_of(unbuilt, fig_u);
    ASSERT_TRUE(du);
    EXPECT_TRUE(du->series.empty());
    const auto buf = samples_of<spectra::LineSeries3D>(
        [](auto& s)
        {
            const std::vector<float> v{0.f, 1.f};
            s.set_x(v);
            s.set_y(v);
            s.set_z(v);
        });
    std::string why;
    int         code = 0;
    EXPECT_TRUE(unbuilt.set_series_samples(fig_u, idx, buf, &why, &code)) << why;
}

TEST(SetSamples, LineTakesSamplesAndOffsets)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t idx = add_series(model, fig, "line");

    fb::SeriesDataT sd;
    sd.x_offset = 1.7e9;
    sd.y_offset = -5.0;
    fb::LineDataT line;
    line.x = {0.f, 1.f, 2.f};
    line.y = {3.f, 4.f, 5.f};
    sd.samples.Set(line);

    std::string why;
    int         code = 0;
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(sd), &why, &code)) << why;

    const auto got = samples_in(model, fig, idx);
    ASSERT_TRUE(got);
    EXPECT_DOUBLE_EQ(got->x_offset, 1.7e9);
    EXPECT_DOUBLE_EQ(got->y_offset, -5.0);
    const auto* l = got->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x, (std::vector<float>{0.f, 1.f, 2.f}));
    EXPECT_EQ(l->y, (std::vector<float>{3.f, 4.f, 5.f}));

    const auto* s = model.live_figure(fig)->axes()[0]->series()[0].get();
    EXPECT_DOUBLE_EQ(s->x_offset(), 1.7e9);
}

TEST(SetSamples, BarHistogramImageContourSurface)
{
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "bar");
        const auto     buf = samples_of<spectra::BarSeries>(
            [](auto& b)
            {
                const std::vector<float> p{0.f, 1.f, 2.f}, h{3.f, 4.f, 5.f};
                b.set_data(p, h);
            });
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;
        const auto got = samples_in(model, fig, idx);
        ASSERT_TRUE(got);
        const auto* d = got->samples.AsBarData();
        ASSERT_NE(d, nullptr);
        EXPECT_EQ(d->positions, (std::vector<float>{0.f, 1.f, 2.f}));
        EXPECT_EQ(d->heights, (std::vector<float>{3.f, 4.f, 5.f}));
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "histogram");
        const auto     buf = samples_of<spectra::HistogramSeries>(
            [](auto& h)
            {
                const std::vector<float> v{1.f, 2.f, 3.f, 4.f};
                h.set_data(v, 4);
            });
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;
        const auto got = samples_in(model, fig, idx);
        ASSERT_TRUE(got);
        const auto* d = got->samples.AsHistogramData();
        ASSERT_NE(d, nullptr);
        EXPECT_EQ(d->values, (std::vector<float>{1.f, 2.f, 3.f, 4.f}));
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "image");
        const auto     buf = samples_of<spectra::ImageSeries>(
            [](auto& im)
            {
                const std::vector<float> v{1.f, 2.f, 3.f, 4.f, 5.f, 6.f};
                im.set_data(v, 2, 3);
            });
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;
        const auto got = samples_in(model, fig, idx);
        ASSERT_TRUE(got);
        const auto* d = got->samples.AsImageData();
        ASSERT_NE(d, nullptr);
        EXPECT_EQ(d->cols, 2);
        EXPECT_EQ(d->rows, 3);
        EXPECT_EQ(d->values.size(), 6u);
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "contour");
        const auto     buf = samples_of<spectra::ContourSeries>(
            [](auto& c)
            {
                const std::vector<float> v{1.f, 2.f, 3.f, 4.f, 5.f, 6.f};
                c.set_data(v, 2, 3);
            });
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;
        const auto got = samples_in(model, fig, idx);
        ASSERT_TRUE(got);
        const auto* d = got->samples.AsContourData();
        ASSERT_NE(d, nullptr);
        EXPECT_EQ(d->cols, 2);
        EXPECT_EQ(d->rows, 3);
        EXPECT_EQ(d->z, (std::vector<float>{1.f, 2.f, 3.f, 4.f, 5.f, 6.f}));
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig, 0, 1, 0, 1, true);
        const uint32_t idx = add_series(model, fig, "surface");
        const auto     buf = samples_of<spectra::SurfaceSeries>(
            [](auto& s)
            {
                const std::vector<float> x{0.f, 1.f}, y{0.f, 1.f}, z{1.f, 2.f, 3.f, 4.f};
                s.set_data(x, y, z);
            });
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;
        const auto got = samples_in(model, fig, idx);
        ASSERT_TRUE(got);
        const auto* d = got->samples.AsSurfaceData();
        ASSERT_NE(d, nullptr);
        EXPECT_EQ(d->x_grid, (std::vector<float>{0.f, 1.f}));
        EXPECT_EQ(d->y_grid, (std::vector<float>{0.f, 1.f}));
        EXPECT_EQ(d->z, (std::vector<float>{1.f, 2.f, 3.f, 4.f}));
    }
}

TEST(SetSamples, BoxTakesSamplesTwice)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    add_series(model, fig, "line");
    const uint32_t box = add_series(model, fig, "box");
    add_series(model, fig, "line");

    const auto first = samples_of<spectra::BoxPlotSeries>(
        [](auto& b)
        {
            const std::vector<float> a{10.f, 20.f, 30.f, 40.f, 50.f}, c{15.f, 25.f, 35.f, 45.f};
            b.add_box(1.0f, a);
            b.add_box(2.0f, c);
        });
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, box, first, &why)) << why;

    const auto d0 = doc_of(model, fig);
    ASSERT_TRUE(d0);
    ASSERT_EQ(d0->series.size(), 3u);
    const uint64_t node_id = d0->series[box]->id;

    const auto second = samples_of<spectra::BoxPlotSeries>(
        [](auto& b)
        {
            const std::vector<float> v{1.f, 2.f, 3.f};
            b.add_box(3.0f, v);
        });
    ASSERT_TRUE(model.set_series_samples(fig, box, second, &why)) << why;

    const auto got = samples_in(model, fig, box);
    ASSERT_TRUE(got);
    const auto* bd = got->samples.AsBoxPlotData();
    ASSERT_NE(bd, nullptr);
    ASSERT_EQ(bd->boxes.size(), 1u);
    EXPECT_FLOAT_EQ(static_cast<float>(bd->boxes[0]->position), 3.0f);

    // Same series at its place: node ID, kind, position in the axes, order.
    const auto d1 = doc_of(model, fig);
    ASSERT_TRUE(d1);
    ASSERT_EQ(d1->series.size(), 3u);
    EXPECT_EQ(d1->series[box]->id, node_id);
    EXPECT_NE(d1->series[box]->kind.AsBoxPlotState(), nullptr);
    EXPECT_NE(d1->series[0]->kind.AsLineState(), nullptr);
    EXPECT_NE(d1->series[2]->kind.AsLineState(), nullptr);
    EXPECT_NE(dynamic_cast<const spectra::BoxPlotSeries*>(
                  model.live_figure(fig)->axes()[0]->series()[box].get()),
              nullptr);
}

TEST(SetSamples, WrongTypeRefused)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t idx = add_series(model, fig, "line");

    fb::SeriesDataT ok;
    fb::LineDataT   line;
    line.x = {0.f, 1.f};
    line.y = {2.f, 3.f};
    ok.samples.Set(line);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(ok), &why)) << why;

    // A bar buffer for a line series.
    fb::SeriesDataT bar_sd;
    fb::BarDataT    bar;
    bar.positions = {0.f, 1.f};
    bar.heights   = {1.f, 2.f};
    bar_sd.samples.Set(bar);
    int code = 0;
    EXPECT_FALSE(model.set_series_samples(fig, idx, series_data(bar_sd), &why, &code));
    EXPECT_EQ(code, 400);

    // The line kept its samples.
    const auto got = samples_in(model, fig, idx);
    ASSERT_TRUE(got);
    const auto* l = got->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x, (std::vector<float>{0.f, 1.f}));
    EXPECT_EQ(l->y, (std::vector<float>{2.f, 3.f}));

    // Garbage bytes.
    const std::vector<uint8_t> garbage{1, 2, 3};
    EXPECT_FALSE(model.set_series_samples(fig, idx, garbage, &why, &code));
    EXPECT_EQ(code, 400);
}

TEST(SetSamples, UnknownFigureOrSeries)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    add_series(model, fig, "line");

    const auto buf = samples_of<spectra::LineSeries>(
        [](auto& s)
        {
            const std::vector<float> x{0.f}, y{1.f};
            s.set_x(x);
            s.set_y(y);
        });
    std::string why;
    int         code = 0;
    EXPECT_FALSE(model.set_series_samples(fig + 1000, 0, buf, &why, &code));
    EXPECT_EQ(code, 404);
    EXPECT_FALSE(model.set_series_samples(fig, 5, buf, &why, &code));
    EXPECT_EQ(code, 404);
}

TEST(SetSamples, KindPropertiesBeforeSamplesStay)
{
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "bar");

        fb::BarStateT bst;
        bst.bar_width = 0.25f;
        const std::vector<uint16_t> props{static_cast<uint16_t>(doc::BarProp::BarWidth)};
        const auto                  state = doc::encode(bst);
        std::string                 why;
        ASSERT_TRUE(
            model.set_properties(fig, ipc::PropertyNode::SeriesKind, idx, 0, props, state, &why))
            << why;

        const auto buf = samples_of<spectra::BarSeries>(
            [](auto& b)
            {
                const std::vector<float> p{0.f}, h{1.f};
                b.set_data(p, h);
            });
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;

        const auto d = doc_of(model, fig);
        ASSERT_TRUE(d);
        const auto* kind = d->series[idx]->kind.AsBarState();
        ASSERT_NE(kind, nullptr);
        EXPECT_FLOAT_EQ(kind->bar_width, 0.25f);
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "histogram");

        fb::HistogramStateT hst;
        hst.bins = 7;
        const std::vector<uint16_t> props{static_cast<uint16_t>(doc::HistogramProp::Bins)};
        const auto                  state = doc::encode(hst);
        std::string                 why;
        ASSERT_TRUE(
            model.set_properties(fig, ipc::PropertyNode::SeriesKind, idx, 0, props, state, &why))
            << why;

        const auto buf = samples_of<spectra::HistogramSeries>(
            [](auto& h)
            {
                const std::vector<float> v{1.f, 2.f};
                h.set_data(v, 2);
            });
        ASSERT_TRUE(model.set_series_samples(fig, idx, buf, &why)) << why;

        const auto d = doc_of(model, fig);
        ASSERT_TRUE(d);
        const auto* kind = d->series[idx]->kind.AsHistogramState();
        ASSERT_NE(kind, nullptr);
        EXPECT_EQ(kind->bins, 7);
    }
}

TEST(SetSamples, ChunkedTransfer)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t idx = add_series(model, fig, "line");

    std::vector<float> xs(1000), ys(1000);
    for (size_t i = 0; i < xs.size(); ++i)
    {
        xs[i] = static_cast<float>(i);
        ys[i] = static_cast<float>(i) * 2.f;
    }
    const auto buf = samples_of<spectra::LineSeries>(
        [&](auto& s)
        {
            s.set_x(xs);
            s.set_y(ys);
        });
    ASSERT_FALSE(buf.empty());

    auto chunk = [&](size_t start, size_t len, uint32_t c)
    {
        ipc::ReqSetSamplesPayload req;
        req.figure_id    = fig;
        req.series_index = idx;
        req.samples.assign(buf.begin() + start, buf.begin() + start + len);
        req.chunk_index = c;
        req.chunk_count = 3;
        req.total_size  = buf.size();
        return req;
    };

    // In order: three chunks.
    SamplesChunkAssembler assembler(1u << 20, 2u << 20);
    const size_t          third = buf.size() / 3;
    std::vector<uint8_t>  assembled;
    for (uint32_t c = 0; c < 3; ++c)
    {
        const size_t start = c * third;
        const size_t len   = (c == 2) ? buf.size() - start : third;
        const auto   r     = assembler.add(7, chunk(start, len, c));
        if (c < 2)
            EXPECT_EQ(r.status, SamplesChunkAssembler::Status::Pending) << r.error;
        else
        {
            EXPECT_EQ(r.status, SamplesChunkAssembler::Status::Complete) << r.error;
            assembled = r.bytes;
        }
    }
    EXPECT_EQ(assembled, buf);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, idx, assembled, &why)) << why;
    const auto got = samples_in(model, fig, idx);
    ASSERT_TRUE(got);
    const auto* l = got->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x.size(), 1000u);

    // Out of order: chunk 0 then chunk 2.
    SamplesChunkAssembler ooo(1u << 20, 2u << 20);
    EXPECT_EQ(ooo.add(7, chunk(0, third, 0)).status, SamplesChunkAssembler::Status::Pending);
    EXPECT_EQ(ooo.add(7, chunk(2 * third, buf.size() - 2 * third, 2)).status,
              SamplesChunkAssembler::Status::Error);

    // A total size over the assembler's limit.
    SamplesChunkAssembler     small(64, 128);
    ipc::ReqSetSamplesPayload req;
    req.figure_id    = fig;
    req.series_index = idx;
    req.samples.assign(8, 0);
    req.chunk_index = 0;
    req.chunk_count = 2;
    req.total_size  = 1000;
    EXPECT_EQ(small.add(7, std::move(req)).status, SamplesChunkAssembler::Status::Error);
}

TEST(SetSamples, WindowUpdateCarriesSamples)
{
    FigureStore    model;
    WindowFeed     feed{model};
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t idx = add_series(model, fig, "line");

    const auto shown = [](uint64_t) { return true; };
    // The first update is the window's initial sync; ignore it.
    (void)feed.window_updates(std::vector<uint64_t>{fig}, 1, shown);

    fb::SeriesDataT sd;
    fb::LineDataT   line;
    line.x = {6.f, 7.f};
    line.y = {8.f, 9.f};
    sd.samples.Set(line);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(sd), &why)) << why;

    const auto updates = feed.window_updates(std::vector<uint64_t>{fig}, 1, shown);
    ASSERT_EQ(updates.size(), 1u);
    const ipc::Message* found = nullptr;
    for (const auto& m : updates[0].messages)
        if (m.header.type == ipc::MessageType::STATE_SAMPLES)
            found = &m;
    ASSERT_NE(found, nullptr);

    const auto payload = ipc::decode_state_samples(found->payload);
    ASSERT_TRUE(payload);
    EXPECT_FALSE(payload->append);
    EXPECT_EQ(payload->series_index, 0u);
    const auto data = doc::decode<fb::SeriesDataT>(payload->data);
    ASSERT_TRUE(data);
    const auto* l = data->samples.AsLineData();
    ASSERT_NE(l, nullptr);
    EXPECT_EQ(l->x, (std::vector<float>{6.f, 7.f}));
    EXPECT_EQ(l->y, (std::vector<float>{8.f, 9.f}));
}

TEST(SetSamples, EmptyLineDataSetsStreamOrigin)
{
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "line");

        fb::SeriesDataT sd;
        sd.x_offset = 1.7e9;
        sd.y_offset = 100.0;
        fb::LineDataT line;
        sd.samples.Set(line);
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(sd), &why)) << why;

        const auto* l = dynamic_cast<const spectra::LineSeries*>(
            model.live_figure(fig)->axes()[0]->series()[0].get());
        ASSERT_NE(l, nullptr);
        EXPECT_EQ(l->point_count(), 0u);
        EXPECT_DOUBLE_EQ(l->x_offset(), 1.7e9);
        EXPECT_DOUBLE_EQ(l->y_offset(), 100.0);

        // Appended values are offsets from the origin.
        model.append_series_data(fig, idx, {1.f, 2.f, 3.f, 4.f});
        EXPECT_EQ(floats(l->x_data()), (std::vector<float>{1.f, 3.f}));
        EXPECT_EQ(floats(l->y_data()), (std::vector<float>{2.f, 4.f}));
        EXPECT_DOUBLE_EQ(l->x_offset(), 1.7e9);
    }
    {
        FigureStore    model;
        const uint64_t fig = model.create_figure("f");
        model.add_axes(fig);
        const uint32_t idx = add_series(model, fig, "scatter");

        fb::SeriesDataT sd;
        sd.x_offset = 1.7e9;
        sd.y_offset = 100.0;
        fb::ScatterDataT sc;
        sd.samples.Set(sc);
        std::string why;
        ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(sd), &why)) << why;

        const auto* s = dynamic_cast<const spectra::ScatterSeries*>(
            model.live_figure(fig)->axes()[0]->series()[0].get());
        ASSERT_NE(s, nullptr);
        EXPECT_EQ(s->point_count(), 0u);
        EXPECT_DOUBLE_EQ(s->x_offset(), 1.7e9);
        EXPECT_DOUBLE_EQ(s->y_offset(), 100.0);

        model.append_series_data(fig, idx, {1.f, 2.f, 3.f, 4.f});
        EXPECT_EQ(floats(s->x_data()), (std::vector<float>{1.f, 3.f}));
        EXPECT_EQ(floats(s->y_data()), (std::vector<float>{2.f, 4.f}));
        EXPECT_DOUBLE_EQ(s->x_offset(), 1.7e9);
    }
}

TEST(SetSamples, ScatterKeepsOrReplacesColorValues)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t idx = add_series(model, fig, "scatter");

    fb::SeriesDataT  first;
    fb::ScatterDataT sc;
    sc.x            = {0.f, 1.f, 2.f};
    sc.y            = {0.f, 1.f, 2.f};
    sc.color_values = {0.1f, 0.2f, 0.3f};
    first.samples.Set(sc);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(first), &why)) << why;

    const auto g1 = samples_in(model, fig, idx);
    ASSERT_TRUE(g1);
    const auto* c1 = g1->samples.AsScatterData();
    ASSERT_NE(c1, nullptr);
    EXPECT_EQ(c1->color_values, (std::vector<float>{0.1f, 0.2f, 0.3f}));

    // Without color_values the series keeps its own (a client sets them on
    // their own, with REQ_SET_COLOR_VALUES).
    fb::SeriesDataT  second;
    fb::ScatterDataT sc2;
    sc2.x = {0.f, 1.f};
    sc2.y = {0.f, 1.f};
    second.samples.Set(sc2);
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(second), &why)) << why;

    const auto g2 = samples_in(model, fig, idx);
    ASSERT_TRUE(g2);
    const auto* c2 = g2->samples.AsScatterData();
    ASSERT_NE(c2, nullptr);
    EXPECT_EQ(c2->x.size(), 2u);
    EXPECT_EQ(c2->color_values, (std::vector<float>{0.1f, 0.2f, 0.3f}));

    // With color_values they replace the old, in the document and the series.
    fb::SeriesDataT  third;
    fb::ScatterDataT sc3;
    sc3.x            = {0.f, 1.f};
    sc3.y            = {0.f, 1.f};
    sc3.color_values = {0.7f, 0.8f};
    third.samples.Set(sc3);
    ASSERT_TRUE(model.set_series_samples(fig, idx, series_data(third), &why)) << why;

    const auto g3 = samples_in(model, fig, idx);
    ASSERT_TRUE(g3);
    const auto* c3 = g3->samples.AsScatterData();
    ASSERT_NE(c3, nullptr);
    EXPECT_EQ(c3->color_values, (std::vector<float>{0.7f, 0.8f}));

    const auto* s = dynamic_cast<const spectra::ScatterSeries*>(
        model.live_figure(fig)->axes()[0]->series()[0].get());
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->color_values_data().size(), 2u);
}

TEST(SetSamples, PointArraysOfDifferentLengthsRefused)
{
    FigureStore    model;
    const uint64_t fig = model.create_figure("f");
    model.add_axes(fig);
    const uint32_t line = add_series(model, fig, "line");
    const uint32_t sc   = add_series(model, fig, "scatter");

    fb::SeriesDataT good;
    fb::LineDataT   l;
    l.x = {0.f, 1.f};
    l.y = {2.f, 3.f};
    good.samples.Set(l);
    std::string why;
    ASSERT_TRUE(model.set_series_samples(fig, line, series_data(good), &why)) << why;

    fb::SeriesDataT bad_line;
    fb::LineDataT   bl;
    bl.x = {0.f, 1.f, 2.f};
    bl.y = {0.f};
    bad_line.samples.Set(bl);
    int code = 0;
    EXPECT_FALSE(model.set_series_samples(fig, line, series_data(bad_line), &why, &code));
    EXPECT_EQ(code, 400);

    fb::SeriesDataT  bad_sc;
    fb::ScatterDataT bs;
    bs.x = {0.f};
    bs.y = {0.f, 1.f};
    bad_sc.samples.Set(bs);
    code = 0;
    EXPECT_FALSE(model.set_series_samples(fig, sc, series_data(bad_sc), &why, &code));
    EXPECT_EQ(code, 400);

    // A buffer without samples is no client's: refused too.
    code = 0;
    EXPECT_FALSE(model.set_series_samples(fig, line, series_data(fb::SeriesDataT{}), &why, &code));
    EXPECT_EQ(code, 400);

    // The refused buffers changed nothing.
    const auto g = samples_in(model, fig, line);
    ASSERT_TRUE(g);
    ASSERT_NE(g->samples.AsLineData(), nullptr);
    EXPECT_EQ(g->samples.AsLineData()->y, (std::vector<float>{2.f, 3.f}));
}