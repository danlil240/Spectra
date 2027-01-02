#include <algorithm>
#include <gtest/gtest.h>
#include <memory>
#include <set>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/chunked_series.hpp>
#include <spectra/colormap.hpp>
#include <spectra/custom_series.hpp>
#include <spectra/figure.hpp>
#include <spectra/frame.hpp>
#include <spectra/series3d.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_shapes.hpp>
#include <spectra/series_shapes3d.hpp>
#include <spectra/series_states.hpp>
#include <spectra/series_stats.hpp>
#include <string>
#include <typeindex>
#include <typeinfo>
#include <vector>

#include "ui/figures/figure_manager.hpp"
#include <spectra/figure_registry.hpp>
#include "ui/figures/tab_bar.hpp"

namespace spectra
{

// ─── Test Fixture ─────────────────────────────────────────────────────────────

class FigureManagerTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        registry_.clear();
        first_id_ = registry_.register_figure(std::make_unique<Figure>());
    }

    FigureRegistry registry_;
    FigureId       first_id_ = INVALID_FIGURE_ID;
};

// ─── Construction ─────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, ConstructWithSingleFigure)
{
    FigureManager mgr(registry_);
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.active_index(), first_id_);
    EXPECT_NE(mgr.active_figure(), nullptr);
    EXPECT_EQ(mgr.active_figure(), registry_.get(first_id_));
}

TEST_F(FigureManagerTest, ConstructWithMultipleFigures)
{
    registry_.register_figure(std::make_unique<Figure>());
    registry_.register_figure(std::make_unique<Figure>());
    FigureManager mgr(registry_);
    EXPECT_EQ(mgr.count(), 3u);
    EXPECT_EQ(mgr.active_index(), first_id_);
}

// ─── Create Figure ────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, CreateFigure)
{
    FigureManager mgr(registry_);
    FigureId      idx = mgr.create_figure();
    EXPECT_NE(idx, INVALID_FIGURE_ID);
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.active_index(), idx);   // Auto-switches to new figure
    EXPECT_EQ(registry_.count(), 2u);
}

TEST_F(FigureManagerTest, CreateFigureWithConfig)
{
    FigureManager mgr(registry_);
    FigureConfig  cfg;
    cfg.width    = 1920;
    cfg.height   = 1080;
    FigureId idx = mgr.create_figure(cfg);
    EXPECT_NE(idx, INVALID_FIGURE_ID);
    Figure* fig = registry_.get(idx);
    ASSERT_NE(fig, nullptr);
    EXPECT_EQ(fig->width(), 1920u);
    EXPECT_EQ(fig->height(), 1080u);
}

TEST_F(FigureManagerTest, CreateMultipleFigures)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    FigureId      id2 = mgr.create_figure();
    FigureId      id3 = mgr.create_figure();
    EXPECT_EQ(mgr.count(), 4u);
    EXPECT_EQ(mgr.active_index(), id3);
    (void)id1;
    (void)id2;
}

// ─── Close Figure ─────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, CloseFigure)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.create_figure();
    EXPECT_EQ(mgr.count(), 3u);

    bool closed = mgr.close_figure(id1);
    EXPECT_TRUE(closed);
    EXPECT_EQ(mgr.count(), 2u);
}

TEST_F(FigureManagerTest, CannotCloseLastFigure)
{
    FigureManager mgr(registry_);
    bool          closed = mgr.close_figure(first_id_);
    EXPECT_FALSE(closed);
    EXPECT_EQ(mgr.count(), 1u);
}

TEST_F(FigureManagerTest, CloseOutOfBounds)
{
    FigureManager mgr(registry_);
    bool          closed = mgr.close_figure(99);
    EXPECT_FALSE(closed);
}

// A figure's limits changed while another figure is active (a field dropped
// on its split pane, live data, a script) survive switching to it.  The
// switch restored the limits saved when the figure was last left, so a pane
// that had been empty jumped back to 0..1 (QA branch recheck B-N1).
TEST_F(FigureManagerTest, SwitchKeepsLimitsChangedWhileInactive)
{
    Figure& first = *registry_.get(first_id_);
    Axes&   ax    = first.subplot(1, 1, 1);
    ax.xlim(0.0, 1.0);
    ax.ylim(0.0, 1.0);

    FigureManager  mgr(registry_);
    const FigureId second = mgr.create_figure();   // switches away from the first
    ASSERT_EQ(mgr.active_index(), second);

    ax.xlim(-25.0, 525.0);
    ax.ylim(-2.9, 12.8);
    mgr.switch_to(first_id_);

    EXPECT_DOUBLE_EQ(ax.x_limits().min, -25.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 525.0);
    EXPECT_DOUBLE_EQ(ax.y_limits().min, -2.9);
    EXPECT_DOUBLE_EQ(ax.y_limits().max, 12.8);
}

TEST_F(FigureManagerTest, CloseActiveFigureAdjustsIndex)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    FigureId id2 = mgr.create_figure();
    mgr.switch_to(id2);
    EXPECT_EQ(mgr.active_index(), id2);

    mgr.close_figure(id2);   // Close active (last positionally)
    // Should move to nearest remaining figure
    EXPECT_NE(mgr.active_index(), id2);
    EXPECT_EQ(mgr.count(), 2u);
}

TEST_F(FigureManagerTest, CloseBeforeActiveAdjustsIndex)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    FigureId id2 = mgr.create_figure();
    mgr.switch_to(id2);

    mgr.close_figure(first_id_);          // Close first figure
    EXPECT_EQ(mgr.active_index(), id2);   // Active unchanged (different ID)
    EXPECT_EQ(mgr.count(), 2u);
}

// ─── Close All Except ─────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, CloseAllExcept)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.create_figure();
    mgr.create_figure();
    EXPECT_EQ(mgr.count(), 4u);

    bool result = mgr.close_all_except(id1);
    EXPECT_TRUE(result);
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.active_index(), id1);
}

TEST_F(FigureManagerTest, CloseAllExceptOutOfBounds)
{
    FigureManager mgr(registry_);
    bool          result = mgr.close_all_except(99);
    EXPECT_FALSE(result);
}

// ─── Close To Right ───────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, CloseToRight)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.create_figure();
    mgr.create_figure();
    EXPECT_EQ(mgr.count(), 4u);

    bool result = mgr.close_to_right(id1);
    EXPECT_TRUE(result);
    EXPECT_EQ(mgr.count(), 2u);   // first_id_ + id1
}

