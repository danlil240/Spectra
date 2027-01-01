// A 3D plot shown as a real 2D one and back (ui/commands/dimension_ops.hpp), what the
// document keeps of it, and a 2D plot of two or three curves as a 3D one.

#include <cmath>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/figure_registry.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <vector>

#include "core/data_binding.hpp"
#include "core/flat_view.hpp"
#include "core/series_columns.hpp"
#include "core/stored_samples.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "ui/commands/dimension_ops.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/ops_undo.hpp"
#include "ui/commands/series_transform.hpp"
#include "ui/commands/undo_manager.hpp"

using namespace spectra;
namespace dim = dimension_ops;

namespace
{

// Far from zero with small steps: floats would round them.
constexpr double FAR_X = 1.0e7 + 0.125;
constexpr double FAR_Y = -4.0e6 + 0.1;

struct Points
{
    std::vector<double> x, y, z;
};

Points helix(size_t n)
{
    Points p;
    for (size_t i = 0; i < n; ++i)
    {
        const double t = 0.1 * static_cast<double>(i);
        p.x.push_back(FAR_X + std::cos(t));
        p.y.push_back(FAR_Y + std::sin(t));
        p.z.push_back(0.25 * t);
    }
    return p;
}

std::vector<double> read(const data::SampleView& v, double offset = 0.0)
{
    std::vector<double> out(v.size());
    for (size_t i = 0; i < v.size(); ++i)
        out[i] = v[i] + offset;
    return out;
}

void expect_near(const std::vector<double>& got, const std::vector<double>& want, const char* what)
{
    ASSERT_EQ(got.size(), want.size()) << what;
    for (size_t i = 0; i < got.size(); ++i)
        ASSERT_NEAR(got[i], want[i], 2e-9 * std::max(1.0, std::abs(want[i]) * 1e-7)) << what << i;
}

// What a figure's document says, samples included.
struct Doc
{
    doc::fb::FigureDocT                            state;
    std::vector<std::vector<std::vector<uint8_t>>> samples;

    explicit Doc(const Figure& fig) : state(doc::capture_document(fig))
    {
        for (const Series* s : doc::document_series(fig))
            samples.push_back(doc::encode_samples(*s));
    }
};
void expect_same(const Doc& got, const Doc& want)
{
    test::expect_same_doc(got.state, want.state);
    EXPECT_EQ(got.samples, want.samples);
}

// A window: a figure with a 3D line and a cloud, and undo as the app has it.
struct Window
{
    FigureRegistry           registry;
    FigureId                 id  = INVALID_FIGURE_ID;
    Figure*                  fig = nullptr;
    UndoManager              mgr;
    std::shared_ptr<OpsUndo> undo;
    Points                   p = helix(50);

    Window()
    {
        id   = registry.register_figure(std::make_unique<Figure>());
        fig  = registry.get(id);
        undo = OpsUndo::install(mgr,
                                {[this] { return std::vector<FigureId>{id}; },
                                 [this](FigureId f) { return f == id ? fig : nullptr; }});
    }

    Axes3D& add_3d(int rows = 1, int cols = 1, int index = 1)
    {
        Axes3D& ax = fig->subplot3d(rows, cols, index);
        ax.title("Flight");
        ax.xlabel("east");
        ax.ylabel("north");
        ax.zlabel("up");
        ax.zlim(-1.0, 7.0);
        ax.camera().azimuth   = 20.0f;
        ax.camera().elevation = 55.0f;
        ax.camera().update_position_from_orbit();
        ax.fog(0.4f);
        ax.light_dir(0.2f, 0.3f, 0.9f);
        ax.line3d(std::span<const double>(p.x),
                  std::span<const double>(p.y),
                  std::span<const double>(p.z))
            .label("track")
            .width(3.5f)
            .depth_shade(true)
            .color(Color{0.8f, 0.2f, 0.1f, 1.0f});
        std::vector<float> level;
        for (double z : p.z)
            level.push_back(static_cast<float>(z));
        ax.scatter3d(std::span<const double>(p.x),
                     std::span<const double>(p.y),
                     std::span<const double>(p.z))
            .label("fixes")
            .size(9.0f)
            .color_values(level)
            .colormap(ColormapType::Plasma)
            .colormap_range(0.0f, 2.0f);
        return ax;
    }
    Axes3D& ax3() { return dynamic_cast<Axes3D&>(*fig->all_axes()[0]); }
};

const LineSeries& line_of(const Axes& ax, size_t i = 0)
{
    return dynamic_cast<const LineSeries&>(*ax.series()[i]);
}
const LineSeries3D& line3_of(const Axes3D& ax, size_t i = 0)
{
    return dynamic_cast<const LineSeries3D&>(*ax.series()[i]);
}

class EveryPlane : public testing::TestWithParam<FlatPlane>
{
};

}   // namespace

