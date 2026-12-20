// Series line style and marker style (e.g. from a Python format string "r--o")
// travel over multiproc IPC as document state (src/doc): capture_document() /
// FigureModel::document() encode the figure, apply_document() and
// set_series_samples() rebuild it in the window / the daemon model.  The
// "line_style" / "marker_style" properties and every other style keep the
// series defaults when unset.

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/plot_style.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>

#include "core/figure_layout.hpp"
#include "daemon/figure_model.hpp"
#include "doc/doc_state.hpp"
#include "ipc/codec.hpp"
#include "ipc/colormap_state.hpp"
#include "model_edits.hpp"
#include "ui/overlay/legend_layout.hpp"

#include "doc_compare.hpp"
#include "support/series_samples.hpp"

using namespace spectra;

namespace doc = spectra::doc;
namespace fb  = doc::fb;

namespace
{

// The op reaches the backend's model as is (single ops travel in a state
// diff; the figure itself travels as its document).
ipc::DiffOp round_trip(const ipc::DiffOp& op)
{
    ipc::StateDiffPayload d;
    d.ops.push_back(op);
    auto back = ipc::decode_state_diff(ipc::encode_state_diff(d));
    EXPECT_TRUE(back.has_value());
    return back ? back->ops.at(0) : ipc::DiffOp{};
}

}   // namespace

TEST(SeriesStyleTransport, WindowBuildsStyledSeriesAndKeepsDefaultsWhenUnset)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x{0.0f, 1.0f};
    std::vector<float> y{1.0f, 2.0f};
    auto&              styled = ax.line(x, y);
    styled.line_style(LineStyle::DashDot);
    styled.marker_style(MarkerStyle::TriangleUp);
    ax.line(x, y);   // unset: defaults
    ax.scatter(x, y);

    const auto doc = doc::capture_document(fig);
    Figure     dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    ASSERT_EQ(dst.axes().size(), 1u);
    const auto& series = dst.axes()[0]->series();
    ASSERT_EQ(series.size(), 3u);
    EXPECT_EQ(series[0]->line_style(), LineStyle::DashDot);
    EXPECT_EQ(series[0]->marker_style(), MarkerStyle::TriangleUp);

    // Unset: whatever a freshly created series of that type uses.
    Figure ref;
    auto&  rax = ref.subplot(1, 1, 1);
    auto&  rl  = rax.line(x, y);
    auto&  rs  = rax.scatter(x, y);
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

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series.size(), 1u);
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    const auto& s = *dst.axes()[0]->series()[0];
    EXPECT_EQ(s.line_style(), LineStyle::Dotted);
    EXPECT_EQ(s.marker_style(), MarkerStyle::Square);
}

// ─── 3D styles: depth shade, surface edges / floor contours, light ──────────