TEST_F(FigureManagerTest, CloseToRightLastTab)
{
    FigureManager mgr(registry_);
    FigureId      id1    = mgr.create_figure();
    bool          result = mgr.close_to_right(id1);
    EXPECT_FALSE(result);   // Nothing to close (id1 is last positionally)
}

TEST_F(FigureManagerTest, CloseToRightAdjustsActiveIndex)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.create_figure();
    FigureId id3 = mgr.create_figure();
    mgr.switch_to(id3);   // Active = last

    mgr.close_to_right(id1);   // Close everything after id1
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.active_index(), id1);   // Clamped to id1
}

// ─── Duplicate Figure ─────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, DuplicateFigure)
{
    FigureManager mgr(registry_);
    FigureId      dup_idx = mgr.duplicate_figure(first_id_);
    EXPECT_NE(dup_idx, INVALID_FIGURE_ID);
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.active_index(), dup_idx);   // Switches to duplicate
}

TEST_F(FigureManagerTest, DuplicatePreservesDimensions)
{
    FigureConfig cfg;
    cfg.width  = 1920;
    cfg.height = 1080;
    registry_.clear();
    FigureId src_id = registry_.register_figure(std::make_unique<Figure>(cfg));

    FigureManager mgr(registry_);
    FigureId      dup_id = mgr.duplicate_figure(src_id);
    Figure*       dup    = registry_.get(dup_id);
    ASSERT_NE(dup, nullptr);
    EXPECT_EQ(dup->width(), 1920u);
    EXPECT_EQ(dup->height(), 1080u);
}

TEST_F(FigureManagerTest, CreateFigureStartsWithDefaultCanvas)
{
    FigureManager mgr(registry_);
    FigureId      id  = mgr.create_figure();
    Figure*       fig = registry_.get(id);

    ASSERT_NE(fig, nullptr);
    ASSERT_FALSE(fig->axes().empty());
    ASSERT_NE(fig->axes()[0], nullptr);
}

TEST_F(FigureManagerTest, DuplicateOutOfBounds)
{
    FigureManager mgr(registry_);
    FigureId      idx = mgr.duplicate_figure(99);
    EXPECT_EQ(idx, INVALID_FIGURE_ID);
    EXPECT_EQ(mgr.count(), 1u);
}

TEST_F(FigureManagerTest, DuplicateTitleUsesNextAvailableName)
{
    FigureManager mgr(registry_);
    mgr.set_title(first_id_, "My Plot");
    FigureId    dup_id    = mgr.duplicate_figure(first_id_);
    std::string dup_title = mgr.get_title(dup_id);
    // Duplicate gets next available "Figure N" name, not a copy suffix
    EXPECT_EQ(dup_title, "Figure 2");
}

// QA S2-R4: a new figure is not called like one in another window.
TEST_F(FigureManagerTest, NewFiguresSkipTheNumbersOfOtherWindows)
{
    FigureRegistry registry;
    FigureManager  other(registry);
    FigureManager  mgr(registry);
    const auto     titles = [](const FigureManager& m)
    {
        std::vector<std::string> out;
        for (FigureId id : m.figure_ids())
            out.push_back(m.get_title(id));
        return out;
    };
    mgr.set_titles_elsewhere([&] { return titles(other); });
    other.set_titles_elsewhere([&] { return titles(mgr); });

    EXPECT_EQ(other.get_title(other.create_figure()), "Figure 1");
    EXPECT_EQ(mgr.get_title(mgr.create_figure()), "Figure 2");
    EXPECT_EQ(other.get_title(other.create_figure()), "Figure 3");
    EXPECT_EQ(mgr.get_title(mgr.duplicate_figure(mgr.active_index())), "Figure 4");
}

namespace
{

// A figure keeps its 2D axes in axes() and its 3D axes in all_axes(), each
// with empty slots where the other kind is.
size_t axes_slots(const Figure& fig)
{
    return std::max(fig.axes().size(), fig.all_axes().size());
}

const AxesBase* axes_at(const Figure& fig, size_t slot)
{
    if (slot < fig.all_axes().size() && fig.all_axes()[slot])
        return fig.all_axes()[slot].get();
    if (slot < fig.axes().size() && fig.axes()[slot])
        return fig.axes()[slot].get();
    return nullptr;
}

std::vector<float> ramp(size_t n, float scale)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = static_cast<float>(i) * scale;
    return v;
}

void expect_same_color(const Color& a, const Color& b)
{
    EXPECT_FLOAT_EQ(a.r, b.r);
    EXPECT_FLOAT_EQ(a.g, b.g);
    EXPECT_FLOAT_EQ(a.b, b.b);
    EXPECT_FLOAT_EQ(a.a, b.a);
}

}   // namespace