// ─── 3D to 2D and back ──────────────────────────────────────────────────────

TEST_P(EveryPlane, AFlatPlotIsAReal2DPlotOfTheTwoAxes)
{
    Window     w;
    Axes3D&    from = w.add_3d();
    const auto id   = from.series()[0]->node_id();
    from.series_mut()[0]->set_computed_from("formula=y&of=1");
    Axes* ax = dim::flatten(&w.mgr, *w.fig, from, GetParam());
    ASSERT_NE(ax, nullptr);
    EXPECT_TRUE(w.fig->all_axes().empty());
    ASSERT_EQ(w.fig->axes().size(), 1u);
    EXPECT_EQ(w.fig->axes()[0].get(), ax);

    const std::vector<double>* data[3]   = {&w.p.x, &w.p.y, &w.p.z};
    const std::string          labels[3] = {"east", "north", "up"};
    const auto                 shown     = flat_plane_axes(GetParam());
    EXPECT_EQ(ax->title(), "Flight");
    EXPECT_EQ(ax->xlabel(), labels[shown[0]]);
    EXPECT_EQ(ax->ylabel(), labels[shown[1]]);
    ASSERT_EQ(ax->series().size(), 2u);
    const LineSeries& line = line_of(*ax);
    expect_near(read(x_samples(line), line.x_offset()), *data[shown[0]], "x");
    expect_near(read(y_samples(line), line.y_offset()), *data[shown[1]], "y");
    expect_near(read(line.columns().depth()), *data[shown[2]], "depth");
    EXPECT_EQ(line.label(), "track");
    EXPECT_EQ(line.computed_from(), "") << "its y can be another coordinate";
    EXPECT_FLOAT_EQ(line.width(), 3.5f);
    EXPECT_FLOAT_EQ(line.color().r, 0.8f);
    EXPECT_NE(line.node_id(), 0u);
    if (id != 0)
    {
        EXPECT_EQ(line.node_id(), id);
    }
    const auto& dots = dynamic_cast<const ScatterSeries&>(*ax->series()[1]);
    EXPECT_FLOAT_EQ(dots.size(), 9.0f);
    EXPECT_EQ(dots.colormap(), ColormapType::Plasma);
    EXPECT_EQ(dots.color_values_data().size(), w.p.z.size());
    EXPECT_EQ(ax->explicit_ylim().has_value(), shown[1] == 2) << "only z had limits";
}

TEST_P(EveryPlane, AFlatPlotGoesBackToWhereItWas)
{
    Window w;
    w.add_3d();
    const Doc before(*w.fig);
    Axes*     ax = dim::flatten(&w.mgr, *w.fig, w.ax3(), GetParam());
    ASSERT_NE(ax, nullptr);
    EXPECT_EQ(dim::raise_blocked_reason(*w.fig, *ax), "");
    Axes3D* back = dim::raise(&w.mgr, *w.fig, *ax);
    ASSERT_NE(back, nullptr);
    EXPECT_TRUE(w.fig->axes().empty());
    const LineSeries3D& line = line3_of(*back);
    expect_near(read(line.x_samples()), w.p.x, "x");
    expect_near(read(line.y_samples()), w.p.y, "y");
    expect_near(read(line.z_samples()), w.p.z, "z");
    EXPECT_TRUE(line.depth_shade());
    // Everything but the IDs of the axes and the last digits of the samples.
    Doc after(*w.fig);
    after.state.axes[0]->id = before.state.axes[0]->id;
    test::expect_same_doc(after.state, before.state);
}

