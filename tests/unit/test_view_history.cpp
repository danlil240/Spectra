// View history (Back / Forward) and single-axis navigation: the history
// model, wheel modifiers, axis gutters, thin box zoom, horizontal wheel pan,
// and how view changes interact with the undo stack and linked axes.

#include <cmath>

#include <chrono>
#include <functional>
#include <limits>
#include <gtest/gtest.h>
#include <thread>
#include <memory>
#include <vector>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series_image.hpp>
#include <spectra/series_states.hpp>

#include "core/state_strips.hpp"
#include "draw/axes_frame.hpp"
#include "ui/animation/animation_controller.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/axis_link.hpp"
#include "ui/input/gesture_recognizer.hpp"
#include "ui/input/input.hpp"
#include "ui/input/view_history.hpp"
#include "ui/input/view_nav.hpp"
#include "ui/viewmodel/figure_view_model.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <spectra/figure_registry.hpp>

    #include "render/backend.hpp"
    #include "render/renderer.hpp"
    #include "ui/app/session_runtime.hpp"
    #include "ui/app/window_ui_context.hpp"
    #include "ui/app/window_ui_context_builder.hpp"
    #include "ui/commands/command_registry.hpp"
    #include "ui/commands/shortcut_manager.hpp"
    #include "ui/imgui/imgui_integration.hpp"
    #include "ui/overlay/toast_queue.hpp"
    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;
using namespace std::chrono_literals;

namespace
{
constexpr int kPress   = 1;
constexpr int kRelease = 0;
constexpr int kLeft    = 0;
constexpr int kMiddle  = 2;
constexpr int kBack    = 3;   // mouse button 4
constexpr int kForward = 4;   // mouse button 5
constexpr int kShift   = 0x0001;
constexpr int kCtrl    = 0x0002;
constexpr int kAlt     = 0x0004;
constexpr int kKeyEsc  = 256;

ViewState one(Axes* ax, double x0, double x1, double y0 = 0.0, double y1 = 1.0)
{
    return {{ax, {x0, x1}, {y0, y1}}};
}
}   // namespace

// ─── ViewHistory model ──────────────────────────────────────────────────────

TEST(ViewHistory, PushBackForwardWalkTheStates)
{
    auto        owned = std::make_unique<Axes>();
    Axes*       ax    = owned.get();
    ViewHistory h;
    EXPECT_FALSE(h.can_back());
    EXPECT_FALSE(h.can_forward());
    EXPECT_EQ(h.back(), nullptr);

    ASSERT_TRUE(h.push("a", one(ax, 0, 10), one(ax, 2, 8)).entry);
    ASSERT_TRUE(h.push("b", one(ax, 2, 8), one(ax, 3, 5)).entry);
    EXPECT_EQ(h.size(), 2u);
    EXPECT_EQ(h.back_label(), "b");

    const ViewState* s = h.back();
    ASSERT_NE(s, nullptr);
    EXPECT_DOUBLE_EQ(s->front().x.min, 2.0);
    s = h.back();
    ASSERT_NE(s, nullptr);
    EXPECT_DOUBLE_EQ(s->front().x.min, 0.0);
    EXPECT_EQ(h.back(), nullptr);
    EXPECT_EQ(h.forward_label(), "a");

    s = h.forward();
    ASSERT_NE(s, nullptr);
    EXPECT_DOUBLE_EQ(s->front().x.max, 8.0);
    s = h.forward();
    ASSERT_NE(s, nullptr);
    EXPECT_DOUBLE_EQ(s->front().x.max, 5.0);
    EXPECT_EQ(h.forward(), nullptr);
}

TEST(ViewHistory, NewChangeDropsForwardEntries)
{
    auto        owned = std::make_unique<Axes>();
    Axes*       ax    = owned.get();
    ViewHistory h;
    h.push("a", one(ax, 0, 10), one(ax, 2, 8));
    h.push("b", one(ax, 2, 8), one(ax, 3, 5));
    h.back();
    h.push("c", one(ax, 2, 8), one(ax, 1, 9));
    EXPECT_EQ(h.size(), 2u);
    EXPECT_FALSE(h.can_forward());
    EXPECT_EQ(h.back_label(), "c");
}

TEST(ViewHistory, UnchangedViewIsNotRecorded)
{
    auto        owned = std::make_unique<Axes>();
    Axes*       ax    = owned.get();
    ViewHistory h;
    EXPECT_FALSE(h.push("noop", one(ax, 0, 10), one(ax, 0, 10)).entry);
    EXPECT_EQ(h.size(), 0u);
}

TEST(ViewHistory, CoalescesABurstWithinTheWindow)
{
    auto                                 owned = std::make_unique<Axes>();
    Axes*                                ax    = owned.get();
    ViewHistory                          h;
    const ViewHistory::Clock::time_point t0{};
    auto r1 = h.push("Zoom", one(ax, 0, 10), one(ax, 1, 9), "wheel", 600ms, t0 + 1s);
    auto r2 = h.push("Zoom", one(ax, 1, 9), one(ax, 2, 8), "wheel", 600ms, t0 + 1s + 100ms);
    auto r3 = h.push("Zoom", one(ax, 2, 8), one(ax, 3, 7), "wheel", 600ms, t0 + 1s + 600ms);
    EXPECT_FALSE(r1.coalesced);
    EXPECT_TRUE(r2.coalesced);
    EXPECT_TRUE(r3.coalesced);   // 500 ms after the previous step
    EXPECT_EQ(r1.entry, r3.entry);
    ASSERT_EQ(h.size(), 1u);
    EXPECT_DOUBLE_EQ(r1.entry->before.front().x.min, 0.0);
    EXPECT_DOUBLE_EQ(r1.entry->after.front().x.min, 3.0);

    // A pause longer than the window starts a new entry, as does a new key.
    auto r4 = h.push("Zoom", one(ax, 3, 7), one(ax, 4, 6), "wheel", 600ms, t0 + 3s);
    EXPECT_FALSE(r4.coalesced);
    auto r5 = h.push("Zoom", one(ax, 4, 6), one(ax, 4, 5), "other", 600ms, t0 + 3s);
    EXPECT_FALSE(r5.coalesced);
    EXPECT_EQ(h.size(), 3u);

    // No coalescing after stepping back: the burst is over.
    h.back();
    auto r6 = h.push("Zoom", one(ax, 4, 6), one(ax, 5, 6), "other", 600ms, t0 + 3s);
    EXPECT_FALSE(r6.coalesced);
}

TEST(ViewHistory, ZeroWindowCoalescesWhileTheKeyMatches)
{
    auto                                 owned = std::make_unique<Axes>();
    Axes*                                ax    = owned.get();
    ViewHistory                          h;
    const ViewHistory::Clock::time_point t0{};
    h.push("Edit", one(ax, 0, 10), one(ax, 0, 11), "edit:1", {}, t0);
    auto r = h.push("Edit", one(ax, 0, 11), one(ax, 0, 12), "edit:1", {}, t0 + 1h);
    EXPECT_TRUE(r.coalesced);
    EXPECT_EQ(h.size(), 1u);
    EXPECT_DOUBLE_EQ(r.entry->after.front().x.max, 12.0);
}

TEST(ViewHistory, CapsTheNumberOfEntries)
{
    auto        owned = std::make_unique<Axes>();
    Axes*       ax    = owned.get();
    ViewHistory h;
    for (int i = 0; i < 150; ++i)
        h.push("p", one(ax, i, i + 10.0), one(ax, i + 1.0, i + 11.0));
    EXPECT_EQ(h.size(), ViewHistory::MAX_ENTRIES);
    EXPECT_EQ(h.cursor(), ViewHistory::MAX_ENTRIES);
}

TEST(ViewHistory, UndoAndRedoKeepTheCursorInStep)
{
    auto        owned = std::make_unique<Axes>();
    Axes*       ax    = owned.get();
    ViewHistory h;
    auto        a = h.push("a", one(ax, 0, 10), one(ax, 2, 8)).entry;
    auto        b = h.push("b", one(ax, 2, 8), one(ax, 3, 5)).entry;
    EXPECT_DOUBLE_EQ(h.undo_entry(b).front().x.min, 2.0);
    EXPECT_EQ(h.cursor(), 1u);
    EXPECT_DOUBLE_EQ(h.undo_entry(a).front().x.min, 0.0);
    EXPECT_EQ(h.cursor(), 0u);
    EXPECT_DOUBLE_EQ(h.redo_entry(a).front().x.min, 2.0);
    EXPECT_EQ(h.cursor(), 1u);
    // Not adjacent: state returned, cursor untouched.
    EXPECT_DOUBLE_EQ(h.undo_entry(b).front().x.min, 2.0);
    EXPECT_EQ(h.cursor(), 1u);
}

TEST(ViewHistory, ApplySkipsAxesNoLongerInTheFigure)
{
    Figure fig(FigureConfig{400, 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 1.0);
    ViewState s = one(&ax, 3, 4);
    {
        auto gone = std::make_unique<Axes>();
        s.push_back({gone.get(), {0, 1}, {0, 1}});
    }   // gone destroyed: the entry must be skipped
    EXPECT_EQ(apply_view_state(fig, s), 1u);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 3.0);
}

TEST(ViewHistory, FindAndViewStateAfterAxesDestroyed)
{
    Figure fig(FigureConfig{400, 300});
    auto&  ax = fig.subplot(1, 1, 1);
    ax.xlim(0.0, 10.0);

    Axes*     gone_ptr;
    ViewState captured;
    {
        auto gone = std::make_unique<Axes>();
        gone_ptr  = gone.get();
        captured.push_back({gone.get(), {0.0, 100.0}, {0.0, 1.0}});
        captured.push_back({&ax, {1.0, 5.0}, {0.0, 1.0}});
    }   // gone destroyed; captured still names it by ID

    // find_axes_view resolves by identity: the live axes is found, the
    // destroyed one is not (is() never reads the dangling pointer).
    EXPECT_NE(find_axes_view(captured, &ax), nullptr);
    EXPECT_EQ(find_axes_view(captured, gone_ptr), nullptr);

    // Restoring applies the live axes only.
    EXPECT_EQ(apply_view_state(fig, captured), 1u);
    EXPECT_DOUBLE_EQ(ax.x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(ax.x_limits().max, 5.0);
}

TEST(ViewHistoryStore, OneHistoryPerFigureForgottenOnClose)
{
    ViewHistoryStore store;
    Figure           f1(FigureConfig{100, 100});
    Figure           f2(FigureConfig{100, 100});
    auto             h1 = store.history(&f1);
    EXPECT_EQ(store.history(&f1), h1);
    EXPECT_NE(store.history(&f2), h1);
    EXPECT_EQ(store.find(&f1), h1.get());
    std::weak_ptr<ViewHistory> weak = h1;
    h1.reset();
    store.forget(&f1);
    EXPECT_TRUE(weak.expired());
    EXPECT_EQ(store.find(&f1), nullptr);
}

TEST(UndoManagerRevision, BumpsOnEveryStackChange)
{
    spectra::UndoManager mgr;
    uint64_t             r = mgr.revision();
    mgr.push(spectra::UndoAction{"a", []() {}, []() {}});
    EXPECT_GT(mgr.revision(), r);
    r = mgr.revision();
    mgr.undo();
    EXPECT_GT(mgr.revision(), r);
    r = mgr.revision();
    mgr.redo();
    EXPECT_GT(mgr.revision(), r);
    r = mgr.revision();
    mgr.begin_group("g");
    mgr.push(spectra::UndoAction{"b", []() {}, []() {}});
    EXPECT_EQ(mgr.revision(), r);   // inside a group: not on the stack yet
    mgr.end_group();
    EXPECT_GT(mgr.revision(), r);
    r = mgr.revision();
    EXPECT_FALSE(mgr.undo_description().empty());
    EXPECT_EQ(mgr.revision(), r);   // queries do not count
    mgr.clear();
    EXPECT_GT(mgr.revision(), r);
}

// ─── Pure navigation helpers ────────────────────────────────────────────────

TEST(ViewNav, WheelModifiersPickTheAxes)
{
    EXPECT_EQ(wheel_zoom_axes(0), ViewAxes::Both);
    EXPECT_EQ(wheel_zoom_axes(kShift), ViewAxes::X);
    EXPECT_EQ(wheel_zoom_axes(kCtrl), ViewAxes::Y);
    EXPECT_EQ(wheel_zoom_axes(kAlt), ViewAxes::Y);
    EXPECT_EQ(wheel_zoom_axes(kShift | kCtrl), ViewAxes::Both);
}

TEST(ViewNav, GutterHitTesting)
{
    const Rect vp{100.0f, 50.0f, 400.0f, 300.0f};   // data area 100..500 × 50..350
    EXPECT_EQ(hit_test_axis_gutter(vp, 300, 200), AxisGutter::None);   // inside
    EXPECT_EQ(hit_test_axis_gutter(vp, 300, 360), AxisGutter::X);      // below
    EXPECT_EQ(hit_test_axis_gutter(vp, 300, 350 + AXIS_GUTTER_X_BAND), AxisGutter::X);
    EXPECT_EQ(hit_test_axis_gutter(vp, 300, 351 + AXIS_GUTTER_X_BAND), AxisGutter::None);
    EXPECT_EQ(hit_test_axis_gutter(vp, 60, 200), AxisGutter::Y);   // left
    EXPECT_EQ(hit_test_axis_gutter(vp, 100 - AXIS_GUTTER_Y_BAND - 1, 200), AxisGutter::None);
    EXPECT_EQ(hit_test_axis_gutter(vp, 60, 360), AxisGutter::None);    // corner
    EXPECT_EQ(hit_test_axis_gutter(vp, 300, 40), AxisGutter::None);    // title above
    EXPECT_EQ(hit_test_axis_gutter(vp, 510, 200), AxisGutter::None);   // right
    EXPECT_EQ(hit_test_axis_gutter(Rect{0, 0, 0, 0}, 0, 1), AxisGutter::None);
}

TEST(ViewNav, ThinBoxZoomKeepsOneAxis)
{
    EXPECT_EQ(classify_box_zoom(3, 2), BoxZoomKind::None);   // a click
    EXPECT_EQ(classify_box_zoom(5, -5), BoxZoomKind::None);
    EXPECT_EQ(classify_box_zoom(200, 150), BoxZoomKind::XY);
    EXPECT_EQ(classify_box_zoom(200, 3), BoxZoomKind::X);     // used to be dropped
    EXPECT_EQ(classify_box_zoom(-200, 10), BoxZoomKind::X);   // nearly horizontal
    EXPECT_EQ(classify_box_zoom(4, -120), BoxZoomKind::Y);
    EXPECT_EQ(classify_box_zoom(11, 120), BoxZoomKind::Y);
    EXPECT_EQ(classify_box_zoom(30, 11), BoxZoomKind::XY);   // short, not thin
    EXPECT_EQ(classify_box_zoom(30, 20), BoxZoomKind::XY);
}

// A narrow box as high as the plot is a slice of x, one as wide as the plot a slice of y.
TEST(ViewNav, AThinBoxAcrossThePlotZoomsTheOtherAxis)
{
    const auto kind = [](double dx, double dy) { return classify_box_zoom(dx, dy, 800, 400); };
    EXPECT_EQ(kind(8, 400), BoxZoomKind::X);
    EXPECT_EQ(kind(-8, -320), BoxZoomKind::X);   // 80 % of the height
    EXPECT_EQ(kind(8, 316), BoxZoomKind::Y);
    EXPECT_EQ(kind(800, 8), BoxZoomKind::Y);
    EXPECT_EQ(kind(640, -8), BoxZoomKind::Y);
    EXPECT_EQ(kind(632, 8), BoxZoomKind::X);
    // A line has no width to zoom to.
    EXPECT_EQ(kind(5, 400), BoxZoomKind::Y);
    EXPECT_EQ(kind(800, 5), BoxZoomKind::X);
    EXPECT_EQ(kind(13, 400), BoxZoomKind::XY);   // not thin
}

TEST(ViewNav, ClampMinSpanKeepsARepresentableRange)
{
    const AxisLimits l = clamp_min_span({1e9, 1e9});
    EXPECT_GT(l.max, l.min);
    const AxisLimits ok = clamp_min_span({0.0, 1.0});
    EXPECT_DOUBLE_EQ(ok.min, 0.0);
    EXPECT_DOUBLE_EQ(ok.max, 1.0);
}

// ─── InputHandler ───────────────────────────────────────────────────────────

namespace
{
class ViewInputFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        fig_     = std::make_unique<Figure>(FigureConfig{800, 600});
        auto& ax = fig_->subplot(1, 1, 1);
        ax.xlim(0.0, 10.0);
        ax.ylim(0.0, 10.0);
        fig_->compute_layout();
        handler_.set_figure(fig_.get());
        handler_.set_active_axes(&ax);
        handler_.set_undo_manager(&undo_);
        handler_.set_axis_link_manager(&links_);
        const auto& vp = ax.viewport();
        handler_.set_viewport(vp.x, vp.y, vp.w, vp.h);
    }

    Axes&        axes() { return *fig_->axes()[0]; }
    const Rect&  vp() { return axes().viewport(); }
    double       px(double fx) { return vp().x + vp().w * fx; }
    double       py(double fy) { return vp().y + vp().h * fy; }
    ViewHistory* history() { return handler_.view_history_store().find(fig_.get()); }

    void drag(int button, double x0, double y0, double x1, double y1, int mods = 0)
    {
        handler_.on_mouse_button(button, kPress, mods, x0, y0);
        handler_.on_mouse_move((x0 + x1) * 0.5, (y0 + y1) * 0.5);
        handler_.on_mouse_move(x1, y1);
        handler_.on_mouse_button(button, kRelease, mods, x1, y1);
    }

    std::unique_ptr<Figure> fig_;
    UndoManager             undo_;
    AxisLinkManager         links_;
    InputHandler            handler_;
};
}   // namespace