// One series of every Series subclass, each with its own label and colour:
// the duplicate has the same series, in the same axes and order.
// tools/check_series_coverage.py fails when a Series subclass is missing here.
TEST_F(FigureManagerTest, DuplicateKeepsEverySeriesType)
{
    FigureConfig cfg;
    cfg.width       = 800;
    cfg.height      = 600;
    auto  owned_fig = std::make_unique<Figure>(cfg);
    auto& src       = *owned_fig;

    const auto           x   = ramp(8, 1.0f);
    const auto           y   = ramp(8, 0.5f);
    const auto           img = ramp(16, 1.0f);
    std::vector<Series*> made;

    auto& a2 = src.subplot(1, 2, 1);
    made.push_back(&a2.line(x, y));
    made.push_back(&a2.scatter(x, y));
    made.push_back(&a2.imshow(img, 4, 4));
    made.push_back(&a2.contour(img, 4, 4, 3));
    made.push_back(&a2.band(x, y, x));
    auto& box = a2.box_plot();
    box.add_box(1.0f, y);
    made.push_back(&box);
    auto& violin = a2.violin();
    violin.add_violin(1.0f, y);
    made.push_back(&violin);
    made.push_back(&a2.histogram(y, 4));
    made.push_back(&a2.bar(x, y));
    made.push_back(&a2.stem(x, y));
    made.push_back(&a2.states(std::vector<double>{0.0, 1.0}, std::vector<std::string>{"A", "B"}));
    auto& shapes = a2.shapes();
    shapes.rect(0.0f, 0.0f, 1.0f, 1.0f);
    made.push_back(&shapes);
    auto& chunked = a2.chunked_line();
    chunked.set_data(x, y);
    made.push_back(&chunked);
    auto plugin = std::make_unique<CustomSeries>("plugin_type");
    made.push_back(plugin.get());
    a2.series_mut().push_back(std::move(plugin));

    auto&                 a3  = src.subplot3d(1, 2, 2);
    std::vector<float>    g   = {0.0f, 1.0f};
    std::vector<float>    z   = {0.0f, 1.0f, 1.0f, 0.0f};
    std::vector<float>    tri = {0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    made.push_back(&a3.line3d(x, y, x));
    made.push_back(&a3.scatter3d(x, y, x));
    made.push_back(&a3.surface(g, g, z));
    made.push_back(&a3.mesh(tri, idx));
    auto& shapes3d = a3.shapes3d();
    shapes3d.sphere(0.0f, 0.0f, 0.0f, 1.0f);
    made.push_back(&shapes3d);

    for (size_t i = 0; i < made.size(); ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(made.size());
        made[i]->label("series " + std::to_string(i));
        made[i]->color(Color{t, 0.5f, 1.0f - t, 1.0f});
    }

    // The figure holds exactly one of each Series subclass.
    const std::set<std::type_index> every_type = {
        typeid(LineSeries),        typeid(ScatterSeries),   typeid(ImageSeries),
        typeid(ContourSeries),     typeid(BandSeries),      typeid(BoxPlotSeries),
        typeid(ViolinSeries),      typeid(HistogramSeries), typeid(BarSeries),
        typeid(StemSeries),        typeid(StateSeries),     typeid(ShapeSeries),
        typeid(ChunkedLineSeries), typeid(CustomSeries),    typeid(LineSeries3D),
        typeid(ScatterSeries3D),   typeid(SurfaceSeries),   typeid(MeshSeries),
        typeid(ShapeSeries3D),
    };
    std::set<std::type_index> built;
    for (const Series* s : made)
        built.insert(typeid(*s));
    ASSERT_EQ(built, every_type);
    ASSERT_EQ(made.size(), every_type.size());

    registry_.clear();
    const FigureId src_id = registry_.register_figure(std::move(owned_fig));
    FigureManager  mgr(registry_);
    const FigureId dup_id = mgr.duplicate_figure(src_id);
    ASSERT_NE(dup_id, INVALID_FIGURE_ID);
    const Figure* dup = registry_.get(dup_id);
    ASSERT_NE(dup, nullptr);
    ASSERT_NE(dup, &src);

    EXPECT_EQ(dup->grid_rows(), src.grid_rows());
    EXPECT_EQ(dup->grid_cols(), src.grid_cols());
    ASSERT_EQ(axes_slots(*dup), axes_slots(src));
    size_t copied = 0;
    for (size_t a = 0; a < axes_slots(src); ++a)
    {
        const AxesBase* in_ax  = axes_at(src, a);
        const AxesBase* out_ax = axes_at(*dup, a);
        ASSERT_NE(in_ax, nullptr) << "axes " << a;
        ASSERT_NE(out_ax, nullptr) << "axes " << a;
        EXPECT_EQ(typeid(*out_ax), typeid(*in_ax)) << "axes " << a;
        const auto& in  = in_ax->series();
        const auto& out = out_ax->series();
        EXPECT_EQ(out.size(), in.size()) << "axes " << a;
        for (size_t i = 0; i < std::min(in.size(), out.size()); ++i)
        {
            const Series& s = *in[i];
            const Series& d = *out[i];
            SCOPED_TRACE("axes " + std::to_string(a) + " series " + std::to_string(i) + " "
                         + typeid(s).name());
            EXPECT_EQ(typeid(d), typeid(s));
            EXPECT_EQ(d.label(), s.label());
            expect_same_color(d.color(), s.color());
            EXPECT_NE(&d, &s);
        }
        copied += out.size();
    }
    EXPECT_EQ(copied, every_type.size());
}

// The settings the hand-written copy set before the duplicate went through
// the figure serializer, user colormaps included.  The hand copy lost fixed
// axis limits: it set the autoscale mode after them.
TEST_F(FigureManagerTest, DuplicateKeepsAxesAndSeriesStyle)
{
    auto  owned_fig         = std::make_unique<Figure>();
    auto& src               = *owned_fig;
    src.style().margin_left = 90.0f;
    src.legend().position   = LegendPosition::TopLeft;

    std::vector<Color> stops = {Color{1.0f, 0.0f, 0.0f, 1.0f},
                                Color{0.0f, 1.0f, 0.0f, 1.0f},
                                Color{0.0f, 0.0f, 1.0f, 1.0f}};
    const Colormap     user  = Colormap::from_colors(stops);
    const auto         x     = ramp(8, 1.0f);
    const auto         y     = ramp(8, 0.5f);

    auto& ax = src.subplot(1, 2, 1);
    ax.title("two d");
    ax.xlabel("time");
    ax.ylabel("value");
    ax.xlim(-1.0, 9.0);
    ax.ylim(-2.0, 5.0);
    ax.grid(false);
    ax.line(x, y).width(3.5f);
    auto& sc = ax.scatter(x, y);
    sc.size(7.0f);
    sc.color_values(y).colormap(user);
    sc.colormap_range(0.0f, 10.0f);
    ax.bar(x, y).bar_width(0.4f).categories({"a", "b", "c", "d", "e", "f", "g", "h"});

    auto& a3 = src.subplot3d(1, 2, 2);
    a3.title("three d");
    a3.zlim(-3.0, 3.0);
    a3.camera().azimuth   = 30.0f;
    a3.camera().elevation = 10.0f;
    auto& sc3             = a3.scatter3d(x, y, x);
    sc3.colormap(user);
    sc3.color_values(y);
    std::vector<float> g = {0.0f, 1.0f};
    std::vector<float> z = {0.0f, 1.0f, 1.0f, 0.0f};
    a3.surface(g, g, z).colormap(user).wireframe(true);

    registry_.clear();
    const FigureId src_id = registry_.register_figure(std::move(owned_fig));
    FigureManager  mgr(registry_);
    const Figure*  dup = registry_.get(mgr.duplicate_figure(src_id));
    ASSERT_NE(dup, nullptr);

    EXPECT_FLOAT_EQ(dup->style().margin_left, 90.0f);
    EXPECT_EQ(dup->legend().position, LegendPosition::TopLeft);

    ASSERT_FALSE(dup->axes().empty());
    const Axes* dax = dup->axes()[0].get();
    ASSERT_NE(dax, nullptr);
    EXPECT_EQ(dax->get_title(), "two d");
    EXPECT_EQ(dax->get_xlabel(), "time");
    EXPECT_EQ(dax->get_ylabel(), "value");
    EXPECT_DOUBLE_EQ(dax->x_limits().min, -1.0);
    EXPECT_DOUBLE_EQ(dax->x_limits().max, 9.0);
    EXPECT_DOUBLE_EQ(dax->y_limits().min, -2.0);
    EXPECT_FALSE(dax->grid_enabled());
    ASSERT_EQ(dax->series().size(), 3u);
    const auto* dl = dynamic_cast<const LineSeries*>(dax->series()[0].get());
    const auto* ds = dynamic_cast<const ScatterSeries*>(dax->series()[1].get());
    const auto* db = dynamic_cast<const BarSeries*>(dax->series()[2].get());
    ASSERT_NE(dl, nullptr);
    ASSERT_NE(ds, nullptr);
    ASSERT_NE(db, nullptr);
    EXPECT_FLOAT_EQ(dl->width(), 3.5f);
    EXPECT_EQ(dl->x_data().size(), x.size());
    EXPECT_FLOAT_EQ(ds->size(), 7.0f);
    EXPECT_EQ(ds->color_values_data().size(), y.size());
    EXPECT_TRUE(ds->cmap().is_custom());
    EXPECT_EQ(ds->cmap().rgba8(), user.rgba8());
    EXPECT_TRUE(ds->colormap_range_set());
    EXPECT_FLOAT_EQ(ds->colormap_max(), 10.0f);
    EXPECT_FLOAT_EQ(db->bar_width(), 0.4f);
    EXPECT_EQ(db->categories().size(), 8u);

    const Axes3D* d3 = nullptr;
    for (const auto& a : dup->all_axes())
        if (auto* p = dynamic_cast<const Axes3D*>(a.get()))
            d3 = p;
    ASSERT_NE(d3, nullptr);
    EXPECT_EQ(d3->get_title(), "three d");
    EXPECT_DOUBLE_EQ(d3->z_limits().min, -3.0);
    EXPECT_FLOAT_EQ(d3->camera().azimuth, 30.0f);
    EXPECT_FLOAT_EQ(d3->camera().elevation, 10.0f);
    ASSERT_EQ(d3->series().size(), 2u);
    const auto* ds3 = dynamic_cast<const ScatterSeries3D*>(d3->series()[0].get());
    const auto* dsf = dynamic_cast<const SurfaceSeries*>(d3->series()[1].get());
    ASSERT_NE(ds3, nullptr);
    ASSERT_NE(dsf, nullptr);
    EXPECT_TRUE(ds3->cmap().is_custom());
    EXPECT_EQ(ds3->cmap().rgba8(), user.rgba8());
    EXPECT_TRUE(dsf->cmap().is_custom());
    EXPECT_EQ(dsf->cmap().rgba8(), user.rgba8());
    EXPECT_TRUE(dsf->wireframe());
}

// A duplicate is a still copy: the source's frame callback would change the
// source's series, so it is not copied.
TEST_F(FigureManagerTest, DuplicateOfAnimatedFigureIsStatic)
{
    Figure* src = registry_.get(first_id_);
    ASSERT_NE(src, nullptr);
    src->subplot(1, 1, 1).line(ramp(4, 1.0f), ramp(4, 2.0f));
    src->animate().fps(30.0f).on_frame([](Frame&) {}).play();
    ASSERT_TRUE(src->has_animation());

    FigureManager mgr(registry_);
    const Figure* dup = registry_.get(mgr.duplicate_figure(first_id_));
    ASSERT_NE(dup, nullptr);
    EXPECT_FALSE(dup->has_animation());
    ASSERT_FALSE(dup->axes().empty());
    EXPECT_EQ(dup->axes()[0]->series().size(), 1u);
}

// ─── Switch ───────────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, SwitchTo)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    mgr.create_figure();
    mgr.switch_to(first_id_);
    EXPECT_EQ(mgr.active_index(), first_id_);
    EXPECT_EQ(mgr.active_figure(), registry_.get(first_id_));
}