TEST_P(EveryPlane, UndoAndRedoSwapThePlots)
{
    Window w;
    w.add_3d();
    const Doc in_3d(*w.fig);
    ASSERT_NE(dim::flatten(&w.mgr, *w.fig, w.ax3(), GetParam()), nullptr);
    const Doc flat(*w.fig);
    EXPECT_EQ(w.mgr.undo_count(), 1u);
    ASSERT_TRUE(w.mgr.undo());
    expect_same(Doc(*w.fig), in_3d);
    ASSERT_TRUE(w.mgr.redo());
    expect_same(Doc(*w.fig), flat);
    ASSERT_NE(dim::raise(&w.mgr, *w.fig, *w.fig->axes()[0]), nullptr);
    ASSERT_TRUE(w.mgr.undo());
    expect_same(Doc(*w.fig), flat);
    ASSERT_TRUE(w.mgr.undo());
    expect_same(Doc(*w.fig), in_3d);
}

// A saved figure or another process has the way back too.
TEST_P(EveryPlane, TheDocumentKeepsTheWayBack)
{
    Window w;
    w.add_3d();
    ASSERT_NE(dim::flatten(nullptr, *w.fig, w.ax3(), GetParam()), nullptr);
    const Doc saved(*w.fig);

    const auto bytes = doc::encode(saved.state);
    const auto state = doc::decode<doc::fb::FigureDocT>(bytes);
    ASSERT_TRUE(state.has_value());
    Figure opened;
    ASSERT_TRUE(doc::apply_document(*state, opened, test::fill_from(saved.samples)));
    expect_same(Doc(opened), saved);
    ASSERT_EQ(opened.axes().size(), 1u);
    const auto& flat = opened.axes()[0]->flat_view();
    ASSERT_NE(flat, nullptr);
    EXPECT_EQ(flat->plane, GetParam());
    ASSERT_NE(flat->axes, nullptr);
    EXPECT_FLOAT_EQ(flat->axes->camera().azimuth, 20.0f);
    Axes3D* back = dim::raise(nullptr, opened, *opened.axes()[0]);
    ASSERT_NE(back, nullptr);
    expect_near(read(line3_of(*back).z_samples()), w.p.z, "z");
    EXPECT_FLOAT_EQ(back->fog(), 0.4f);
}

INSTANTIATE_TEST_SUITE_P(DimensionOps,
                         EveryPlane,
                         testing::ValuesIn(ALL_FLAT_PLANES),
                         [](const auto& p) { return std::string(flat_plane_name(p.param)); });

TEST(DimensionOps, ChangesMadeIn2DGoBackTo3D)
{
    Window w;
    w.add_3d();
    Axes* ax = dim::flatten(&w.mgr, *w.fig, w.ax3(), FlatPlane::XZ);
    ASSERT_NE(ax, nullptr);
    ax->title("Profile");
    ax->ylabel("height");
    ax->xlim(FAR_X, FAR_X + 1.0);
    ax->clear_ylim();
    ax->series_mut()[0]->label("renamed");
    dynamic_cast<LineSeries&>(*ax->series_mut()[0]).width(1.25f);
    Axes3D* back = dim::raise(&w.mgr, *w.fig, *ax);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(back->title(), "Profile");
    EXPECT_EQ(back->xlabel(), "east");
    EXPECT_EQ(back->ylabel(), "north");
    EXPECT_EQ(back->zlabel(), "height");
    ASSERT_TRUE(back->explicit_xlim().has_value());
    EXPECT_DOUBLE_EQ(back->explicit_xlim()->max, FAR_X + 1.0);
    EXPECT_FALSE(back->explicit_ylim().has_value());
    EXPECT_FALSE(back->explicit_zlim().has_value());
    EXPECT_EQ(back->series()[0]->label(), "renamed");
    EXPECT_FLOAT_EQ(line3_of(*back).width(), 1.25f);
}