// QA S3-09: the wheel stops zooming while the view still spans thousands of
// ulps, so the ticks stay evenly spaced, and says so with a toast.
TEST_F(ViewInputFixture, WheelZoomStopsBeforeTicksBreakUp)
{
    const double c = 249.580224302;
    axes().xlim(c - 125.0, c + 125.0);
#ifdef SPECTRA_USE_IMGUI
    ui::ToastQueue toasts;
    handler_.set_toast_queue(&toasts);
#endif
    for (int i = 0; i < 180; ++i)
        handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);
    const auto   x    = axes().x_limits();
    const double span = x.max - x.min;
    EXPECT_GE(span, c * std::numeric_limits<double>::epsilon() * 2000.0);
    EXPECT_LT(span, 1e-6);

    const auto t = axes().compute_x_ticks();
    ASSERT_GE(t.positions.size(), 3u);
    const double step = t.positions[1] - t.positions[0];
    for (size_t i = 1; i < t.positions.size(); ++i)
    {
        EXPECT_NEAR(t.positions[i] - t.positions[i - 1], step, 0.02 * step) << i;
    }
    for (size_t i = 1; i < t.labels.size(); ++i)
    {
        EXPECT_NE(t.labels[i], t.labels[i - 1]);
    }
#ifdef SPECTRA_USE_IMGUI
    ASSERT_EQ(toasts.size(), 1u);
    EXPECT_EQ(toasts.toasts().front().title, "Maximum zoom");
#endif
}

// QA S3-09: a box zoom stops at the same narrowest view as the wheel.
TEST_F(ViewInputFixture, BoxZoomStopsBeforeTicksBreakUp)
{
    const double c      = 249.580224302;
    const double narrow = c * std::numeric_limits<double>::epsilon() * 4096.0;
    axes().xlim(c - narrow * 2.0, c + narrow * 2.0);
#ifdef SPECTRA_USE_IMGUI
    ui::ToastQueue toasts;
    handler_.set_toast_queue(&toasts);
#endif
    handler_.set_tool_mode(ToolMode::BoxZoom);
    drag(kLeft, px(0.48), py(0.3), px(0.52), py(0.7));
    const auto x = axes().x_limits();
    EXPECT_GE(x.max - x.min, narrow * 0.99);
    EXPECT_NEAR(axes().y_limits().max - axes().y_limits().min, 4.0, 0.1);
#ifdef SPECTRA_USE_IMGUI
    ASSERT_EQ(toasts.size(), 1u);
    EXPECT_EQ(toasts.toasts().front().title, "Maximum zoom");
#endif
}

TEST_F(ViewInputFixture, ShiftWheelZoomsXOnly)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);
    EXPECT_LT(axes().x_limits().max - axes().x_limits().min, 10.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);
}

TEST_F(ViewInputFixture, CtrlOrAltWheelZoomsYOnly)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kCtrl);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
    const double span = axes().y_limits().max - axes().y_limits().min;
    EXPECT_LT(span, 10.0);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kAlt);
    EXPECT_LT(axes().y_limits().max - axes().y_limits().min, span);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
}

TEST_F(ViewInputFixture, PlainWheelStillZoomsBothAboutTheCursor)
{
    handler_.on_scroll(0.0, 1.0, px(0.25), py(0.5));
    const auto x = axes().x_limits();
    const auto y = axes().y_limits();
    EXPECT_NEAR(x.max - x.min, 8.0, 1e-4);   // 1 / 1.25
    EXPECT_NEAR(y.max - y.min, 8.0, 1e-4);
    // Cursor at x=2.5 stays put: 2.5 - 0.25 * 8 = 0.5
    EXPECT_NEAR(x.min, 0.5, 1e-4);
}

TEST_F(ViewInputFixture, SingleAxisWheelZoomRespectsLogScale)
{
    axes().xscale(ScaleType::Log10);
    axes().xlim(1.0, 1000.0);
    // Cursor at the middle of the axis: 10^1.5.
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);
    const auto x = axes().x_limits();
    EXPECT_GT(x.min, 0.0);
    // Three decades zoomed by 1/1.25 in axis space, centred on 10^1.5.
    EXPECT_NEAR(std::log10(x.max) - std::log10(x.min), 2.4, 1e-4);
    EXPECT_NEAR((std::log10(x.max) + std::log10(x.min)) * 0.5, 1.5, 1e-4);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);
}

TEST_F(ViewInputFixture, HorizontalWheelPansX)
{
    // Positive x offset scrolls left: the view moves to smaller x.
    handler_.on_scroll(1.0, 0.0, px(0.5), py(0.5));
    EXPECT_NEAR(axes().x_limits().min, -1.0, 1e-9);
    EXPECT_NEAR(axes().x_limits().max, 9.0, 1e-9);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);

    // On a log axis it pans by ratios (never to zero or below).
    axes().xscale(ScaleType::Log10);
    axes().xlim(1.0, 100.0);
    handler_.on_scroll(5.0, 0.0, px(0.5), py(0.5));
    EXPECT_NEAR(std::log10(axes().x_limits().min), -1.0, 1e-9);
    EXPECT_NEAR(std::log10(axes().x_limits().max), 1.0, 1e-9);
}

TEST_F(ViewInputFixture, WheelOverGuttersZoomsThatAxisOnly)
{
    // X gutter: below the data area.
    handler_.on_scroll(0.0, 1.0, px(0.5), vp().y + vp().h + 15.0);
    EXPECT_LT(axes().x_limits().max - axes().x_limits().min, 10.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);

    // Y gutter: left of the data area.
    const double xspan = axes().x_limits().max - axes().x_limits().min;
    handler_.on_scroll(0.0, 1.0, vp().x - 20.0, py(0.5));
    EXPECT_LT(axes().y_limits().max - axes().y_limits().min, 10.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max - axes().x_limits().min, xspan);
}

TEST_F(ViewInputFixture, DragInGutterPansThatAxisOnly)
{
    const double gy = vp().y + vp().h + 15.0;
    drag(kLeft, px(0.5), gy, px(0.6), gy + 30.0);   // vertical motion ignored
    EXPECT_NEAR(axes().x_limits().min, -1.0, 1e-6);
    EXPECT_NEAR(axes().x_limits().max, 9.0, 1e-6);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);
    EXPECT_EQ(handler_.gutter_drag_axis(), AxisGutter::None);
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->back_label(), "Pan X");

    const double gx = vp().x - 20.0;
    // Dragging up by 10% pulls the content up (like a plot drag).
    drag(kMiddle, gx, py(0.5), gx + 40.0, py(0.4));
    EXPECT_NEAR(axes().y_limits().min, -1.0, 1e-6);
    EXPECT_NEAR(axes().x_limits().min, -1.0, 1e-6);
    EXPECT_EQ(history()->back_label(), "Pan Y");
}

namespace
{
void add_ramp(Axes& ax, int n = 101)
{
    std::vector<float> x, y;
    for (int i = 0; i < n; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(static_cast<float>(i));
    }
    ax.line(x, y);
}

bool automatic(const Axes& ax)
{
    return !ax.explicit_xlim().has_value() && !ax.explicit_ylim().has_value();
}
}   // namespace

// A fit ends automatic: data added later stays in view.  Back and Undo bring
// an automatic view back as an automatic one.
TEST_F(ViewInputFixture, AFittedPlotGoesOnScalingToNewData)
{
    AnimationController anim;
    GestureRecognizer   gesture;
    handler_.set_animation_controller(&anim);
    handler_.set_gesture_recognizer(&gesture);
    add_ramp(axes());

    const auto double_click = [&]()
    {
        for (int i = 0; i < 2; ++i)
        {
            handler_.on_mouse_button(kLeft, kPress, 0, px(0.5), py(0.5));
            handler_.on_mouse_button(kLeft, kRelease, 0, px(0.5), py(0.5));
        }
    };
    constexpr int kKeyR = 82;
    constexpr int kKeyA = 65;
    for (int way = 0; way < 3; ++way)
    {
        SCOPED_TRACE(way);
        axes().xlim(20.0, 40.0);
        axes().ylim(20.0, 40.0);
        if (way == 0)
            double_click();
        else
            handler_.on_key(way == 1 ? kKeyR : kKeyA, kPress, 0);
        handler_.update(0.1f);   // the first frame draws the start
        EXPECT_DOUBLE_EQ(axes().x_limits().min, 20.0);
        for (int i = 0; i < 10; ++i)
            handler_.update(0.05f);
        EXPECT_TRUE(automatic(axes()));
        EXPECT_LE(axes().x_limits().min, 0.0);
        EXPECT_GE(axes().x_limits().max, 100.0);
    }

    // Zoom, then back: automatic again, not the old numbers.
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_FALSE(automatic(axes()));
    ASSERT_TRUE(handler_.view_back());
    EXPECT_TRUE(automatic(axes()));
    ASSERT_TRUE(handler_.view_forward());
    EXPECT_FALSE(automatic(axes()));
    ASSERT_TRUE(undo_.undo());
}

// A pan let go while the pointer moves glides on, by the same distance at any
// frame rate, and linked axes go with it; one that rested first stays put.
TEST_F(ViewInputFixture, APanGlidesOnAndLinkedAxesWithIt)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    Axes& other = fig_->subplot(2, 1, 2);
    fig_->compute_layout();
    other.xlim(0.0, 10.0);
    other.ylim(-1.0, 1.0);
    links_.link(&axes(), &other, LinkAxis::X);

    const auto drag_left = [&](bool rest)
    {
        axes().xlim(0.0, 10.0);
        handler_.on_mouse_button(kLeft, kPress, 0, px(0.8), py(0.5));
        for (int i = 1; i <= 10; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            handler_.on_mouse_move(px(0.8) - 12.0 * i, py(0.5));
        }
        if (rest)
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
        handler_.on_mouse_button(kLeft, kRelease, 0, px(0.8) - 120.0, py(0.5));
        return axes().x_limits().min;
    };

    const double released = drag_left(false);
    ASSERT_TRUE(handler_.has_active_animations());
    handler_.update(0.0f);
    handler_.update(0.1f);
    EXPECT_GT(axes().x_limits().min, released);
    EXPECT_DOUBLE_EQ(other.x_limits().min, axes().x_limits().min);
    EXPECT_DOUBLE_EQ(other.y_limits().min, -1.0);
    for (int i = 0; i < 10; ++i)
        handler_.update(0.05f);
    EXPECT_FALSE(handler_.has_active_animations());
    EXPECT_DOUBLE_EQ(other.x_limits().max, axes().x_limits().max);
    ASSERT_TRUE(handler_.view_back());   // one entry for the drag and its glide
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 0.0);

    drag_left(true);
    EXPECT_FALSE(handler_.has_active_animations());
}