TEST_F(FigureManagerTest, SwitchToSameIsNoop)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.switch_to(id1);
    EXPECT_EQ(mgr.active_index(), id1);
    mgr.switch_to(id1);   // Same index
    EXPECT_EQ(mgr.active_index(), id1);
}

TEST_F(FigureManagerTest, SwitchToOutOfBounds)
{
    FigureManager mgr(registry_);
    mgr.switch_to(99);
    EXPECT_EQ(mgr.active_index(), first_id_);   // Unchanged
}

TEST_F(FigureManagerTest, SwitchToNext)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    FigureId      id2 = mgr.create_figure();
    mgr.switch_to(first_id_);

    mgr.switch_to_next();
    EXPECT_EQ(mgr.active_index(), id1);
    mgr.switch_to_next();
    EXPECT_EQ(mgr.active_index(), id2);
    mgr.switch_to_next();
    EXPECT_EQ(mgr.active_index(), first_id_);   // Wraps around
}

TEST_F(FigureManagerTest, SwitchToPrevious)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    FigureId id2 = mgr.create_figure();
    mgr.switch_to(first_id_);

    mgr.switch_to_previous();
    EXPECT_EQ(mgr.active_index(), id2);   // Wraps around
}

TEST_F(FigureManagerTest, ShortcutsFollowTheDrawnTabOrder)
{
    FigureManager  mgr(registry_);
    TabBar         bar;
    int            changes = 0;
    const FigureId b       = mgr.create_figure();
    const FigureId c       = mgr.create_figure();
    mgr.set_tab_bar(&bar);
    bar.set_tab_change_callback([&](size_t) { ++changes; });

    mgr.set_tab_order(std::vector<FigureId>{c, first_id_});   // b is in no strip yet
    EXPECT_EQ(mgr.figure_ids(), (std::vector<FigureId>{c, first_id_, b}));
    EXPECT_EQ(changes, 0);
    EXPECT_EQ(mgr.active_index(), c);
    EXPECT_EQ(bar.get_active_tab(), 0u);
    mgr.switch_to_next();
    EXPECT_EQ(mgr.active_index(), first_id_);
}

