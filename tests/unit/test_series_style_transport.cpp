// Series line style and marker style (e.g. from a Python format string "r--o")
// travel over multiproc IPC: the "line_style" / "marker_style" property tokens,
// the SnapshotSeriesState fields and the SET_SERIES_LINE_STYLE /
// SET_SERIES_MARKER_STYLE diff ops.  Unset fields keep the series defaults.

#include <gtest/gtest.h>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/series3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <vector>

#include "agent/figure_cache.hpp"
#include "core/figure_layout.hpp"
#include "agent/snapshot_figure_builder.hpp"
#include "daemon/figure_model.hpp"
#include "ipc/codec.hpp"
#include "ipc/colormap_state.hpp"
#include "ipc/series_style_state.hpp"
#include "ipc/style3d_state.hpp"
#include "ui/app/figure_snapshot.hpp"
#include "ui/overlay/legend_layout.hpp"

using namespace spectra;

namespace
{

ipc::SnapshotFigureState round_trip(const ipc::SnapshotFigureState& s)
{
    ipc::StateSnapshotPayload p;
    p.figures.push_back(s);
    auto back = ipc::decode_state_snapshot(ipc::encode_state_snapshot(p));
    EXPECT_TRUE(back.has_value());
    return back ? back->figures.at(0) : ipc::SnapshotFigureState{};
}

ipc::DiffOp round_trip(const ipc::DiffOp& op)
{
    ipc::StateDiffPayload d;
    d.ops.push_back(op);
    auto back = ipc::decode_state_diff(ipc::encode_state_diff(d));
    EXPECT_TRUE(back.has_value());
    return back ? back->ops.at(0) : ipc::DiffOp{};
}

ipc::SnapshotSeriesState line_state(const char* type = "line")
{
    ipc::SnapshotSeriesState ss;
    ss.type = type;
    ss.data = {0.0f, 1.0f, 1.0f, 2.0f, 2.0f, 0.5f};
    return ss;
}

}   // namespace

TEST(SeriesStyleTransport, LineStyleTokens)
{
    LineStyle ls{};
    ASSERT_TRUE(ipc::parse_line_style_token("--", ls));
    EXPECT_EQ(ls, LineStyle::Dashed);
    ASSERT_TRUE(ipc::parse_line_style_token(":", ls));
    EXPECT_EQ(ls, LineStyle::Dotted);
    ASSERT_TRUE(ipc::parse_line_style_token("-.", ls));
    EXPECT_EQ(ls, LineStyle::DashDot);
    ASSERT_TRUE(ipc::parse_line_style_token("-..", ls));
    EXPECT_EQ(ls, LineStyle::DashDotDot);
    ASSERT_TRUE(ipc::parse_line_style_token("-", ls));
    EXPECT_EQ(ls, LineStyle::Solid);
    ASSERT_TRUE(ipc::parse_line_style_token("none", ls));
    EXPECT_EQ(ls, LineStyle::None);
    EXPECT_FALSE(ipc::parse_line_style_token("dashed!", ls));
    EXPECT_FALSE(ipc::parse_line_style_token("---", ls));
}

TEST(SeriesStyleTransport, MarkerStyleTokens)
{
    MarkerStyle ms{};
    ASSERT_TRUE(ipc::parse_marker_style_token("o", ms));
    EXPECT_EQ(ms, MarkerStyle::Circle);
    ASSERT_TRUE(ipc::parse_marker_style_token("^", ms));
    EXPECT_EQ(ms, MarkerStyle::TriangleUp);
    ASSERT_TRUE(ipc::parse_marker_style_token("D", ms));
    EXPECT_EQ(ms, MarkerStyle::FilledDiamond);
    ASSERT_TRUE(ipc::parse_marker_style_token("none", ms));
    EXPECT_EQ(ms, MarkerStyle::None);
    EXPECT_FALSE(ipc::parse_marker_style_token("Q", ms));
    EXPECT_FALSE(ipc::parse_marker_style_token("oo", ms));
}

TEST(SeriesStyleTransport, WireValuesAreValidated)
{
    LineStyle   ls{};
    MarkerStyle ms{};
    EXPECT_FALSE(ipc::line_style_from_wire(ipc::SERIES_STYLE_UNSET, ls));
    EXPECT_FALSE(ipc::line_style_from_wire(ipc::LINE_STYLE_WIRE_MAX + 1, ls));
    EXPECT_FALSE(ipc::marker_style_from_wire(ipc::SERIES_STYLE_UNSET, ms));
    EXPECT_FALSE(ipc::marker_style_from_wire(ipc::MARKER_STYLE_WIRE_MAX + 1, ms));
    EXPECT_EQ(ipc::style_wire_from_double(2.0, ipc::LINE_STYLE_WIRE_MAX), 2);
    EXPECT_EQ(ipc::style_wire_from_double(2.5, ipc::LINE_STYLE_WIRE_MAX), ipc::SERIES_STYLE_UNSET);
    EXPECT_EQ(ipc::style_wire_from_double(-1.0, ipc::LINE_STYLE_WIRE_MAX), ipc::SERIES_STYLE_UNSET);
    EXPECT_EQ(ipc::style_wire_from_double(99.0, ipc::LINE_STYLE_WIRE_MAX), ipc::SERIES_STYLE_UNSET);
}

TEST(SeriesStyleTransport, SnapshotFieldsRoundTrip)
{
    ipc::SnapshotFigureState fig;
    fig.axes.emplace_back();
    auto styled         = line_state();
    styled.line_style   = static_cast<uint8_t>(LineStyle::Dashed);
    styled.marker_style = static_cast<uint8_t>(MarkerStyle::Circle);
    fig.series.push_back(styled);
    fig.series.push_back(line_state());   // unset: defaults

    const auto back = round_trip(fig);
    ASSERT_EQ(back.series.size(), 2u);
    EXPECT_EQ(back.series[0].line_style, static_cast<uint8_t>(LineStyle::Dashed));
    EXPECT_EQ(back.series[0].marker_style, static_cast<uint8_t>(MarkerStyle::Circle));
    EXPECT_EQ(back.series[1].line_style, ipc::SERIES_STYLE_UNSET);
    EXPECT_EQ(back.series[1].marker_style, ipc::SERIES_STYLE_UNSET);
}