// Surface style through the doc codec, built by hand (no model setter).
TEST(Style3DTransport, SurfaceStyleCodecRoundTrip)
{
    Axes3D             ax;
    std::vector<float> v    = {0.0f, 1.0f};
    std::vector<float> z    = {0.0f, 1.0f, 1.0f, 2.0f};
    auto&              surf = ax.surface(v, v, z);
    fb::SurfaceStateT  want;
    want.show_edges         = true;
    want.contour_projection = true;
    want.contour_levels     = 6;
    want.edge_color         = std::make_unique<fb::Color>(1.0f, 1.0f, 1.0f, 0.5f);
    const auto got          = doc::decode<fb::SurfaceStateT>(doc::encode(want));
    ASSERT_TRUE(got.has_value());
    doc::apply(*got, surf);
    EXPECT_TRUE(surf.show_edges());
    EXPECT_TRUE(surf.contour_projection());
    EXPECT_EQ(surf.contour_levels(), 6);
    EXPECT_FLOAT_EQ(surf.edge_color().r, 1.0f);
    EXPECT_FLOAT_EQ(surf.edge_color().a, 0.5f);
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

    const auto doc = doc::capture_document(fig);
    Figure     dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    ASSERT_FALSE(dst.all_axes().empty());
    auto* wax = dynamic_cast<Axes3D*>(dst.all_axes()[0].get());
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

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series.size(), 3u);
    const auto* s0w = doc.series[0]->kind.AsSurfaceState();
    ASSERT_NE(s0w, nullptr);
    const auto* builtin = s0w->colormap.AsBuiltinColormap();
    ASSERT_NE(builtin, nullptr);
    EXPECT_EQ(builtin->type, static_cast<fb::ColormapType>(ColormapType::Plasma));
    const auto* s1w = doc.series[1]->kind.AsSurfaceState();
    ASSERT_NE(s1w, nullptr);
    EXPECT_NE(s1w->colormap.AsCustomColormap(), nullptr);
    const auto* s2w = doc.series[2]->kind.AsScatterState();
    ASSERT_NE(s2w, nullptr);
    EXPECT_NE(s2w->colormap.AsBuiltinColormap(), nullptr);

    std::vector<std::vector<std::vector<uint8_t>>> samples;
    for (const Series* s : doc::document_series(fig))
    {
        std::vector<std::vector<uint8_t>> bufs;
        for (auto& b : doc::encode_samples(*s))
            bufs.push_back(std::move(b));
        samples.push_back(std::move(bufs));
    }
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst, test::fill_from(samples)));
    auto* r3 = dynamic_cast<Axes3D*>(dst.all_axes()[0].get());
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

    // The 2D axes sits in cell 1; cell 0 is the 3D axes, so axes()[0] is a
    // null slot (subplot() indexes the 2D list by cell).
    Axes* twod = nullptr;
    for (const auto& a : dst.axes())
        if (a)
            twod = a.get();
    ASSERT_NE(twod, nullptr);
    ASSERT_EQ(twod->series().size(), 1u);
    auto* sc = dynamic_cast<ScatterSeries*>(twod->series()[0].get());
    ASSERT_NE(sc, nullptr);
    EXPECT_EQ(sc->colormap(), ColormapType::Turbo);
    EXPECT_TRUE(sc->has_colormap());
    EXPECT_EQ(std::vector<float>(sc->color_values_data().begin(), sc->color_values_data().end()),
              vals);
}

// A user table through the doc codec, built by hand (no model setter).
TEST(ColormapTransport, ColormapPropertyAndCustomTableCodecRoundTrip)
{
    Axes3D              ax;
    std::vector<float>  g    = {0.0f, 1.0f};
    std::vector<float>  z    = {0.0f, 1.0f, 1.0f, 2.0f};
    auto&               surf = ax.surface(g, g, z);
    fb::SurfaceStateT   custom;
    fb::CustomColormapT cm;
    cm.colors.push_back(fb::Color{0.0f, 0.0f, 0.0f, 1.0f});
    cm.colors.push_back(fb::Color{1.0f, 1.0f, 1.0f, 1.0f});
    custom.colormap.Set(std::move(cm));
    const auto got = doc::decode<fb::SurfaceStateT>(doc::encode(custom));
    ASSERT_TRUE(got.has_value());
    doc::apply(*got, surf);
    EXPECT_TRUE(surf.cmap().is_custom());
    EXPECT_FALSE(surf.colormap_range_set());
    EXPECT_NEAR(surf.cmap().sample(1.0f).r, 1.0f, 1e-5f);
    EXPECT_NEAR(surf.cmap().sample(0.0f).r, 0.0f, 1e-5f);
}

TEST(ColormapTransport, ColorValuesOpUpdatesModelAndLiveScatter)
{
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    uint32_t sidx = 0;
    model.add_series_with_diff(fid, "pts", "scatter", 0, sidx);

    ipc::DiffOp op;
    EXPECT_FALSE(model.set_series_color_values(fid, 99, {1.0f}, &op));
    ASSERT_TRUE(model.set_series_color_values(fid, sidx, {0.0f, 0.5f, 1.0f}, &op));
    op = round_trip(op);
    EXPECT_EQ(op.type, ipc::DiffOp::Type::SET_SERIES_COLOR_VALUES);
    EXPECT_EQ(op.series_index, sidx);
    EXPECT_EQ(op.data, (std::vector<float>{0.0f, 0.5f, 1.0f}));
    const auto* live = model.live_figure(fid);
    ASSERT_NE(live, nullptr);
    const auto* sc0 = dynamic_cast<const ScatterSeries*>(live->axes()[0]->series()[sidx].get());
    ASSERT_NE(sc0, nullptr);
    EXPECT_EQ(sc0->color_values_data().size(), 3u);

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
    const auto* sc1 =
        dynamic_cast<const ScatterSeries*>(model.live_figure(fid)->axes()[0]->series()[sidx].get());
    ASSERT_NE(sc1, nullptr);
    EXPECT_TRUE(sc1->color_values_data().empty());
}

