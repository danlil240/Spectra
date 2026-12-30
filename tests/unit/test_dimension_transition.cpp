// A plot that became a 2D or a 3D one turns into it on the screen
// (ui/animation/dimension_transition.hpp): where the turn starts and ends, what is drawn, and
// that the document has none of it.

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series3d.hpp>
#include <string>
#include <vector>

#include "core/flat_view.hpp"
#include "doc/doc_state.hpp"
#include "doc_compare.hpp"
#include "draw/axes3d_view.hpp"
#include "draw/axes_frame.hpp"
#include "draw/data_map.hpp"
#include "render/renderer.hpp"
#include "ui/animation/dimension_transition.hpp"
#include "ui/commands/dimension_ops.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/theme/theme.hpp"

#include "support/draw_log_backend.hpp"

using namespace spectra;
namespace dim = dimension_ops;

namespace
{

// Far from zero with small steps: floats would round them.
constexpr double FAR_X = 1.0e7 + 0.125;
constexpr double FAR_Y = -4.0e6 + 0.1;

struct Helix
{
    std::vector<double> x, y, z;

    explicit Helix(size_t n = 60)
    {
        for (size_t i = 0; i < n; ++i)
        {
            const double t = 0.1 * static_cast<double>(i);
            x.push_back(FAR_X + 2.0 * std::cos(t));
            y.push_back(FAR_Y + std::sin(t));
            z.push_back(0.25 * t);
        }
    }
};

struct Scene
{
    Helix               data;
    Figure              fig{{.width = 900, .height = 600}};
    UndoManager         undo;
    DimensionTransition turning;

    Scene()
    {
        auto& line = fig.subplot3d(1, 1, 1).line3d(data.x, data.y, data.z);
        line.label("path").color(rgb(1.0f, 0.0f, 0.0f));
        (void)doc::capture_document(fig);   // names the nodes
        fig.compute_layout();
    }

    Axes3D& deep() { return static_cast<Axes3D&>(*fig.all_axes().at(0)); }
    Axes&   flat() { return *fig.axes().at(0); }

    // One frame of a window; `see` runs while the figure is as it is drawn.
    void frame(double dt, const DimensionTransition::Render& see = {}, bool animate = true)
    {
        fig.compute_layout();
        turning.next_frame(dt, animate);
        turning.draw(fig,
                     nullptr,
                     [&](const SeriesLooks* looks)
                     {
                         if (see)
                             see(looks);
                     });
    }
    // The frames up to the last one that turns.
    void to_the_end(const DimensionTransition::Render& see)
    {
        for (int i = 0; i < 1000; ++i)
        {
            fig.compute_layout();
            turning.next_frame(0.0007, true);
            if (!turning.is_active())
                return;
            turning.draw(fig, nullptr, see);
        }
        FAIL() << "it never ends";
    }
};

using Pixels = std::vector<std::pair<double, double>>;

Pixels pixels(const Axes3D& axes, const Helix& of)
{
    const Axes3DView view = axes3d_view(axes);
    Pixels           out;
    for (size_t i = 0; i < of.x.size(); ++i)
    {
        const auto p = view.project({of.x[i], of.y[i], of.z[i]});
        out.push_back(p ? std::pair<double, double>{p->x, p->y} : std::pair{-1e9, -1e9});
    }
    return out;
}

Pixels pixels(const Axes& axes, const Helix& of, FlatPlane plane)
{
    const DataMap2D            map   = axes_data_map(axes);
    const auto                 shown = flat_plane_axes(plane);
    const std::vector<double>* at[3] = {&of.x, &of.y, &of.z};
    Pixels                     out;
    for (size_t i = 0; i < of.x.size(); ++i)
        out.emplace_back(map.map_x((*at[shown[0]])[i]), map.map_y((*at[shown[1]])[i]));
    return out;
}

double furthest(const Pixels& a, const Pixels& b)
{
    double most = 0.0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        most = std::max(most, std::hypot(a[i].first - b[i].first, a[i].second - b[i].second));
    return a.size() == b.size() ? most : 1e9;
}

}   // namespace