TEST(DimensionOps, OnlyItsCellChanges)
{
    Window w;
    w.fig->subplot(2, 2, 1).line(std::vector<float>{0, 1}, std::vector<float>{0, 1});
    Axes* const first = w.fig->axes()[0].get();
    w.add_3d(2, 2, 4);
    Axes3D& ax3  = dynamic_cast<Axes3D&>(*w.fig->all_axes()[3]);
    int     gone = 0;
    Axes*   ax =
        dim::flatten(&w.mgr, *w.fig, ax3, FlatPlane::XY, [&](AxesBase& a) { gone += &a == &ax3; });
    ASSERT_NE(ax, nullptr);
    EXPECT_EQ(gone, 1);
    ASSERT_EQ(w.fig->axes().size(), 4u);
    EXPECT_EQ(w.fig->axes()[0].get(), first);
    EXPECT_EQ(w.fig->axes()[1], nullptr);
    EXPECT_EQ(w.fig->axes()[3].get(), ax);
    EXPECT_EQ(w.fig->grid_rows(), 2);
    EXPECT_EQ(w.fig->grid_cols(), 2);
    ASSERT_NE(dim::raise(&w.mgr, *w.fig, *ax), nullptr);
    EXPECT_EQ(w.fig->axes()[0].get(), first);
    ASSERT_EQ(w.fig->all_axes().size(), 4u);
}

TEST(DimensionOps, SaysWhyA3DPlotStays)
{
    Window  w;
    Axes3D& empty = w.fig->subplot3d(1, 1, 1);
    EXPECT_EQ(dim::flatten_blocked_reason(*w.fig, empty), "The plot has no data");
    empty
        .surface(std::vector<float>{0, 1}, std::vector<float>{0, 1}, std::vector<float>{0, 1, 2, 3})
        .label("hill");
    EXPECT_NE(dim::flatten_blocked_reason(*w.fig, empty).find("\"hill\""), std::string::npos);
    EXPECT_EQ(dim::flatten(&w.mgr, *w.fig, empty, FlatPlane::XY), nullptr);
    EXPECT_EQ(w.mgr.undo_count(), 0u);

    Window  sized;
    Axes3D& ax = sized.add_3d();
    dynamic_cast<ScatterSeries3D&>(*ax.series_mut()[1])
        .sizes(std::vector<float>(sized.p.x.size(), 4.0f));
    EXPECT_NE(dim::flatten_blocked_reason(*sized.fig, ax), "");

    Window  live;
    Axes3D& moving = live.add_3d();
    moving.series_mut()[0]->set_data_binding("topic://imu");
    EXPECT_NE(dim::flatten_blocked_reason(*live.fig, moving), "");
}

// ─── Curves of a 2D plot ────────────────────────────────────────────────────

namespace
{

struct Curves
{
    Window              w;
    Axes&               ax = w.fig->subplot(1, 1, 1);
    std::vector<double> t, a, b, c;

    Curves()
    {
        for (int i = 0; i < 20; ++i)
        {
            t.push_back(i);
            a.push_back(10.0 + i);
            b.push_back(20.0 - 2.0 * i);
            c.push_back(0.5 * i * i);
        }
        ax.xlabel("Time (s)");
    }
    LineSeries& add(const char* name, const std::vector<double>& x, const std::vector<double>& y)
    {
        LineSeries& s = ax.line(std::span<const float>{}, std::span<const float>{});
        s.set_x(std::span<const double>(x));
        s.set_y(std::span<const double>(y));
        s.label(name);
        return s;
    }
};

}   // namespace

TEST(DimensionOps, TwoCurvesOverOneXBecomeALine)
{
    Curves k;
    k.add("a", k.t, k.a);
    EXPECT_NE(dim::raise_blocked_reason(*k.w.fig, k.ax), "") << "one curve has no third axis";
    k.add("b", k.t, k.b);
    const Doc before(*k.w.fig);
    ASSERT_EQ(dim::raise_blocked_reason(*k.w.fig, k.ax), "");
    Axes3D* made = dim::raise(&k.w.mgr, *k.w.fig, k.ax);
    ASSERT_NE(made, nullptr);
    ASSERT_EQ(made->series().size(), 1u);
    EXPECT_EQ(read(line3_of(*made).x_samples()), k.t);
    EXPECT_EQ(read(line3_of(*made).y_samples()), k.a);
    EXPECT_EQ(read(line3_of(*made).z_samples()), k.b);
    EXPECT_EQ(made->xlabel(), "Time (s)");
    EXPECT_EQ(made->ylabel(), "a");
    EXPECT_EQ(made->zlabel(), "b");
    ASSERT_TRUE(k.w.mgr.undo());
    expect_same(Doc(*k.w.fig), before);
}