TEST(ColormapTransport, ColorbarVisibilityTravelsToTheWindow)
{
    // App -> document -> window rebuild.
    Figure             fig;
    auto&              ax = fig.subplot(1, 2, 1);
    std::vector<float> xs = {0.0f, 1.0f, 2.0f};
    ax.scatter(xs, xs).color_values(xs).colormap(ColormapType::Viridis);
    ax.show_colorbar(true);
    fig.subplot(1, 2, 2).line(xs, xs);
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 2u);
    const auto* a0 = doc.axes[0]->axes.AsAxesState();
    const auto* a1 = doc.axes[1]->axes.AsAxesState();
    ASSERT_NE(a0, nullptr);
    ASSERT_NE(a1, nullptr);
    EXPECT_TRUE(a0->colorbar_visible);
    EXPECT_FALSE(a1->colorbar_visible);
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    EXPECT_TRUE(dst.axes()[0]->colorbar_visible());
    EXPECT_FALSE(dst.axes()[1]->colorbar_visible());

    // A property change reaches the model's live figure.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    ASSERT_TRUE(test::set_colorbar_visible(model, fid, 0, true));
    EXPECT_TRUE(model.live_figure(fid)->axes()[0]->colorbar_visible());
    ASSERT_TRUE(test::set_colorbar_visible(model, fid, 0, false));
    EXPECT_FALSE(model.live_figure(fid)->axes()[0]->colorbar_visible());
}

TEST(ColormapTransport, ColorbarLabelTravelsToTheWindow)
{
    // App -> document -> window rebuild.
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> xs = {0.0f, 1.0f, 2.0f};
    ax.scatter(xs, xs).color_values(xs).colormap(ColormapType::Viridis);
    ax.show_colorbar(true);
    ax.set_colorbar_label("Temperature (K)");
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 1u);
    const auto* a0 = doc.axes[0]->axes.AsAxesState();
    ASSERT_NE(a0, nullptr);
    EXPECT_EQ(a0->colorbar_label, "Temperature (K)");
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    EXPECT_EQ(dst.axes()[0]->colorbar_label(), "Temperature (K)");

    // A property change reaches the model's live figure.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    ASSERT_TRUE(test::set_colorbar_label(model, fid, 0, "Depth (m)"));
    EXPECT_EQ(model.live_figure(fid)->axes()[0]->colorbar_label(), "Depth (m)");
    ASSERT_TRUE(test::set_colorbar_label(model, fid, 0, ""));
    EXPECT_TRUE(model.live_figure(fid)->axes()[0]->colorbar_label().empty());
}

TEST(AxisTicksTransport, FixedTicksTravelToTheWindow)
{
    // App -> document -> window rebuild.
    Figure fig;
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);
    ax.xticks({1.0, 5.0}, {"one", "five"});
    ax.yticks({0.25});
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 1u);
    const auto* a0 = doc.axes[0]->axes.AsAxesState();
    ASSERT_NE(a0, nullptr);
    ASSERT_NE(a0->xticks, nullptr);
    EXPECT_EQ(a0->xticks->positions, (std::vector<double>{1.0, 5.0}));
    EXPECT_EQ(a0->xticks->labels, (std::vector<std::string>{"one", "five"}));
    ASSERT_NE(a0->yticks, nullptr);
    EXPECT_TRUE(a0->yticks->labels.empty());
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    auto* bax = dynamic_cast<Axes*>(dst.axes()[0].get());
    ASSERT_NE(bax, nullptr);
    ASSERT_NE(bax->manual_xticks(), nullptr);
    EXPECT_EQ(bax->manual_xticks()->positions, (std::vector<double>{1.0, 5.0}));
    ASSERT_NE(bax->manual_yticks(), nullptr);

    // A property change reaches the model's live figure (epoch-size values
    // stay precise); an axes the figure does not have is refused.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    fb::AxesStateT              st;
    const std::vector<uint16_t> props = {static_cast<uint16_t>(doc::AxesProp::Xticks)};
    EXPECT_FALSE(
        model.set_properties(fid, ipc::PropertyNode::Axes, 7, 0, props, doc::encode(st), nullptr));
    ASSERT_TRUE(
        test::set_axis_ticks(model, fid, 0, 0, true, {1.7e9, 1.7e9 + 0.5}, {"start", "half"}));
    const Axes* lax = model.live_figure(fid)->axes()[0].get();
    ASSERT_NE(lax, nullptr);
    ASSERT_NE(lax->manual_xticks(), nullptr);
    EXPECT_EQ(lax->manual_xticks()->labels[0], "start");
    EXPECT_EQ(lax->manual_xticks()->positions, (std::vector<double>{1.7e9, 1.7e9 + 0.5}));

    // Back to automatic.
    ASSERT_TRUE(test::set_axis_ticks(model, fid, 0, 0, false, {}, {}));
    EXPECT_EQ(model.live_figure(fid)->axes()[0]->manual_xticks(), nullptr);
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

