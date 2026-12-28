// Backend side of the matplotlib-style Python API: native statistical series
// samples over REQ_SET_SAMPLES, axis scale and date-time properties,
// REQ_EXPORT_FIGURE codec and export request validation.

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "daemon/figure_export.hpp"
#include "daemon/figure_store.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "model_edits.hpp"
#include "support/series_samples.hpp"

using namespace spectra;
namespace fs = std::filesystem;

namespace
{

// The backend's document and samples, as a window rebuilds them: a Figure
// built from the model's FigureDocument.
Figure rebuild(const daemon::FigureStore& model, uint64_t figure)
{
    auto d = model.document(figure, true);
    EXPECT_TRUE(d.has_value());
    Figure fig;
    if (!d)
        return fig;
    auto doc = doc::decode<doc::fb::FigureDocT>(d->doc);
    EXPECT_TRUE(doc.has_value());
    if (!doc)
        return fig;
    std::vector<std::vector<std::vector<uint8_t>>> samples(doc->series.size());
    for (const auto& s : d->samples)
        if (s.series_index < samples.size())
            samples[s.series_index].push_back(s.data.bytes());
    EXPECT_TRUE(doc::apply_document(*doc, fig, test::fill_from(samples)));
    return fig;
}

void expect_spans_eq(std::span<const float> a, std::span<const float> b, const char* what)
{
    ASSERT_EQ(a.size(), b.size()) << what;
    for (size_t i = 0; i < a.size(); ++i)
        EXPECT_FLOAT_EQ(a[i], b[i]) << what << "[" << i << "]";
}

}   // namespace

// ─── Band / stem samples ───────────────────────────────────────────────────

TEST(PythonMplApi, BandAndStemRebuildThroughDocument)
{
    const std::vector<float> x  = {0.0f, 1.0f, 2.0f, 3.0f};
    const std::vector<float> lo = {-1.0f, -0.5f, 0.0f, 0.5f};
    const std::vector<float> hi = {1.0f, 1.5f, 2.0f, 2.5f};
    const std::vector<float> y  = {0.5f, 2.0f, -1.0f, 3.0f};

    daemon::FigureStore model;
    const auto          fid  = model.create_figure("mpl");
    const auto          axes = model.add_axes(fid);
    uint32_t            sidx = 99;
    model.add_series_with_diff(fid, "CI", "band", axes, sidx);
    EXPECT_EQ(sidx, 0u);
    model.add_series_with_diff(fid, "impulses", "stem", axes, sidx);
    EXPECT_EQ(sidx, 1u);
    EXPECT_EQ(model.series_type(fid, 0), "band");
    EXPECT_EQ(model.series_type(fid, 1), "stem");

    doc::fb::BandStateT bst;
    bst.fill_opacity = 0.4f;
    bst.edge_width   = 2.0f;
    bst.show_edges   = false;
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::SeriesKind,
                                0,
                                {static_cast<uint16_t>(doc::BandProp::FillOpacity),
                                 static_cast<uint16_t>(doc::BandProp::EdgeWidth),
                                 static_cast<uint16_t>(doc::BandProp::ShowEdges)},
                                doc::encode(bst)));
    doc::fb::StemStateT sst;
    sst.baseline   = 0.25f;
    sst.stem_width = 3.0f;
    sst.show_heads = false;
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::SeriesKind,
                                1,
                                {static_cast<uint16_t>(doc::StemProp::Baseline),
                                 static_cast<uint16_t>(doc::StemProp::StemWidth),
                                 static_cast<uint16_t>(doc::StemProp::ShowHeads)},
                                doc::encode(sst)));

    std::string why;
    int         code = 0;
    ASSERT_TRUE(model.set_series_samples(
        fid,
        0,
        test::samples_of<BandSeries>([&](BandSeries& s) { s.set_data(x, lo, hi); }),
        &why,
        &code));
    ASSERT_TRUE(model.set_series_samples(
        fid,
        1,
        test::samples_of<StemSeries>([&](StemSeries& s) { s.set_data(x, y); }),
        &why,
        &code));

    const Figure live = rebuild(model, fid);
    ASSERT_EQ(live.axes().size(), 1u);
    const auto& series = live.axes()[0]->series();
    ASSERT_EQ(series.size(), 2u);

    const auto* rband = dynamic_cast<const BandSeries*>(series[0].get());
    ASSERT_NE(rband, nullptr);
    EXPECT_EQ(rband->label(), "CI");
    EXPECT_FLOAT_EQ(rband->fill_opacity(), 0.4f);
    EXPECT_FLOAT_EQ(rband->edge_width(), 2.0f);
    EXPECT_FALSE(rband->show_edges());
    expect_spans_eq(rband->x_values(), x, "band x");
    expect_spans_eq(rband->lower_values(), lo, "band lower");
    expect_spans_eq(rband->upper_values(), hi, "band upper");

    const auto* rstem = dynamic_cast<const StemSeries*>(series[1].get());
    ASSERT_NE(rstem, nullptr);
    EXPECT_EQ(rstem->label(), "impulses");
    EXPECT_FLOAT_EQ(rstem->baseline(), 0.25f);
    EXPECT_FLOAT_EQ(rstem->stem_width(), 3.0f);
    EXPECT_FALSE(rstem->show_heads());
    expect_spans_eq(rstem->stem_x(), x, "stem x");
    expect_spans_eq(rstem->stem_y(), y, "stem y");
}