TEST_F(FigureManagerTest, SwitchNextSingleFigureNoop)
{
    FigureManager mgr(registry_);
    mgr.switch_to_next();
    EXPECT_EQ(mgr.active_index(), first_id_);
}

// ─── Move Tab ─────────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, MoveTab)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    FigureId      id2 = mgr.create_figure();
    mgr.set_title(first_id_, "A");
    mgr.set_title(id1, "B");
    mgr.set_title(id2, "C");

    mgr.switch_to(first_id_);
    // Move first_id_ from pos 0 to pos 2 (where id2 is)
    mgr.move_tab(first_id_, id2);
    // After move: ordered should be [id1, id2, first_id_]
    // Titles are keyed by ID, so get_title still works by ID
    EXPECT_EQ(mgr.get_title(first_id_), "A");
    EXPECT_EQ(mgr.get_title(id1), "B");
    EXPECT_EQ(mgr.get_title(id2), "C");
    EXPECT_EQ(mgr.count(), 3u);
}

TEST_F(FigureManagerTest, MoveTabSameIndex)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    mgr.move_tab(first_id_, first_id_);   // Noop
    EXPECT_EQ(mgr.count(), 2u);
}

// ─── Title Management ─────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, DefaultTitle)
{
    // default_title uses the FigureId directly (1-based IDs from registry)
    EXPECT_EQ(FigureManager::default_title(1), "Figure 1");
    EXPECT_EQ(FigureManager::default_title(5), "Figure 5");
}

TEST_F(FigureManagerTest, GetSetTitle)
{
    FigureManager mgr(registry_);
    mgr.set_title(first_id_, "My Custom Plot");
    EXPECT_EQ(mgr.get_title(first_id_), "My Custom Plot");
}

TEST_F(FigureManagerTest, GetTitleOutOfBounds)
{
    FigureManager mgr(registry_);
    std::string   title = mgr.get_title(99);
    // Should return a default title, not crash
    EXPECT_FALSE(title.empty());
}

// ─── Modified State ───────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, ModifiedState)
{
    FigureManager mgr(registry_);
    EXPECT_FALSE(mgr.is_modified(first_id_));
    mgr.mark_modified(first_id_, true);
    EXPECT_TRUE(mgr.is_modified(first_id_));
    mgr.mark_modified(first_id_, false);
    EXPECT_FALSE(mgr.is_modified(first_id_));
}

TEST_F(FigureManagerTest, ModifiedOutOfBounds)
{
    FigureManager mgr(registry_);
    EXPECT_FALSE(mgr.is_modified(99));
}

// ─── Per-Figure State ─────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, StateAccessor)
{
    FigureManager mgr(registry_);
    auto&         st = mgr.state(first_id_);
    st.set_selected_series_index(3);
    EXPECT_EQ(mgr.state(first_id_).selected_series_index(), 3);
}

TEST_F(FigureManagerTest, ActiveState)
{
    FigureManager mgr(registry_);
    mgr.active_state().set_inspector_scroll_y(42.0f);
    EXPECT_FLOAT_EQ(mgr.state(first_id_).inspector_scroll_y(), 42.0f);
}

TEST_F(FigureManagerTest, SaveRestoreAxisState)
{
    // Create a figure with axes
    registry_.clear();
    auto  fig = std::make_unique<Figure>();
    auto& ax  = fig->subplot(1, 1, 1);
    ax.xlim(10.0f, 20.0f);
    ax.ylim(30.0f, 40.0f);
    FigureId fig_id = registry_.register_figure(std::move(fig));

    FigureManager mgr(registry_);
    mgr.create_figure();   // Creates new fig, switches to it

    // The save should have captured fig_id's axis state
    const auto& st = mgr.state(fig_id);
    ASSERT_EQ(st.axes_snapshots().size(), 1u);
    EXPECT_FLOAT_EQ(st.axes_snapshots()[0].x_limits.min, 10.0f);
    EXPECT_FLOAT_EQ(st.axes_snapshots()[0].x_limits.max, 20.0f);
    EXPECT_FLOAT_EQ(st.axes_snapshots()[0].y_limits.min, 30.0f);
    EXPECT_FLOAT_EQ(st.axes_snapshots()[0].y_limits.max, 40.0f);
}

TEST_F(FigureManagerTest, SwitchPreservesAndRestoresState)
{
    // Create a figure with axes
    registry_.clear();
    auto fig0 = std::make_unique<Figure>();
    fig0->subplot(1, 1, 1).xlim(1.0f, 2.0f);
    fig0->subplot(1, 1, 1).ylim(3.0f, 4.0f);
    FigureId id0 = registry_.register_figure(std::move(fig0));

    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    // Now active = id1

    // Switch back to fig 0, modify limits
    mgr.switch_to(id0);
    auto& ax0 = *registry_.get(id0)->axes_mut()[0];
    ax0.xlim(100.0f, 200.0f);

    // Switch to fig 1 (saves fig 0 state)
    mgr.switch_to(id1);

    // Switch back to fig 0 (restores fig 0 state)
    mgr.switch_to(id0);
    auto xlim = registry_.get(id0)->axes()[0]->x_limits();
    EXPECT_FLOAT_EQ(xlim.min, 100.0f);
    EXPECT_FLOAT_EQ(xlim.max, 200.0f);
}

// ─── Queued Operations ────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, QueueCreate)
{
    FigureManager mgr(registry_);
    mgr.queue_create();
    EXPECT_EQ(mgr.count(), 1u);   // Not yet processed

    bool changed = mgr.process_pending();
    EXPECT_TRUE(changed);
    EXPECT_EQ(mgr.count(), 2u);
}