TEST(SeriesStyleTransport, DiffOpsRoundTripAndUpdateTheDaemonModel)
{
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid);
    uint32_t idx = 0;
    model.add_series_with_diff(fid, "s", "line", 0, idx);

    // Fresh series: unset.
    auto snap = model.snapshot();
    EXPECT_EQ(snap.figures[0].series[0].line_style, ipc::SERIES_STYLE_UNSET);
    EXPECT_EQ(snap.figures[0].series[0].marker_style, ipc::SERIES_STYLE_UNSET);

    auto op_ls =
        round_trip(model.set_series_line_style(fid, idx, static_cast<uint8_t>(LineStyle::Dotted)));
    EXPECT_EQ(op_ls.type, ipc::DiffOp::Type::SET_SERIES_LINE_STYLE);
    EXPECT_EQ(op_ls.f1, static_cast<double>(LineStyle::Dotted));
    auto op_ms = round_trip(
        model.set_series_marker_style(fid, idx, static_cast<uint8_t>(MarkerStyle::Square)));
    EXPECT_EQ(op_ms.type, ipc::DiffOp::Type::SET_SERIES_MARKER_STYLE);

    snap = model.snapshot();
    EXPECT_EQ(snap.figures[0].series[0].line_style, static_cast<uint8_t>(LineStyle::Dotted));
    EXPECT_EQ(snap.figures[0].series[0].marker_style, static_cast<uint8_t>(MarkerStyle::Square));

    // A peer's diff op is applied (and validated) by the model too.
    daemon::FigureModel peer;
    const auto          pid = peer.create_figure("p");
    peer.add_axes(pid);
    uint32_t pidx = 0;
    peer.add_series_with_diff(pid, "s", "line", 0, pidx);
    op_ls.figure_id = pid;
    op_ms.figure_id = pid;
    ASSERT_TRUE(peer.apply_diff_op(op_ls));
    ASSERT_TRUE(peer.apply_diff_op(op_ms));
    auto bad = op_ls;
    bad.f1   = 42.0;
    EXPECT_FALSE(peer.apply_diff_op(bad));
    const auto psnap = peer.snapshot();
    EXPECT_EQ(psnap.figures[0].series[0].line_style, static_cast<uint8_t>(LineStyle::Dotted));
    EXPECT_EQ(psnap.figures[0].series[0].marker_style, static_cast<uint8_t>(MarkerStyle::Square));
}

TEST(SeriesStyleTransport, WindowBuildsStyledSeriesAndKeepsDefaultsWhenUnset)
{
    ipc::SnapshotFigureState snap;
    snap.axes.emplace_back();
    auto styled         = line_state();
    styled.line_style   = static_cast<uint8_t>(LineStyle::DashDot);
    styled.marker_style = static_cast<uint8_t>(MarkerStyle::TriangleUp);
    snap.series.push_back(styled);
    snap.series.push_back(line_state());
    snap.series.push_back(line_state("scatter"));

    auto fig = agent::build_figure_from_snapshot(round_trip(snap));
    ASSERT_EQ(fig->axes().size(), 1u);
    const auto& series = fig->axes()[0]->series();
    ASSERT_EQ(series.size(), 3u);
    EXPECT_EQ(series[0]->line_style(), LineStyle::DashDot);
    EXPECT_EQ(series[0]->marker_style(), MarkerStyle::TriangleUp);

    // Unset: whatever a freshly created series of that type uses.
    Figure ref;
    auto&  rax = ref.subplot(1, 1, 1);
    auto&  rl  = rax.line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    auto&  rs  = rax.scatter(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    EXPECT_EQ(series[1]->line_style(), rl.line_style());
    EXPECT_EQ(series[1]->marker_style(), rl.marker_style());
    EXPECT_EQ(series[2]->line_style(), rs.line_style());
    EXPECT_EQ(series[2]->marker_style(), rs.marker_style());
}

TEST(SeriesStyleTransport, AppSnapshotCapturesStyle)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.plot(std::vector<float>{0, 1, 2}, std::vector<float>{1, 0, 1}, "r:s");

    const auto snap = figure_to_snapshot(fig, 1);
    ASSERT_EQ(snap.series.size(), 1u);
    EXPECT_EQ(snap.series[0].line_style, static_cast<uint8_t>(LineStyle::Dotted));
    EXPECT_EQ(snap.series[0].marker_style, static_cast<uint8_t>(MarkerStyle::Square));

    auto        rebuilt = agent::build_figure_from_snapshot(round_trip(snap));
    const auto& s       = *rebuilt->axes()[0]->series()[0];
    EXPECT_EQ(s.line_style(), LineStyle::Dotted);
    EXPECT_EQ(s.marker_style(), MarkerStyle::Square);
}

// ─── 3D styles: depth shade, surface edges / floor contours, light ──────────

TEST(Style3DTransport, SnapshotFieldsRoundTrip)
{
    ipc::SnapshotFigureState snap;
    ipc::SnapshotAxisState   sa;
    sa.is_3d            = true;
    sa.light_mode       = static_cast<uint8_t>(LightMode::Headlight);
    sa.fog              = 0.25f;
    sa.light_angles_set = true;
    sa.light_azimuth    = 60.0f;
    sa.light_elevation  = 20.0f;
    snap.axes.push_back(sa);
    auto ss           = line_state("surface");
    ss.show_edges     = true;
    ss.contour_levels = 8;
    ss.depth_shade    = 0;
    ss.edge_color     = {0.9f, 0.1f, 0.2f, 0.6f};
    snap.series.push_back(ss);

    const auto back = round_trip(snap);
    ASSERT_EQ(back.axes.size(), 1u);
    EXPECT_EQ(back.axes[0].light_mode, static_cast<uint8_t>(LightMode::Headlight));
    EXPECT_FLOAT_EQ(back.axes[0].fog, 0.25f);
    EXPECT_TRUE(back.axes[0].light_angles_set);
    EXPECT_FLOAT_EQ(back.axes[0].light_azimuth, 60.0f);
    EXPECT_FLOAT_EQ(back.axes[0].light_elevation, 20.0f);
    ASSERT_EQ(back.series.size(), 1u);
    EXPECT_TRUE(back.series[0].show_edges);
    EXPECT_EQ(back.series[0].contour_levels, 8);
    EXPECT_EQ(back.series[0].depth_shade, 0);
    EXPECT_FLOAT_EQ(back.series[0].edge_color[0], 0.9f);
    EXPECT_FLOAT_EQ(back.series[0].edge_color[1], 0.1f);
    EXPECT_FLOAT_EQ(back.series[0].edge_color[2], 0.2f);
    EXPECT_FLOAT_EQ(back.series[0].edge_color[3], 0.6f);

    // Defaults survive as "unset" / off.
    ipc::SnapshotFigureState plain;
    plain.axes.emplace_back();
    plain.series.push_back(line_state());
    const auto pb = round_trip(plain);
    EXPECT_EQ(pb.series[0].depth_shade, ipc::SERIES_STYLE_UNSET);
    EXPECT_FALSE(pb.series[0].show_edges);
    EXPECT_EQ(pb.series[0].contour_levels, 0);
    EXPECT_EQ(pb.axes[0].light_mode, 0);
}