TEST(DimensionOps, ThreeCurvesBecomeThePathThroughThem)
{
    Curves k;
    k.add("a", k.t, k.a);
    k.add("b", k.t, k.b);
    k.add("c", k.t, k.c);
    Axes3D* made = dim::raise(&k.w.mgr, *k.w.fig, k.ax);
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(read(line3_of(*made).x_samples()), k.a);
    EXPECT_EQ(read(line3_of(*made).y_samples()), k.b);
    EXPECT_EQ(read(line3_of(*made).z_samples()), k.c);
    EXPECT_EQ(made->xlabel(), "a");
    EXPECT_EQ(made->zlabel(), "c");
}

TEST(DimensionOps, TheSelectionPicksTheCurvesAndTheirOrder)
{
    Curves  k;
    Series& a = k.add("a", k.t, k.a);
    k.add("b", k.t, k.b);
    Series& c = k.add("c", k.t, k.c);
    k.add("d", k.t, k.c);
    EXPECT_NE(dim::raise_blocked_reason(*k.w.fig, k.ax), "") << "four, none chosen";
    const Series* chosen[] = {&c, &a};
    ASSERT_EQ(dim::raise_blocked_reason(*k.w.fig, k.ax, chosen), "");
    Axes3D* made = dim::raise(&k.w.mgr, *k.w.fig, k.ax, chosen);
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(read(line3_of(*made).y_samples()), k.c);
    EXPECT_EQ(read(line3_of(*made).z_samples()), k.a);
}

TEST(DimensionOps, CurvesOfOtherTimesAreMatched)
{
    Curves k;
    k.add("a", k.t, k.a);
    k.add("b", {0.5, 10.5, 18.5}, {1.0, 21.0, 37.0});   // 2 t
    Axes3D* made = dim::raise(&k.w.mgr, *k.w.fig, k.ax);
    ASSERT_NE(made, nullptr);
    const auto z = read(line3_of(*made).z_samples());
    ASSERT_EQ(z.size(), k.t.size());
    EXPECT_TRUE(std::isnan(z[0]));
    EXPECT_NEAR(z[4], 8.0, 1e-9);

    Curves far;
    far.add("a", far.t, far.a);
    far.add("b", {100.0, 101.0}, {0.0, 1.0});
    EXPECT_NE(dim::raise_blocked_reason(*far.w.fig, far.ax), "");
}

// A curve of steps has no values between its own.
TEST(DimensionOps, StepsAreMatchedAsTheyAreDrawn)
{
    const auto z_of = [](DrawStyle style)
    {
        Curves k;
        k.add("a", {0.0, 1.0, 1.5, 2.0, 3.0, 5.0}, {0.0, 1.0, 2.0, 3.0, 4.0, 5.0});
        k.add("b", {0.0, 2.0, 4.0}, {10.0, 11.0, 12.0}).draw_style(style);
        Axes3D* made = dim::raise(&k.w.mgr, *k.w.fig, k.ax);
        if (!made)
            return std::vector<double>();
        std::vector<double> z = read(line3_of(*made).z_samples());
        EXPECT_TRUE(z.size() == 6 && std::isnan(z.back())) << "after the last step";
        z.pop_back();
        return z;
    };
    EXPECT_EQ(z_of(DrawStyle::StepsPost), (std::vector<double>{10, 10, 10, 11, 11}));
    EXPECT_EQ(z_of(DrawStyle::StepsPre), (std::vector<double>{10, 11, 11, 11, 12}));
    EXPECT_EQ(z_of(DrawStyle::StepsMid), (std::vector<double>{10, 11, 11, 11, 12}));
    EXPECT_EQ(z_of(DrawStyle::Default), (std::vector<double>{10, 10.5, 10.75, 11, 11.5}));
}

