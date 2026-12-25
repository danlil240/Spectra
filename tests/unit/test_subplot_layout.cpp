// Subplot grid spacing (FigureStyle margins / hgap / vgap), constrained layout,
// shared axes (sharex / sharey) and the figure suptitle.

#include <gtest/gtest.h>

#include <filesystem>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <string>
#include <vector>

#include "core/figure_layout.hpp"
#include "core/layout.hpp"
#include "daemon/figure_store.hpp"
#include "doc/doc_state.hpp"
#include "ipc/axes_format_state.hpp"
#include "ipc/codec.hpp"
#include "model_edits.hpp"
#include "ui/workspace/figure_serializer.hpp"
#include "ui/workspace/workspace.hpp"

using namespace spectra;

namespace
{

const std::vector<float> X{0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
const std::vector<float> Y{0.0f, 1.0f, 4.0f, 9.0f, 16.0f};

float right(const Rect& r)
{
    return r.x + r.w;
}

float bottom(const Rect& r)
{
    return r.y + r.h;
}

// 2x2 figure with labels and titles on every axes.
std::unique_ptr<Figure> labelled_grid(uint32_t w = 1000, uint32_t h = 700)
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = w, .height = h});
    for (int i = 1; i <= 4; ++i)
    {
        auto& ax = fig->subplot(2, 2, i);
        ax.plot(X, std::vector<float>{0.0f, 1000.0f, -2500.0f, 4000.0f, 12345.0f});
        ax.title("Panel " + std::to_string(i));
        ax.xlabel("time (s)");
        ax.ylabel("amplitude");
    }
    return fig;
}

std::string temp_path(const char* name)
{
    return (std::filesystem::temp_directory_path() / name).string();
}

}   // namespace

// ─── Grid math ──────────────────────────────────────────────────────────────

TEST(GridLayout, OuterMarginsAndGaps)
{
    GridSpacing sp;
    sp.outer     = Margins{10.0f, 20.0f, 30.0f, 40.0f};   // left right bottom top
    sp.col_gaps  = {50.0f};
    sp.row_gaps  = {60.0f};
    const auto r = compute_grid_layout(1030.0f, 800.0f, 2, 2, sp, 5.0f, 7.0f);
    ASSERT_EQ(r.size(), 4u);
    const float w = (1030.0f - 10.0f - 20.0f - 50.0f) / 2.0f;
    const float h = (800.0f - 30.0f - 40.0f - 60.0f) / 2.0f;
    EXPECT_FLOAT_EQ(r[0].x, 15.0f);
    EXPECT_FLOAT_EQ(r[0].y, 47.0f);
    EXPECT_FLOAT_EQ(r[0].w, w);
    EXPECT_FLOAT_EQ(r[0].h, h);
    EXPECT_FLOAT_EQ(r[1].x - right(r[0]), 50.0f);    // hgap between columns
    EXPECT_FLOAT_EQ(r[2].y - bottom(r[0]), 60.0f);   // vgap between rows
    EXPECT_FLOAT_EQ(right(r[3]), 5.0f + 1030.0f - 20.0f);
    EXPECT_FLOAT_EQ(bottom(r[3]), 7.0f + 800.0f - 30.0f);
}

TEST(GridLayout, MinSubplotHeightScrolls)
{
    GridSpacing sp;
    sp.outer           = Margins{0.0f, 0.0f, 10.0f, 10.0f};
    sp.row_gaps        = {20.0f, 20.0f};
    float      content = 0.0f;
    const auto r = compute_grid_layout(400.0f, 300.0f, 3, 1, sp, 0.0f, 0.0f, 150.0f, &content);
    ASSERT_EQ(r.size(), 3u);
    EXPECT_FLOAT_EQ(r[0].h, 150.0f);
    EXPECT_FLOAT_EQ(content, 10.0f + 10.0f + 40.0f + 450.0f);
}

TEST(GridLayout, MissingGapsCountAsZeroAndSizesNeverNegative)
{
    GridSpacing sp;
    sp.outer     = Margins{300.0f, 300.0f, 300.0f, 300.0f};
    const auto r = compute_grid_layout(200.0f, 200.0f, 1, 3, sp);
    ASSERT_EQ(r.size(), 3u);
    for (const auto& c : r)
    {
        EXPECT_GE(c.w, 0.0f);
        EXPECT_GE(c.h, 0.0f);
    }
}