// Linked axes move in step with an animated zoom, not ahead of it.
TEST_F(ViewInputFixture, LinkedAxesFollowAnAnimatedZoom)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    Axes& other = fig_->subplot(2, 1, 2);
    other.xlim(0.0, 10.0);
    links_.link(&axes(), &other, LinkAxis::X);

    handler_.zoom_view(&axes(), {4.0, 5.0}, {2.0, 3.0}, "Zoom to region");
    handler_.update(0.0f);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 0.0);
    handler_.update(0.05f);
    EXPECT_GT(other.x_limits().min, 0.0);
    EXPECT_LT(other.x_limits().min, 4.0);
    EXPECT_DOUBLE_EQ(other.x_limits().min, axes().x_limits().min);
    for (int i = 0; i < 10; ++i)
        handler_.update(0.05f);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 4.0);
    EXPECT_DOUBLE_EQ(other.x_limits().max, 5.0);

    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(other.x_limits().max, 10.0);
    ASSERT_TRUE(undo_.redo());
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 3.0);
    EXPECT_DOUBLE_EQ(other.x_limits().max, 5.0);
}

// A fit treats linked axes as one: they end on the range of all their data, and
// automatic where that is the range of their own data.
TEST_F(ViewInputFixture, AFitTreatsLinkedAxesAsOne)
{
    AnimationController anim;
    const auto          line = [](Axes& ax, float x1)
    { ax.line(std::vector<float>{0.0f, x1}, std::vector<float>{0.0f, 1.0f}); };
    Axes& same  = fig_->subplot(3, 1, 2);
    Axes& wider = fig_->subplot(3, 1, 3);
    line(axes(), 100.0f);
    line(same, 100.0f);
    links_.link(&axes(), &same, LinkAxis::X);
    for (const bool animated : {false, true})
    {
        SCOPED_TRACE(animated);
        handler_.set_animation_controller(animated ? &anim : nullptr);
        axes().xlim(3.0, 4.0);
        same.xlim(3.0, 4.0);
        same.ylim(0.0, 0.5);
        handler_.fit_axes_with_links(&axes(), "Fit");
        for (int i = 0; i < 20; ++i)
            handler_.update(0.05f);
        EXPECT_FALSE(axes().explicit_xlim().has_value());
        EXPECT_FALSE(same.explicit_xlim().has_value());
        EXPECT_GE(same.x_limits().max, 100.0);
        EXPECT_TRUE(same.explicit_ylim().has_value());   // only X is linked
        ASSERT_TRUE(undo_.undo());
        EXPECT_DOUBLE_EQ(same.x_limits().max, 4.0);
        ASSERT_TRUE(undo_.redo());
        EXPECT_FALSE(same.explicit_xlim().has_value());
    }

    line(wider, 1000.0f);
    links_.link(&axes(), &wider, LinkAxis::X);
    handler_.fit_axes_with_links(&axes(), "Fit");
    for (int i = 0; i < 20; ++i)
        handler_.update(0.05f);
    EXPECT_GE(axes().x_limits().max, 1000.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, same.x_limits().max);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, wider.x_limits().max);
    EXPECT_FALSE(wider.explicit_xlim().has_value());
}

// Esc during a pan or a right-drag zoom puts the view back; what the button
// does afterwards changes nothing and nothing is recorded.
TEST_F(ViewInputFixture, EscapeDropsARunningPanOrZoom)
{
    constexpr int kRight = 1;
    for (int button : {kLeft, kRight, 2})
    {
        SCOPED_TRACE(button);
        handler_.on_mouse_button(button, kPress, 0, px(0.5), py(0.5));
        EXPECT_FALSE(button != 2 && handler_.has_active_gesture());
        handler_.on_mouse_move(px(0.5) + 40.0, py(0.5));
        handler_.on_mouse_move(px(0.5) + 80.0, py(0.5));
        EXPECT_NE(axes().x_limits().min, 0.0);
        ASSERT_TRUE(handler_.cancel_active_gesture());
        EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
        EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
        handler_.on_mouse_move(px(0.5) + 120.0, py(0.5));
        handler_.on_mouse_button(button, kRelease, 0, px(0.5) + 120.0, py(0.5));
        EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
        EXPECT_FALSE(handler_.can_view_back(fig_.get()));
    }
}

// Zooming out on a log axis stops while the data can still be found.
TEST_F(ViewInputFixture, WheelZoomOutStopsOnALogAxis)
{
    axes().yscale(ScaleType::Log10);
    axes().ylim(1.0, 1000.0);
#ifdef SPECTRA_USE_IMGUI
    ui::ToastQueue toasts;
    handler_.set_toast_queue(&toasts);
#endif
    for (int i = 0; i < 100; ++i)
        handler_.on_scroll(0.0, -1.0, px(0.5), py(0.5), kCtrl);
    const AxisLimits y = axes().y_limits();
    EXPECT_GT(y.min, 0.0);
    EXPECT_GT(std::log10(y.max / y.min), 40.0);
    EXPECT_LE(std::log10(y.max / y.min), MAX_LOG_SPAN_DECADES);
#ifdef SPECTRA_USE_IMGUI
    ASSERT_EQ(toasts.size(), 1u);
    EXPECT_EQ(toasts.toasts().front().title, "Minimum zoom");
#endif
}

// So does zooming out on a linear axis.
TEST_F(ViewInputFixture, WheelZoomOutStopsOnALinearAxis)
{
    add_ramp(axes());
#ifdef SPECTRA_USE_IMGUI
    ui::ToastQueue toasts;
    handler_.set_toast_queue(&toasts);
#endif
    for (int i = 0; i < 1000; ++i)
        handler_.on_scroll(0.0, -1.0, px(0.5), py(0.5));
    const AxisLimits x = axes().x_limits();
    const AxisLimits y = axes().y_limits();
    EXPECT_GT(x.max - x.min, 1e12);
    EXPECT_LE(x.max - x.min, MAX_LINEAR_SPAN);
    EXPECT_LE(y.max - y.min, MAX_LINEAR_SPAN);
#ifdef SPECTRA_USE_IMGUI
    ASSERT_EQ(toasts.size(), 1u);
    EXPECT_EQ(toasts.toasts().front().title, "Minimum zoom");
#endif
}

// An axis drawn from high to low (depth, rows of a picture) zooms as any other.
TEST_F(ViewInputFixture, TheWheelZoomsAReversedAxis)
{
    add_ramp(axes());
    axes().xlim(10.0, 0.0);
    axes().ylim(100.0, 0.0);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_LT(axes().x_limits().min - axes().x_limits().max, 10.0);
    EXPECT_GT(axes().x_limits().min - axes().x_limits().max, 5.0);
    EXPECT_LT(axes().y_limits().min - axes().y_limits().max, 100.0);
    EXPECT_GT(axes().y_limits().min - axes().y_limits().max, 50.0);

    for (int i = 0; i < 1000; ++i)
        handler_.on_scroll(0.0, -1.0, px(0.5), py(0.5));
    EXPECT_GT(axes().y_limits().min - axes().y_limits().max, 1e12);
    EXPECT_LE(axes().y_limits().min - axes().y_limits().max, MAX_LINEAR_SPAN);

    axes().ylim(100.0, 0.0);
    for (int i = 0; i < 1000; ++i)
        handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_GT(axes().y_limits().min, axes().y_limits().max);
}

// Data of any size can be seen, and zoomed out from to well past it.
TEST_F(ViewInputFixture, LargeValuesAreWithinReachOfTheWheel)
{
    for (const double big : {1.7e18, 1e300})
    {
        SCOPED_TRACE(big);
        axes().clear_series();
        axes().line(std::vector<double>{big, big * 1.01}, std::vector<double>{0.0, 1.0});
        axes().auto_fit();
        EXPECT_LE(axes().x_limits().min, big);
        EXPECT_GE(axes().x_limits().max, big * 1.01);
        for (int i = 0; i < 1000; ++i)
            handler_.on_scroll(0.0, -1.0, px(0.5), py(0.5));
        const AxisLimits x = axes().x_limits();
        EXPECT_LT(x.min, 0.0);
        EXPECT_GT(x.max, 1000.0 * big);
        EXPECT_LE(x.max - x.min, 2.0 * MAX_LINEAR_SPAN_PER_FIT * big);
    }
    // Limits that were set are kept, and only a zoom in changes them.
    axes().clear_series();
    axes().xlim(0.0, 1e200);
    handler_.on_scroll(0.0, -1.0, px(0.5), py(0.5));
    EXPECT_DOUBLE_EQ(axes().x_limits().max - axes().x_limits().min, 1e200);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_LT(axes().x_limits().max - axes().x_limits().min, 1e200);
}

// A new gesture during a fit keeps the limits it set.
TEST_F(ViewInputFixture, AnInterruptedFitDoesNotTakeOver)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    add_ramp(axes());
    handler_.on_key(65, kPress, 0);
    handler_.update(0.1f);
    handler_.update(0.1f);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    const AxisLimits x = axes().x_limits();
    for (int i = 0; i < 10; ++i)
        handler_.update(0.1f);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, x.min);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, x.max);
    EXPECT_FALSE(automatic(axes()));
}

TEST_F(ViewInputFixture, FittingALivePlotKeepsItLive)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    add_ramp(axes());
    axes().presented_buffer(5.0f);
    axes().ylim(-500.0, 500.0);
    handler_.on_key(82, kPress, 0);
    for (int i = 0; i < 10; ++i)
        handler_.update(0.1f);
    EXPECT_TRUE(axes().is_presented_buffer_following());
    EXPECT_TRUE(automatic(axes()));

    // A pan pauses it; Back follows again.
    drag(kLeft, px(0.5), py(0.5), px(0.7), py(0.5));
    EXPECT_FALSE(axes().is_presented_buffer_following());
    ASSERT_TRUE(handler_.view_back());
    EXPECT_TRUE(axes().is_presented_buffer_following());
}

// The right Y axis fits its own data with the left one, and undo brings both back.
TEST_F(ViewInputFixture, AFitKeepsTheRightAxisOnItsData)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    add_ramp(axes());
    Axes& right = axes().twinx();
    right.line(std::vector<float>{0.0f, 100.0f}, std::vector<float>{1000.0f, 2000.0f});
    axes().xlim(20.0, 40.0);
    axes().ylim(20.0, 40.0);
    right.ylim(1100.0, 1200.0);
    axes().mark_twin_y_synced();

    handler_.on_key(82, kPress, 0);
    handler_.update(0.0f);
    handler_.update(0.05f);
    axes().sync_twin_y();
    // Both are on their way.
    EXPECT_LT(axes().y_limits().min, 20.0);
    EXPECT_GT(axes().y_limits().min, 0.0);
    EXPECT_LT(right.y_limits().min, 1100.0);
    EXPECT_GT(right.y_limits().min, 1000.0);
    for (int i = 0; i < 10; ++i)
    {
        handler_.update(0.1f);
        axes().sync_twin_y();
    }
    EXPECT_FALSE(axes().explicit_xlim().has_value());
    EXPECT_FALSE(axes().explicit_ylim().has_value());
    EXPECT_FALSE(right.explicit_ylim().has_value());
    EXPECT_LE(right.y_limits().min, 1000.0);
    EXPECT_GE(right.y_limits().min, 900.0);
    EXPECT_GE(right.y_limits().max, 2000.0);
    EXPECT_LE(right.y_limits().max, 2100.0);

    ASSERT_TRUE(undo_.undo());
    axes().sync_twin_y();
    EXPECT_DOUBLE_EQ(right.y_limits().min, 1100.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 20.0);
}

// Home is the view the plot started with: automatic if it was.
TEST_F(ViewInputFixture, HomeOfAnAutomaticPlotIsAutomatic)
{
    add_ramp(axes());
    ViewState after;
    HomeView  home{{0.0, 5.0}, {1.0, 6.0}, true, false};
    handler_.fit_axes(&axes(), after, &home);
    EXPECT_FALSE(axes().explicit_xlim().has_value());
    EXPECT_GE(axes().x_limits().max, 100.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 6.0);
}

// An axis that runs backwards stays so: an image with row 0 at the top is not
// turned upside down.
TEST_F(ViewInputFixture, AFitKeepsTheDirectionOfAnAxis)
{
    AnimationController      anim;
    const std::vector<float> v{0.0f, 100.0f};
    axes().line(v, v);
    axes().twinx().line(v, v);
    Axes& right = *axes().twin();
    axes().auto_fit();
    const AxisLimits x = axes().x_limits();
    const AxisLimits y = axes().y_limits();
    const AxisLimits r = right.y_limits();
    for (const bool animated : {false, true})
    {
        SCOPED_TRACE(animated);
        handler_.set_animation_controller(animated ? &anim : nullptr);
        axes().xlim(20.0, 40.0);
        axes().ylim(40.0, 20.0);
        right.ylim(30.0, 10.0);
        axes().mark_twin_y_synced();
        handler_.fit_axes_with_links(&axes(), "Fit");
        for (int i = 0; i < 20; ++i)
        {
            handler_.update(0.05f);
            axes().sync_twin_y();
        }
        EXPECT_FALSE(axes().explicit_xlim().has_value());
        EXPECT_DOUBLE_EQ(axes().x_limits().min, x.min);
        EXPECT_DOUBLE_EQ(axes().y_limits().min, y.max);
        EXPECT_DOUBLE_EQ(axes().y_limits().max, y.min);
        EXPECT_DOUBLE_EQ(right.y_limits().min, r.max);
        EXPECT_DOUBLE_EQ(right.y_limits().max, r.min);
    }

    axes().xlim(40.0, 20.0);
    axes().ylim(20.0, 40.0);
    fit_view(axes());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, x.max);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, x.min);
    EXPECT_FALSE(axes().explicit_ylim().has_value());

    // Home is the view the plot started with, its direction too.
    axes().ylim(40.0, 20.0);
    const HomeView home{x, y, true, true};
    fit_view(axes(), &home);
    EXPECT_FALSE(axes().explicit_xlim().has_value());
    EXPECT_FALSE(axes().explicit_ylim().has_value());
}