// The first frame is what was there, the last one what comes, and between two frames no point
// jumps.
TEST(DimensionTransition, StartsAtThe3DPlotAndEndsOnThePixelsOfThe2DPlot)
{
    for (const FlatPlane plane : ALL_FLAT_PLANES)
    {
        SCOPED_TRACE(flat_plane_name(plane));
        Scene s;
        s.frame(0.016);
        const Pixels before = pixels(s.deep(), s.data);
        ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), plane), nullptr);

        Pixels last;
        s.frame(0.016,
                [&](const SeriesLooks*)
                {
                    ASSERT_EQ(s.fig.all_axes().size(), 1u);
                    last = pixels(s.deep(), s.data);
                });
        EXPECT_TRUE(s.turning.is_active());
        EXPECT_LT(furthest(last, before), 0.1);

        double step = 0.0;
        s.to_the_end(
            [&](const SeriesLooks*)
            {
                const Pixels now = pixels(s.deep(), s.data);
                step             = std::max(step, furthest(now, last));
                last             = now;
            });
        EXPECT_LT(step, 4.0);
        EXPECT_LT(furthest(last, pixels(s.flat(), s.data, plane)), 0.5);
        EXPECT_TRUE(s.fig.all_axes().empty());
    }
}

// As in a program's figure before its first edit.
TEST(DimensionTransition, TurnsCurvesThatHadNoIdsYet)
{
    const Helix         data;
    Figure              fig{{.width = 900, .height = 600}};
    UndoManager         undo;
    DimensionTransition turning;
    auto&               deep = fig.subplot3d(1, 1, 1);
    auto&               line = deep.line3d(data.x, data.y, data.z);
    const auto          draw = [&]
    {
        fig.compute_layout();
        turning.next_frame(0.016, true);
        turning.draw(fig, nullptr, [](const SeriesLooks*) {});
    };
    draw();
    draw();
    EXPECT_EQ(line.node_id(), 0u) << "drawing gives none";
    ASSERT_NE(dim::flatten(&undo, fig, deep, FlatPlane::XZ), nullptr);
    draw();
    EXPECT_TRUE(turning.is_active());
}

// A log scale chosen while it turns: the plot is no plane of the box any more.
TEST(DimensionTransition, StopsWhenThe2DPlotGetsALogScale)
{
    Scene s;
    s.frame(0.016);
    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XZ), nullptr);
    s.frame(0.016);
    ASSERT_TRUE(s.turning.is_active());
    s.flat().xscale(ScaleType::Log10);
    s.frame(0.016, [&](const SeriesLooks*) { EXPECT_TRUE(s.fig.all_axes().empty()); });
    EXPECT_FALSE(s.turning.is_active());
    s.flat().xscale(ScaleType::Linear);
    s.frame(0.016);
    EXPECT_FALSE(s.turning.is_active());
}

// Three curves over time become a path that has no time: it starts as wide as it is, not with
// the limits of the time.
TEST(DimensionTransition, APathOfThreeCurvesStartsWithAllOfItInTheFrame)
{
    const Helix         path;
    std::vector<double> time;
    for (size_t i = 0; i < path.x.size(); ++i)
        time.push_back(static_cast<double>(i));
    Figure fig{{.width = 900, .height = 600}};
    Axes&  flat = fig.subplot(1, 1, 1);
    for (const auto* values : {&path.x, &path.y, &path.z})
        flat.line(std::span<const float>{}, std::span<const float>{})
            .set_x(std::span<const double>(time))
            .set_y(std::span<const double>(*values));
    UndoManager         undo;
    DimensionTransition turning;
    const auto          frame = [&](const DimensionTransition::Render& see)
    {
        fig.compute_layout();
        turning.next_frame(0.0007, true);
        turning.draw(fig, nullptr, see);
    };
    frame([](const SeriesLooks*) {});
    const Rect place = flat.viewport();
    ASSERT_NE(dim::raise(&undo, fig, flat), nullptr);

    bool drawn = false;
    frame(
        [&](const SeriesLooks*)
        {
            drawn = true;
            for (const auto& [x, y] :
                 pixels(static_cast<const Axes3D&>(*fig.all_axes().at(0)), path))
            {
                EXPECT_GE(x, place.x - 1.0);
                EXPECT_LE(x, place.x + place.w + 1.0);
                EXPECT_GE(y, place.y - 1.0);
                EXPECT_LE(y, place.y + place.h + 1.0);
            }
        });
    EXPECT_TRUE(drawn);
    EXPECT_TRUE(turning.is_active());
}