// ─── Manual layout: the style drives the grid exactly ───────────────────────

TEST(FigureLayout, ManualLayoutUsesStyleGapsAndMargins)
{
    Figure fig({.width = 1000, .height = 800});
    fig.subplot(2, 2, 1);
    fig.subplot(2, 2, 2);
    fig.subplot(2, 2, 3);
    fig.subplot(2, 2, 4);
    auto& st              = fig.style();
    st.constrained_layout = false;
    st.margin_left        = 100.0f;   // room for the y tick labels: no left growth
    st.margin_right       = 30.0f;
    st.margin_top         = 25.0f;
    st.margin_bottom      = 35.0f;
    st.subplot_hgap       = 120.0f;
    st.subplot_vgap       = 90.0f;
    fig.compute_layout();

    const Rect a = fig.axes()[0]->viewport();
    const Rect b = fig.axes()[1]->viewport();
    const Rect c = fig.axes()[2]->viewport();
    const Rect d = fig.axes()[3]->viewport();
    EXPECT_FLOAT_EQ(a.x, 100.0f);
    EXPECT_FLOAT_EQ(a.y, 25.0f);
    EXPECT_FLOAT_EQ(b.x - right(a), 120.0f);
    EXPECT_FLOAT_EQ(c.y - bottom(a), 90.0f);
    EXPECT_FLOAT_EQ(right(d), 1000.0f - 30.0f);
    EXPECT_FLOAT_EQ(bottom(d), 800.0f - 35.0f);

    // Inspector edits take effect on the next layout.
    st.subplot_vgap = 20.0f;
    fig.compute_layout();
    EXPECT_FLOAT_EQ(fig.axes()[2]->viewport().y - bottom(fig.axes()[0]->viewport()), 20.0f);
}

TEST(FigureLayout, ManualLayoutStillKeepsYTickLabelsOutOfTheNeighbour)
{
    Figure fig({.width = 1000, .height = 600});
    fig.subplot(1, 2, 1).plot(X, Y);
    fig.subplot(1, 2, 2).plot(X, std::vector<float>{0.0f, 1e5f, 2e5f, 3e5f, 4e5f});
    fig.subplot(1, 2, 2).ylabel("big values");
    fig.style().constrained_layout = false;
    fig.style().subplot_hgap       = 10.0f;
    fig.compute_layout();
    const Rect a = fig.axes()[0]->viewport();
    const Rect b = fig.axes()[1]->viewport();
    // The right plot shrinks from the left so its labels fit the 10 px gap + its cell.
    EXPECT_GE(b.x - left_label_extent(*fig.axes()[1]) + LEFT_LABEL_OUTER_PAD, right(a) - 0.5f);
}

// ─── Constrained layout ─────────────────────────────────────────────────────

TEST(FigureLayout, ConstrainedIsDefaultAndSingleAxesKeepsStyleMargins)
{
    Figure fig({.width = 800, .height = 600});
    fig.subplot(1, 1, 1).plot(X, Y);
    EXPECT_TRUE(fig.style().constrained_layout);
    fig.compute_layout();
    const Rect r = fig.axes()[0]->viewport();
    // Small labels fit the default margins: nothing grows.
    EXPECT_FLOAT_EQ(r.x, fig.style().margin_left);
    EXPECT_FLOAT_EQ(r.y, fig.style().margin_top);
    EXPECT_FLOAT_EQ(right(r), 800.0f - fig.style().margin_right);
    EXPECT_FLOAT_EQ(bottom(r), 600.0f - fig.style().margin_bottom);
}

// A last x tick label centred on the right edge ("4.00") overhangs the plot
// but still fits the default right margin: the plot must not shrink for it
// (golden p2_zoomed_region).
TEST(FigureLayout, EdgeTickLabelThatFitsTheMarginDoesNotGrowIt)
{
    Figure fig({.width = 640, .height = 480});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.plot(X, Y).label("signal");
    ax.xlim(2.0f, 4.0f);
    ax.ylim(-0.5f, 0.5f);
    ax.title("Zoomed Region");
    ax.xlabel("Time");
    ax.ylabel("Amplitude");
    fig.compute_layout();
    const Rect r = fig.axes()[0]->viewport();
    EXPECT_FLOAT_EQ(r.x, fig.style().margin_left);
    EXPECT_FLOAT_EQ(r.y, fig.style().margin_top);
    EXPECT_FLOAT_EQ(right(r), 640.0f - fig.style().margin_right);
    EXPECT_FLOAT_EQ(bottom(r), 480.0f - fig.style().margin_bottom);
}