TEST(Style3DTransport, DiffOpsUpdateModelAndLiveSeries)
{
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, true);
    uint32_t sidx = 0;
    model.add_series_with_diff(fid, "s", "scatter3d", 0, sidx);

    auto op = round_trip(model.update_series_style_3d(fid,
                                                      sidx,
                                                      [](ipc::SnapshotSeriesState& ss)
                                                      { ss.depth_shade = 0; }));
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_SERIES_STYLE_3D);
    auto lop = round_trip(model.update_axes_light_3d(fid,
                                                     0,
                                                     [](ipc::SnapshotAxisState& sa)
                                                     {
                                                         sa.light_mode = 1;
                                                         sa.fog        = 0.5f;
                                                     }));
    EXPECT_EQ(lop.type, ipc::DiffOp::Type::SET_AXES_LIGHT_3D);
    auto snap = model.snapshot();
    EXPECT_EQ(snap.figures[0].series[0].depth_shade, 0);
    EXPECT_EQ(snap.figures[0].axes[0].light_mode, 1);
    EXPECT_FLOAT_EQ(snap.figures[0].axes[0].fog, 0.5f);

    // The ops applied to live objects in a window.
    Axes3D                   ax;
    std::vector<float>       v  = {0.0f, 1.0f};
    auto&                    sc = ax.scatter3d(v, v, v);
    ipc::SnapshotSeriesState ss;
    ipc::series_style_3d_from_op(op, ss);
    ipc::apply_series_style_3d(sc, ss);
    EXPECT_FALSE(sc.depth_shade());
    ipc::SnapshotAxisState sa;
    ipc::axes_light_3d_from_op(lop, sa);
    ipc::apply_axes_light_3d(ax, sa);
    EXPECT_EQ(ax.light_mode(), LightMode::Headlight);
    EXPECT_FLOAT_EQ(ax.fog(), 0.5f);

    // Surface: edges + contour levels through the op.
    std::vector<float>       z    = {0.0f, 1.0f, 1.0f, 2.0f};
    auto&                    surf = ax.surface(v, v, z);
    ipc::DiffOp              sop;
    ipc::SnapshotSeriesState want;
    want.show_edges     = true;
    want.contour_levels = 6;
    want.edge_color     = {1.0f, 1.0f, 1.0f, 0.5f};
    ipc::series_style_3d_to_op(want, sop);
    ipc::SnapshotSeriesState got;
    ipc::series_style_3d_from_op(round_trip(sop), got);
    ipc::apply_series_style_3d(surf, got);
    EXPECT_TRUE(surf.show_edges());
    EXPECT_TRUE(surf.contour_projection());
    EXPECT_EQ(surf.contour_levels(), 6);
    EXPECT_FLOAT_EQ(surf.edge_color().r, 1.0f);
    EXPECT_FLOAT_EQ(surf.edge_color().a, 0.5f);

    // The daemon keeps the edge colour and sends it with the op.
    uint32_t sfidx = 0;
    model.add_series_with_diff(fid, "surf", "surface", 0, sfidx);
    auto eop = round_trip(model.update_series_style_3d(fid,
                                                       sfidx,
                                                       [](ipc::SnapshotSeriesState& ss)
                                                       {
                                                           ss.show_edges = true;
                                                           ss.edge_color = {0.2f, 0.4f, 0.6f, 0.8f};
                                                       }));
    ASSERT_EQ(eop.data.size(), 4u);
    EXPECT_FLOAT_EQ(eop.data[2], 0.6f);
    EXPECT_FLOAT_EQ(model.snapshot().figures[0].series[sfidx].edge_color[3], 0.8f);
}

TEST(Style3DTransport, AppSnapshotCapturesAndWindowRebuilds3DStyle)
{
    Figure             fig;
    auto&              ax = fig.subplot3d(1, 1, 1);
    std::vector<float> v  = {0.0f, 1.0f};
    std::vector<float> z  = {0.0f, 1.0f, 1.0f, 2.0f};
    ax.light_mode(LightMode::Headlight);
    ax.fog(0.4f);
    ax.scatter3d(v, v, v).depth_shade(false);
    ax.surface(v, v, z)
        .show_edges(true)
        .edge_color(Color{0.8f, 0.2f, 0.1f, 0.7f})
        .contour_projection(true)
        .contour_levels(5);

    const auto snap = figure_to_snapshot(fig, 1);
    auto       win  = agent::build_figure_from_snapshot(round_trip(snap));
    ASSERT_FALSE(win->all_axes().empty());
    auto* wax = dynamic_cast<Axes3D*>(win->all_axes()[0].get());
    ASSERT_NE(wax, nullptr);
    EXPECT_EQ(wax->light_mode(), LightMode::Headlight);
    EXPECT_FLOAT_EQ(wax->fog(), 0.4f);
    ASSERT_EQ(wax->series().size(), 2u);
    auto* sc = dynamic_cast<ScatterSeries3D*>(wax->series()[0].get());
    auto* sf = dynamic_cast<SurfaceSeries*>(wax->series()[1].get());
    ASSERT_TRUE(sc && sf);
    EXPECT_FALSE(sc->depth_shade());
    EXPECT_TRUE(sf->show_edges());
    EXPECT_TRUE(sf->contour_projection());
    EXPECT_EQ(sf->contour_levels(), 5);
    EXPECT_FLOAT_EQ(sf->edge_color().r, 0.8f);
    EXPECT_FLOAT_EQ(sf->edge_color().g, 0.2f);
    EXPECT_FLOAT_EQ(sf->edge_color().b, 0.1f);
    EXPECT_FLOAT_EQ(sf->edge_color().a, 0.7f);
}

// ─── Colormaps: surfaces and colormapped scatters ───────────────────────────