TEST(DimensionTransition, GoesBackTheSameWay)
{
    for (const FlatPlane plane : ALL_FLAT_PLANES)
    {
        SCOPED_TRACE(flat_plane_name(plane));
        Scene s;
        ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), plane), nullptr);
        s.flat().xlim(s.flat().x_limits().min + 0.5, s.flat().x_limits().max);   // zoomed
        s.frame(0.016);
        const Pixels before = pixels(s.flat(), s.data, plane);
        ASSERT_NE(dim::raise(&s.undo, s.fig, s.flat()), nullptr);

        Pixels last;
        s.frame(0.016, [&](const SeriesLooks*) { last = pixels(s.deep(), s.data); });
        EXPECT_LT(furthest(last, before), 0.5);
        s.to_the_end([&](const SeriesLooks*) { last = pixels(s.deep(), s.data); });
        EXPECT_LT(furthest(last, pixels(s.deep(), s.data)), 0.5);
    }
}

// Only what is drawn turns.
TEST(DimensionTransition, LeavesTheDocumentAlone)
{
    Scene s;
    s.deep().camera().set_azimuth(20.0f);
    s.deep().fog(0.4f);
    s.frame(0.016);
    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XZ), nullptr);
    s.fig.compute_layout();
    const auto flat = doc::capture_document(s.fig);
    for (int i = 0; i < 5; ++i)
    {
        s.frame(0.05);
        ASSERT_TRUE(s.turning.is_active());
        test::expect_same_doc(doc::capture_document(s.fig), flat);
        EXPECT_EQ(s.fig.axes().size(), 1u);
        EXPECT_TRUE(s.fig.all_axes().empty());
    }

    // Undone in the middle: it goes on from where it is.
    Pixels at;
    s.frame(0.0, [&](const SeriesLooks*) { at = pixels(s.deep(), s.data); });
    ASSERT_TRUE(s.undo.undo());
    const auto deep = doc::capture_document(s.fig);
    s.fig.compute_layout();
    const Rect placed = s.deep().viewport();
    Pixels     first;
    s.frame(0.0, [&](const SeriesLooks*) { first = pixels(s.deep(), s.data); });
    EXPECT_LT(furthest(first, at), 0.5);
    for (int i = 0; i < 5; ++i)
    {
        s.frame(0.05);
        ASSERT_TRUE(s.turning.is_active());
        test::expect_same_doc(doc::capture_document(s.fig), deep);
        EXPECT_EQ(s.deep().turn().stretch, 1.0f);
        EXPECT_EQ(s.deep().turn().depth_cue, 1.0f);
    }
    EXPECT_FLOAT_EQ(s.deep().viewport().w, placed.w);
    EXPECT_TRUE(s.fig.axes().empty());
}

TEST(DimensionTransition, TurnsFromOnePlaneToAnother)
{
    Scene s;
    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XY), nullptr);
    s.frame(0.016);
    const Pixels before = pixels(s.flat(), s.data, FlatPlane::XY);
    ASSERT_NE(dim::show_plane(&s.undo, s.fig, s.flat(), FlatPlane::YZ), nullptr);
    Pixels last;
    s.frame(0.016, [&](const SeriesLooks*) { last = pixels(s.deep(), s.data); });
    EXPECT_LT(furthest(last, before), 0.5);
    float box = 0.0f;
    s.to_the_end(
        [&](const SeriesLooks* looks)
        {
            last = pixels(s.deep(), s.data);
            box  = std::max(box, looks->frame_opacity(s.deep()));
        });
    EXPECT_LT(furthest(last, pixels(s.flat(), s.data, FlatPlane::YZ)), 0.5);
    EXPECT_FLOAT_EQ(box, 1.0f);   // a 3D plot on the way
}

// Each curve is drawn once, in the colour of the real one.
TEST(DimensionTransition, DrawsEachCurveOnce)
{
    Scene s;
    s.frame(0.016);
    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XY), nullptr);
    s.flat().series()[0]->color(rgb(0.0f, 1.0f, 0.0f));
    const auto seen = [&](const SeriesLooks* looks)
    {
        ASSERT_NE(looks, nullptr);
        EXPECT_FALSE(looks->look_of(*s.flat().series()[0]).visible);
        const SeriesLook look = looks->look_of(*s.deep().series()[0]);
        EXPECT_TRUE(look.visible);
        EXPECT_FLOAT_EQ(look.color.g, 1.0f);
        // Never both frames at once.
        EXPECT_LT(looks->frame_opacity(s.flat()) * looks->frame_opacity(s.deep()), 0.01f);
    };
    s.frame(0.016, seen);
    s.to_the_end(seen);
    s.frame(0.016, [](const SeriesLooks* looks) { EXPECT_EQ(looks, nullptr); });
}