TEST(FigureLayout, ConstrainedGapsFitTheLabelsWithoutOverlap)
{
    auto fig                  = labelled_grid();
    fig->style().subplot_hgap = 0.0f;   // let the labels alone decide
    fig->style().subplot_vgap = 0.0f;
    fig->compute_layout();
    const auto& ax = fig->axes();
    for (int row = 0; row < 2; ++row)
    {
        const Axes&           l  = *ax[row * 2];
        const Axes&           r  = *ax[row * 2 + 1];
        const AxesDecorations dl = measure_decorations(l);
        const AxesDecorations dr = measure_decorations(r);
        EXPECT_LE(right(l.viewport()) + dl.right, r.viewport().x - dr.left + 0.5f);
    }
    for (int col = 0; col < 2; ++col)
    {
        const Axes&           t  = *ax[col];
        const Axes&           b  = *ax[2 + col];
        const AxesDecorations dt = measure_decorations(t);
        const AxesDecorations db = measure_decorations(b);
        EXPECT_LE(bottom(t.viewport()) + dt.bottom, b.viewport().y - db.top + 0.5f);
        EXPECT_GT(db.top, 0.0f);       // the title is counted
        EXPECT_GT(dt.bottom, 30.0f);   // tick labels + x label
    }
    // Every label stays inside the figure.
    const Axes& tl = *ax[0];
    EXPECT_GE(tl.viewport().x - measure_decorations(tl).left, -0.5f);
    EXPECT_GE(tl.viewport().y - measure_decorations(tl).top, -0.5f);
}

TEST(FigureLayout, ConstrainedGapsAreAtLeastTheStyleGaps)
{
    Figure fig({.width = 1000, .height = 800});
    for (int i = 1; i <= 4; ++i)
        fig.subplot(2, 2, i);   // no labels
    fig.style().subplot_hgap = 150.0f;
    fig.style().subplot_vgap = 140.0f;
    fig.compute_layout();
    EXPECT_NEAR(fig.axes()[1]->viewport().x - right(fig.axes()[0]->viewport()), 150.0f, 0.01f);
    EXPECT_NEAR(fig.axes()[2]->viewport().y - bottom(fig.axes()[0]->viewport()), 140.0f, 0.01f);
}

TEST(FigureLayout, ConstrainedVerticalGapIsSmallerThanTheOldFixedSpacing)
{
    // The old layout put margin_top + margin_bottom (100 px) between rows even
    // without titles; constrained layout only takes what the labels need.
    Figure fig({.width = 1000, .height = 800});
    fig.subplot(2, 1, 1).plot(X, Y);
    fig.subplot(2, 1, 2).plot(X, Y);
    fig.compute_layout();
    const float gap = fig.axes()[1]->viewport().y - bottom(fig.axes()[0]->viewport());
    EXPECT_LT(gap, 100.0f);
    EXPECT_GE(gap, fig.style().subplot_vgap - 0.01f);
}

TEST(FigureLayout, SpacingGrowthIsCappedOnTinyFigures)
{
    auto fig = labelled_grid(160, 120);
    fig->compute_layout();
    for (const auto& a : fig->axes())
    {
        EXPECT_GT(a->viewport().w, 0.0f);
        EXPECT_GT(a->viewport().h, 0.0f);
    }
}

// A stack of plots in too little height: the gaps between the plots give way,
// not the room of the x label below the last one.
TEST(FigureLayout, TheLabelsBelowAFullStackStayInTheFigure)
{
    Figure fig({.width = 1440, .height = 900});
    for (int i = 1; i <= 16; ++i)
        fig.subplot(16, 1, i).plot(X, Y);
    fig.share_x();
    fig.axes().back()->xlabel("time (s)");
    fig.compute_layout();
    const Rect last = fig.axes().back()->viewport();
    EXPECT_GE(900.0f - bottom(last), measure_decorations(*fig.axes().back()).bottom - 0.01f);
    EXPECT_GT(last.h, 15.0f);
    EXPECT_GT(fig.axes()[1]->viewport().y, bottom(fig.axes()[0]->viewport()));
}