TEST(ColormapTransport, SnapshotFieldsRoundTrip)
{
    ipc::SnapshotFigureState snap;
    snap.axes.emplace_back();
    auto ss               = line_state("surface");
    ss.colormap           = static_cast<uint8_t>(ColormapType::Custom);
    ss.colormap_reversed  = true;
    ss.colormap_range_set = true;
    ss.colormap_min       = -2.5f;
    ss.colormap_max       = 4.0f;
    ss.colormap_colors    = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.5f};
    ss.color_values       = {0.1f, 0.2f, 0.3f};
    snap.series.push_back(ss);

    const auto back = round_trip(snap);
    ASSERT_EQ(back.series.size(), 1u);
    const auto& b = back.series[0];
    EXPECT_EQ(b.colormap, static_cast<uint8_t>(ColormapType::Custom));
    EXPECT_TRUE(b.colormap_reversed);
    EXPECT_TRUE(b.colormap_range_set);
    EXPECT_FLOAT_EQ(b.colormap_min, -2.5f);
    EXPECT_FLOAT_EQ(b.colormap_max, 4.0f);
    EXPECT_EQ(b.colormap_colors, ss.colormap_colors);
    EXPECT_EQ(b.color_values, ss.color_values);

    // A sender without colormap fields reads as "keep the type's default".
    ipc::SnapshotFigureState plain;
    plain.axes.emplace_back();
    plain.series.push_back(line_state());
    const auto pb = round_trip(plain);
    EXPECT_EQ(pb.series[0].colormap, ipc::SERIES_STYLE_UNSET);
    EXPECT_FALSE(pb.series[0].colormap_range_set);
    EXPECT_TRUE(pb.series[0].colormap_colors.empty());
    EXPECT_TRUE(pb.series[0].color_values.empty());
}

TEST(ColormapTransport, FigureSnapshotRebuildKeepsColormaps)
{
    std::vector<float> g = {0.0f, 1.0f, 2.0f};
    std::vector<float> z = {0.0f, 1.0f, 2.0f, 1.0f, 2.0f, 3.0f, 2.0f, 3.0f, 4.0f};

    Figure fig;
    auto&  ax3 = fig.subplot3d(1, 2, 1);
    ax3.surface(g, g, z).colormap(Colormap(ColormapType::Plasma, true)).colormap_range(-1.0f, 5.0f);
    const std::vector<Color> stops = {{1.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.5f, 1.0f, 1.0f}};
    const Colormap           user  = Colormap::from_colors(stops).reversed(true);
    ax3.surface(g, g, z).colormap(user);
    auto&                    ax2  = fig.subplot(1, 2, 2);
    std::vector<float>       xs   = {0.0f, 1.0f, 2.0f};
    const std::vector<float> vals = {3.0f, 1.0f, 2.0f};
    ax2.scatter(xs, xs).color_values(vals).colormap(ColormapType::Turbo);

    const auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.series.size(), 3u);
    EXPECT_EQ(snap.series[0].colormap, static_cast<uint8_t>(ColormapType::Plasma));
    EXPECT_EQ(snap.series[1].colormap_colors.size(), Colormap::LUT_SIZE * 4);
    EXPECT_EQ(snap.series[2].color_values, vals);

    auto  rebuilt = agent::build_figure_from_snapshot(snap);
    auto* r3      = dynamic_cast<Axes3D*>(rebuilt->all_axes()[0].get());
    ASSERT_NE(r3, nullptr);
    ASSERT_EQ(r3->series().size(), 2u);
    auto* s0 = dynamic_cast<SurfaceSeries*>(r3->series()[0].get());
    auto* s1 = dynamic_cast<SurfaceSeries*>(r3->series()[1].get());
    ASSERT_TRUE(s0 && s1);
    EXPECT_EQ(s0->colormap_type(), ColormapType::Plasma);
    EXPECT_TRUE(s0->colormap_reversed());
    EXPECT_TRUE(s0->colormap_range_set());
    EXPECT_FLOAT_EQ(s0->colormap_min(), -1.0f);
    EXPECT_FLOAT_EQ(s0->colormap_max(), 5.0f);
    EXPECT_TRUE(s1->cmap().is_custom());
    EXPECT_TRUE(s1->colormap_reversed());
    EXPECT_FALSE(s1->colormap_range_set());
    for (float t : {0.0f, 0.3f, 0.5f, 0.99f})
    {
        const Color want = user.sample(t);
        const Color got  = s1->cmap().sample(t);
        EXPECT_NEAR(got.r, want.r, 1e-5f);
        EXPECT_NEAR(got.g, want.g, 1e-5f);
        EXPECT_NEAR(got.b, want.b, 1e-5f);
    }

    auto* sc = dynamic_cast<ScatterSeries*>(rebuilt->axes()[1]->series()[0].get());
    ASSERT_NE(sc, nullptr);
    EXPECT_EQ(sc->colormap(), ColormapType::Turbo);
    EXPECT_TRUE(sc->has_colormap());
}