TEST(PythonMplApi, MalformedBandPayloadKeepsSlot)
{
    daemon::FigureStore model;
    const auto          fid  = model.create_figure("mpl");
    const auto          axes = model.add_axes(fid);
    uint32_t            sidx = 99;
    model.add_series_with_diff(fid, "bad", "band", axes, sidx);
    EXPECT_EQ(sidx, 0u);
    model.add_series_with_diff(fid, "after", "line", axes, sidx);
    EXPECT_EQ(sidx, 1u);

    // A band buffer cut short: the model refuses it and changes nothing.
    const std::vector<float> bx = {0.0f, 1.0f, 2.0f};
    const std::vector<float> bl = {-1.0f, -1.0f, -1.0f};
    const std::vector<float> bh = {1.0f, 1.0f, 1.0f};
    const auto good = test::samples_of<BandSeries>([&](BandSeries& s) { s.set_data(bx, bl, bh); });
    ASSERT_FALSE(good.empty());
    const std::vector<uint8_t> bad(good.begin(),
                                   good.begin() + static_cast<ptrdiff_t>(good.size()) / 2);

    std::string why;
    int         code = 0;
    EXPECT_FALSE(model.set_series_samples(fid, 0, bad, &why, &code));
    EXPECT_EQ(code, 400);
    EXPECT_FALSE(why.empty());

    // Both slots are as they were: the band keeps its slot without data,
    // and the line after it takes its own.
    EXPECT_EQ(model.series_type(fid, 0), "band");
    EXPECT_EQ(model.series_type(fid, 1), "line");
    const auto kept = test::samples_in(model, fid, 0);
    ASSERT_TRUE(kept.has_value());
    const auto* bd = kept->samples.AsBandData();
    ASSERT_NE(bd, nullptr);
    EXPECT_TRUE(bd->x.empty());
    EXPECT_TRUE(bd->lower.empty());
    EXPECT_TRUE(bd->upper.empty());
    const std::vector<float> lx = {0.0f, 1.0f, 2.0f};
    const std::vector<float> ly = {0.5f, 1.5f, 0.5f};
    EXPECT_TRUE(model.set_series_samples(
        fid,
        1,
        test::samples_of<LineSeries>([&](LineSeries& s) { s.set_x(lx).set_y(ly); }),
        &why,
        &code));
    EXPECT_TRUE(test::samples_in(model, fid, 1).has_value());
}