TEST(FigureLayout, TightLayoutTurnsConstrainedLayoutOn)
{
    Figure fig;
    fig.style().constrained_layout = false;
    fig.tight_layout();
    EXPECT_TRUE(fig.style().constrained_layout);
}

// ─── Suptitle ───────────────────────────────────────────────────────────────

TEST(FigureLayout, SuptitleTakesABandAboveTheGrid)
{
    Figure fig({.width = 900, .height = 600});
    fig.subplot(1, 2, 1).plot(X, Y);
    fig.subplot(1, 2, 2).plot(X, Y);
    fig.compute_layout();
    const float top_without = fig.axes()[0]->viewport().y;
    EXPECT_FLOAT_EQ(fig.suptitle_rect().w, 0.0f);

    fig.suptitle("Overview");
    EXPECT_EQ(fig.suptitle(), "Overview");
    fig.compute_layout();
    const Rect  s = fig.suptitle_rect();
    const float b = suptitle_band_height(fig);
    EXPECT_GT(b, 20.0f);
    EXPECT_NEAR(fig.axes()[0]->viewport().y, top_without + b, 0.01f);
    // Centred over the grid, above the plots.
    EXPECT_NEAR(s.x + s.w * 0.5f,
                (fig.axes()[0]->viewport().x + right(fig.axes()[1]->viewport())) * 0.5f,
                40.0f);
    EXPECT_LT(s.y + s.h, fig.axes()[0]->viewport().y);
    EXPECT_GE(s.y, 0.0f);

    fig.suptitle("");
    fig.compute_layout();
    EXPECT_FLOAT_EQ(fig.suptitle_rect().w, 0.0f);
    EXPECT_NEAR(fig.axes()[0]->viewport().y, top_without, 0.01f);
}

// ─── Shared axes ────────────────────────────────────────────────────────────