TEST(ColormapTransport, PropertyOpUpdatesModelCacheAndLiveSeries)
{
    ipc::SnapshotSeriesState parsed;
    EXPECT_FALSE(ipc::parse_colormap_property("no-such-map", {}, parsed));
    EXPECT_FALSE(ipc::parse_colormap_property("custom", {1.0f, 0.0f, 0.0f}, parsed));
    ASSERT_TRUE(ipc::parse_colormap_property("inferno_r", {}, parsed));
    EXPECT_EQ(parsed.colormap, static_cast<uint8_t>(ColormapType::Inferno));
    EXPECT_TRUE(parsed.colormap_reversed);

    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, true);
    uint32_t sidx = 0;
    model.add_series_with_diff(fid, "surf", "surface", 0, sidx);
    ipc::SnapshotFigureState cache = model.snapshot().figures.at(0);

    ipc::DiffOp op;
    EXPECT_FALSE(model.update_series_colormap(fid, 99, [](ipc::SnapshotSeriesState&) {}, &op));
    ASSERT_TRUE(model.update_series_colormap(
        fid,
        sidx,
        [&](ipc::SnapshotSeriesState& ss)
        {
            ss.colormap          = parsed.colormap;
            ss.colormap_reversed = parsed.colormap_reversed;
        },
        &op));
    ipc::DiffOp rop;
    ASSERT_TRUE(model.update_series_colormap(
        fid,
        sidx,
        [](ipc::SnapshotSeriesState& ss)
        {
            ss.colormap_range_set = true;
            ss.colormap_min       = -3.0f;
            ss.colormap_max       = 3.0f;
        },
        &rop));
    rop = round_trip(rop);
    EXPECT_EQ(rop.type, ipc::DiffOp::Type::SET_SERIES_COLORMAP);
    // The range op still carries the colormap set before.
    EXPECT_EQ(static_cast<int>(rop.f1), static_cast<int>(ColormapType::Inferno));

    const auto  model_snap = model.snapshot();
    const auto& ms         = model_snap.figures[0].series[sidx];
    EXPECT_EQ(ms.colormap, static_cast<uint8_t>(ColormapType::Inferno));
    EXPECT_TRUE(ms.colormap_range_set);

    // Window cache: a rebuild from it keeps the colormap.
    agent::apply_diff_op_to_cache(cache, round_trip(op));
    agent::apply_diff_op_to_cache(cache, rop);
    EXPECT_EQ(cache.series[sidx].colormap, static_cast<uint8_t>(ColormapType::Inferno));
    EXPECT_TRUE(cache.series[sidx].colormap_reversed);
    EXPECT_FLOAT_EQ(cache.series[sidx].colormap_min, -3.0f);

    // Applied to a live surface in a window.
    Axes3D                   ax;
    std::vector<float>       g    = {0.0f, 1.0f};
    std::vector<float>       z    = {0.0f, 1.0f, 1.0f, 2.0f};
    auto&                    surf = ax.surface(g, g, z);
    ipc::SnapshotSeriesState ss;
    ipc::series_colormap_from_op(rop, ss);
    ipc::apply_series_colormap(surf, ss);
    EXPECT_EQ(surf.colormap_type(), ColormapType::Inferno);
    EXPECT_TRUE(surf.colormap_reversed());
    EXPECT_FLOAT_EQ(surf.colormap_min(), -3.0f);
    EXPECT_FLOAT_EQ(surf.colormap_max(), 3.0f);

    // A user table through the op ("custom" + RGBA colours).
    ipc::SnapshotSeriesState custom;
    ASSERT_TRUE(ipc::parse_colormap_property("custom",
                                             {0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f},
                                             custom));
    ipc::DiffOp cop;
    ipc::series_colormap_to_op(custom, cop);
    ipc::SnapshotSeriesState cs;
    ipc::series_colormap_from_op(round_trip(cop), cs);
    ipc::apply_series_colormap(surf, cs);
    EXPECT_TRUE(surf.cmap().is_custom());
    EXPECT_FALSE(surf.colormap_range_set());
    EXPECT_NEAR(surf.cmap().sample(1.0f).r, 1.0f, 1e-5f);
    EXPECT_NEAR(surf.cmap().sample(0.0f).r, 0.0f, 1e-5f);
}

TEST(ColormapTransport, ColorValuesOpUpdatesModelCacheAndLiveScatter)
{
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    uint32_t sidx = 0;
    model.add_series_with_diff(fid, "pts", "scatter", 0, sidx);
    ipc::SnapshotFigureState cache = model.snapshot().figures.at(0);

    ipc::DiffOp op;
    EXPECT_FALSE(model.set_series_color_values(fid, 99, {1.0f}, &op));
    ASSERT_TRUE(model.set_series_color_values(fid, sidx, {0.0f, 0.5f, 1.0f}, &op));
    op = round_trip(op);
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_SERIES_COLOR_VALUES);
    EXPECT_EQ(op.series_index, sidx);
    EXPECT_EQ(op.data, (std::vector<float>{0.0f, 0.5f, 1.0f}));
    EXPECT_EQ(model.snapshot().figures[0].series[sidx].color_values.size(), 3u);

    // The window cache keeps them for a rebuild.
    agent::apply_diff_op_to_cache(cache, op);
    EXPECT_EQ(cache.series[sidx].color_values, op.data);

    // A live scatter takes them; an empty op clears them; other types ignore it.
    Axes               ax;
    std::vector<float> xs = {0.0f, 1.0f, 2.0f};
    auto&              sc = ax.scatter(xs, xs);
    sc.colormap(ColormapType::Viridis);
    ipc::apply_series_color_values(sc, op.data);
    EXPECT_EQ(sc.color_values_data().size(), 3u);
    ipc::apply_series_color_values(sc, {});
    EXPECT_TRUE(sc.color_values_data().empty());
    auto& ln = ax.line(xs, xs);
    ipc::apply_series_color_values(ln, op.data);   // no effect, no crash

    // The daemon model applies the op too (e.g. ops replayed from an app).
    ipc::DiffOp clear_op = op;
    clear_op.data.clear();
    EXPECT_TRUE(model.apply_diff_op(clear_op));
    EXPECT_TRUE(model.snapshot().figures[0].series[sidx].color_values.empty());
}

TEST(ColormapTransport, ColorbarVisibilityTravelsToTheWindow)
{
    // App snapshot -> wire -> window rebuild.
    Figure             fig;
    auto&              ax = fig.subplot(1, 2, 1);
    std::vector<float> xs = {0.0f, 1.0f, 2.0f};
    ax.scatter(xs, xs).color_values(xs).colormap(ColormapType::Viridis);
    ax.show_colorbar(true);
    fig.subplot(1, 2, 2).line(xs, xs);
    auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.axes.size(), 2u);
    EXPECT_TRUE(snap.axes[0].colorbar_visible);
    EXPECT_FALSE(snap.axes[1].colorbar_visible);
    auto built = agent::build_figure_from_snapshot(snap);
    EXPECT_TRUE(built->axes()[0]->colorbar_visible());
    EXPECT_FALSE(built->axes()[1]->colorbar_visible());

    // Python property -> daemon model -> op -> window cache and live axes.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    ipc::SnapshotFigureState cache = model.snapshot().figures.at(0);
    const auto               op    = round_trip(model.set_colorbar_visible(fid, 0, true));
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_COLORBAR_VISIBLE);
    EXPECT_TRUE(model.snapshot().figures[0].axes[0].colorbar_visible);
    agent::apply_diff_op_to_cache(cache, op);
    EXPECT_TRUE(cache.axes[0].colorbar_visible);
    ipc::DiffOp off = op;
    off.bool_val    = false;
    EXPECT_TRUE(model.apply_diff_op(off));
    EXPECT_FALSE(model.snapshot().figures[0].axes[0].colorbar_visible);
}