// QA S3-36: double-click on the tick labels fits that axis only: Y to the data
// visible in the current X range, X to all the data.
TEST_F(ViewInputFixture, DoubleClickOnAGutterFitsThatAxis)
{
    GestureRecognizer gesture;
    handler_.set_gesture_recognizer(&gesture);
    std::vector<float> x, y;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(static_cast<float>(i));   // y = x
    }
    axes().line(x, y);
    axes().xlim(20.0, 40.0);
    axes().ylim(-500.0, 500.0);

    auto click = [&](double cx, double cy)
    {
        handler_.on_mouse_button(kLeft, kPress, 0, cx, cy);
        handler_.on_mouse_button(kLeft, kRelease, 0, cx, cy);
    };
    const double gx = vp().x - 20.0;
    click(gx, py(0.5));
    click(gx, py(0.5));
    // Y fits 20..40 (the visible samples) with 5% padding; X is unchanged.
    EXPECT_NEAR(axes().y_limits().min, 19.0, 1e-6);
    EXPECT_NEAR(axes().y_limits().max, 41.0, 1e-6);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 20.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 40.0);
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->back_label(), "Fit Y");

    // X gutter: X fits all the data, Y stays.
    gesture.cancel_click();
    const double gy = vp().y + vp().h + 15.0;
    click(px(0.5), gy);
    click(px(0.5), gy);
    EXPECT_NEAR(axes().x_limits().min, -5.0, 1e-6);
    EXPECT_NEAR(axes().x_limits().max, 105.0, 1e-6);
    EXPECT_NEAR(axes().y_limits().min, 19.0, 1e-6);
    EXPECT_EQ(history()->back_label(), "Fit X");

    // Undo / Back returns the previous view.
    handler_.view_back();
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 20.0);
}

// An axis that runs from high to low is fitted in that direction, and Y to the
// samples between the ends of a reversed X axis.
TEST_F(ViewInputFixture, DoubleClickOnAGutterKeepsAReversedAxis)
{
    GestureRecognizer gesture;
    handler_.set_gesture_recognizer(&gesture);
    std::vector<float> x, y;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(static_cast<float>(i));   // y = x
    }
    axes().line(x, y);
    axes().xlim(40.0, 20.0);
    axes().ylim(500.0, -500.0);

    auto double_click = [&](double cx, double cy)
    {
        for (int i = 0; i < 2; ++i)
        {
            handler_.on_mouse_button(kLeft, kPress, 0, cx, cy);
            handler_.on_mouse_button(kLeft, kRelease, 0, cx, cy);
        }
    };
    double_click(vp().x - 20.0, py(0.5));
    EXPECT_NEAR(axes().y_limits().min, 41.0, 1e-6);
    EXPECT_NEAR(axes().y_limits().max, 19.0, 1e-6);

    gesture.cancel_click();
    double_click(px(0.5), vp().y + vp().h + 15.0);
    EXPECT_NEAR(axes().x_limits().min, 105.0, 1e-6);
    EXPECT_NEAR(axes().x_limits().max, -5.0, 1e-6);
}

TEST_F(ViewInputFixture, EscCancelsAGutterDrag)
{
    const double gy = vp().y + vp().h + 15.0;
    handler_.on_mouse_button(kLeft, kPress, 0, px(0.5), gy);
    handler_.on_mouse_move(px(0.8), gy);
    EXPECT_TRUE(handler_.has_active_gesture());
    handler_.on_key(kKeyEsc, kPress, 0);
    EXPECT_EQ(handler_.gutter_drag_axis(), AxisGutter::None);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    handler_.on_mouse_button(kLeft, kRelease, 0, px(0.8), gy);
    EXPECT_EQ(history() ? history()->size() : 0u, 0u);
}

TEST_F(ViewInputFixture, ThinBoxZoomZoomsOneAxis)
{
    handler_.set_tool_mode(ToolMode::BoxZoom);
    drag(kLeft, px(0.2), py(0.5), px(0.6), py(0.5) + 2.0);
    EXPECT_NEAR(axes().x_limits().min, 2.0, 1e-3);
    EXPECT_NEAR(axes().x_limits().max, 6.0, 1e-3);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);
    EXPECT_EQ(history()->back_label(), "Zoom X");

    drag(kLeft, px(0.5), py(0.1), px(0.5) + 3.0, py(0.6));   // vertical band
    EXPECT_NEAR(axes().y_limits().min, 4.0, 1e-3);
    EXPECT_NEAR(axes().y_limits().max, 9.0, 1e-3);
    EXPECT_NEAR(axes().x_limits().min, 2.0, 1e-3);
    EXPECT_EQ(history()->back_label(), "Zoom Y");
}

TEST_F(ViewInputFixture, ANarrowBoxOverTheWholeHeightZoomsXOnly)
{
    handler_.set_tool_mode(ToolMode::BoxZoom);
    drag(kLeft, px(0.5), py(0.02), px(0.5) + 8.0, py(0.98));
    EXPECT_NEAR(axes().x_limits().min, 5.0, 1e-3);
    EXPECT_NEAR(axes().x_limits().max, 5.0 + 80.0 / vp().w, 1e-3);
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);
    EXPECT_EQ(history()->back_label(), "Zoom X");
}

// The box is drawn from any corner; an axis from high to low keeps its direction.
TEST_F(ViewInputFixture, BoxZoomKeepsAReversedAxis)
{
    add_ramp(axes());
    axes().xlim(0.0, 10.0);
    axes().ylim(100.0, 0.0);
    handler_.set_tool_mode(ToolMode::BoxZoom);
    drag(kLeft, px(0.2), py(0.2), px(0.6), py(0.7));
    EXPECT_LT(axes().x_limits().min, axes().x_limits().max);
    EXPECT_GT(axes().y_limits().min, axes().y_limits().max);
    EXPECT_NEAR(axes().y_limits().min - axes().y_limits().max, 50.0, 1.0);
}

TEST_F(ViewInputFixture, ThinBoxZoomOnLogAxisStaysPositive)
{
    axes().yscale(ScaleType::Log10);
    axes().ylim(1.0, 1e4);
    handler_.set_tool_mode(ToolMode::BoxZoom);
    drag(kLeft, px(0.5), py(0.25), px(0.5) + 2.0, py(0.75));
    const auto y = axes().y_limits();
    EXPECT_NEAR(std::log10(y.min), 1.0, 1e-3);
    EXPECT_NEAR(std::log10(y.max), 3.0, 1e-3);
}

TEST_F(ViewInputFixture, WheelBurstIsOneEntryAndBackForwardRestore)
{
    for (int i = 0; i < 5; ++i)
        handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    const auto zoomed = axes().x_limits();
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 1u);
    EXPECT_EQ(undo_.undo_count(), 1u);

    EXPECT_TRUE(handler_.can_view_back());
    EXPECT_TRUE(handler_.view_back());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
    EXPECT_FALSE(handler_.view_back());

    EXPECT_TRUE(handler_.view_forward());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, zoomed.min);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, zoomed.max);
    EXPECT_FALSE(handler_.view_forward());
    // Navigation is not an edit.
    EXPECT_EQ(undo_.undo_count(), 1u);
}

TEST_F(ViewInputFixture, AnotherUndoStepEndsTheWheelBurst)
{
    // Zoom, an unrelated undoable action (e.g. toggling the crosshair), then
    // zoom again within the burst window: the second zoom is its own step.
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    const auto first     = axes().x_limits();
    bool       crosshair = false;
    undo_.push(UndoAction{"Show crosshair",
                          [&crosshair]() { crosshair = false; },
                          [&crosshair]() { crosshair = true; }});
    crosshair = true;
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 2u);
    EXPECT_EQ(undo_.undo_count(), 3u);

    // Ctrl+Z undoes the latest zoom, then the crosshair, then the first zoom.
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, first.min);
    EXPECT_TRUE(crosshair);
    ASSERT_TRUE(undo_.undo());
    EXPECT_FALSE(crosshair);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, first.min);
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
}

TEST_F(ViewInputFixture, ZoomAfterUndoingAnotherStepClearsItsRedo)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    bool flag = true;
    undo_.push(UndoAction{"Other", [&flag]() { flag = false; }, [&flag]() { flag = true; }});
    ASSERT_TRUE(undo_.undo());
    EXPECT_EQ(undo_.redo_count(), 1u);

    // Still inside the burst window, but the undo ended the burst: a new
    // step, pushed normally, which drops the stale redo.
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_EQ(history()->size(), 2u);
    EXPECT_EQ(undo_.redo_count(), 0u);
    EXPECT_EQ(undo_.undo_count(), 2u);
}

TEST_F(ViewInputFixture, ShiftAndCtrlBurstsAreSeparateEntries)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kCtrl);
    EXPECT_EQ(history()->size(), 2u);
    EXPECT_EQ(history()->back_label(), "Zoom Y");
}

TEST_F(ViewInputFixture, PanDragIsOneEntryUndoneByCtrlZ)
{
    handler_.set_tool_mode(ToolMode::Pan);
    drag(kLeft, px(0.5), py(0.5), px(0.6), py(0.5));
    EXPECT_NEAR(axes().x_limits().min, -1.0, 1e-6);
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 1u);
    EXPECT_EQ(history()->back_label(), "Pan");

    ASSERT_TRUE(undo_.undo());
    EXPECT_NEAR(axes().x_limits().min, 0.0, 1e-9);
    EXPECT_FALSE(handler_.can_view_back());   // the cursor moved with the undo
    ASSERT_TRUE(undo_.redo());
    EXPECT_NEAR(axes().x_limits().min, -1.0, 1e-6);
    EXPECT_TRUE(handler_.can_view_back());
}

// QA S3-35: a run of pans / zooms is one undo step, so the edit before it
// is one Ctrl+Z further away, and Ctrl+Z after Back never moves the view
// forward.
TEST_F(ViewInputFixture, NavigationRunIsOneUndoStepAndCtrlZNeverGoesForward)
{
    bool edited = false;
    undo_.push(UndoAction{"Edit", [&edited]() { edited = false; }, [&edited]() { edited = true; }});
    edited = true;

    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));           // zoom
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kShift);   // zoom X
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kCtrl);    // zoom Y
    handler_.set_tool_mode(ToolMode::Pan);
    drag(kLeft, px(0.5), py(0.5), px(0.6), py(0.5));   // pan
    const auto last_x = axes().x_limits();
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 4u);
    EXPECT_EQ(undo_.undo_count(), 2u);
    EXPECT_EQ(undo_.undo_description(), "4 view changes");

    // Back twice, then Ctrl+Z: the view from before the run, not forward.
    ASSERT_TRUE(handler_.view_back());
    ASSERT_TRUE(handler_.view_back());
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 10.0);
    EXPECT_FALSE(handler_.can_view_back());
    EXPECT_TRUE(edited);
    ASSERT_TRUE(undo_.undo());   // the edit
    EXPECT_FALSE(edited);

    ASSERT_TRUE(undo_.redo());
    ASSERT_TRUE(undo_.redo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, last_x.min);
    EXPECT_FALSE(handler_.can_view_forward());

    // Back to the start of the run, then Ctrl+Z: the view stays.
    while (handler_.view_back())
    {
    }
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
}

TEST_F(ViewInputFixture, ClickWithoutDragRecordsNothing)
{
    handler_.set_tool_mode(ToolMode::Pan);
    drag(kLeft, px(0.5), py(0.5), px(0.5) + 1.0, py(0.5));
    EXPECT_EQ(history() ? history()->size() : 0u, 0u);
    EXPECT_EQ(undo_.undo_count(), 0u);
}

TEST_F(ViewInputFixture, MiddlePanAndRightDragZoomAreRecorded)
{
    drag(kMiddle, px(0.5), py(0.5), px(0.6), py(0.5));
    drag(1, px(0.5), py(0.5), px(0.7), py(0.5));
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 2u);
    EXPECT_EQ(history()->back_label(), "Zoom");
    handler_.view_back();
    handler_.view_back();
    EXPECT_NEAR(axes().x_limits().min, 0.0, 1e-9);
    EXPECT_NEAR(axes().x_limits().max, 10.0, 1e-9);
}

TEST_F(ViewInputFixture, MouseButtons4And5StepBackAndForward)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    const auto zoomed = axes().x_limits();
    handler_.on_mouse_button(kBack, kPress, 0, px(0.5), py(0.5));
    handler_.on_mouse_button(kBack, kRelease, 0, px(0.5), py(0.5));
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
    handler_.on_mouse_button(kForward, kPress, 0, px(0.5), py(0.5));
    EXPECT_DOUBLE_EQ(axes().x_limits().max, zoomed.max);
}