// What changes only the values leaves the points, so the way back to 3D stays.
TEST(DimensionOps, ATransformKeepsTheThirdCoordinate)
{
    const auto spec = [](const char* name)
    {
        SeriesTransformSpec out;
        EXPECT_TRUE(make_registry_transform_spec(name, out)) << name;
        return out;
    };
    for (const bool by_ops : {true, false})
    {
        SCOPED_TRACE(by_ops);
        Window w;
        w.add_3d();
        Axes* flat = dim::flatten(&w.mgr, *w.fig, w.ax3(), FlatPlane::XZ);
        ASSERT_NE(flat, nullptr);
        SeriesTransformHooks hooks;
        if (by_ops)
            hooks.figure_of = [&w](Axes*) { return w.fig; };
        const std::vector<double> depth = read(depth_samples(line_of(*flat)));
        ASSERT_EQ(depth.size(), w.p.y.size());
        const auto apply = [&](const char* name, SeriesTransformMode mode)
        {
            return apply_series_transform({{flat, flat->series()[0].get()}},
                                          spec(name),
                                          mode,
                                          &w.mgr,
                                          hooks);
        };

        apply("Negate", SeriesTransformMode::Overwrite);
        EXPECT_EQ(read(depth_samples(line_of(*flat))), depth);
        ASSERT_TRUE(w.mgr.undo());
        EXPECT_EQ(read(depth_samples(line_of(*flat))), depth);
        ASSERT_TRUE(w.mgr.redo());
        EXPECT_EQ(read(depth_samples(line_of(*flat))), depth);

        const auto made = apply("Abs", SeriesTransformMode::Copy).created;
        ASSERT_EQ(made.size(), 1u);
        EXPECT_EQ(read(depth_samples(*made[0])), depth);
        ASSERT_TRUE(w.mgr.undo());

        // Differences are one point less; undo brings the first ones back.
        apply("Diff", SeriesTransformMode::Overwrite);
        EXPECT_FALSE(depth_samples(line_of(*flat)));
        ASSERT_TRUE(w.mgr.undo());
        EXPECT_EQ(read(depth_samples(line_of(*flat))), depth);

        Axes3D* back = dim::raise(&w.mgr, *w.fig, *flat);
        ASSERT_NE(back, nullptr);
        const LineSeries3D& line = line3_of(*back);
        expect_near(read(line.y_samples()), w.p.y, "y");
        std::vector<double> z = w.p.z;
        for (double& v : z)
            v = -v;
        expect_near(read(line.z_samples()), z, "z");
    }
}

TEST(DimensionOps, ABarChartStays2D)
{
    Curves k;
    k.add("a", k.t, k.a);
    k.add("b", k.t, k.b);
    k.ax.bar(std::vector<float>{0, 1}, std::vector<float>{1, 2}).label("bars");
    EXPECT_NE(dim::raise_blocked_reason(*k.w.fig, k.ax).find("\"bars\""), std::string::npos);
    EXPECT_EQ(dim::raise(&k.w.mgr, *k.w.fig, k.ax), nullptr);
}

TEST(DimensionOps, AThirdCoordinateFromOutsideMakesA3DPlot)
{
    Curves      k;
    LineSeries& track = k.add("track", k.a, k.b);
    LineSeries& other = k.add("other", k.b, k.a);
    track.set_data_binding("ulog://pos.y?x=pos.x&file=/f.ulg");
    k.ax.xlabel("x");
    const Doc  before(*k.w.fig);
    const auto other_id = other.node_id();
    Axes3D*    made     = dim::raise_with(&k.w.mgr,
                                   *k.w.fig,
                                   k.ax,
                                          {{&track, k.c, "ulog://pos.y?x=pos.x&z=pos.z&file=/f.ulg"}},
                                   "height");
    ASSERT_NE(made, nullptr);
    EXPECT_EQ(made->zlabel(), "height");
    EXPECT_EQ(read(line3_of(*made).z_samples()), k.c);
    EXPECT_EQ(made->series()[0]->data_binding(), "ulog://pos.y?x=pos.x&z=pos.z&file=/f.ulg");
    EXPECT_EQ(made->series()[1]->node_id(), other_id);
    EXPECT_EQ(read(line3_of(*made, 1).z_samples()), std::vector<double>(k.c.size(), 0.0));
    ASSERT_TRUE(k.w.mgr.undo());
    expect_same(Doc(*k.w.fig), before);
}

// ─── What a curve is read from ──────────────────────────────────────────────