TEST(ColormapTransport, ColorbarLabelTravelsToTheWindow)
{
    // App snapshot -> wire -> window rebuild.
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> xs = {0.0f, 1.0f, 2.0f};
    ax.scatter(xs, xs).color_values(xs).colormap(ColormapType::Viridis);
    ax.show_colorbar(true);
    ax.set_colorbar_label("Temperature (K)");
    auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.axes.size(), 1u);
    EXPECT_EQ(snap.axes[0].colorbar_label, "Temperature (K)");
    auto built = agent::build_figure_from_snapshot(snap);
    EXPECT_EQ(built->axes()[0]->colorbar_label(), "Temperature (K)");

    // Python property -> daemon model -> op -> window cache.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    ipc::SnapshotFigureState cache = model.snapshot().figures.at(0);
    const auto               op    = round_trip(model.set_colorbar_label(fid, 0, "Depth (m)"));
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_COLORBAR_LABEL);
    EXPECT_EQ(op.str_val, "Depth (m)");
    EXPECT_EQ(model.snapshot().figures[0].axes[0].colorbar_label, "Depth (m)");
    agent::apply_diff_op_to_cache(cache, op);
    EXPECT_EQ(cache.axes[0].colorbar_label, "Depth (m)");
    ipc::DiffOp clear = op;
    clear.str_val.clear();
    EXPECT_TRUE(model.apply_diff_op(clear));
    EXPECT_TRUE(model.snapshot().figures[0].axes[0].colorbar_label.empty());
}

TEST(AxisTicksTransport, FixedTicksTravelToTheWindow)
{
    // App snapshot -> wire -> window rebuild.
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);
    ax.xticks({1.0, 5.0}, {"one", "five"});
    ax.yticks({0.25});
    auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.axes.size(), 1u);
    EXPECT_TRUE(snap.axes[0].xticks_set);
    EXPECT_EQ(snap.axes[0].xtick_labels, (std::vector<std::string>{"one", "five"}));
    EXPECT_TRUE(snap.axes[0].ytick_labels.empty());
    auto  built = agent::build_figure_from_snapshot(snap);
    auto* bax   = dynamic_cast<Axes*>(built->axes()[0].get());
    ASSERT_NE(bax, nullptr);
    ASSERT_NE(bax->manual_xticks(), nullptr);
    EXPECT_EQ(bax->manual_xticks()->positions, (std::vector<double>{1.0, 5.0}));
    ASSERT_NE(bax->manual_yticks(), nullptr);

    // Daemon model -> op (epoch-size values stay precise) -> cache and model.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    ipc::SnapshotFigureState cache = model.snapshot().figures.at(0);
    ipc::DiffOp              op;
    EXPECT_FALSE(model.set_axis_ticks(fid, 7, 0, true, {1.0}, {}, &op));
    ASSERT_TRUE(
        model.set_axis_ticks(fid, 0, 0, true, {1.7e9, 1.7e9 + 0.5}, {"start", "half"}, &op));
    op = round_trip(op);
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_AXIS_TICKS);
    agent::apply_diff_op_to_cache(cache, op);
    EXPECT_TRUE(cache.axes[0].xticks_set);
    ASSERT_EQ(cache.axes[0].xtick_positions.size(), 2u);
    EXPECT_DOUBLE_EQ(cache.axes[0].xtick_positions[1], 1.7e9 + 0.5);
    EXPECT_EQ(cache.axes[0].xtick_labels[1], "half");
    EXPECT_EQ(model.snapshot().figures[0].axes[0].xtick_labels[0], "start");

    // Back to automatic.
    ASSERT_TRUE(model.set_axis_ticks(fid, 0, 0, false, {}, {}, &op));
    EXPECT_TRUE(model.apply_diff_op(round_trip(op)));
    EXPECT_FALSE(model.snapshot().figures[0].axes[0].xticks_set);

    // Malformed ops are rejected.
    ipc::SnapshotAxisState sa;
    ipc::DiffOp            bad = op;
    bad.f1                     = 2.0;
    EXPECT_FALSE(ipc::axis_ticks_from_op(bad, sa));
    bad.f1      = 0.0;
    bad.data    = {0.0f, 1.0f};
    bad.f3      = 3.0;
    bad.str_val = "a";
    EXPECT_FALSE(ipc::axis_ticks_from_op(bad, sa));
}

// ─── Window agent cache: ops a rebuild must not lose ────────────────────────

TEST(AgentFigureCache, KeepsGridVisibilityAndLiveFps)
{
    ipc::SnapshotFigureState cache;
    cache.figure_id = 5;
    cache.axes.resize(2);
    cache.axes[1].is_3d = true;

    ipc::DiffOp grid;
    grid.type       = ipc::DiffOp::Type::SET_GRID_VISIBLE;
    grid.figure_id  = 5;
    grid.axes_index = 1;
    grid.bool_val   = false;
    agent::apply_diff_op_to_cache(cache, round_trip(grid));
    EXPECT_TRUE(cache.axes[0].grid_visible);
    EXPECT_FALSE(cache.axes[1].grid_visible);

    ipc::DiffOp fps;
    fps.type     = ipc::DiffOp::Type::SET_LIVE_FPS;
    fps.f1       = 30.0;
    fps.bool_val = true;
    agent::apply_diff_op_to_cache(cache, round_trip(fps));
    EXPECT_FLOAT_EQ(cache.live_fps, 30.0f);

    // A rebuild from the cache keeps both.
    auto rebuilt = agent::build_figure_from_snapshot(cache);
    ASSERT_NE(agent::live_axes_at(*rebuilt, 0), nullptr);
    ASSERT_NE(agent::live_axes_at(*rebuilt, 1), nullptr);
    EXPECT_TRUE(agent::live_axes_at(*rebuilt, 0)->grid_enabled());
    EXPECT_FALSE(agent::live_axes_at(*rebuilt, 1)->grid_enabled());
    EXPECT_TRUE(rebuilt->anim_.live_streaming);
    EXPECT_FLOAT_EQ(rebuilt->anim_.fps, 30.0f);

    grid.axes_index = 0;
    agent::apply_diff_op_to_cache(cache, grid);
    EXPECT_FALSE(cache.axes[0].grid_visible);

    fps.bool_val = false;
    agent::apply_diff_op_to_cache(cache, fps);
    EXPECT_FLOAT_EQ(cache.live_fps, 0.0f);
}

// ─── twinx(): a second y axis on the right ──────────────────────────────────