TEST(DimensionTransition, DoesNotTurnWhatIsNotTheSamePlot)
{
    Scene s;
    s.frame(0.016);
    // Reduced motion.
    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XY), nullptr);
    s.frame(0.016, {}, false);
    EXPECT_FALSE(s.turning.is_active());
    s.frame(0.016);
    EXPECT_FALSE(s.turning.is_active());

    // Not on the screen when it changed.
    s.turning.next_frame(0.016, true);
    ASSERT_NE(dim::raise(&s.undo, s.fig, s.flat()), nullptr);
    s.frame(0.016);
    EXPECT_FALSE(s.turning.is_active());

    // Another plot in the same place.
    s.fig.all_axes_mut().clear();
    s.fig.subplot(1, 1, 1).line(s.data.x, s.data.y);
    (void)doc::capture_document(s.fig);   // names the nodes
    s.frame(0.016);
    EXPECT_FALSE(s.turning.is_active());
}

// Two curves over one x: the first of them is where it was, and the second gives it depth.
TEST(DimensionTransition, ACurveGetsItsDepthFromAnother)
{
    Scene s;
    s.fig.all_axes_mut().clear();
    Axes& axes = s.fig.subplot(1, 1, 1);
    axes.line(s.data.x, s.data.y).label("a");
    axes.line(s.data.x, s.data.z).label("b");
    axes.ylim(FAR_Y - 2.0, FAR_Y + 2.0);
    (void)doc::capture_document(s.fig);   // names the nodes
    s.frame(0.016);
    const Pixels before = pixels(axes, s.data, FlatPlane::XY);
    ASSERT_NE(dim::raise(&s.undo, s.fig, axes), nullptr);
    Pixels first;
    s.frame(0.016, [&](const SeriesLooks*) { first = pixels(s.deep(), s.data); });
    EXPECT_TRUE(s.turning.is_active());
    EXPECT_LT(furthest(first, before), 0.5);
}

// The window draws it: grid, frame and texts of what goes fade out, and those of what comes in.
TEST(DimensionTransition, TheRendererFadesTheFrames)
{
    Scene s;
    s.fig.legend().visible = false;   // its frame and samples are lines too
    test::DrawLogBackend backend;
    ui::ThemeManager     theme;
    theme.ensure_initialized();
    Renderer renderer{backend, theme};
    ASSERT_TRUE(renderer.init());
    const auto strongest = [&](PipelineType pipeline)
    {
        float most = 0.0f;
        for (const auto& d : backend.draws)
            if (d.pipeline == pipeline)
                most = std::max(most, d.pc.color[3]);
        return most;
    };
    const auto draw = [&](double dt)
    {
        backend.draws.clear();
        s.frame(dt,
                [&](const SeriesLooks* looks) { renderer.render_figure_content(s.fig, looks); });
    };
    draw(0.016);
    const float box = strongest(PipelineType::Grid3D);
    EXPECT_GT(box, 0.0f);
    EXPECT_EQ(strongest(PipelineType::Grid), 0.0f);

    ASSERT_NE(dim::flatten(&s.undo, s.fig, s.deep(), FlatPlane::XY), nullptr);
    draw(0.016);
    EXPECT_FLOAT_EQ(strongest(PipelineType::Grid3D), box);
    EXPECT_EQ(strongest(PipelineType::Grid), 0.0f);
    EXPECT_GT(strongest(PipelineType::Line3D), 0.0f);
    EXPECT_EQ(strongest(PipelineType::Line), 0.0f);

    float last_box   = box;
    float last_frame = 0.0f;
    while (s.turning.is_active())
    {
        draw(0.02);
        EXPECT_LE(strongest(PipelineType::Grid3D), last_box + 1e-5f);
        EXPECT_GE(strongest(PipelineType::Grid), last_frame - 1e-5f);
        last_box   = strongest(PipelineType::Grid3D);
        last_frame = strongest(PipelineType::Grid);
    }
    EXPECT_EQ(last_box, 0.0f);
    EXPECT_GT(last_frame, 0.0f);
    EXPECT_GT(strongest(PipelineType::Line), 0.0f);
    EXPECT_EQ(strongest(PipelineType::Line3D), 0.0f);
    EXPECT_EQ(backend.dead_handles, 0u);
}
