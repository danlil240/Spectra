// Undo behaviour of the view commands (make_view_commands): each command run
// adds exactly one undo step (unless it changes nothing), and undo / redo put
// the view back and forth.  Driven through CommandDescriptor::action().

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/axes3d.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <algorithm>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/time_zone.hpp"
#include "ui/app/commands/command_context.hpp"
#include "ui/app/commands/command_descriptor.hpp"
#include "ui/app/commands/command_groups.hpp"
#include "ui/app/window_ui_context.hpp"
#include "ui/commands/undoable_property.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/figures/figure_manager.hpp"
#include "ui/figures/figure_registry.hpp"

using namespace spectra;

#ifdef SPECTRA_USE_IMGUI
namespace
{

class ViewCommandsUndo : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui_.fig_mgr_owned = std::make_unique<FigureManager>(registry_);
        ui_.fig_mgr       = ui_.fig_mgr_owned.get();
        ui_.input_handler.set_undo_manager(&ui_.undo_mgr);   // as in a window
        CommandContext ctx{ui_, registry_, &active_fig_, &active_id_};
        commands_ = make_view_commands(ctx);
        for (CommandDescriptor& c : make_axes_style_commands(ctx))
            commands_.push_back(std::move(c));
    }

    const CommandDescriptor* find(const std::string& id) const
    {
        auto it = std::find_if(commands_.begin(),
                               commands_.end(),
                               [&](const CommandDescriptor& c) { return c.id == id; });
        return it == commands_.end() ? nullptr : &*it;
    }

    void run(const std::string& id)
    {
        const CommandDescriptor* c = find(id);
        ASSERT_NE(c, nullptr) << id;
        c->action();
    }

    // Registers @p f in the registry and the figure manager, and makes it the
    // active figure the commands read (through the fixture's pointer).
    Figure& add(std::unique_ptr<Figure> f)
    {
        const FigureId id = registry_.register_figure(std::move(f));
        ui_.fig_mgr->add_figure(id, FigureState{});
        ui_.fig_mgr->state(id).set_model(registry_.get(id));
        active_fig_ = registry_.get(id);
        active_id_  = id;
        return *active_fig_;
    }

    // A 3D figure with three scattered points, auto-fit, as the active figure.
    Axes3D& add_fig3d()
    {
        auto        f   = std::make_unique<Figure>(FigureConfig{900, 700});
        auto&       ax  = f->subplot3d(1, 1, 1);
        const float x[] = {0.0f, 1.0f, 2.0f};
        const float y[] = {0.0f, 2.0f, 1.0f};
        const float z[] = {0.0f, 1.0f, 3.0f};
        ax.scatter3d(std::span(x), std::span(y), std::span(z));
        ax.auto_fit();
        add(std::move(f));
        return ax;
    }

    WindowUIContext                ui_;
    FigureRegistry                 registry_;
    Figure*                        active_fig_ = nullptr;
    FigureId                       active_id_  = INVALID_FIGURE_ID;
    std::vector<CommandDescriptor> commands_;
};

}   // namespace

// The three 3D view toggles each push one undo step: undo restores the
// property, redo re-applies the change.
TEST_F(ViewCommandsUndo, ThreeDGridBorderAndAspectUndoAndRedo)
{
    Axes3D& ax = add_fig3d();

    // redo() puts the step back on the undo stack, so each command's "+1
    // step" is checked against the depth just before it runs.
    const size_t steps0 = ui_.undo_mgr.undo_count();
    const auto   grid0  = ax.grid_planes();
    run("view.toggle_grid");
    EXPECT_NE(ax.grid_planes(), grid0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), steps0 + 1);
    ui_.undo_mgr.undo();
    EXPECT_EQ(ax.grid_planes(), grid0);
    ui_.undo_mgr.redo();
    EXPECT_NE(ax.grid_planes(), grid0);

    const size_t steps1 = ui_.undo_mgr.undo_count();
    const bool   box0   = ax.show_bounding_box();
    run("view.toggle_border");
    EXPECT_EQ(ax.show_bounding_box(), !box0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), steps1 + 1);
    ui_.undo_mgr.undo();
    EXPECT_EQ(ax.show_bounding_box(), box0);
    ui_.undo_mgr.redo();
    EXPECT_EQ(ax.show_bounding_box(), !box0);

    const size_t steps2  = ui_.undo_mgr.undo_count();
    const bool   aspect0 = ax.equal_aspect();
    run("view.3d_equal_aspect");
    EXPECT_EQ(ax.equal_aspect(), !aspect0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), steps2 + 1);
    ui_.undo_mgr.undo();
    EXPECT_EQ(ax.equal_aspect(), aspect0);
    ui_.undo_mgr.redo();
    EXPECT_EQ(ax.equal_aspect(), !aspect0);
}