TEST(TwinxTransport, TwinTravelsThroughSnapshotAndModel)
{
    // App -> document -> window rebuild.
    Figure fig;
    auto&  ax = fig.subplot(1, 2, 1);
    fig.subplot(1, 2, 2);
    std::vector<float> x{0.0f, 1.0f};
    ax.line(x, x).label("a");
    auto& tw = ax.twinx();
    tw.line(x, std::vector<float>{5.0f, 9.0f}).label("b");
    tw.ylabel("right");
    tw.ylim(0.0, 50.0);
    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.axes.size(), 3u);
    // Each 2D axes, then its twin: host, twin, the second axes.
    EXPECT_EQ(doc.axes[1]->twin_of, 0);
    EXPECT_EQ(doc.series.at(1)->axes, 1u);
    EXPECT_EQ(doc.axes[0]->cell, 0);
    EXPECT_EQ(doc.axes[1]->cell, -1);   // the twin shares its host's cell
    EXPECT_EQ(doc.axes[2]->cell, 1);
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    ASSERT_EQ(dst.axes().size(), 2u);
    Axes* bt = dst.axes()[0]->twin();
    ASSERT_NE(bt, nullptr);
    EXPECT_EQ(bt->ylabel(), "right");
    EXPECT_DOUBLE_EQ(bt->y_limits().max, 50.0);
    ASSERT_EQ(bt->series().size(), 1u);

    // Daemon model: a twin takes no slot, keeps the host's x, continues its
    // colours.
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
    const auto all = axes_with_twins(*model.live_figure(fid));
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[1]->series()[0]->auto_color_index(), 1);
    auto op = model.set_axis_limits(fid, 0, 2.0, 4.0, 0.0, 1.0);
    op      = model.set_axis_limits(fid, 1, 7.0, 9.0, 10.0, 20.0);
    EXPECT_DOUBLE_EQ(op.f1, 2.0);   // a twin keeps its host's x
    EXPECT_DOUBLE_EQ(op.f3, 10.0);
    EXPECT_DOUBLE_EQ(all[1]->x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(all[0]->y_limits().min, 0.0);
}