TEST(SharedAxes, AutoscaleFitsTheWholeGroup)
{
    Axes a;
    Axes b;
    a.plot(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    b.plot(std::vector<float>{10.0f, 20.0f}, std::vector<float>{5.0f, 6.0f});
    a.sharex(b);
    EXPECT_TRUE(a.x_shared());
    EXPECT_TRUE(b.x_shared());
    EXPECT_FALSE(a.y_shared());
    EXPECT_DOUBLE_EQ(a.x_limits().min, b.x_limits().min);
    EXPECT_DOUBLE_EQ(a.x_limits().max, b.x_limits().max);
    EXPECT_LT(a.x_limits().min, 0.0);
    EXPECT_GT(a.x_limits().max, 20.0);
    // Y stays per-axes.
    EXPECT_LT(a.y_limits().max, 2.0);
    EXPECT_GT(b.y_limits().min, 4.0);
}

TEST(SharedAxes, LimitsPropagateAndAutoFitResetsAll)
{
    Axes a;
    Axes b;
    Axes c;
    a.plot(X, Y);
    b.plot(X, Y);
    c.plot(X, Y);
    b.sharey(a);
    c.sharey(a);
    b.ylim(-3.0, 3.0);
    EXPECT_DOUBLE_EQ(a.y_limits().min, -3.0);
    EXPECT_DOUBLE_EQ(c.y_limits().max, 3.0);
    c.auto_fit();
    EXPECT_GT(a.y_limits().max, 15.0);
    EXPECT_GT(b.y_limits().max, 15.0);
    a.clear_ylim();
    EXPECT_EQ(a.shared_y_axes().size(), 2u);
}

TEST(SharedAxes, JoiningMergesExplicitLimits)
{
    Axes a;
    Axes b;
    a.xlim(0.0, 5.0);
    b.xlim(3.0, 9.0);
    a.sharex(b);
    EXPECT_DOUBLE_EQ(a.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(a.x_limits().max, 9.0);
    EXPECT_DOUBLE_EQ(b.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(b.x_limits().max, 9.0);
}

TEST(SharedAxes, UnshareAndDestructionLeaveTheOthersConsistent)
{
    Axes a;
    Axes b;
    {
        Axes c;
        b.sharex(a);
        c.sharex(a);
        EXPECT_EQ(a.shared_x_axes().size(), 2u);
    }   // c destroyed: leaves the group
    EXPECT_EQ(a.shared_x_axes().size(), 1u);
    b.unshare_x();
    EXPECT_FALSE(a.x_shared());
    EXPECT_FALSE(b.x_shared());
    a.xlim(1.0, 2.0);
    EXPECT_NE(b.x_limits().min, 1.0);
}

TEST(SharedAxes, FigureShareModesGroupByRowAndColumn)
{
    Figure fig({.width = 900, .height = 700});
    fig.share_x(ShareAxes::Col);
    fig.share_y(ShareAxes::Row);
    for (int i = 1; i <= 4; ++i)
        fig.subplot(2, 2, i).plot(X, Y);   // axes created after the mode join too
    const auto& ax = fig.axes();
    EXPECT_EQ(ax[0]->shared_x_axes(), std::vector<Axes*>{ax[2].get()});
    EXPECT_EQ(ax[1]->shared_x_axes(), std::vector<Axes*>{ax[3].get()});
    EXPECT_EQ(ax[0]->shared_y_axes(), std::vector<Axes*>{ax[1].get()});
    EXPECT_EQ(ax[2]->shared_y_axes(), std::vector<Axes*>{ax[3].get()});

    ax[0]->xlim(-1.0, 1.0);
    EXPECT_DOUBLE_EQ(ax[2]->x_limits().max, 1.0);
    EXPECT_NE(ax[1]->x_limits().max, 1.0);

    fig.share_x(ShareAxes::All);
    EXPECT_EQ(ax[3]->shared_x_axes().size(), 3u);
    fig.share_x(ShareAxes::None);
    EXPECT_FALSE(ax[3]->x_shared());
}

TEST(SharedAxes, InnerTickLabelsAreHidden)
{
    Figure fig({.width = 900, .height = 700});
    for (int i = 1; i <= 4; ++i)
        fig.subplot(2, 2, i).plot(X, Y);
    fig.share_x(ShareAxes::All);
    fig.share_y(ShareAxes::All);
    fig.compute_layout();
    const auto& ax = fig.axes();
    EXPECT_FALSE(ax[0]->x_tick_labels_visible());   // top row
    EXPECT_FALSE(ax[1]->x_tick_labels_visible());
    EXPECT_TRUE(ax[2]->x_tick_labels_visible());   // bottom row
    EXPECT_TRUE(ax[3]->x_tick_labels_visible());
    EXPECT_TRUE(ax[0]->y_tick_labels_visible());   // left column
    EXPECT_FALSE(ax[1]->y_tick_labels_visible());
    EXPECT_TRUE(ax[2]->y_tick_labels_visible());
    EXPECT_FALSE(ax[3]->y_tick_labels_visible());

    // Hidden labels need no room: the shared grid packs tighter.
    const float vgap = ax[2]->viewport().y - bottom(ax[0]->viewport());
    fig.share_x(ShareAxes::None);
    fig.share_y(ShareAxes::None);
    fig.compute_layout();
    EXPECT_TRUE(ax[0]->x_tick_labels_visible());
    EXPECT_TRUE(ax[1]->y_tick_labels_visible());
    EXPECT_LE(vgap, ax[2]->viewport().y - bottom(ax[0]->viewport()) + 0.01f);
}

// The layout decides about the inner axes of a shared grid only.
TEST(SharedAxes, HiddenTickLabelsStayHidden)
{
    Figure fig({.width = 900, .height = 700});
    for (int i = 1; i <= 2; ++i)
        fig.subplot(2, 1, i).plot(X, Y);
    const auto& ax = fig.axes();
    ax[1]->set_tick_labels_visible(false, false);
    fig.compute_layout();
    EXPECT_FALSE(ax[1]->x_tick_labels_visible());
    EXPECT_FALSE(ax[1]->y_tick_labels_visible());

    ax[1]->set_tick_labels_visible(true, true);
    fig.share_x(ShareAxes::All);
    fig.compute_layout();
    EXPECT_FALSE(ax[0]->x_tick_labels_visible());
    EXPECT_TRUE(ax[0]->x_tick_labels_enabled());
    ax[0]->set_tick_labels_visible(false, true);
    fig.share_x(ShareAxes::None);
    fig.compute_layout();
    EXPECT_FALSE(ax[0]->x_tick_labels_visible());
    EXPECT_TRUE(ax[0]->y_tick_labels_visible());
}

// ─── Persistence and IPC ────────────────────────────────────────────────────

namespace
{

std::unique_ptr<Figure> layout_figure_fixture()
{
    auto fig = std::make_unique<Figure>(FigureConfig{.width = 640, .height = 480});
    for (int i = 1; i <= 4; ++i)
        fig->subplot(2, 2, i).plot(X, Y);
    fig->suptitle("Run 42");
    fig->share_x(ShareAxes::Col);
    fig->share_y(ShareAxes::All);
    auto& st              = fig->style();
    st.constrained_layout = false;
    st.subplot_hgap       = 33.0f;
    st.subplot_vgap       = 44.0f;
    st.margin_left        = 81.0f;
    return fig;
}

void expect_layout_restored(const Figure& fig, bool with_style)
{
    EXPECT_EQ(fig.suptitle(), "Run 42");
    EXPECT_EQ(fig.share_x(), ShareAxes::Col);
    EXPECT_EQ(fig.share_y(), ShareAxes::All);
    EXPECT_FALSE(fig.style().constrained_layout);
    ASSERT_EQ(fig.axes().size(), 4u);
    EXPECT_EQ(fig.axes()[0]->shared_x_axes(), std::vector<Axes*>{fig.axes()[2].get()});
    EXPECT_EQ(fig.axes()[0]->shared_y_axes().size(), 3u);
    if (with_style)
    {
        EXPECT_FLOAT_EQ(fig.style().subplot_hgap, 33.0f);
        EXPECT_FLOAT_EQ(fig.style().subplot_vgap, 44.0f);
        EXPECT_FLOAT_EQ(fig.style().margin_left, 81.0f);
    }
}

}   // namespace

TEST(SubplotLayoutPersistence, BinaryFigureFileRoundTrip)
{
    auto              fig  = layout_figure_fixture();
    const std::string path = temp_path("spectra_subplot_layout_fig.spectra");
    ASSERT_TRUE(FigureSerializer::save(path, *fig));
    Figure loaded({.width = 640, .height = 480});
    ASSERT_TRUE(FigureSerializer::load(path, loaded));
    expect_layout_restored(loaded, true);
    std::filesystem::remove(path);
}

TEST(SubplotLayoutPersistence, WorkspaceJsonRoundTrip)
{
    auto                 fig = layout_figure_fixture();
    std::vector<Figure*> figs{fig.get()};
    const auto           data = Workspace::capture(figs, 0, "night", true, 320.0f, false);
    const std::string    path = temp_path("spectra_subplot_layout_ws.spectra");
    ASSERT_TRUE(Workspace::save(path, data));
    WorkspaceData loaded;
    ASSERT_TRUE(Workspace::load(path, loaded));
    ASSERT_EQ(loaded.figures.size(), 1u);
    EXPECT_TRUE(loaded.figures[0].has_layout);

    Figure fresh({.width = 640, .height = 480});
    for (int i = 1; i <= 4; ++i)
        fresh.subplot(2, 2, i).plot(X, Y);
    std::vector<Figure*> targets{&fresh};
    ASSERT_TRUE(Workspace::apply(loaded, targets));
    expect_layout_restored(fresh, true);
    std::filesystem::remove(path);
}

TEST(SubplotLayoutTransport, SnapshotRebuildsTheModelFigure)
{
    auto       fig = layout_figure_fixture();
    const auto doc = doc::capture_document(*fig);
    Figure     dst;
    ASSERT_TRUE(doc::apply_document(doc, dst));
    expect_layout_restored(dst, false);
}

TEST(SubplotLayoutTransport, LayoutChangesUpdateTheDaemonModel)
{
    daemon::FigureStore model;
    const auto          fid = model.create_figure("f");
    model.add_axes(fid);

    ASSERT_TRUE(test::set_figure_suptitle(model, fid, "Hello"));
    ASSERT_TRUE(test::set_figure_layout(model, fid, false, ShareAxes::Row, ShareAxes::Col));

    const auto snap = model.snapshot();
    ASSERT_EQ(snap.figures.size(), 1u);
    const Figure* live = model.live_figure(fid);
    ASSERT_NE(live, nullptr);
    EXPECT_EQ(live->suptitle(), "Hello");
    EXPECT_FALSE(live->style().constrained_layout);
    EXPECT_EQ(live->share_x(), ShareAxes::Row);
    EXPECT_EQ(live->share_y(), ShareAxes::Col);

    EXPECT_EQ(ipc::share_axes_from_wire(99), ShareAxes::None);
    EXPECT_EQ(ipc::share_axes_from_wire(-1), ShareAxes::None);
}

TEST(SubplotLayoutTransport, DaemonLimitUpdatesReachSharePeers)
{
    daemon::FigureStore model;
    const auto          fid = model.create_figure("f");
    for (int i = 0; i < 4; ++i)
        model.add_axes(fid);
    model.set_grid(fid, 2, 2);
    model.set_axis_limits(fid, 0, 0.0, 10.0, 0.0, 1.0);
    model.set_axis_limits(fid, 2, -5.0, 4.0, 0.0, 1.0);
    // Linking merges the column's limits, like Axes::sharex() in the window.
    ASSERT_TRUE(test::set_figure_layout(model, fid, true, ShareAxes::Col, ShareAxes::None));
    {
        const Figure* live = model.live_figure(fid);
        ASSERT_NE(live, nullptr);
        EXPECT_DOUBLE_EQ(live->axes()[0]->x_limits().min, -5.0);
        EXPECT_DOUBLE_EQ(live->axes()[2]->x_limits().max, 10.0);
    }

    // set_xlim(2, 3) on one shared axes (as the Python "xlim" property does).
    model.set_axis_limits(fid, 0, 2.0, 3.0, 0.0, 1.0);
    const Figure* live = model.live_figure(fid);
    ASSERT_NE(live, nullptr);
    EXPECT_DOUBLE_EQ(live->axes()[2]->x_limits().min, 2.0);
    EXPECT_DOUBLE_EQ(live->axes()[2]->x_limits().max, 3.0);
    EXPECT_NE(live->axes()[1]->x_limits().max, 3.0);   // other column untouched

    // A window reporting a pan through a diff op updates the peers too.
    ipc::DiffOp op;
    op.type       = ipc::DiffOp::Type::SET_AXIS_LIMITS;
    op.figure_id  = fid;
    op.axes_index = 2;
    op.f1         = 4.0;
    op.f2         = 6.0;
    op.f3         = 0.0;
    op.f4         = 1.0;
    ASSERT_TRUE(model.apply_diff_op(op));
    live = model.live_figure(fid);
    ASSERT_NE(live, nullptr);
    EXPECT_DOUBLE_EQ(live->axes()[0]->x_limits().min, 4.0);

    // Both axes of the column see the same limits.
    EXPECT_DOUBLE_EQ(live->axes()[0]->x_limits().max, 6.0);
    EXPECT_DOUBLE_EQ(live->axes()[2]->x_limits().max, 6.0);
}

namespace
{

// Workspace data captured from a figure with its own limits per axes and the
// given share modes.
WorkspaceData capture_with_limits(ShareAxes sx, ShareAxes sy)
{
    Figure fig({.width = 640, .height = 480});
    for (int i = 1; i <= 4; ++i)
    {
        auto& ax = fig.subplot(2, 2, i);
        ax.xlim(i, 10.0 * i);
        ax.ylim(-i, i);
    }
    fig.share_x(sx);
    fig.share_y(sy);
    std::vector<Figure*> figs{&fig};
    return Workspace::capture(figs, 0, "night", true, 320.0f, false);
}

}   // namespace

TEST(SubplotLayoutPersistence, ApplyingAnUnsharedWorkspaceDetachesOldGroups)
{
    const WorkspaceData data = capture_with_limits(ShareAxes::None, ShareAxes::None);

    Figure fig({.width = 640, .height = 480});
    for (int i = 1; i <= 4; ++i)
        fig.subplot(2, 2, i).plot(X, Y);
    fig.share_x(ShareAxes::All);
    fig.share_y(ShareAxes::All);
    std::vector<Figure*> targets{&fig};
    ASSERT_TRUE(Workspace::apply(data, targets));

    EXPECT_EQ(fig.share_x(), ShareAxes::None);
    for (int i = 0; i < 4; ++i)
    {
        const Axes& ax = *fig.axes()[static_cast<size_t>(i)];
        EXPECT_FALSE(ax.x_shared());
        EXPECT_DOUBLE_EQ(ax.x_limits().min, i + 1.0) << i;
        EXPECT_DOUBLE_EQ(ax.x_limits().max, 10.0 * (i + 1)) << i;
        EXPECT_DOUBLE_EQ(ax.y_limits().min, -(i + 1.0)) << i;
    }
}

TEST(SubplotLayoutPersistence, ApplyingSwitchesBetweenRowAndColumnSharing)
{
    // Saved with columns shared: each column has one x range.
    WorkspaceData data = capture_with_limits(ShareAxes::Col, ShareAxes::None);

    Figure fig({.width = 640, .height = 480});
    for (int i = 1; i <= 4; ++i)
        fig.subplot(2, 2, i).plot(X, Y);
    fig.share_x(ShareAxes::Row);   // currently rows shared
    std::vector<Figure*> targets{&fig};
    ASSERT_TRUE(Workspace::apply(data, targets));

    const auto& ax = fig.axes();
    EXPECT_EQ(fig.share_x(), ShareAxes::Col);
    EXPECT_EQ(ax[0]->shared_x_axes(), std::vector<Axes*>{ax[2].get()});
    // Column limits come from the file (union of the column), not from the
    // last axes restored while the row groups were still linked.
    EXPECT_DOUBLE_EQ(ax[0]->x_limits().min, data.figures[0].axes[0].x_min);
    EXPECT_DOUBLE_EQ(ax[1]->x_limits().max, data.figures[0].axes[1].x_max);
    EXPECT_NE(ax[0]->x_limits().max, ax[1]->x_limits().max);
}

// Rows that share their x axis hide the inner tick labels, but the gaps kept the
// room for them: five plots did not fit a 900 px window.
TEST(FigureLayout, RowsWithoutTickLabelsStandCloserSoFivePlotsFitAWindow)
{
    Figure fig({.width = 1400, .height = 792});
    for (int i = 1; i <= 5; ++i)
    {
        auto& ax = fig.subplot(5, 1, i);
        ax.plot(X, Y);
        ax.ylabel("channel");
        if (i > 1)
            ax.sharex(*fig.axes()[0]);
    }
    fig.axes()[4]->xlabel("time_s");
    const Rect    window{0.0f, 0.0f, 1400.0f, 792.0f};
    const Margins outer{60.0f, 32.0f, 60.0f, 40.0f};
    EXPECT_FLOAT_EQ(layout_figure(fig, window, outer, min_row_height(fig.style(), 1.0f)), 792.0f);
    for (int i = 0; i < 4; ++i)
    {
        const float gap = fig.axes()[i + 1]->viewport().y - bottom(fig.axes()[i]->viewport());
        EXPECT_LT(gap, 30.0f) << i;
        EXPECT_GE(gap, 10.0f) << i;
    }

    // Values that were set are kept.
    fig.style().subplot_vgap       = 60.0f;
    fig.style().min_subplot_height = 160.0f;
    EXPECT_GT(layout_figure(fig, window, outer, min_row_height(fig.style(), 1.0f)), 800.0f);
    EXPECT_NEAR(fig.axes()[1]->viewport().y - bottom(fig.axes()[0]->viewport()), 60.0f, 0.01f);
}

// ─── Divider lines ──────────────────────────────────────────────────────────

TEST(GridDividers, LieBetweenTheLabelsOfNeighbouringSubplots)
{
    auto fig = labelled_grid();
    fig->subplot(2, 2, 2).twinx().ylabel("right");
    // A page that scrolled by 80 px.
    layout_figure(*fig, Rect{40.0f, -80.0f, 1000.0f, 700.0f}, Margins{});
    const GridDividers lines = grid_dividers(*fig);
    ASSERT_EQ(lines.rows.size(), 1u);
    ASSERT_EQ(lines.cols.size(), 1u);
    for (int i = 0; i < 4; ++i)
    {
        const Axes&           ax = *fig->axes()[i];
        const AxesDecorations d  = measure_decorations(ax);
        const Rect            vp = ax.viewport();
        if (i < 2)
        {
            EXPECT_GE(lines.rows[0], bottom(vp) + d.bottom) << i;
        }
        else
        {
            EXPECT_LE(lines.rows[0], vp.y - d.top) << i;
        }
        if (i % 2 == 0)
        {
            EXPECT_GE(lines.cols[0], right(vp) + d.right) << i;
        }
        else
        {
            EXPECT_LE(lines.cols[0], vp.x - d.left) << i;
        }
    }

    // No free room, no line through the labels.
    fig->style().constrained_layout = false;
    fig->style().subplot_vgap       = 10.0f;
    fig->compute_layout();
    EXPECT_TRUE(grid_dividers(*fig).rows.empty());
}