// A Python client creates a "bar" series: its samples and category state go
// through the model; a window rebuilds a native BarSeries from the document.
TEST(PythonMplApi, PythonBarSeriesThroughFigureStore)
{
    daemon::FigureStore model;
    const auto          fid  = model.create_figure("bars");
    const auto          axes = model.add_axes(fid, 0.0, 4.0, 0.0, 10.0);
    uint32_t            sidx = 99;
    model.add_series_with_diff(fid, "sales", "bar", axes, sidx);
    EXPECT_EQ(sidx, 0u);
    EXPECT_EQ(model.series_type(fid, 0), "bar");
    EXPECT_EQ(model.series_type(fid, 5), "");

    doc::fb::BarStateT bst;
    bst.bar_width  = 0.5f;
    bst.categories = {"a", "b", "c"};
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::SeriesKind,
                                0,
                                {static_cast<uint16_t>(doc::BarProp::BarWidth),
                                 static_cast<uint16_t>(doc::BarProp::Categories)},
                                doc::encode(bst)));

    const std::vector<float> positions = {0.0f, 1.0f, 2.0f};
    const std::vector<float> heights   = {4.0f, 7.0f, 5.0f};
    std::string              why;
    int                      code = 0;
    ASSERT_TRUE(model.set_series_samples(
        fid,
        0,
        test::samples_of<BarSeries>([&](BarSeries& s) { s.set_data(positions, heights); }),
        &why,
        &code));

    const Figure live = rebuild(model, fid);
    ASSERT_EQ(live.axes().size(), 1u);
    const auto* bar = dynamic_cast<const BarSeries*>(live.axes()[0]->series()[0].get());
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->label(), "sales");
    EXPECT_FLOAT_EQ(bar->bar_width(), 0.5f);
    ASSERT_EQ(bar->bar_heights().size(), 3u);
    EXPECT_FLOAT_EQ(bar->bar_heights()[1], 7.0f);
    EXPECT_EQ(bar->categories(), (std::vector<std::string>{"a", "b", "c"}));
    EXPECT_GT(bar->fill_vertex_count(), 0u);
}

// ─── Axis scale / date-time ─────────────────────────────────────────────────

TEST(PythonMplApi, SetAxisFormatKeepsOtherFields)
{
    daemon::FigureStore model;
    const auto          fid = model.create_figure("scales");
    const auto          ax  = model.add_axes(fid);

    ASSERT_TRUE(test::set_axis_format(model, fid, ax, -1, 1, -1, -1));   // yscale log10
    ASSERT_TRUE(test::set_axis_format(model, fid, ax, 3, -1, 1, -1));    // xscale sqrt + datetime

    const auto d = test::doc_of(model, fid);
    ASSERT_TRUE(d.has_value());
    ASSERT_EQ(d->axes.size(), 1u);
    const auto* st = d->axes[0]->axes.AsAxesState();
    ASSERT_NE(st, nullptr);
    EXPECT_EQ(st->xscale, doc::fb::ScaleType::Sqrt);
    EXPECT_EQ(st->yscale, doc::fb::ScaleType::Log10);
    EXPECT_TRUE(st->x_datetime);
    EXPECT_FALSE(st->y_datetime);

    // A window applies the document to a live axes.
    Figure fig;
    ASSERT_TRUE(doc::apply_document(*d, fig));
    auto& live = *fig.axes()[0];
    EXPECT_EQ(live.xscale(), ScaleType::Sqrt);
    EXPECT_EQ(live.yscale(), ScaleType::Log10);
    EXPECT_TRUE(live.xaxis_datetime());
}

// ─── REQ_EXPORT_FIGURE ──────────────────────────────────────────────────────