TEST_F(ViewInputFixture, LinkedAxesGoBackTogether)
{
    fig_      = std::make_unique<Figure>(FigureConfig{800, 600});
    auto& top = fig_->subplot(2, 1, 1);
    auto& bot = fig_->subplot(2, 1, 2);
    top.xlim(0.0, 10.0);
    top.ylim(0.0, 10.0);
    bot.xlim(0.0, 10.0);
    bot.ylim(-1.0, 1.0);
    fig_->compute_layout();
    handler_.set_figure(fig_.get());
    links_.link(&top, &bot, LinkAxis::X);

    const Rect& v = top.viewport();
    handler_.on_scroll(0.0, 2.0, v.x + v.w * 0.5, v.y + v.h * 0.5, kShift);
    EXPECT_DOUBLE_EQ(bot.x_limits().min, top.x_limits().min);
    EXPECT_LT(bot.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(bot.y_limits().min, -1.0);

    ASSERT_TRUE(handler_.view_back());
    EXPECT_DOUBLE_EQ(top.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(bot.x_limits().max, 10.0);
}

// A subplot linked after a zoom (Add Formula in spectra-px4) was left behind
// when the zoom was undone, so linked time axes no longer lined up (QA S7-18).
TEST_F(ViewInputFixture, AnAxesLinkedAfterAZoomFollowsItsUndo)
{
    fig_       = std::make_unique<Figure>(FigureConfig{800, 600});
    auto& top  = fig_->subplot(3, 1, 1);
    auto& mid  = fig_->subplot(3, 1, 2);
    auto& late = fig_->subplot(3, 1, 3);
    for (Axes* ax : {&top, &mid, &late})
    {
        ax->xlim(0.0, 10.0);
        ax->ylim(0.0, 10.0);
    }
    fig_->compute_layout();
    handler_.set_figure(fig_.get());
    links_.link(&top, &mid, LinkAxis::X);

    const Rect& v = top.viewport();
    handler_.on_scroll(0.0, 2.0, v.x + v.w * 0.5, v.y + v.h * 0.5, kShift);
    ASSERT_LT(top.x_limits().max, 10.0);

    // The new subplot joins the link with a range of its own.
    late.xlim(-5.0, 20.0);
    links_.link(&top, &late, LinkAxis::X);

    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(top.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(top.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(mid.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(late.x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(late.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(late.y_limits().max, 10.0);   // only X is linked
}

TEST_F(ViewInputFixture, InspectorEditsCoalescePerEditAndMoveLinkedAxes)
{
    fig_      = std::make_unique<Figure>(FigureConfig{800, 600});
    auto& top = fig_->subplot(2, 1, 1);
    auto& bot = fig_->subplot(2, 1, 2);
    top.xlim(0.0, 10.0);
    bot.xlim(0.0, 10.0);
    fig_->compute_layout();
    handler_.set_figure(fig_.get());
    links_.link(&top, &bot, LinkAxis::X);

    // One drag of the range field: three changes, one key.
    for (double hi : {11.0, 12.0, 13.0})
    {
        const auto old_x = top.x_limits();
        const auto old_y = top.y_limits();
        top.xlim(0.0, hi);
        handler_.commit_axes_limits_edit(fig_.get(), &top, old_x, old_y, "inspector-xlim:1");
    }
    EXPECT_DOUBLE_EQ(bot.x_limits().max, 13.0);
    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 1u);
    EXPECT_EQ(undo_.undo_count(), 1u);

    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(top.x_limits().max, 10.0);
    EXPECT_DOUBLE_EQ(bot.x_limits().max, 10.0);
}

// The renderer draws the limits the figure's view model returns.  A middle
// pan and an Inspector range edit write through the view model; auto-fit,
// wheel zoom and undo write the Axes directly.  The view model kept its own
// copy from the first kind, so the canvas stayed on the old view while the
// ticks followed the Axes (QA S3-01, S4-R1).
TEST_F(ViewInputFixture, MiddlePanThenAutoFitIsDrawn)
{
    FigureViewModel vm(1, fig_.get());
    handler_.set_figure_view_model(&vm);
    auto& avm = vm.get_or_create_axes_vm(&axes());

    drag(kMiddle, px(0.5), py(0.5), px(0.6), py(0.55));
    EXPECT_NE(axes().x_limits().min, 0.0);

    axes().xlim(-25.0, 525.0);   // what A (auto-fit) does
    EXPECT_DOUBLE_EQ(avm.visual_xlim().min, -25.0);
    EXPECT_DOUBLE_EQ(avm.visual_xlim().max, 525.0);

    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));   // later zooms are drawn too
    EXPECT_DOUBLE_EQ(avm.visual_xlim().min, axes().x_limits().min);
    EXPECT_DOUBLE_EQ(avm.visual_xlim().max, axes().x_limits().max);
    EXPECT_DOUBLE_EQ(avm.visual_ylim().min, axes().y_limits().min);
    EXPECT_DOUBLE_EQ(avm.visual_ylim().max, axes().y_limits().max);
}

TEST_F(ViewInputFixture, UndoOfAnInspectorRangeEditIsDrawn)
{
    FigureViewModel vm(1, fig_.get());
    handler_.set_figure_view_model(&vm);
    auto& avm = vm.get_or_create_axes_vm(&axes());

    // The Inspector's X Range field: min = 2.
    const auto old_x = axes().x_limits();
    const auto old_y = axes().y_limits();
    avm.set_visual_xlim(2.0, 10.0);
    handler_.commit_axes_limits_edit(fig_.get(), &axes(), old_x, old_y, "inspector-xlim:1");
    EXPECT_DOUBLE_EQ(avm.visual_xlim().min, 2.0);

    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(avm.visual_xlim().min, 0.0);
    EXPECT_DOUBLE_EQ(avm.visual_xlim().max, 10.0);
}

// QA S3-27: live data scrolls the limits under a still pointer; the status
// bar readout follows the limits, not only mouse moves.
TEST_F(ViewInputFixture, CursorReadoutFollowsTheLimitsUnderAStillPointer)
{
    handler_.on_mouse_move(px(0.5), py(0.5));
    ASSERT_TRUE(handler_.cursor_readout().valid);
    EXPECT_NEAR(handler_.cursor_readout().data_x, 5.0, 1e-6);
    axes().xlim(10.0, 20.0);   // the view follows newer samples
    axes().ylim(-10.0, 0.0);
    handler_.refresh_cursor_readout();
    EXPECT_NEAR(handler_.cursor_readout().data_x, 15.0, 1e-6);
    EXPECT_NEAR(handler_.cursor_readout().data_y, -5.0, 1e-6);
}

// Wheel steps ease in: the point under the pointer stays where it is in every
// frame, and the view ends where the steps lead without easing.
TEST_F(ViewInputFixture, WheelStepsEaseInAboutThePointer)
{
    constexpr float FRAME = 1.0f / 60.0f;
    fig_->subplot(2, 1, 2);
    Axes& peer = *fig_->axes()[1];
    fig_->compute_layout();
    links_.link(&axes(), &peer, LinkAxis::X);
    axes().yscale(ScaleType::Log10);
    const auto reset = [&]()
    {
        axes().xlim(0.0, 10.0);
        axes().ylim(1.0, 1e4);
        peer.xlim(0.0, 10.0);
    };
    const double x = px(0.3);
    const double y = py(0.8);

    reset();
    for (int i = 0; i < 4; ++i)
        handler_.on_scroll(0.0, 1.0, x, y);
    const AxisLimits want_x = axes().x_limits();
    const AxisLimits want_y = axes().y_limits();

    reset();
    handler_.set_smooth_wheel(true);
    double at_x = 0.0;
    double at_y = 0.0;
    handler_.screen_to_data(x, y, at_x, at_y);
    double span = 10.0;
    for (int i = 0; i < 4; ++i)
    {
        handler_.on_scroll(0.0, 1.0, x, y);
        EXPECT_DOUBLE_EQ(axes().x_limits().max - axes().x_limits().min, span);   // no jump
        for (int f = 0; f < 2; ++f)
        {
            handler_.update(FRAME);
            const double now = axes().x_limits().max - axes().x_limits().min;
            EXPECT_LT(now, span);
            span      = now;
            double dx = 0.0;
            double dy = 0.0;
            handler_.screen_to_data(x, y, dx, dy);
            EXPECT_NEAR(dx, at_x, 1e-9);
            EXPECT_NEAR(dy, at_y, 1e-6 * at_y);
        }
    }
    EXPECT_TRUE(handler_.has_active_animations());
    for (int f = 0; f < 8; ++f)
        handler_.update(FRAME);
    EXPECT_FALSE(handler_.has_active_animations());
    EXPECT_NEAR(axes().x_limits().min, want_x.min, 1e-9);
    EXPECT_NEAR(axes().x_limits().max, want_x.max, 1e-9);
    EXPECT_NEAR(axes().y_limits().min, want_y.min, 1e-9 * want_y.min);
    EXPECT_NEAR(axes().y_limits().max, want_y.max, 1e-9 * want_y.max);
    EXPECT_NEAR(peer.x_limits().max, want_x.max, 1e-9);

    const AxisLimits rest = axes().x_limits();
    handler_.update(FRAME);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, rest.min);

    // One burst, one step back.
    EXPECT_TRUE(handler_.view_back());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 10.0);
}

TEST_F(ViewInputFixture, FineWheelStepsAndOtherChangesDoNotWait)
{
    handler_.set_smooth_wheel(true);
    // Another view set meanwhile stays.
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    handler_.update(1.0f / 60.0f);
    axes().xlim(3.0, 4.0);
    handler_.update(1.0f / 60.0f);
    handler_.update(1.0f / 60.0f);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 3.0);
    EXPECT_FALSE(handler_.has_active_animations());

    // A touchpad's steps apply at once, a larger one among them too.
    handler_.on_scroll(0.0, 0.25, px(0.5), py(0.5));
    const double span = axes().x_limits().max - axes().x_limits().min;
    EXPECT_LT(span, 1.0);
    handler_.on_scroll(0.0, 2.0, px(0.5), py(0.5));
    EXPECT_LT(axes().x_limits().max - axes().x_limits().min, span);
    EXPECT_FALSE(handler_.has_active_animations());
}

// The zoom of a right-drag follows from where the pointer is, however many
// events took it there.
TEST_F(ViewInputFixture, RightDragZoomDoesNotDependOnTheEventRate)
{
    const auto zoomed = [&](int events)
    {
        axes().xlim(0.0, 10.0);
        const double x0 = px(0.4);
        handler_.on_mouse_button(1, kPress, 0, x0, py(0.5));
        for (int i = 1; i <= events; ++i)
            handler_.on_mouse_move(x0 + 200.0 * i / events, py(0.5));
        const double span = axes().x_limits().max - axes().x_limits().min;
        // Back to the start of the zoom: the first view again.
        handler_.on_mouse_move(x0 + 10.0, py(0.5));
        EXPECT_NEAR(axes().x_limits().max - axes().x_limits().min, 10.0, 1e-6);
        handler_.on_mouse_button(1, kRelease, 0, x0 + 10.0, py(0.5));
        return span;
    };
    const double slow = zoomed(100);
    EXPECT_NEAR(slow, 10.0 * std::exp(-0.005 * 190.0), 1e-6);
    EXPECT_NEAR(zoomed(2), slow, 1e-6);
    EXPECT_NEAR(zoomed(1), slow, 1e-6);
}

TEST_F(ViewInputFixture, ReducedMotionGoesToTheEndAtOnce)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    handler_.set_smooth_wheel(true);
    handler_.set_reduced_motion(true);
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    EXPECT_NEAR(axes().x_limits().max - axes().x_limits().min, 8.0, 1e-5);
    handler_.zoom_view(&axes(), {1.0, 2.0}, {3.0, 4.0}, "Zoom");
    handler_.update(1.0f / 60.0f);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 1.0);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 4.0);
    EXPECT_FALSE(handler_.has_active_animations());
}

// What counts as a click grows with the UI scale.
TEST_F(ViewInputFixture, ClickDistanceFollowsTheUiScale)
{
    const auto drag = [&](double way)
    {
        axes().xlim(0.0, 10.0);
        handler_.on_mouse_button(0, kPress, 0, px(0.5), py(0.5));
        handler_.on_mouse_move(px(0.5) + way, py(0.5));
        const double moved = std::abs(axes().x_limits().min);
        handler_.on_mouse_button(0, 0, 0, px(0.5) + way, py(0.5));
        return moved > 0.0;
    };
    EXPECT_TRUE(drag(8.0));
    handler_.set_ui_scale(2.0f);
    EXPECT_TRUE(drag(12.0));
    EXPECT_FALSE(drag(8.0));
}

TEST_F(ViewInputFixture, AFitOfA3DPlotIsAnimated)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    auto&                    ax3 = fig_->subplot3d(1, 1, 1);
    const std::vector<float> v{0.0f, 1.0f, 2.0f};
    ax3.line3d(v, v, v);
    ax3.auto_fit();
    const AxisLimits fit  = ax3.x_limits();
    const float      dist = ax3.camera().distance;
    ax3.xlim(0.5, 0.6);
    ax3.camera().distance = dist * 3.0f;

    handler_.fit_axes3d(&ax3, "Fit");
    EXPECT_DOUBLE_EQ(ax3.x_limits().min, 0.5);
    handler_.update(1.0f / 60.0f);
    EXPECT_LT(ax3.camera().distance, dist * 3.0f);
    EXPECT_GT(ax3.camera().distance, dist);
    for (int i = 0; i < 30; ++i)
        handler_.update(1.0f / 60.0f);
    EXPECT_FALSE(handler_.has_active_animations());
    EXPECT_FLOAT_EQ(ax3.camera().distance, dist);
    EXPECT_DOUBLE_EQ(ax3.x_limits().min, fit.min);
    EXPECT_DOUBLE_EQ(ax3.x_limits().max, fit.max);
}

// The right Y axis goes back with the left one, also when the view it goes back
// to is an automatic one.
TEST_F(ViewInputFixture, ViewChangesOfARightAxisAreUndone)
{
    AnimationController anim;
    add_ramp(axes());
    Axes& right = axes().twinx();
    right.line(std::vector<float>{0.0f, 100.0f}, std::vector<float>{-3.0f, 3.0f});
    axes().auto_fit();
    fig_->compute_layout();
    const auto draw = [&]
    {
        for (int i = 0; i < 20; ++i)
        {
            handler_.update(0.05f);
            axes().sync_twin_y();   // as the renderer does
        }
    };
    draw();
    const AxisLimits left0  = axes().y_limits();
    const AxisLimits right0 = right.y_limits();

    const auto wheel     = [&] { handler_.on_scroll(0.0, 3.0, px(0.5), py(0.3)); };
    const auto pan       = [&] { drag(kLeft, px(0.5), py(0.5), px(0.6), py(0.8)); };
    const auto box       = [&] { drag(kLeft, px(0.3), py(0.2), px(0.6), py(0.6), kCtrl); };
    const auto rightdrag = [&] { drag(1, px(0.5), py(0.5), px(0.5) + 4.0, py(0.2)); };
    int        step      = 0;
    for (const bool animated : {false, true})
    {
        handler_.set_animation_controller(animated ? &anim : nullptr);
        handler_.set_smooth_wheel(animated);
        for (const std::function<void()>& gesture :
             std::vector<std::function<void()>>{wheel, pan, box, rightdrag})
        {
            SCOPED_TRACE(step++);
            gesture();
            draw();
            const AxisLimits left1  = axes().y_limits();
            const AxisLimits right1 = right.y_limits();
            EXPECT_NE(left1.min, left0.min);
            // Both moved by the same share of their range.
            EXPECT_NEAR((right1.min - right0.min) / (right0.max - right0.min),
                        (left1.min - left0.min) / (left0.max - left0.min),
                        1e-9);

            ASSERT_TRUE(handler_.view_back());
            draw();
            EXPECT_DOUBLE_EQ(axes().y_limits().min, left0.min);
            EXPECT_DOUBLE_EQ(right.y_limits().min, right0.min);
            EXPECT_DOUBLE_EQ(right.y_limits().max, right0.max);
            EXPECT_FALSE(right.explicit_ylim().has_value());

            ASSERT_TRUE(handler_.view_forward());
            draw();
            EXPECT_NEAR(axes().y_limits().min, left1.min, 1e-9);
            EXPECT_NEAR(right.y_limits().min, right1.min, 1e-9);
            EXPECT_NEAR(right.y_limits().max, right1.max, 1e-9);
            ASSERT_TRUE(undo_.undo());
            draw();
            EXPECT_DOUBLE_EQ(right.y_limits().max, right0.max);
        }
    }

    // A zoom of the right axis alone, then one of the plot.
    handler_.on_scroll(0.0, 3.0, vp().x + vp().w + 20.0, py(0.3));
    draw();
    handler_.on_scroll(0.0, 3.0, px(0.5), py(0.3));
    draw();
    ASSERT_TRUE(undo_.undo());
    draw();
    EXPECT_DOUBLE_EQ(axes().y_limits().min, left0.min);
    EXPECT_DOUBLE_EQ(right.y_limits().min, right0.min);

    // The left axis typed into the Inspector.
    const AxisLimits x = axes().x_limits();
    axes().ylim(10.0, 20.0);
    handler_.commit_axes_limits_edit(fig_.get(), &axes(), x, left0, "inspector-ylim:1");
    draw();
    EXPECT_NE(right.y_limits().min, right0.min);
    ASSERT_TRUE(undo_.undo());
    draw();
    EXPECT_NEAR(right.y_limits().min, right0.min, 1e-9);
    EXPECT_NEAR(right.y_limits().max, right0.max, 1e-9);
}