TEST(Twinx, SharesXOwnYColourCycleAndLegend)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x{0.0f, 1.0f, 2.0f};
    std::vector<float> y{0.0f, 1.0f, 0.5f};
    std::vector<float> y2{100.0f, 300.0f, 200.0f};
    ax.line(x, y).label("left");
    auto& tw = ax.twinx();
    EXPECT_EQ(&ax.twinx(), &tw);
    EXPECT_EQ(&tw.twinx(), &tw);
    EXPECT_TRUE(tw.is_twin());
    EXPECT_EQ(tw.twin_host(), &ax);
    EXPECT_EQ(ax.twin(), &tw);
    EXPECT_FALSE(tw.grid_enabled());
    EXPECT_FALSE(tw.x_tick_labels_visible());
    auto& s2 = tw.line(x, y2).label("right");
    EXPECT_EQ(s2.auto_color_index(), 1);   // continues the host's cycle

    // x is shared, y is not.
    ax.xlim(-1.0, 5.0);
    EXPECT_DOUBLE_EQ(tw.x_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(tw.x_limits().max, 5.0);
    EXPECT_GT(tw.y_limits().max, 250.0);
    EXPECT_LT(ax.y_limits().max, 2.0);

    // The legend of the host lists both.
    const auto entries = legend_layout::legend_entries(ax);
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[1]->label(), "right");

    // The twin is listed after its host and not as a subplot.
    EXPECT_EQ(fig.axes().size(), 1u);
    const auto all = axes_with_twins(fig);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[1], &tw);

    // Home (auto_fit) refits the twin too.
    tw.ylim(0.0, 1.0);
    ax.auto_fit();
    EXPECT_GT(tw.y_limits().max, 250.0);
}

TEST(Twinx, LayoutKeepsRoomOnTheRightAndShareModesKeepTheTwin)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 2, 1);
    fig.subplot(1, 2, 2);
    std::vector<float> x{0.0f, 1.0f};
    std::vector<float> y{0.0f, 123456.0f};
    ax.line(x, x);
    auto& tw = ax.twinx();
    tw.line(x, y);
    tw.ylabel("right label");
    ax.set_viewport(Rect{100.0f, 50.0f, 500.0f, 400.0f});
    EXPECT_LT(ax.viewport().w, 500.0f - 30.0f);   // tick labels + label on the right
    EXPECT_EQ(tw.viewport().x, ax.viewport().x);
    EXPECT_EQ(tw.viewport().w, ax.viewport().w);

    fig.share_x(ShareAxes::All);
    EXPECT_TRUE(tw.x_shared());
    ax.xlim(2.0, 3.0);
    EXPECT_DOUBLE_EQ(tw.x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(fig.axes()[1]->x_limits().min, 2.0);
}

TEST(Twinx, PanAndZoomOfTheHostMoveTheTwinAlong)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    auto&  tw = ax.twinx();
    ax.ylim(0.0, 10.0);
    tw.ylim(100.0, 200.0);
    ax.sync_twin_y();   // first frame: only recorded
    EXPECT_DOUBLE_EQ(tw.y_limits().min, 100.0);
    ax.ylim(5.0, 10.0);   // zoom into the top half
    ax.sync_twin_y();
    EXPECT_DOUBLE_EQ(tw.y_limits().min, 150.0);
    EXPECT_DOUBLE_EQ(tw.y_limits().max, 200.0);
    ax.ylim(6.0, 11.0);   // pan up by a fifth
    ax.sync_twin_y();
    EXPECT_DOUBLE_EQ(tw.y_limits().min, 160.0);
    EXPECT_DOUBLE_EQ(tw.y_limits().max, 210.0);
    ax.remove_twin();
    EXPECT_EQ(ax.twin(), nullptr);
}

TEST(TwinxTransport, TwinTravelsThroughSnapshotModelAndCache)
{
    // App snapshot -> wire -> window rebuild.
    Figure fig;
    auto&  ax = fig.subplot(1, 2, 1);
    fig.subplot(1, 2, 2);
    std::vector<float> x{0.0f, 1.0f};
    ax.line(x, x).label("a");
    auto& tw = ax.twinx();
    tw.line(x, std::vector<float>{5.0f, 9.0f}).label("b");
    tw.ylabel("right");
    tw.ylim(0.0, 50.0);
    auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.axes.size(), 3u);
    EXPECT_EQ(snap.axes[2].twin_of, 0);
    EXPECT_EQ(snap.series.at(1).axes_index, 2u);
    EXPECT_EQ(ipc::axes_grid_slot(snap.axes, 1), 1u);
    EXPECT_EQ(ipc::axes_grid_slot(snap.axes, 2), 0u);
    auto built = agent::build_figure_from_snapshot(snap);
    ASSERT_EQ(built->axes().size(), 2u);
    Axes* bt = built->axes()[0]->twin();
    ASSERT_NE(bt, nullptr);
    EXPECT_EQ(bt->ylabel(), "right");
    EXPECT_DOUBLE_EQ(bt->y_limits().max, 50.0);
    ASSERT_EQ(bt->series().size(), 1u);
    EXPECT_EQ(agent::live_axes_at(*built, 2, &snap), bt);
    EXPECT_EQ(agent::live_axes_at(*built, 1, &snap), built->axes()[1].get());

    // Daemon model: a twin takes no slot, keeps the host's x, continues its colours.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    EXPECT_EQ(model.add_twin_axes(fid, 5), -1);
    bool          created = false;
    const int32_t t       = model.add_twin_axes(fid, 0, &created);
    EXPECT_EQ(t, 1);
    EXPECT_TRUE(created);
    EXPECT_EQ(model.add_twin_axes(fid, 0, &created), 1);
    EXPECT_FALSE(created);
    EXPECT_EQ(model.add_twin_axes(fid, 1), 1);
    uint32_t si = 0;
    model.add_series_with_diff(fid, "a", "line", 0, si);
    model.add_series_with_diff(fid, "b", "line", 1, si);
    EXPECT_EQ(model.snapshot().figures[0].series[1].color_index, 1);
    auto op = model.set_axis_limits(fid, 0, 2.0, 4.0, 0.0, 1.0);
    op      = model.set_axis_limits(fid, 1, 7.0, 9.0, 10.0, 20.0);
    EXPECT_DOUBLE_EQ(op.f1, 2.0);   // a twin keeps its host's x
    EXPECT_DOUBLE_EQ(op.f3, 10.0);
    const auto  msnap = model.snapshot();
    const auto& m     = msnap.figures[0].axes;
    EXPECT_DOUBLE_EQ(m[1].x_min, 2.0);
    EXPECT_DOUBLE_EQ(m[0].y_min, 0.0);

    // ADD_AXES op carrying the host (f3 = host + 1) builds the cache entry.
    ipc::SnapshotFigureState cache;
    cache.axes.resize(1);
    ipc::DiffOp add;
    add.type       = ipc::DiffOp::Type::ADD_AXES;
    add.axes_index = 1;
    add.f3         = 1.0;
    agent::apply_diff_op_to_cache(cache, round_trip(add));
    ASSERT_EQ(cache.axes.size(), 2u);
    EXPECT_EQ(cache.axes[1].twin_of, 0);
}