// A restored session queues all of its figures in one frame.
TEST_F(FigureManagerTest, EachQueuedCallbackGetsAFigureOfItsOwn)
{
    FigureManager         mgr(registry_);
    std::vector<FigureId> made;
    for (int i = 0; i < 3; ++i)
        mgr.queue_create([&](FigureId id) { made.push_back(id); });
    EXPECT_TRUE(mgr.process_pending());
    EXPECT_EQ(mgr.count(), 4u);
    ASSERT_EQ(made.size(), 3u);
    EXPECT_NE(made[0], made[1]);
    EXPECT_NE(made[1], made[2]);
    EXPECT_NE(made[0], made[2]);
    EXPECT_EQ(mgr.active_index(), made[2]);
    EXPECT_FALSE(mgr.process_pending());

    // One queued from a callback comes with the next call.
    mgr.queue_create([&](FigureId) { mgr.queue_create([&](FigureId id) { made.push_back(id); }); });
    EXPECT_TRUE(mgr.process_pending());
    EXPECT_EQ(made.size(), 3u);
    EXPECT_TRUE(mgr.process_pending());
    EXPECT_EQ(made.size(), 4u);
    EXPECT_EQ(mgr.count(), 6u);
}

TEST_F(FigureManagerTest, QueueClose)
{
    FigureManager mgr(registry_);
    mgr.create_figure();
    EXPECT_EQ(mgr.count(), 2u);

    mgr.queue_close(first_id_);
    EXPECT_EQ(mgr.count(), 2u);   // Not yet processed

    bool changed = mgr.process_pending();
    EXPECT_TRUE(changed);
    EXPECT_EQ(mgr.count(), 1u);
}

TEST_F(FigureManagerTest, SeveralQueuedClosesAllRun)
{
    FigureManager  mgr(registry_);
    const FigureId a = mgr.create_figure();
    const FigureId b = mgr.create_figure();
    mgr.queue_close_keep_window(a);
    mgr.queue_close_keep_window(b);
    EXPECT_EQ(mgr.count(), 3u);   // nothing goes while the frame is built
    EXPECT_NE(registry_.get(b), nullptr);

    mgr.process_pending();
    EXPECT_EQ(mgr.figure_ids(), (std::vector<FigureId>{first_id_}));
    EXPECT_EQ(mgr.active_index(), first_id_);
}

TEST_F(FigureManagerTest, QueueSwitch)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.switch_to(first_id_);

    mgr.queue_switch(id1);
    EXPECT_EQ(mgr.active_index(), first_id_);   // Not yet

    bool changed = mgr.process_pending();
    EXPECT_TRUE(changed);
    EXPECT_EQ(mgr.active_index(), id1);
}

TEST_F(FigureManagerTest, ProcessPendingNoOps)
{
    FigureManager mgr(registry_);
    bool          changed = mgr.process_pending();
    EXPECT_FALSE(changed);
}

// ─── Can Close ────────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, CanClose)
{
    FigureManager mgr(registry_);
    EXPECT_FALSE(mgr.can_close(first_id_));   // Only one figure

    FigureId id1 = mgr.create_figure();
    EXPECT_TRUE(mgr.can_close(first_id_));
    EXPECT_TRUE(mgr.can_close(id1));
}

// ─── Callbacks ────────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, FigureChangedCallback)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();
    mgr.switch_to(first_id_);

    FigureId callback_index = INVALID_FIGURE_ID;
    Figure*  callback_fig   = nullptr;
    mgr.set_on_figure_changed(
        [&](FigureId idx, Figure* fig)
        {
            callback_index = idx;
            callback_fig   = fig;
        });

    mgr.switch_to(id1);
    EXPECT_EQ(callback_index, id1);
    EXPECT_EQ(callback_fig, registry_.get(id1));
}

TEST_F(FigureManagerTest, FigureClosedCallback)
{
    FigureManager mgr(registry_);
    FigureId      id1 = mgr.create_figure();

    FigureId closed_index = INVALID_FIGURE_ID;
    mgr.set_on_figure_closed([&](FigureId idx) { closed_index = idx; });

    mgr.close_figure(id1);
    EXPECT_EQ(closed_index, id1);
}

// ─── TabBar Integration ───────────────────────────────────────────────────────

// Note: TabBar requires ImGui context for draw(), but we can test the
// data management methods without drawing.

TEST_F(FigureManagerTest, TabBarWiring)
{
    FigureManager mgr(registry_);
    EXPECT_EQ(mgr.tab_bar(), nullptr);

    // We can't fully test TabBar without ImGui, but we can verify
    // the pointer is stored correctly
    TabBar tabs;
    mgr.set_tab_bar(&tabs);
    EXPECT_EQ(mgr.tab_bar(), &tabs);
}

// ─── Edge Cases ───────────────────────────────────────────────────────────────

TEST_F(FigureManagerTest, RapidCreateClose)
{
    FigureManager mgr(registry_);
    for (int i = 0; i < 10; ++i)
    {
        mgr.create_figure();
    }
    EXPECT_EQ(mgr.count(), 11u);

    // Close all except first
    mgr.close_all_except(first_id_);
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.active_index(), first_id_);
}

TEST_F(FigureManagerTest, CreateCloseCreateSequence)
{
    FigureManager mgr(registry_);
    mgr.create_figure();                     // Now 2
    mgr.close_figure(first_id_);             // Now 1
    FigureId id_new = mgr.create_figure();   // Now 2 again
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.active_index(), id_new);
}

TEST_F(FigureManagerTest, QueueMultipleOperations)
{
    FigureManager mgr(registry_);
    mgr.queue_create();
    mgr.process_pending();
    EXPECT_EQ(mgr.count(), 2u);

    mgr.queue_close(first_id_);
    mgr.process_pending();
    EXPECT_EQ(mgr.count(), 1u);
}

// Undo of a step that opened a figure, and its redo: the steps made on the
// figure afterwards name its ID.
// What the window keeps about a figure comes back with it; its undo steps stay
// where they are, because redo opens the same figure again.
TEST_F(FigureManagerTest, WhatIsKeptOfAFigureClosedByUndoComesBackWithIt)
{
    FigureManager     mgr(registry_);
    const FigureId    id = mgr.create_figure(FigureConfig{});
    std::vector<bool> kept;
    FigureId          restored = INVALID_FIGURE_ID;
    mgr.set_keep_for_reopen(
        [&](FigureId, bool by_undo)
        {
            kept.push_back(by_undo);
            return FigureManager::Kept{[&](FigureId now) { restored = now; }, 0};
        });
    const auto open_again = mgr.queue_close_for_undo(id);
    mgr.process_pending();
    ASSERT_EQ(mgr.get_figure(id), nullptr);
    EXPECT_EQ(restored, INVALID_FIGURE_ID);
    open_again();
    EXPECT_EQ(restored, id);
    mgr.close_figure(id, true);
    EXPECT_EQ(kept, (std::vector<bool>{true, false}));
}