// A run of view changes is one undo step, also when they were in several plots.
TEST_F(ViewInputFixture, UndoOfARunTakesEveryPlotBack)
{
    Axes& other = fig_->subplot(2, 1, 2);
    other.xlim(0.0, 10.0);
    other.ylim(0.0, 10.0);
    fig_->compute_layout();
    const auto zoom = [&](const Axes& ax)
    {
        const Rect& r = ax.viewport();
        handler_.on_scroll(0.0, 2.0, r.x + r.w * 0.5, r.y + r.h * 0.5);
    };
    zoom(axes());
    zoom(other);
    const double a = axes().x_limits().min;
    const double b = other.x_limits().min;
    ASSERT_GT(a, 0.0);
    ASSERT_GT(b, 0.0);
    ASSERT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 0.0);
    ASSERT_TRUE(undo_.redo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, a);
    EXPECT_DOUBLE_EQ(other.x_limits().min, b);

    // The zoom of the second plot is taken back alone, then the first is
    // changed again: redo brings only what was there.
    ASSERT_TRUE(handler_.view_back());
    EXPECT_DOUBLE_EQ(other.x_limits().min, 0.0);
    zoom(axes());
    ASSERT_TRUE(undo_.undo());
    ASSERT_TRUE(undo_.redo());
    EXPECT_GT(axes().x_limits().min, a);
    EXPECT_DOUBLE_EQ(other.x_limits().min, 0.0);
}

namespace
{
// Two 3D plots of the same data, linked on all axes.
struct Linked3D
{
    Linked3D(Figure& fig, AxisLinkManager& links)
        : a(fig.subplot3d(1, 2, 1)), b(fig.subplot3d(1, 2, 2))
    {
        const std::vector<float> v{0.0f, 1.0f, 2.0f};
        for (Axes3D* ax : {&a, &b})
        {
            ax->line3d(v, v, v);
            ax->auto_fit();
        }
        fig.compute_layout();
        links.link_3d(&a, &b);
        fit = a.x_limits();
    }
    double x(const Axes3D& ax, double f) const { return ax.viewport().x + ax.viewport().w * f; }
    double y(const Axes3D& ax, double f) const { return ax.viewport().y + ax.viewport().h * f; }

    Axes3D&    a;
    Axes3D&    b;
    AxisLimits fit;
};
}   // namespace

// Ctrl+Z and Back after a pan or a range zoom take linked 3D plots back together.
TEST_F(ViewInputFixture, Linked3DPlotsGoBackTogether)
{
    fig_ = std::make_unique<Figure>(FigureConfig{800, 600});
    Linked3D p(*fig_, links_);
    handler_.set_figure(fig_.get());

    const auto pan = [&]
    { drag(kLeft, p.x(p.a, 0.3), p.y(p.a, 0.7), p.x(p.a, 0.6), p.y(p.a, 0.7), kShift); };
    const auto zoom = [&] { handler_.on_scroll(0.0, 2.0, p.x(p.a, 0.5), p.y(p.a, 0.5), kShift); };
    for (const std::function<void()>& gesture : std::vector<std::function<void()>>{pan, zoom})
    {
        gesture();
        const AxisLimits moved = p.a.x_limits();
        ASSERT_NE(moved.min, p.fit.min);
        ASSERT_DOUBLE_EQ(p.b.x_limits().min, moved.min);

        ASSERT_TRUE(undo_.undo());
        EXPECT_DOUBLE_EQ(p.a.x_limits().min, p.fit.min);
        EXPECT_DOUBLE_EQ(p.b.x_limits().min, p.fit.min);
        EXPECT_DOUBLE_EQ(p.b.x_limits().max, p.fit.max);
        ASSERT_TRUE(undo_.redo());
        EXPECT_DOUBLE_EQ(p.b.x_limits().min, moved.min);
        ASSERT_TRUE(handler_.view_back());
        EXPECT_DOUBLE_EQ(p.b.x_limits().min, p.fit.min);
    }
}

// Home and Fit of linked 3D plots end at the fit, also when the second plot is
// turned back at the same time.
TEST_F(ViewInputFixture, AFitOfLinked3DPlotsGetsThere)
{
    AnimationController anim;
    handler_.set_animation_controller(&anim);
    fig_ = std::make_unique<Figure>(FigureConfig{800, 600});
    Linked3D p(*fig_, links_);
    handler_.set_figure(fig_.get());
    const float azimuth = p.b.camera().azimuth;

    p.b.camera().azimuth += 20.0f;
    p.a.xlim(5.0, 7.0);
    links_.propagate_from_3d(&p.a);
    const ViewState before = handler_.capture_figure_view_3d(*fig_);
    for (Axes3D* ax : {&p.a, &p.b})
        ax->auto_fit();
    p.b.camera().azimuth = azimuth;
    handler_.ease_3d_views_from(before);
    for (int i = 0; i < 60; ++i)
        handler_.update(1.0f / 60.0f);
    EXPECT_DOUBLE_EQ(p.a.x_limits().min, p.fit.min);
    EXPECT_DOUBLE_EQ(p.a.x_limits().max, p.fit.max);
    EXPECT_DOUBLE_EQ(p.b.x_limits().min, p.fit.min);
    EXPECT_DOUBLE_EQ(p.b.x_limits().max, p.fit.max);
    EXPECT_FLOAT_EQ(p.b.camera().azimuth, azimuth);
}

// A 3D plot cannot be zoomed out until its ranges are no longer numbers.
TEST_F(ViewInputFixture, ZoomingOutA3DPlotStops)
{
    fig_ = std::make_unique<Figure>(FigureConfig{800, 600});
    Linked3D p(*fig_, links_);
    handler_.set_figure(fig_.get());
    for (int i = 0; i < 200; ++i)
        for (const double to : {-3000.0, 3000.0})
        {
            const AxisLimits before = p.a.x_limits();
            drag(1, p.x(p.a, 0.5), p.y(p.a, 0.5), p.x(p.a, 0.5) + to, p.y(p.a, 0.5));
            if (p.a.x_limits().max - p.a.x_limits().min < before.max - before.min)
                undo_.undo();   // that way zooms in
        }
    for (const AxisLimits& l : {p.a.x_limits(), p.a.y_limits(), p.a.z_limits()})
    {
        EXPECT_TRUE(std::isfinite(l.min) && std::isfinite(l.max));
        EXPECT_LE(l.max - l.min, 1e16);
    }
    for (int i = 0; i < 2000; ++i)
        handler_.on_scroll(0.0, -10.0, p.x(p.a, 0.5), p.y(p.a, 0.5), kShift);
    EXPECT_LE(p.a.x_limits().max - p.a.x_limits().min, 1e16);
    EXPECT_LE(p.a.z_limits().max - p.a.z_limits().min, 1e16);
}

// Linked axes that run backwards fit the data of them all too.
TEST_F(ViewInputFixture, AFitOfReversedLinkedAxesFitsAllTheirData)
{
    const auto line = [](Axes& ax, float x1)
    { ax.line(std::vector<float>{0.0f, x1}, std::vector<float>{0.0f, x1}); };
    Axes& wider = fig_->subplot(2, 1, 2);
    line(axes(), 100.0f);
    line(wider, 1000.0f);
    links_.link(&axes(), &wider, LinkAxis::Both);
    for (Axes* ax : {&axes(), &wider})
    {
        ax->xlim(40.0, 20.0);
        ax->ylim(40.0, 20.0);
    }
    handler_.fit_axes_with_links(&axes(), "Fit");
    for (Axes* ax : {&axes(), &wider})
    {
        EXPECT_GE(ax->x_limits().min, 1000.0);
        EXPECT_LE(ax->x_limits().max, 0.0);
        EXPECT_GE(ax->y_limits().min, 1000.0);
        EXPECT_LE(ax->y_limits().max, 0.0);
    }
}

// A double-click on the Y tick labels fits bars, stems and images as well, and
// bars stand on the axis as after Fit.
TEST_F(ViewInputFixture, FitYLooksAtEverySeriesType)
{
    GestureRecognizer gesture;
    handler_.set_gesture_recognizer(&gesture);
    std::vector<float> x, bars, line;
    for (int i = 0; i < 20; ++i)
    {
        x.push_back(static_cast<float>(i));
        line.push_back(4.0f + 0.1f * static_cast<float>(i));
        bars.push_back(10.0f + static_cast<float>(i));
    }
    axes().line(x, line);
    axes().bar(x, bars);
    axes().auto_fit();
    const AxisLimits fit = axes().y_limits();
    ASSERT_GE(fit.max, 29.0);

    const auto fit_y = [&]
    {
        gesture.cancel_click();
        axes().ylim(-500.0, 500.0);
        for (int i = 0; i < 2; ++i)
        {
            handler_.on_mouse_button(kLeft, kPress, 0, vp().x - 20.0, py(0.5));
            handler_.on_mouse_button(kLeft, kRelease, 0, vp().x - 20.0, py(0.5));
        }
        return axes().y_limits();
    };
    const AxisLimits all = fit_y();
    EXPECT_NEAR(all.min, fit.min, 1e-6);
    EXPECT_NEAR(all.max, fit.max, 1e-6);

    // Only the bars on screen.
    axes().xlim(-1.0, 4.5);
    const AxisLimits some = fit_y();
    EXPECT_GE(some.max, 14.0);
    EXPECT_LT(some.max, 16.0);

    axes().imshow(std::vector<float>(4, 1.0f), 2, 2).extent(0.0, 3.0, -50.0, 50.0);
    const AxisLimits image = fit_y();
    EXPECT_LE(image.min, -50.0);
    EXPECT_GE(image.max, 50.0);
}

// With larger text the tick labels take more room, and the band that zooms and
// pans their axis covers them.
TEST_F(ViewInputFixture, TheGuttersGrowWithTheText)
{
    axes().twinx();
    axes().set_text_scale(2.0f);
    Axes* hit = nullptr;
    EXPECT_EQ(handler_.hit_test_gutter(px(0.5), vp().y + vp().h + 60.0, &hit), AxisGutter::X);
    EXPECT_EQ(handler_.hit_test_gutter(vp().x - 110.0, py(0.5), &hit), AxisGutter::Y);
    EXPECT_EQ(hit, &axes());
    EXPECT_EQ(handler_.hit_test_gutter(vp().x + vp().w + 110.0, py(0.5), &hit), AxisGutter::Y);
    EXPECT_EQ(hit, axes().twin());
    axes().set_text_scale(1.0f);
    EXPECT_EQ(handler_.hit_test_gutter(px(0.5), vp().y + vp().h + 60.0, &hit), AxisGutter::None);
}

// A box zoom dragged past the plot ends at its edge.
TEST_F(ViewInputFixture, ABoxZoomStaysInsideThePlot)
{
    for (const int mods : {0, kCtrl})
    {
        SCOPED_TRACE(mods);
        handler_.set_tool_mode(mods == 0 ? ToolMode::BoxZoom : ToolMode::Pan);
        handler_.on_mouse_button(kLeft, kPress, mods, px(0.5), py(0.5));
        handler_.on_mouse_move(vp().x - 60.0, vp().y + vp().h + 30.0);
        EXPECT_DOUBLE_EQ(handler_.box_zoom_rect().x1, vp().x);
        EXPECT_DOUBLE_EQ(handler_.box_zoom_rect().y1, static_cast<double>(vp().y) + vp().h);
        handler_.on_mouse_button(kLeft, kRelease, mods, vp().x - 60.0, vp().y + vp().h + 30.0);
        EXPECT_NEAR(axes().x_limits().min, 0.0, 1e-9);
        EXPECT_NEAR(axes().x_limits().max, 5.0, 1e-9);
        EXPECT_NEAR(axes().y_limits().min, 0.0, 1e-9);
        EXPECT_NEAR(axes().y_limits().max, 5.0, 1e-9);
        ASSERT_TRUE(undo_.undo());
    }
}

TEST_F(ViewInputFixture, ClosingTheFigureDropsItsHistory)
{
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5));
    ASSERT_EQ(undo_.undo_count(), 1u);
    handler_.clear_figure_cache(fig_.get());
    EXPECT_EQ(handler_.view_history_store().find(fig_.get()), nullptr);
    const auto x = axes().x_limits();
    // The undo step can no longer reach the figure: a harmless no-op.
    EXPECT_TRUE(undo_.undo());
    EXPECT_DOUBLE_EQ(axes().x_limits().min, x.min);
}

// ─── Fit Y to Visible, Keep Y Fitted ────────────────────────────────────────

namespace
{
// x = 0..100 and y = scale * x, so the visible part of y follows from x.
void add_slope(Axes& ax, double scale = 1.0)
{
    std::vector<double> x;
    std::vector<double> y;
    for (int i = 0; i <= 100; ++i)
    {
        x.push_back(i);
        y.push_back(scale * i);
    }
    ax.line(x, y);
}

// The y range shows lo..hi with a small margin.
void expect_fits(const Axes& ax, double lo, double hi)
{
    const AxisLimits y = ax.y_limits();
    const double     m = 0.1 * std::abs(hi - lo);
    EXPECT_LE(std::min(y.min, y.max), lo);
    EXPECT_GE(std::min(y.min, y.max), lo - m);
    EXPECT_GE(std::max(y.min, y.max), hi);
    EXPECT_LE(std::max(y.min, y.max), hi + m);
}
}   // namespace