TEST(GridSeriesTransport, ImageHeatmapAndContoursSurviveSnapshotAndRebuild)
{
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);

    const std::vector<float> v    = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    auto&                    heat = ax.heatmap(v, 3, 2, {"a", "b", "c"}, {"top", "bottom"});
    heat.colormap("RdBu_r").colormap_range(0.0f, 10.0f).show_values(true, 1);
    heat.extent(0.0, 3.0, 0.0, 2.0).origin(ImageOrigin::Lower);

    const std::vector<float> z   = {0.0f, 1.0f, 2.0f, 1.0f, 2.0f, 3.0f, 2.0f, 3.0f, 4.0f};
    auto&                    con = ax.contour(z, 3, 3, 4);
    con.colormap("magma").width(2.5f);
    auto& filled = ax.contourf(z, 3, 3, 4);

    const std::vector<float> rgba(2 * 2 * 4, 0.5f);
    auto&                    pic = ax.imshow({}, 0, 0);
    pic.set_rgba(rgba, 2, 2, 4);
    pic.interpolation(ImageInterpolation::Bilinear);

    auto snap = round_trip(figure_to_snapshot(fig, 1));
    ASSERT_EQ(snap.series.size(), 4u);
    EXPECT_EQ(snap.series[0].type, "image");
    EXPECT_EQ(snap.series[1].type, "contour");
    EXPECT_EQ(snap.series[0].categories.size(), 5u);

    auto  built = agent::build_figure_from_snapshot(snap);
    auto& bax   = *built->axes()[0];
    ASSERT_EQ(bax.series().size(), 4u);

    auto* bh = dynamic_cast<ImageSeries*>(bax.series()[0].get());
    ASSERT_NE(bh, nullptr);
    EXPECT_EQ(bh->cols(), 3u);
    EXPECT_EQ(bh->rows(), 2u);
    EXPECT_EQ(std::vector<float>(bh->data().begin(), bh->data().end()), v);
    EXPECT_TRUE(bh->show_values());
    EXPECT_EQ(bh->value_decimals(), 1);
    EXPECT_EQ(bh->origin(), ImageOrigin::Lower);
    EXPECT_DOUBLE_EQ(bh->x1(), 3.0);
    EXPECT_EQ(bh->x_categories(), (std::vector<std::string>{"a", "b", "c"}));
    EXPECT_EQ(bh->y_categories(), (std::vector<std::string>{"top", "bottom"}));
    EXPECT_TRUE(bh->cmap() == heat.cmap());
    EXPECT_TRUE(bh->colormap_range_set());
    EXPECT_FLOAT_EQ(bh->vmax(), 10.0f);

    auto* bc = dynamic_cast<ContourSeries*>(bax.series()[1].get());
    ASSERT_NE(bc, nullptr);
    EXPECT_EQ(bc->level_values(), con.level_values());
    EXPECT_EQ(bc->point_count(), con.point_count());
    EXPECT_FLOAT_EQ(bc->width(), 2.5f);
    EXPECT_TRUE(bc->cmap() == con.cmap());

    auto* bf = dynamic_cast<ImageSeries*>(bax.series()[2].get());
    ASSERT_NE(bf, nullptr);
    EXPECT_EQ(bf->levels(), filled.levels());
    EXPECT_TRUE(bf->node_aligned());
    EXPECT_DOUBLE_EQ(bf->x0(), filled.x0());
    EXPECT_DOUBLE_EQ(bf->y1(), filled.y1());

    auto* bp = dynamic_cast<ImageSeries*>(bax.series()[3].get());
    ASSERT_NE(bp, nullptr);
    EXPECT_TRUE(bp->is_rgba());
    EXPECT_EQ(bp->interpolation(), ImageInterpolation::Bilinear);
}

TEST(GridSeriesTransport, ClientPayloadWithoutExtentOrCoordinatesUsesTheDefaults)
{
    // What the Python / Rust clients send: imshow without extent, contour by
    // level count without node coordinates.
    ipc::SnapshotFigureState snap;
    snap.axes.resize(1);
    ipc::SnapshotSeriesState img;
    img.type = "image";
    img.data = {0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 1, 7, 8};
    ipc::SnapshotSeriesState con;
    con.type = "contour";
    con.data = {1.5f, 5, 1, 0, 10, 20, 0, 1, 0, 2, 2, 0, 1, 2, 3};
    ipc::SnapshotSeriesState filled;   // contourf: one level value = a level count
    filled.type                  = "image";
    filled.data                  = {1, 1, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 1, 4, 2, 2, 1, 0, 1, 2, 3};
    ipc::SnapshotSeriesState bad = img;
    bad.data.pop_back();   // one value short: dropped, slot kept
    snap.series = {img, con, bad, filled};

    auto  built = agent::build_figure_from_snapshot(snap);
    auto& bax   = *built->axes()[0];
    ASSERT_EQ(bax.series().size(), 4u);
    auto* bi = dynamic_cast<ImageSeries*>(bax.series()[0].get());
    ASSERT_NE(bi, nullptr);
    EXPECT_DOUBLE_EQ(bi->x0(), -0.5);
    EXPECT_DOUBLE_EQ(bi->x1(), 1.5);
    auto* bc = dynamic_cast<ContourSeries*>(bax.series()[1].get());
    ASSERT_NE(bc, nullptr);
    EXPECT_FLOAT_EQ(bc->x_coords().back(), 20.0f);
    EXPECT_FALSE(bc->level_values().empty());
    EXPECT_FALSE(bax.series()[2]->visible());
    auto* bf = dynamic_cast<ImageSeries*>(bax.series()[3].get());
    ASSERT_NE(bf, nullptr);
    const std::vector<float> z = {0, 1, 2, 3};
    Axes                     ref;
    EXPECT_EQ(bf->levels(), ref.contourf(z, 2, 2, 4).levels());
}