TEST(FlatBinding, FollowsTheAxesOfThePlane)
{
    const std::string track = "ulog://pos.y?x=pos.x&z=pos.z&file=/f.ulg";
    EXPECT_EQ(flat_binding(track, FlatPlane::XY), track);
    EXPECT_EQ(flat_binding(track, FlatPlane::XZ), "ulog://pos.z?x=pos.x&z=pos.y&file=/f.ulg");
    EXPECT_EQ(flat_binding(track, FlatPlane::YZ), "ulog://pos.z?x=pos.y&z=pos.x&file=/f.ulg");
    for (const FlatPlane plane : ALL_FLAT_PLANES)
        EXPECT_EQ(raised_binding(flat_binding(track, plane), plane), track);

    // Two fields over the time.
    const std::string timed = "log://a.u?z=b.v";
    EXPECT_EQ(flat_binding(timed, FlatPlane::XZ), "log://b.v?z=a.u");
    EXPECT_EQ(flat_binding(timed, FlatPlane::YZ), "log://b.v?x=a.u&z=time");
    for (const FlatPlane plane : ALL_FLAT_PLANES)
        EXPECT_EQ(raised_binding(flat_binding(timed, plane), plane), timed);

    EXPECT_EQ(flat_binding("ulog://pos.y?x=pos.x", FlatPlane::XZ), "") << "no z";
    EXPECT_EQ(flat_binding("csv://f.csv?x=a#b", FlatPlane::XY), "");
    EXPECT_EQ(flat_binding("", FlatPlane::XY), "");
}

TEST(FlatBinding, IsReadAndWritten)
{
    const auto b =
        parse_data_binding("ulog://pos.y?x=pos.x&z=gps%2Eraw.alt&steps=Scale%3A2&file=/f");
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->x_field, "x");
    EXPECT_EQ(b->z_source, "gps.raw");
    EXPECT_EQ(b->z_field, "alt");
    EXPECT_EQ(b->steps, "Scale:2");
    EXPECT_EQ(b->file, "/f");
    EXPECT_EQ(parse_data_binding(format_data_binding(*b)), b);
    EXPECT_FALSE(parse_data_binding("ulog://pos.y?z=alt").has_value());
    const auto timed = parse_data_binding("ulog://pos.y?x=pos.x&z=time");
    ASSERT_TRUE(timed.has_value());
    EXPECT_EQ(timed->z_field, DataBinding::Z_TIME);
    EXPECT_EQ(timed->z_source, "");
    EXPECT_EQ(format_data_binding(*timed), "ulog://pos.y?x=pos.x&z=time");
}

// ─── The third coordinate in the samples ────────────────────────────────────

TEST(SeriesDepth, StaysWithItsPoints)
{
    LineSeries line(std::vector<float>{0, 1, 2, 3}, std::vector<float>{4, 5, 6, 7});
    EXPECT_FALSE(depth_samples(line));
    const std::vector<double> depth{0.1, 0.2, 0.3, 0.4};
    const auto column = [&] { return detail::column_of(data::SampleView(std::span(depth))); };
    detail::StoredSamples::set_depth(line, column());
    EXPECT_EQ(read(depth_samples(line)), depth);

    line.trim_to_max_points(3);
    EXPECT_EQ(read(depth_samples(line)), (std::vector<double>{0.2, 0.3, 0.4}));
    line.append(4.0f, 8.0f);   // a point without one: none has it then
    EXPECT_FALSE(depth_samples(line));

    detail::StoredSamples::set_depth(line, column());
    EXPECT_TRUE(depth_samples(line));
    line.set_y(std::vector<float>{1, 2, 3, 4});
    EXPECT_FALSE(depth_samples(line));

    detail::StoredSamples::set_depth(
        line,
        detail::column_of(data::SampleView(std::span(depth).first(2))));
    EXPECT_FALSE(depth_samples(line)) << "not one per point";
}

TEST(SeriesDepth, IsSavedWithTheSamples)
{
    for (const bool exact : {true, false})
    {
        const std::vector<double> depth = exact ? std::vector<double>{0.5, 1.5, 2.5}
                                                : std::vector<double>{1e7 + 0.1, 1e7 + 0.2, 3.0};
        ScatterSeries             dots(std::vector<float>{0, 1, 2}, std::vector<float>{4, 5, 6});
        detail::StoredSamples::set_depth(
            dots,
            detail::column_of(data::SampleView(std::span<const double>(depth))));
        ScatterSeries back;
        for (const auto& bytes : doc::encode_samples(dots))
            ASSERT_TRUE(doc::apply_samples(bytes, back));
        EXPECT_EQ(read(depth_samples(back)), depth);
    }
}