// ─── Grid series: heatmaps, contours, filled contours, images ───────────────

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

    const auto doc = doc::capture_document(fig);
    ASSERT_EQ(doc.series.size(), 4u);
    const auto* ih = doc.series[0]->kind.AsImageState();
    ASSERT_NE(ih, nullptr);
    EXPECT_NE(doc.series[1]->kind.AsContourState(), nullptr);
    EXPECT_EQ(ih->x_categories.size() + ih->y_categories.size(), 5u);

    std::vector<std::vector<std::vector<uint8_t>>> samples;
    for (const Series* s : doc::document_series(fig))
    {
        std::vector<std::vector<uint8_t>> bufs;
        for (auto& b : doc::encode_samples(*s))
            bufs.push_back(std::move(b));
        samples.push_back(std::move(bufs));
    }
    Figure dst;
    ASSERT_TRUE(doc::apply_document(doc, dst, test::fill_from(samples)));
    auto& bax = *dst.axes()[0];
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
    // What the Python / Rust clients send: image samples without an extent,
    // contour samples by level count without node coordinates.  The model
    // takes the SeriesData buffers as they are; the series keep their
    // defaults.
    daemon::FigureModel model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid, 0.0, 1.0, 0.0, 1.0, false);
    uint32_t img    = 0;
    uint32_t con    = 0;
    uint32_t filled = 0;
    uint32_t bad    = 0;
    model.add_series_with_diff(fid, "img", "image", 0, img);
    model.add_series_with_diff(fid, "con", "contour", 0, con);
    model.add_series_with_diff(fid, "filled", "image", 0, filled);
    model.add_series_with_diff(fid, "bad", "image", 0, bad);

    fb::SeriesDataT img_sd;
    fb::ImageDataT  grid;
    grid.cols     = 2;
    grid.rows     = 2;
    grid.channels = 1;
    grid.values   = {0.0f, 1.0f, 2.0f, 3.0f};
    img_sd.samples.Set(std::move(grid));
    std::string why;
    int         code = 0;
    ASSERT_TRUE(model.set_series_samples(fid, img, test::series_data(img_sd), &why, &code)) << why;

    fb::SeriesDataT  con_sd;
    fb::ContourDataT contour;
    contour.cols = 21;
    contour.rows = 1;
    for (int i = 0; i < 21; ++i)
        contour.z.push_back(static_cast<float>(i));
    con_sd.samples.Set(std::move(contour));
    ASSERT_TRUE(model.set_series_samples(fid, con, test::series_data(con_sd), &why, &code)) << why;

    // contourf: the filled bands are a property (levels); the samples are
    // the grid, as a fresh contourf of the same grid computes them.
    fb::SeriesDataT filled_sd;
    fb::ImageDataT  fgrid;
    fgrid.cols     = 2;
    fgrid.rows     = 2;
    fgrid.channels = 1;
    fgrid.values   = {0.0f, 1.0f, 2.0f, 3.0f};
    filled_sd.samples.Set(std::move(fgrid));
    ASSERT_TRUE(model.set_series_samples(fid, filled, test::series_data(filled_sd), &why, &code))
        << why;
    const std::vector<float> z = {0.0f, 1.0f, 2.0f, 3.0f};
    Axes                     ref;
    const auto               want = ref.contourf(z, 2, 2, 4).levels();
    fb::ImageStateT          lst;
    lst.levels = want;
    ASSERT_TRUE(test::set_props(model,
                                fid,
                                ipc::PropertyNode::SeriesKind,
                                filled,
                                {static_cast<uint16_t>(doc::ImageProp::Levels)},
                                doc::encode(lst)));

    // One value short: refused, the series keeps its place without samples.
    fb::SeriesDataT bad_sd;
    fb::ImageDataT  bgrid;
    bgrid.cols     = 2;
    bgrid.rows     = 2;
    bgrid.channels = 1;
    bgrid.values   = {0.0f, 1.0f, 2.0f};
    bad_sd.samples.Set(std::move(bgrid));
    EXPECT_FALSE(model.set_series_samples(fid, bad, test::series_data(bad_sd), &why, &code)) << why;

    const auto* lf = model.live_figure(fid);
    ASSERT_NE(lf, nullptr);
    auto* bi = dynamic_cast<ImageSeries*>(lf->axes()[0]->series()[img].get());
    ASSERT_NE(bi, nullptr);
    EXPECT_DOUBLE_EQ(bi->x0(), -0.5);
    EXPECT_DOUBLE_EQ(bi->x1(), 1.5);
    auto* bc = dynamic_cast<ContourSeries*>(lf->axes()[0]->series()[con].get());
    ASSERT_NE(bc, nullptr);
    EXPECT_FLOAT_EQ(bc->x_coords().back(), 20.0f);
    // Levels stay automatic: the default count, no explicit values (the
    // computed level_values() arrive with the first draw, not the samples).
    EXPECT_EQ(bc->level_count(), 8);
    EXPECT_TRUE(bc->explicit_levels().empty());
    EXPECT_TRUE(lf->axes()[0]->series()[bad]->visible());
    auto* bf = dynamic_cast<ImageSeries*>(lf->axes()[0]->series()[filled].get());
    ASSERT_NE(bf, nullptr);
    EXPECT_EQ(bf->levels(), want);
}