TEST_F(FigureManagerTest, FigureClosedByUndoComesBackAsItWas)
{
    FigureManager  mgr(registry_);
    const FigureId id = mgr.create_figure();
    mgr.set_title(id, "wide60");
    Figure* const fig = mgr.get_figure(id);
    fig->subplot(1, 1, 1).xlim(2.0, 3.0);

    const auto again = mgr.queue_close_for_undo(id);
    EXPECT_NE(mgr.get_figure(id), nullptr);   // at the frame's end
    mgr.process_pending();
    EXPECT_EQ(mgr.get_figure(id), nullptr);
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.reopenable_count(), 0u);
    const FigureId other = mgr.create_figure();
    EXPECT_NE(other, id);

    again();
    EXPECT_EQ(mgr.get_figure(id), fig);
    EXPECT_EQ(mgr.get_title(id), "wide60");
    EXPECT_EQ(mgr.active_index(), id);
    EXPECT_EQ(mgr.count(), 3u);
    again();   // once
    EXPECT_EQ(mgr.count(), 3u);

    // Undone and redone before the frame's end: it stays open.
    mgr.queue_close_for_undo(id)();
    mgr.process_pending();
    EXPECT_EQ(mgr.get_figure(id), fig);

    // The last figure closes too: the window stays, with its start page.
    mgr.close_all_except(id);
    const auto last = mgr.queue_close_for_undo(id);
    mgr.process_pending();
    EXPECT_EQ(mgr.count(), 0u);
    last();
    EXPECT_EQ(mgr.active_figure(), fig);

    // An ID is only given back to a figure that had it.
    EXPECT_FALSE(registry_.register_figure(id, std::make_unique<Figure>()));
    EXPECT_FALSE(registry_.register_figure(id + 100, std::make_unique<Figure>()));
}

TEST_F(FigureManagerTest, EmptyRegistry)
{
    FigureRegistry empty_reg;
    FigureManager  mgr(empty_reg);
    EXPECT_EQ(mgr.count(), 0u);
    EXPECT_EQ(mgr.active_figure(), nullptr);
}

// ─── Cross-window figure transfer ─────────────────────────────────────────────

TEST_F(FigureManagerTest, RemoveFigureReturnsState)
{
    FigureManager mgr(registry_);
    mgr.set_title(first_id_, "Custom Title");
    mgr.mark_modified(first_id_, true);

    // Need at least 2 figures (remove_figure doesn't enforce min, close does)
    FigureId second = mgr.create_figure();

    FigureState state = mgr.remove_figure(first_id_);
    EXPECT_EQ(state.custom_title(), "Custom Title");
    EXPECT_TRUE(state.is_modified());
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.active_index(), second);

    // Figure still exists in registry (not unregistered)
    EXPECT_NE(registry_.get(first_id_), nullptr);
}

TEST_F(FigureManagerTest, RemoveFigureInvalidId)
{
    FigureManager mgr(registry_);
    FigureState   state = mgr.remove_figure(999);
    // Should return default state, no crash
    EXPECT_TRUE(state.custom_title().empty());
    EXPECT_EQ(mgr.count(), 1u);
}

TEST_F(FigureManagerTest, AddFigureFromAnotherManager)
{
    // Simulate two per-window FigureManagers sharing the same registry
    FigureId second = registry_.register_figure(std::make_unique<Figure>());

    FigureManager src(registry_);
    EXPECT_EQ(src.count(), 2u);

    // Remove figure from source (preserves in registry)
    FigureState transferred = src.remove_figure(second);
    EXPECT_EQ(src.count(), 1u);

    // Create a target manager with only first_id_ initially
    // (FigureManager imports all registry figures on construction, so we
    //  simulate the target by removing second, then re-adding)
    FigureManager dst(registry_);
    // dst imported both figures from registry; remove second to simulate
    // it not being in this window yet
    dst.remove_figure(second);
    EXPECT_EQ(dst.count(), 1u);

    // Transfer
    transferred.set_custom_title("Transferred");
    dst.add_figure(second, std::move(transferred));
    EXPECT_EQ(dst.count(), 2u);
    EXPECT_EQ(dst.active_index(), second);
    EXPECT_EQ(dst.get_title(second), "Transferred");
}

TEST_F(FigureManagerTest, AddFigureDuplicateIsNoop)
{
    FigureManager mgr(registry_);
    FigureState   state;
    state.set_custom_title("Duplicate");
    mgr.add_figure(first_id_, std::move(state));
    // Should be no-op — first_id_ already in manager
    EXPECT_EQ(mgr.count(), 1u);
}

TEST_F(FigureManagerTest, FileNameComesFromAChosenTitle)
{
    FigureManager  mgr(registry_);
    const FigureId id = mgr.active_index();
    EXPECT_EQ(mgr.file_name_for(id), "");
    mgr.set_title(id, "live");
    EXPECT_EQ(mgr.file_name_for(id), "live");
    mgr.set_title(id, "rate [m/s]: \"a\".");
    EXPECT_EQ(mgr.file_name_for(id), "rate [m_s]_ _a_");
    mgr.set_title(id, "/");
    EXPECT_EQ(mgr.file_name_for(id), "");
    EXPECT_EQ(mgr.file_name_for(INVALID_FIGURE_ID), "");
}

TEST_F(FigureManagerTest, RemoveLastFigureSetsInvalidActive)
{
    FigureManager mgr(registry_);
    EXPECT_EQ(mgr.count(), 1u);

    FigureState state = mgr.remove_figure(first_id_);
    EXPECT_EQ(mgr.count(), 0u);
    EXPECT_EQ(mgr.active_index(), INVALID_FIGURE_ID);
}

// ─── Two tabs of one name ────────────────────────────────────────────────────