class FitYFixture : public ViewInputFixture
{
   protected:
    void SetUp() override
    {
        ViewInputFixture::SetUp();
        add_slope(axes());
        axes().xlim(10.0, 20.0);
        axes().ylim(0.0, 100.0);
        handler_.set_animation_controller(&anim_);
    }

    void frame() { handler_.update(1.0f / 60.0f); }
    void settle()
    {
        for (int i = 0; i < 120; ++i)
        {
            anim_.update(1.0f / 60.0f);
            frame();
        }
        EXPECT_FALSE(handler_.has_active_animations());
    }
    void keep(bool on = true)
    {
        handler_.set_keep_y_fitted(&axes(), on);
        settle();
    }

    AnimationController anim_;
};

TEST_F(FitYFixture, FitYToVisibleFitsLinkedPlotsAndBothSidesInOneStep)
{
    Axes& right = axes().twinx();
    add_slope(right, 1000.0);
    auto  other_fig = std::make_unique<Figure>(FigureConfig{800, 600});
    Axes& other     = other_fig->subplot(1, 1, 1);
    add_slope(other, -1.0);
    other.xlim(30.0, 40.0);
    links_.link(&axes(), &other, LinkAxis::X);
    other.xlim(10.0, 20.0);
    other.ylim(-500.0, 500.0);

    handler_.fit_y_visible(&axes());
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 100.0);   // moves there
    settle();
    expect_fits(axes(), 10.0, 20.0);
    expect_fits(right, 10000.0, 20000.0);
    expect_fits(other, -20.0, -10.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 10.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 20.0);
    EXPECT_FALSE(axes().keep_y_fitted());

    ASSERT_NE(history(), nullptr);
    EXPECT_EQ(history()->size(), 1u);
    ASSERT_TRUE(undo_.undo());
    settle();
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 100.0);
    EXPECT_DOUBLE_EQ(other.y_limits().max, 500.0);

    // Already fitted: nothing to undo.
    ASSERT_TRUE(undo_.redo());
    settle();
    expect_fits(axes(), 10.0, 20.0);
    const size_t steps = history()->size();
    handler_.fit_y_visible(&axes());
    settle();
    EXPECT_EQ(history()->size(), steps);
}

TEST_F(FitYFixture, ShiftAFitsYAndLeavesX)
{
    handler_.set_active_axes(&axes());
    handler_.on_key(65, 1, 1);   // Shift+A
    settle();
    expect_fits(axes(), 10.0, 20.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().min, 10.0);
    EXPECT_DOUBLE_EQ(axes().x_limits().max, 20.0);
}

TEST_F(FitYFixture, FitYToVisibleKeepsTheWayAxesRunAndWithoutSamplesChangesNothing)
{
    axes().ylim(100.0, 0.0);
    handler_.fit_y_visible(&axes());
    settle();
    expect_fits(axes(), 10.0, 20.0);
    EXPECT_GT(axes().y_limits().min, axes().y_limits().max);

    axes().xlim(200.0, 300.0);
    const AxisLimits before = axes().y_limits();
    handler_.fit_y_visible(&axes());
    settle();
    EXPECT_DOUBLE_EQ(axes().y_limits().min, before.min);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, before.max);

    handler_.fit_y_visible(nullptr);
    handler_.set_keep_y_fitted(nullptr, true);
}

TEST_F(FitYFixture, KeptYWaitsForTheEndOfADragThenMovesToTheFit)
{
    keep();
    EXPECT_TRUE(axes().keep_y_fitted());
    expect_fits(axes(), 10.0, 20.0);
    const AxisLimits held = axes().y_limits();

    // To the left by half the view, and up: the x range moves, y does not.
    handler_.on_mouse_button(kLeft, kPress, 0, px(0.75), py(0.5));
    for (double f : {0.6, 0.4, 0.25})
    {
        handler_.on_mouse_move(px(f), py(0.7));
        frame();
        EXPECT_DOUBLE_EQ(axes().y_limits().min, held.min);
        EXPECT_DOUBLE_EQ(axes().y_limits().max, held.max);
    }
    EXPECT_NEAR(axes().x_limits().min, 15.0, 1e-6);
    handler_.on_mouse_button(kLeft, kRelease, 0, px(0.25), py(0.7));

    double top = held.max;
    int    n   = 0;
    for (; n < 120 && (n == 0 || handler_.has_active_animations()); ++n)
    {
        frame();
        EXPECT_GE(axes().y_limits().max, top);   // never back
        top = axes().y_limits().max;
    }
    EXPECT_GT(n, 4);   // not a jump
    const AxisLimits x = axes().x_limits();
    expect_fits(axes(), std::ceil(x.min), std::floor(x.max));
    EXPECT_TRUE(axes().keep_y_fitted());

    // One step back is the drag, with the y range that goes with it.
    ASSERT_TRUE(handler_.view_back());
    settle();
    EXPECT_NEAR(axes().x_limits().min, 10.0, 1e-9);
    expect_fits(axes(), 10.0, 20.0);
    EXPECT_TRUE(axes().keep_y_fitted());
}

TEST_F(FitYFixture, KeptYFollowsTheWheelTheBoxAndTheApi)
{
    keep();
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.2));   // both axes: x only
    settle();
    AxisLimits x = axes().x_limits();
    EXPECT_LT(x.max - x.min, 10.0);
    expect_fits(axes(), std::ceil(x.min), std::floor(x.max));
    EXPECT_TRUE(axes().keep_y_fitted());

    axes().xlim(0.0, 100.0);
    settle();
    expect_fits(axes(), 0.0, 100.0);

    // A box takes x; y is of the samples in it.
    drag(kLeft, px(0.4), py(0.1), px(0.6), py(0.2), kCtrl);
    settle();
    x = axes().x_limits();
    EXPECT_NEAR(x.min, 40.0, 0.5);
    EXPECT_NEAR(x.max, 60.0, 0.5);
    expect_fits(axes(), std::ceil(x.min), std::floor(x.max));
    EXPECT_TRUE(axes().keep_y_fitted());
}

TEST_F(FitYFixture, AYRangeSetByHandLeavesTheModeAndUndoBringsItBack)
{
    keep();
    const AxisLimits fitted = axes().y_limits();
    handler_.on_scroll(0.0, 1.0, px(0.5), py(0.5), kCtrl);   // y only
    settle();
    EXPECT_FALSE(axes().keep_y_fitted());
    EXPECT_LT(axes().y_limits().max - axes().y_limits().min, fitted.max - fitted.min);
    ASSERT_TRUE(handler_.view_back());
    settle();
    EXPECT_TRUE(axes().keep_y_fitted());
    EXPECT_NEAR(axes().y_limits().max, fitted.max, 1e-9);

    axes().ylim(1.0, 2.0);   // from a program
    EXPECT_FALSE(axes().keep_y_fitted());
    EXPECT_DOUBLE_EQ(axes().y_limits().max, 2.0);

    // Off: the range on screen stays, and x changes no longer move it.
    keep();
    const AxisLimits shown = axes().y_limits();
    keep(false);
    EXPECT_FALSE(axes().keep_y_fitted());
    axes().xlim(50.0, 60.0);
    settle();
    EXPECT_DOUBLE_EQ(axes().y_limits().min, shown.min);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, shown.max);
}

TEST_F(FitYFixture, OnlyTheSideMovedByHandLeavesTheMode)
{
    Axes& right = axes().twinx();
    add_slope(right, 1000.0);
    keep();
    ASSERT_TRUE(right.keep_y_fitted());
    expect_fits(right, 10000.0, 20000.0);
    right.ylim(0.0, 1.0e6);
    axes().xlim(50.0, 60.0);
    settle();
    EXPECT_TRUE(axes().keep_y_fitted());
    expect_fits(axes(), 50.0, 60.0);
    EXPECT_FALSE(right.keep_y_fitted());
    EXPECT_DOUBLE_EQ(right.y_limits().max, 1.0e6);
}

TEST_F(FitYFixture, KeptYOnLogReversedAndEmptyViews)
{
    axes().yscale(ScaleType::Log10);
    axes().ylim(1000.0, 0.1);   // runs down
    keep();
    AxisLimits y = axes().y_limits();
    EXPECT_GT(y.min, y.max);
    EXPECT_GT(y.max, 5.0);
    EXPECT_LE(y.max, 10.0);
    EXPECT_LT(y.min, 40.0);

    // No sample in view: the range stays.
    axes().xlim(200.0, 300.0);
    settle();
    EXPECT_DOUBLE_EQ(axes().y_limits().min, y.min);
    EXPECT_DOUBLE_EQ(axes().y_limits().max, y.max);
    axes().xlim(50.0, 60.0);
    settle();
    EXPECT_GT(axes().y_limits().max, 40.0);
    EXPECT_GT(axes().y_limits().min, axes().y_limits().max);
}

// Plots that are linked in y show one range; strips of states stay below the data in it.
TEST_F(FitYFixture, LinkedPlotsLeaveRoomForTheStripsOfOne)
{
    for (int i = 0; i < 4; ++i)
        axes().states(std::vector<double>{0.0, 100.0}, std::vector<std::string>{"on", "off"});
    auto  other_fig = std::make_unique<Figure>(FigureConfig{800, 600});
    Axes& other     = other_fig->subplot(1, 1, 1);
    add_slope(other, 10.0);
    other.xlim(10.0, 20.0);
    links_.link(&axes(), &other, LinkAxis::Y);
    const auto check = [&]
    {
        EXPECT_GE(axes().y_limits().max, 200.0);
        EXPECT_LE(axes_data_map(axes()).map_y(10.0), state_strips(axes())[0].row.y + 0.01);
    };
    handler_.fit_y_visible(&axes());
    settle();
    check();
    keep();
    check();
    links_.remove_from_all(&other);
}

// In a program without a window, and in an exported picture.
TEST(KeepYFitted, FollowsXAndTheWayTheAxisRunsWithoutAnInputHandler)
{
    Figure fig;
    Axes&  ax = fig.subplot(1, 1, 1);
    add_slope(ax);
    ax.xlim(10.0, 20.0);
    ax.ylim(100.0, 0.0);
    ax.keep_y_fitted(true);
    expect_fits(ax, 10.0, 20.0);
    EXPECT_GT(ax.y_limits().min, ax.y_limits().max);
    ax.xlim(50.0, 60.0);
    expect_fits(ax, 50.0, 60.0);
    EXPECT_GT(ax.y_limits().min, ax.y_limits().max);
}

TEST_F(FitYFixture, KeptYCountsVisibleSeriesAndBarsFromZero)
{
    std::vector<double> x{12.0, 15.0};
    std::vector<double> y{500.0, 700.0};
    auto&               tall = axes().line(x, y);
    keep();
    EXPECT_GT(axes().y_limits().max, 700.0);
    tall.visible(false);
    settle();
    expect_fits(axes(), 10.0, 20.0);

    tall.visible(true);
    axes().clear_series();
    axes().bar(x, y);
    settle();
    EXPECT_DOUBLE_EQ(axes().y_limits().min, 0.0);
    EXPECT_GT(axes().y_limits().max, 700.0);
}

TEST_F(FitYFixture, ReducedMotionFitsAtOnceAndAClosedFigureIsForgotten)
{
    handler_.set_reduced_motion(true);
    handler_.set_keep_y_fitted(&axes(), true);
    frame();
    frame();
    expect_fits(axes(), 10.0, 20.0);
    EXPECT_FALSE(handler_.has_active_animations());

    handler_.set_reduced_motion(false);
    axes().xlim(50.0, 60.0);
    handler_.fit_y_visible(&axes());
    handler_.clear_figure_cache(fig_.get());
    fig_.reset();
    handler_.update(1.0f / 60.0f);
}

// ─── Full window UI context: commands and shortcuts ─────────────────────────

#ifdef SPECTRA_USE_IMGUI

namespace
{

class NullBackend : public Backend
{
   public:
    bool           init(bool) override { return true; }
    void           shutdown() override {}
    void           wait_idle() override {}
    bool           create_surface(void*) override { return true; }
    bool           create_swapchain(uint32_t, uint32_t) override { return true; }
    bool           recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool           create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }
    PipelineHandle create_pipeline(PipelineType) override { return PipelineHandle{1}; }
    BufferHandle   create_buffer(BufferUsage, size_t) override { return BufferHandle{1}; }
    void           destroy_buffer(BufferHandle) override {}
    void           upload_buffer(BufferHandle, const void*, size_t, size_t) override {}
    TextureHandle  create_texture(uint32_t, uint32_t, const uint8_t*) override
    {
        return TextureHandle{1};
    }
    void     destroy_texture(TextureHandle) override {}
    bool     begin_frame(FrameProfiler*) override { return true; }
    void     end_frame(FrameProfiler*) override {}
    void     begin_render_pass(const Color&) override {}
    void     end_render_pass() override {}
    void     bind_pipeline(PipelineHandle) override {}
    void     bind_buffer(BufferHandle, uint32_t) override {}
    void     bind_index_buffer(BufferHandle) override {}
    void     bind_texture(TextureHandle, uint32_t) override {}
    void     push_constants(const SeriesPushConstants&) override {}
    void     set_viewport(float, float, float, float) override {}
    void     set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void     set_line_width(float) override {}
    void     draw(uint32_t, uint32_t) override {}
    void     draw_instanced(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void     draw_indexed(uint32_t, uint32_t, int32_t) override {}
    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }
};