TEST(PythonMplApi, ExportRequestCodecRoundTrip)
{
    ipc::ReqExportFigurePayload req;
    req.figure_id    = 12;
    req.path         = "/tmp/out dir/figure ü.png";
    req.format       = "svg";
    req.width        = 1920;
    req.height       = 1080;
    req.theme        = "light";
    req.transparent  = true;
    req.vectors_only = true;
    req.embed_font   = true;
    const auto bytes = ipc::encode_req_export_figure(req);
    ASSERT_FALSE(bytes.empty());
    EXPECT_EQ(bytes[0], 0x01);   // FlatBuffers prefix
    auto dec = ipc::decode_req_export_figure(bytes);
    ASSERT_TRUE(dec.has_value());
    EXPECT_EQ(dec->figure_id, 12u);
    EXPECT_EQ(dec->path, req.path);
    EXPECT_EQ(dec->format, "svg");
    EXPECT_EQ(dec->width, 1920u);
    EXPECT_EQ(dec->height, 1080u);
    EXPECT_EQ(dec->theme, "light");
    EXPECT_TRUE(dec->transparent);
    EXPECT_TRUE(dec->vectors_only);
    EXPECT_TRUE(dec->embed_font);

    // Defaults survive, garbage is rejected.
    auto empty = ipc::decode_req_export_figure(ipc::encode_req_export_figure({}));
    ASSERT_TRUE(empty.has_value());
    EXPECT_TRUE(empty->path.empty());
    EXPECT_EQ(empty->width, 0u);
    EXPECT_FALSE(empty->transparent);
    EXPECT_FALSE(empty->vectors_only);
    EXPECT_FALSE(empty->embed_font);
    const std::vector<uint8_t> junk = {0x01, 0xFF, 0x00, 0x13};
    EXPECT_FALSE(ipc::decode_req_export_figure(junk).has_value());
    EXPECT_FALSE(ipc::decode_req_export_figure({}).has_value());
}

TEST(PythonMplApi, ExportFormatFromExtension)
{
    EXPECT_EQ(daemon::resolve_export_format("", "/a/b.png"), "png");
    EXPECT_EQ(daemon::resolve_export_format("", "/a/b.SVG"), "svg");
    EXPECT_EQ(daemon::resolve_export_format("", "/a/b"), "png");
    EXPECT_EQ(daemon::resolve_export_format("SVG", "/a/b.png"), "svg");
    EXPECT_EQ(daemon::resolve_export_format("", "/a/b.pdf"), "pdf");
    EXPECT_EQ(daemon::resolve_export_format("", "/a/b.PDF"), "pdf");
    EXPECT_EQ(daemon::resolve_export_format("pdf", "/a/b.png"), "pdf");
    EXPECT_EQ(daemon::resolve_export_format("jpeg", "/a/b.jpg"), "");
}

TEST(PythonMplApi, ExportRequestValidation)
{
    const fs::path dir = fs::temp_directory_path() / "spectra_mpl_api_validate";
    fs::create_directories(dir);

    ipc::ReqExportFigurePayload req;
    req.path = (dir / "ok.png").string();
    EXPECT_TRUE(daemon::validate_export_request(req).ok());

    auto expect_400 = [](const ipc::ReqExportFigurePayload& r)
    {
        const auto res = daemon::validate_export_request(r);
        EXPECT_FALSE(res.ok()) << r.path;
        EXPECT_EQ(res.code, 400u) << r.path;
        EXPECT_FALSE(res.message.empty());
    };

    auto r = req;
    r.path = "";
    expect_400(r);
    r.path = "relative.png";   // backend cwd differs from the client's
    expect_400(r);
    r.path = (dir / "missing" / "x.png").string();
    expect_400(r);
    r.path = dir.string();   // a directory
    expect_400(r);
    r        = req;
    r.format = "jpeg";
    expect_400(r);
    r       = req;
    r.width = daemon::MAX_EXPORT_EDGE + 1;
    expect_400(r);

    fs::remove_all(dir);
}