TEST_F(FigureManagerTest, ASecondTabOfAFileGetsANumber)
{
    FigureManager  mgr(registry_);
    const FigureId a = mgr.active_index();
    const FigureId b = mgr.create_figure();
    const FigureId c = mgr.create_figure();
    mgr.name_after_file(a, "/data/heater.csv");
    mgr.name_after_file(b, "/other/heater.csv");
    mgr.name_after_file(c, "/data/heater.csv");
    EXPECT_EQ(mgr.get_title(a), "heater");
    EXPECT_EQ(mgr.get_title(b), "heater (2)");
    EXPECT_EQ(mgr.get_title(c), "heater (3)");
    EXPECT_EQ(mgr.file_name_for(b), "heater (2)");
    EXPECT_FALSE(mgr.has_default_title(b));
    // It has a name now.
    mgr.name_after_file(b, "/data/heater.csv");
    EXPECT_EQ(mgr.get_title(b), "heater (2)");

    // A number that is free again, and the own name, are not taken.
    mgr.set_title(b, "mine");
    mgr.set_numbered_title(c, "heater");
    EXPECT_EQ(mgr.get_title(c), "heater (2)");
    mgr.set_numbered_title(a, "heater");
    EXPECT_EQ(mgr.get_title(a), "heater");
    // A typed name stays as typed.
    mgr.set_title(b, "heater");
    EXPECT_EQ(mgr.get_title(b), "heater");

    const FigureId d = mgr.create_figure();
    const FigureId e = mgr.create_figure();
    mgr.name_after_file(d, "run1.csv", 4);
    mgr.name_after_file(e, "run1.csv", 4);
    EXPECT_EQ(mgr.get_title(e), "run1 + 4 more (2)");
}

TEST(TabTitles, FollowTheirFile)
{
    const auto to_run2 = [](const std::string& title)
    { return title_after_file_change(title, "/data/run1.csv", "/data/run2.csv"); };
    EXPECT_EQ(to_run2("run1"), "run2");
    EXPECT_EQ(to_run2("run1 (2)"), "run2");
    EXPECT_EQ(to_run2("run1 (12)"), "run2");
    EXPECT_EQ(to_run2("run1 + 4 more"), "run2 + 4 more");
    EXPECT_EQ(to_run2("run1 + 4 more (3)"), "run2 + 4 more");
    for (const char* typed : {"",
                              "run",
                              "run10",
                              "run1 (cold)",
                              "run1 (2) b",
                              "run1 (1)",
                              "run1 ()",
                              "run1 more",
                              "my run1 (2)"})
        EXPECT_EQ(to_run2(typed), "") << typed;
    // The name of a second download of a file.
    EXPECT_EQ(title_after_file_change("log (2)", "log (2).csv", "new.csv"), "new");
    EXPECT_EQ(title_after_file_change("log (2) (2)", "log (2).csv", "new.csv"), "new");
}

// ─── Reopen Closed Figure (QA S2-19) ─────────────────────────────────────────

TEST_F(FigureManagerTest, ReopenClosedFigureBringsBackItsDataAndName)
{
    FigureManager  mgr(registry_);
    const FigureId plot = mgr.create_figure();
    mgr.get_figure(plot)->axes_mut()[0]->line(std::vector<float>{0.0f, 1.0f},
                                              std::vector<float>{2.0f, 3.0f});
    mgr.set_title(plot, "Sensors");
    const FigureId empty = mgr.create_figure();
    EXPECT_EQ(mgr.reopenable_count(), 0u);

    ASSERT_TRUE(mgr.close_figure(plot));
    ASSERT_TRUE(mgr.close_figure(empty));   // nothing in it: not kept
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.reopenable_count(), 1u);
    EXPECT_EQ(registry_.get(plot), nullptr);

    const FigureId back = mgr.reopen_closed();
    ASSERT_NE(back, INVALID_FIGURE_ID);
    EXPECT_EQ(mgr.count(), 2u);
    EXPECT_EQ(mgr.active_index(), back);
    EXPECT_EQ(mgr.get_title(back), "Sensors");
    ASSERT_NE(mgr.get_figure(back), nullptr);
    ASSERT_EQ(mgr.get_figure(back)->axes()[0]->series().size(), 1u);
    EXPECT_EQ(mgr.reopenable_count(), 0u);
    EXPECT_EQ(mgr.reopen_closed(), INVALID_FIGURE_ID);
}

TEST_F(FigureManagerTest, CloseOthersCanBeReopenedNewestFirst)
{
    FigureManager         mgr(registry_);
    std::vector<FigureId> ids;
    for (const char* name : {"A", "B", "C"})
    {
        const FigureId id = mgr.create_figure();
        mgr.get_figure(id)->axes_mut()[0]->line(std::vector<float>{0.0f, 1.0f},
                                                std::vector<float>{0.0f, 1.0f});
        mgr.set_title(id, name);
        ids.push_back(id);
    }
    ASSERT_TRUE(mgr.close_all_except(first_id_));
    EXPECT_EQ(mgr.count(), 1u);
    EXPECT_EQ(mgr.reopenable_count(), 3u);
    EXPECT_EQ(mgr.get_title(mgr.reopen_closed()), "C");
    EXPECT_EQ(mgr.get_title(mgr.reopen_closed()), "B");
    EXPECT_EQ(mgr.count(), 3u);
}

// Closed figures keep their samples: only as many as the memory limit allows.
TEST_F(FigureManagerTest, ClosedFiguresWithManySamplesAreNotAllKept)
{
    FigureManager            mgr(registry_);
    const std::vector<float> many(100000, 1.0f);   // x and y: 800 kB a figure
    mgr.set_reopen_memory_limit(2'000'000);
    for (const char* name : {"A", "B", "C", "D"})
    {
        const FigureId id = mgr.create_figure();
        mgr.get_figure(id)->axes_mut()[0]->line(many, many);
        mgr.set_title(id, name);
        ASSERT_TRUE(mgr.close_figure(id));
    }
    EXPECT_EQ(mgr.reopenable_count(), 2u);
    mgr.set_reopen_memory_limit(1);
    const FigureId id = mgr.create_figure();
    mgr.get_figure(id)->axes_mut()[0]->line(many, many);
    mgr.set_title(id, "E");
    ASSERT_TRUE(mgr.close_figure(id));
    EXPECT_EQ(mgr.reopenable_count(), 1u);
    EXPECT_EQ(mgr.get_title(mgr.reopen_closed()), "E");
}

}   // namespace spectra