class ViewUiFixture : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ui::ThemeManager::set_current(&theme_mgr_);
        theme_mgr_.ensure_initialized();
        renderer_ = std::make_unique<Renderer>(backend_, theme_mgr_);
        session_  = std::make_unique<SessionRuntime>(backend_, *renderer_, registry_);

        auto fig = std::make_unique<Figure>(FigureConfig{.width = 800, .height = 600});
        fig->subplot(1, 1, 1);
        fig->compute_layout();
        figure_     = fig.get();
        initial_id_ = registry_.register_figure(std::move(fig));

        WindowUIContextBuildOptions options;
        options.registry                 = &registry_;
        options.theme_mgr                = &theme_mgr_;
        options.initial_figure_id        = initial_id_;
        options.active_figure            = &active_figure_;
        options.active_figure_id         = &active_figure_id_;
        options.session                  = session_.get();
        options.create_imgui_integration = true;
        ui_                              = build_window_ui_context(options);
        ASSERT_NE(ui_, nullptr);
        active_figure_ = figure_;

        ui_->input_handler.set_figure(figure_);
        ui_->input_handler.set_active_axes(ax());
        ax()->xlim(0.0, 10.0);
        ax()->ylim(0.0, 10.0);
    }

    void TearDown() override
    {
        ui_.reset();
        session_.reset();
        renderer_.reset();
        ui::ThemeManager::set_current(nullptr);
    }

    Axes* ax() { return figure_->axes()[0].get(); }
    bool  press(int key, int mods) { return ui_->shortcut_mgr.on_key(key, kPress, mods); }

    NullBackend                      backend_;
    ui::ThemeManager                 theme_mgr_;
    FigureRegistry                   registry_;
    std::unique_ptr<Renderer>        renderer_;
    std::unique_ptr<SessionRuntime>  session_;
    std::unique_ptr<WindowUIContext> ui_;
    Figure*                          figure_           = nullptr;
    Figure*                          active_figure_    = nullptr;
    FigureId                         active_figure_id_ = INVALID_FIGURE_ID;
    FigureId                         initial_id_       = INVALID_FIGURE_ID;
};

constexpr int kKeyLeft  = 263;
constexpr int kKeyRight = 262;
constexpr int kKeyZ     = 90;
constexpr int kKeyY     = 89;

}   // namespace

TEST_F(ViewUiFixture, AltArrowsWalkTheViewHistory)
{
    ASSERT_TRUE(ui_->cmd_registry.execute("view.pan_right"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    const auto zoomed = ax()->x_limits();

    ASSERT_TRUE(press(kKeyLeft, kAlt));
    EXPECT_NEAR(ax()->x_limits().min, 1.0, 1e-9);
    ASSERT_TRUE(press(kKeyLeft, kAlt));
    EXPECT_NEAR(ax()->x_limits().min, 0.0, 1e-9);
    ASSERT_TRUE(press(kKeyRight, kAlt));
    ASSERT_TRUE(press(kKeyRight, kAlt));
    EXPECT_DOUBLE_EQ(ax()->x_limits().min, zoomed.min);

    // Plain arrows still pan.
    ASSERT_TRUE(press(kKeyLeft, 0));
    EXPECT_LT(ax()->x_limits().min, zoomed.min);
}

// QA S3-09: the = key and Zoom In stop where the wheel does, and say so.
TEST_F(ViewUiFixture, ZoomInStopsBeforeTicksBreakUp)
{
    const double c = 249.580224302;
    ax()->xlim(c - 125.0, c + 125.0);
    for (int i = 0; i < 250; ++i)
        ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    const auto x = ax()->x_limits();
    EXPECT_GE(x.max - x.min, c * std::numeric_limits<double>::epsilon() * 2000.0);
    EXPECT_LT(x.max - x.min, 1e-6);
    ASSERT_FALSE(ui_->toasts.empty());
    EXPECT_EQ(ui_->toasts.toasts().back().title, "Maximum zoom");
}

TEST_F(ViewUiFixture, PaletteCommandsAndCtrlZUndoViewChangesInOrder)
{
    ASSERT_NE(ui_->cmd_registry.find("view.back"), nullptr);
    ASSERT_NE(ui_->cmd_registry.find("view.forward"), nullptr);

    auto&       in = ui_->input_handler;
    const auto& v  = ax()->viewport();
    in.on_scroll(0.0, 1.0, v.x + v.w * 0.5, v.y + v.h * 0.5, kShift);   // zoom X
    ASSERT_TRUE(ui_->cmd_registry.execute("view.pan_up"));              // pan Y
    const auto after_x = ax()->x_limits();

    ASSERT_TRUE(ui_->cmd_registry.execute("view.back"));
    EXPECT_DOUBLE_EQ(ax()->y_limits().min, 0.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.forward"));
    EXPECT_NEAR(ax()->y_limits().min, 1.0, 1e-9);

    // Ctrl+Z undoes the zoom and the pan together (one run of navigation),
    // Ctrl+Y re-applies both.
    EXPECT_EQ(ui_->undo_mgr.undo_count(), 1u);
    ASSERT_TRUE(press(kKeyZ, kCtrl));
    EXPECT_DOUBLE_EQ(ax()->y_limits().min, 0.0);
    EXPECT_DOUBLE_EQ(ax()->x_limits().max, 10.0);
    ASSERT_TRUE(press(kKeyY, kCtrl));
    EXPECT_NEAR(ax()->y_limits().min, 1.0, 1e-9);
    EXPECT_DOUBLE_EQ(ax()->x_limits().max, after_x.max);
}

TEST_F(ViewUiFixture, FitYCommands)
{
    add_slope(*ax());
    const Command* once = ui_->cmd_registry.find("view.fit_y_visible");
    const Command* keep = ui_->cmd_registry.find("view.keep_y_fitted");
    ASSERT_TRUE(once && keep);
    EXPECT_TRUE(once->unavailable_reason().empty());
    ax()->ylim(-500.0, 500.0);
    ASSERT_TRUE(press(65, kShift));   // Shift+A
    for (int i = 0; i < 60; ++i)
        ui_->input_handler.update(1.0f / 60.0f);
    expect_fits(*ax(), 0.0, 10.0);
    EXPECT_FALSE(keep->checked());

    ASSERT_TRUE(ui_->cmd_registry.execute("view.keep_y_fitted"));
    EXPECT_TRUE(ax()->keep_y_fitted());
    EXPECT_TRUE(keep->checked());
    ASSERT_TRUE(ui_->cmd_registry.execute("view.keep_y_fitted"));
    EXPECT_FALSE(ax()->keep_y_fitted());

    active_figure_ = nullptr;
    ui_->fig_mgr   = nullptr;
    EXPECT_FALSE(once->unavailable_reason().empty());
}

TEST_F(ViewUiFixture, ResetAndAutofitAreRecorded)
{
    ax()->xlim(3.0, 4.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.autofit"));
    ui_->anim_controller.update(1.0f);
    EXPECT_NE(ax()->x_limits().min, 3.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.back"));
    EXPECT_DOUBLE_EQ(ax()->x_limits().min, 3.0);
    EXPECT_DOUBLE_EQ(ax()->x_limits().max, 4.0);

    // Reset view animates; Back cancels the animation and restores.
    ASSERT_TRUE(ui_->cmd_registry.execute("view.reset"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.back"));
    ui_->anim_controller.update(1.0f);
    EXPECT_DOUBLE_EQ(ax()->x_limits().min, 3.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.forward"));
    ui_->anim_controller.update(1.0f);
    EXPECT_NE(ax()->x_limits().min, 3.0);
}

// Home and R of a 3D plot are steps of the view history too, and one undo step.
TEST_F(ViewUiFixture, HomeAndResetOfA3DPlotAreRecorded)
{
    auto&                    ax3 = figure_->subplot3d(1, 2, 2);
    const std::vector<float> v{0.0f, 1.0f, 2.0f};
    ax3.line3d(v, v, v);
    ax3.auto_fit();
    figure_->compute_layout();
    const AxisLimits fit = ax3.x_limits();
    for (const char* command : {"view.home", "view.reset"})
    {
        SCOPED_TRACE(command);
        ax()->xlim(3.0, 4.0);
        ax3.xlim(0.5, 0.6);
        ui_->undo_mgr.clear();
        ASSERT_TRUE(ui_->cmd_registry.execute(command));
        for (int i = 0; i < 60; ++i)
            ui_->input_handler.update(1.0f / 60.0f);
        ui_->anim_controller.update(1.0f);
        ASSERT_DOUBLE_EQ(ax3.x_limits().min, fit.min);
        EXPECT_EQ(ui_->undo_mgr.undo_count(), 1u);

        // One step back for both plots.
        ASSERT_TRUE(press(kKeyLeft, kAlt));
        EXPECT_DOUBLE_EQ(ax3.x_limits().min, 0.5);
        EXPECT_DOUBLE_EQ(ax3.x_limits().max, 0.6);
        EXPECT_DOUBLE_EQ(ax()->x_limits().min, 3.0);
        ASSERT_TRUE(press(kKeyRight, kAlt));
        EXPECT_DOUBLE_EQ(ax3.x_limits().min, fit.min);
        ASSERT_TRUE(ui_->undo_mgr.undo());
        EXPECT_DOUBLE_EQ(ax3.x_limits().min, 0.5);
        EXPECT_DOUBLE_EQ(ax()->x_limits().min, 3.0);
    }
}

// The - key stops where the wheel does.
TEST_F(ViewUiFixture, KeyboardZoomOutStopsAtTheWidestView)
{
    ASSERT_NE(ui_->input_handler.keyboard_axes(), nullptr);
    for (int i = 0; i < 400; ++i)
        ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_out"));
    const AxisLimits x = ax()->x_limits();
    EXPECT_GT(x.max - x.min, 1e12);
    EXPECT_LE(x.max - x.min, MAX_LINEAR_SPAN);
}

// QA S3-31: arrow pan, = / - zoom and A (fit) act on the last plot the
// pointer was over when the pointer is now on the menu or status bar.
TEST_F(ViewUiFixture, KeyboardViewCommandsWorkWithThePointerOffThePlot)
{
    auto&       in = ui_->input_handler;
    const auto& v  = ax()->viewport();
    in.on_mouse_move(v.x + v.w * 0.5, v.y + v.h * 0.5);   // over the plot
    in.on_mouse_move(4.0, 598.0);                         // status bar
    ASSERT_EQ(in.active_axes(), nullptr);

    ASSERT_TRUE(ui_->cmd_registry.execute("view.pan_right"));
    EXPECT_NEAR(ax()->x_limits().min, 1.0, 1e-9);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    EXPECT_LT(ax()->x_limits().max - ax()->x_limits().min, 9.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_out"));
    ax()->line(std::vector<float>{0.0f, 100.0f}, std::vector<float>{0.0f, 50.0f});
    ASSERT_TRUE(ui_->cmd_registry.execute("view.autofit"));
    ui_->anim_controller.update(1.0f);
    EXPECT_GT(ax()->x_limits().max, 90.0);

    // Never hovered: the figure's first plot.
    InputHandler fresh;
    fresh.set_figure(figure_);
    EXPECT_EQ(fresh.keyboard_axes(), ax());
}

// QA S3-14: = then - returns to the same view (the factors are inverses), on
// the data centre as well as with no data.
TEST_F(ViewUiFixture, ZoomInThenZoomOutRestoresTheView)
{
    ax()->line(std::vector<float>{0.0f, 500.0f}, std::vector<float>{0.0f, 20.0f});
    ax()->xlim(-25.0, 525.0);
    ax()->ylim(-1.0, 21.0);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    EXPECT_NEAR(ax()->x_limits().max - ax()->x_limits().min, 440.0, 1e-9);
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_out"));
    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_out"));
    EXPECT_NEAR(ax()->x_limits().min, -25.0, 1e-9);
    EXPECT_NEAR(ax()->x_limits().max, 525.0, 1e-9);
    EXPECT_NEAR(ax()->y_limits().min, -1.0, 1e-9);
    EXPECT_NEAR(ax()->y_limits().max, 21.0, 1e-9);
}

// QA S3-32: D pins a data tip at the view centre from the keyboard; it is
// selected, so the arrows step it and = zooms about it.
TEST_F(ViewUiFixture, KeyboardDataTipAtTheViewCentre)
{
    std::vector<float> x, y;
    for (int i = 0; i <= 10; ++i)
    {
        x.push_back(static_cast<float>(i));
        y.push_back(static_cast<float>((i - 7) * (i - 7)));   // trough at x = 7
    }
    ax()->line(x, y).label("v");
    ax()->xlim(0.0, 10.0);
    ax()->ylim(0.0, 50.0);
    ASSERT_NE(ui_->data_interaction, nullptr);
    auto& di = *ui_->data_interaction;

    constexpr int kKeyD = 68;
    ASSERT_TRUE(press(kKeyD, 0));
    ASSERT_EQ(di.markers().size(), 1u);
    EXPECT_TRUE(di.markers()[0].selected);
    EXPECT_EQ(di.markers()[0].point_index, 5u);
    EXPECT_DOUBLE_EQ(di.markers()[0].data_y, 4.0);

    ASSERT_TRUE(press(kKeyRight, 0));   // steps the tip, not the view
    EXPECT_EQ(di.markers()[0].point_index, 6u);
    EXPECT_DOUBLE_EQ(ax()->x_limits().min, 0.0);

    ASSERT_TRUE(ui_->cmd_registry.execute("view.zoom_in"));
    EXPECT_NEAR(0.5 * (ax()->x_limits().min + ax()->x_limits().max), 6.0, 1e-9);
    EXPECT_NEAR(0.5 * (ax()->y_limits().min + ax()->y_limits().max), 1.0, 1e-9);

    // D on the sample that already has a tip selects it, no duplicate.
    ax()->xlim(5.0, 7.0);
    ASSERT_TRUE(press(kKeyD, 0));
    EXPECT_EQ(di.markers().size(), 1u);
}

#endif   // SPECTRA_USE_IMGUI

// A figure that is destroyed while not shown by the handler must still lose
// its in-flight limit animations: they hold raw Axes* pointers, and
// AnimationController::update() wrote limits into the freed axes (QA fuzz
// SIGSEGV in Axes::xlim, 2026-11-22).
TEST(InputHandlerFigureCache, ClearingAnotherFigureCancelsItsAnimations)
{
    Figure a({320, 240});
    Figure b({320, 240});
    auto&  ax_a = a.subplot(1, 1, 1);
    b.subplot(1, 1, 1);

    AnimationController anim;
    InputHandler        handler;
    handler.set_animation_controller(&anim);
    handler.set_figure(&a);
    anim.animate_axis_limits(ax_a, {0.0, 1.0}, {0.0, 1.0}, 1.0f, ease::ease_out);
    ASSERT_TRUE(anim.has_active_animations());

    handler.set_figure(&b);           // the handler moved on to another figure
    handler.clear_figure_cache(&a);   // figure a is about to be destroyed
    anim.update(0.016f);              // drop finished entries
    EXPECT_FALSE(anim.has_active_animations());
}