// With the input target on a 3D axes, equal-aspect acts on it and on its
// owner figure; when the active figure does not own it, the change happens
// with no undo step.
TEST_F(ViewCommandsUndo, EqualAspectFallsBackToTheActiveFigure)
{
    Axes3D& ax3d = add_fig3d();
    ui_.input_handler.set_active_axes_base(&ax3d);
    ui_.input_handler.set_figure(nullptr);

    const bool aspect0 = ax3d.equal_aspect();
    run("view.3d_equal_aspect");
    EXPECT_EQ(ax3d.equal_aspect(), !aspect0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);
    ui_.undo_mgr.undo();
    EXPECT_EQ(ax3d.equal_aspect(), aspect0);

    // A 2D figure becomes the active one; the 3D axes stay the input target.
    auto f2 = std::make_unique<Figure>(FigureConfig{900, 700});
    f2->subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    add(std::move(f2));
    run("view.3d_equal_aspect");
    EXPECT_EQ(ax3d.equal_aspect(), !aspect0);   // toggles ...
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 0u);   // ... with no undo step
}

// view.home turns the 3D camera back to the home camera in one undo step.
TEST_F(ViewCommandsUndo, HomeRestoresTheHomeCamera)
{
    Axes3D& ax = add_fig3d();
    ui_.fig_mgr->active_state().set_home_camera(&ax, ax.camera());

    const float az_home = ax.camera().azimuth;
    const float el_home = ax.camera().elevation;
    ax.camera().azimuth += 40.0f;
    ax.camera().elevation += 10.0f;
    ax.camera().update_position_from_orbit();
    const float az_moved = ax.camera().azimuth;
    const float el_moved = ax.camera().elevation;

    run("view.home");
    EXPECT_NEAR(ax.camera().azimuth, az_home, 1e-3);
    EXPECT_NEAR(ax.camera().elevation, el_home, 1e-3);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);
    ui_.undo_mgr.undo();
    EXPECT_NEAR(ax.camera().azimuth, az_moved, 1e-3);
    EXPECT_NEAR(ax.camera().elevation, el_moved, 1e-3);
    ui_.undo_mgr.redo();
    EXPECT_NEAR(ax.camera().azimuth, az_home, 1e-3);
    EXPECT_NEAR(ax.camera().elevation, el_home, 1e-3);
}

// view.reset refits the 3D axes; undo restores the explicit limits exactly,
// redo gives back the fitted view.
TEST_F(ViewCommandsUndo, ResetViewFits3DAndUndoes)
{
    Axes3D& ax = add_fig3d();
    ax.xlim(-100.0, 100.0);
    ax.ylim(-100.0, 100.0);
    ax.zlim(-100.0, 100.0);

    run("view.reset");
    EXPECT_NE(ax.x_limits().min, -100.0);
    EXPECT_NE(ax.x_limits().max, 100.0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);
    const AxisLimits fitted = ax.x_limits();
    ui_.undo_mgr.undo();
    EXPECT_DOUBLE_EQ(ax.x_limits().min, -100.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 100.0);
    ui_.undo_mgr.redo();
    EXPECT_DOUBLE_EQ(ax.x_limits().min, fitted.min);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, fitted.max);
}

// A figure already fitted gives view.reset / undoable_reset_view nothing to
// push: no undo step.
TEST_F(ViewCommandsUndo, ResetViewOfAFittedFigurePushesNothing)
{
    add_fig3d();   // auto_fit() in the helper
    run("view.reset");
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 0u);

    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    ax.line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    UndoManager mgr;
    undoable_reset_view(&mgr, fig);
    EXPECT_EQ(mgr.undo_count(), 0u);
}

// The datetime toggle is one undo step restoring every series' x_offset, the
// limits, the origin and the flag; once the figure is gone it does nothing.
TEST_F(ViewCommandsUndo, DateTimeToggleUndoRestoresTheSeriesOffset)
{
    auto       f    = std::make_unique<Figure>(FigureConfig{900, 700});
    Axes&      ax   = f->subplot(1, 1, 1);
    const auto data = parse_csv_text(
        "date,v\n2024-01-02T09:30:00,1\n2024-01-02T09:30:10,2\n2024-01-02T09:30:20,3\n");
    LineSeries* line = plot_csv_column(ax, data, "f.csv", 0, 1);
    ASSERT_NE(line, nullptr);
    ASSERT_TRUE(ax.xaxis_datetime());
    add(std::move(f));

    const double     off0    = line->x_offset();
    const AxisLimits lim0    = ax.x_limits();
    const bool       dt0     = ax.xaxis_datetime();
    const double     origin0 = ax.xaxis_time_origin();

    run("axes.toggle_x_datetime");
    EXPECT_FALSE(ax.xaxis_datetime());
    EXPECT_NE(line->x_offset(), off0);   // the data really moved
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);
    const double     off1    = line->x_offset();
    const AxisLimits lim1    = ax.x_limits();
    const bool       dt1     = ax.xaxis_datetime();
    const double     origin1 = ax.xaxis_time_origin();

    ui_.undo_mgr.undo();
    EXPECT_DOUBLE_EQ(line->x_offset(), off0);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, lim0.min);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, lim0.max);
    EXPECT_EQ(ax.xaxis_datetime(), dt0);
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), origin0);

    ui_.undo_mgr.redo();
    EXPECT_DOUBLE_EQ(line->x_offset(), off1);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, lim1.min);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, lim1.max);
    EXPECT_EQ(ax.xaxis_datetime(), dt1);
    EXPECT_DOUBLE_EQ(ax.xaxis_time_origin(), origin1);

    // The step looks the figure up by ID: once it is gone it does nothing.
    ui_.fig_mgr->remove_figure(active_id_);
    registry_.unregister_figure(active_id_);
    active_fig_ = nullptr;
    ui_.undo_mgr.undo();   // must not crash
}

// Numbers that are Unix times get the default time zone with the date axis, and the
// undo takes both back.  The zone itself is one step too.
TEST_F(ViewCommandsUndo, DateTimeToggleGivesUnixTimesAZone)
{
    auto  f  = std::make_unique<Figure>(FigureConfig{900, 700});
    Axes& ax = f->subplot(1, 1, 1);
    ax.line(std::vector<double>{1766750000.0, 1766750060.0}, std::vector<double>{1.0, 2.0});
    Figure& fig = add(std::move(f));
    set_default_time_zone("+02:00");
    run("axes.toggle_x_datetime");
    set_default_time_zone("UTC");
    EXPECT_TRUE(ax.xaxis_datetime());
    EXPECT_EQ(fig.time_zone(), "+02:00");
    ui_.undo_mgr.undo();
    EXPECT_FALSE(ax.xaxis_datetime());
    EXPECT_EQ(fig.time_zone(), "");
    ui_.undo_mgr.redo();
    EXPECT_EQ(fig.time_zone(), "+02:00");

    run("axes.time_zone_utc");
    EXPECT_EQ(fig.time_zone(), "UTC");
    run("axes.time_zone_data");
    EXPECT_EQ(fig.time_zone(), "");
    ui_.undo_mgr.undo();
    ui_.undo_mgr.undo();
    EXPECT_EQ(fig.time_zone(), "+02:00");
}

// figure.add_subplot_below / _right each add one subplot in one undo step:
// undo removes the new axes, redo adds it back.  ("right" widens the grid,
// so axes() keeps null slots: count the live ones.)
TEST_F(ViewCommandsUndo, AddSubplotIsOneUndoStep)
{
    auto f = std::make_unique<Figure>(FigureConfig{900, 700});
    f->subplot(1, 1, 1).line(std::vector<float>{0.0f, 1.0f}, std::vector<float>{0.0f, 1.0f});
    Figure& fig       = add(std::move(f));
    auto    live_axes = [&fig]()
    {
        size_t n = 0;
        for (const auto& a : fig.axes())
            if (a)
                ++n;
        return n;
    };
    ASSERT_EQ(live_axes(), 1u);

    run("figure.add_subplot_below");
    EXPECT_EQ(live_axes(), 2u);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);
    ui_.undo_mgr.undo();
    EXPECT_EQ(live_axes(), 1u);
    ui_.undo_mgr.redo();
    EXPECT_EQ(live_axes(), 2u);

    run("figure.add_subplot_right");
    EXPECT_EQ(live_axes(), 3u);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 2u);
    ui_.undo_mgr.undo();
    EXPECT_EQ(live_axes(), 2u);
    ui_.undo_mgr.redo();
    EXPECT_EQ(live_axes(), 3u);
}

// QA S7-33: a subplot added to linked ones stayed out of the link, at 0..1.
TEST_F(ViewCommandsUndo, AddedSubplotJoinsTheLinkOfTheOthers)
{
    auto               f = std::make_unique<Figure>(FigureConfig{900, 700});
    std::vector<Axes*> plots;
    for (int i = 1; i <= 2; ++i)
    {
        plots.push_back(&f->subplot(2, 1, i));
        plots.back()->line(std::vector<float>{0.0f, 5.0f}, std::vector<float>{0.0f, 1.0f});
    }
    Figure& fig = add(std::move(f));
    run("figure.add_subplot_below");
    EXPECT_TRUE(ui_.axis_link_mgr.groups().empty());   // nothing was linked

    ui_.undo_mgr.undo();
    link_axes_synced(ui_.axis_link_mgr, plots, LinkAxis::X, plots[0]);
    plots[0]->xlim(1.0, 3.0);
    plots[1]->xlim(1.0, 3.0);
    run("figure.add_subplot_below");
    Axes* made = fig.axes_mut().back().get();
    ASSERT_NE(made, nullptr);
    EXPECT_TRUE(axes_all_linked(ui_.axis_link_mgr, {plots[0], plots[1], made}, LinkAxis::X));
    EXPECT_EQ(ui_.axis_link_mgr.groups().size(), 1u);
    EXPECT_DOUBLE_EQ(made->x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(made->x_limits().max, 3.0);
    EXPECT_EQ(ui_.undo_mgr.undo_count(), 1u);

    // Redo makes the plot again, and it is linked again.
    ASSERT_TRUE(ui_.undo_mgr.undo());
    ui_.axis_link_mgr.join_returned();
    ASSERT_EQ(fig.axes().size(), 2u);
    EXPECT_TRUE(axes_all_linked(ui_.axis_link_mgr, {plots[0], plots[1]}, LinkAxis::X));
    ASSERT_TRUE(ui_.undo_mgr.redo());
    ui_.axis_link_mgr.join_returned();   // as at the end of a frame
    ASSERT_EQ(fig.axes().size(), 3u);
    made = fig.axes_mut().back().get();
    EXPECT_TRUE(axes_all_linked(ui_.axis_link_mgr, {plots[0], plots[1], made}, LinkAxis::X));
    EXPECT_DOUBLE_EQ(made->x_limits().min, 1.0);
}

// Axes > Log Scale is for the plot that was clicked last, as the entries around
// it are, and its check mark is that plot's: on the menu the pointer hovers none.
TEST_F(ViewCommandsUndo, LogScaleIsForTheClickedPlot)
{
    auto f = std::make_unique<Figure>(FigureConfig{900, 700});
    for (int i = 1; i <= 2; ++i)
    {
        Axes& ax = f->subplot(2, 1, i);
        ax.line(std::vector<float>{1.0f, 2.0f}, std::vector<float>{1.0f, 2.0f});
        ax.set_viewport(Rect{100.0f, i == 1 ? 50.0f : 400.0f, 700.0f, 250.0f});
    }
    Figure& fig = add(std::move(f));
    ui_.input_handler.set_figure(&fig);
    ui_.input_handler.on_mouse_button(0, 1, 0, 400.0, 500.0);
    ui_.input_handler.on_mouse_button(0, 0, 0, 400.0, 500.0);
    ui_.input_handler.on_mouse_move(20.0, 5.0);
    ASSERT_EQ(ui_.input_handler.active_axes(), nullptr);

    const CommandDescriptor* log = find("axes.toggle_y_log");
    ASSERT_NE(log, nullptr);
    ASSERT_TRUE(log->checked);
    EXPECT_FALSE(log->checked());
    log->action();
    EXPECT_EQ(fig.axes()[0]->yscale(), ScaleType::Linear);
    EXPECT_EQ(fig.axes()[1]->yscale(), ScaleType::Log10);
    EXPECT_TRUE(log->checked());
}

#else
TEST(ViewCommandsUndo, NeedsImGui)
{
    GTEST_SKIP();
}
#endif