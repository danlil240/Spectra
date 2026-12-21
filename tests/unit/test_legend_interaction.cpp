#include <algorithm>
#include <cmath>
#include <cstdint>
#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/color.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include "ui/overlay/legend_solo.hpp"
#include <string>
#include <unordered_map>
#include <vector>

// LegendInteraction is ImGui-guarded. These tests exercise the pure-logic
// parts (visibility toggling, opacity animation, state tracking) without
// requiring a running ImGui context.

using namespace spectra;

// ─── Standalone legend state logic (mirrors LegendInteraction internals) ────

namespace
{

struct LegendSeriesState
{
    float opacity        = 1.0f;
    float target_opacity = 1.0f;
    bool  user_visible   = true;
};

class TestLegendLogic
{
   public:
    LegendSeriesState& get_state(const Series* s)
    {
        const std::uint64_t id = s ? s->instance_id() : 0;
        auto                it = states_.find(id);
        if (it != states_.end())
            return it->second;
        LegendSeriesState state;
        state.user_visible   = s ? s->visible() : true;
        state.opacity        = state.user_visible ? 1.0f : 0.0f;
        state.target_opacity = state.opacity;
        return states_.emplace(id, state).first->second;
    }

    void toggle(Series* s)
    {
        auto& state          = get_state(s);
        state.user_visible   = !state.user_visible;
        state.target_opacity = state.user_visible ? 1.0f : 0.15f;
        if (s)
            s->visible(state.user_visible);
    }

    void update(float dt)
    {
        float speed = (toggle_duration_ > 0.0f) ? (1.0f / toggle_duration_) : 100.0f;
        for (auto& [_, state] : states_)
        {
            float diff = state.target_opacity - state.opacity;
            if (std::abs(diff) > 0.001f)
            {
                state.opacity += diff * std::min(1.0f, speed * dt);
                if (std::abs(state.opacity - state.target_opacity) < 0.005f)
                {
                    state.opacity = state.target_opacity;
                }
            }
        }
    }

    float series_opacity(const Series* s) const
    {
        auto it = s ? states_.find(s->instance_id()) : states_.end();
        if (it != states_.end())
            return it->second.opacity;
        return s ? (s->visible() ? 1.0f : 0.0f) : 1.0f;
    }

    bool is_series_visible(const Series* s) const
    {
        auto it = s ? states_.find(s->instance_id()) : states_.end();
        if (it != states_.end())
            return it->second.user_visible;
        return s ? s->visible() : true;
    }

    // Hover tracking, keyed by instance ID like the legend's own.
    void set_hovered(const Series* s) { hovered_id_ = s ? s->instance_id() : 0; }
    bool is_hovered(const Series* s) const { return s && hovered_id_ == s->instance_id(); }

    size_t tracked_count() const { return states_.size(); }

    void set_toggle_duration(float d) { toggle_duration_ = d; }

   private:
    std::unordered_map<std::uint64_t, LegendSeriesState> states_;
    std::uint64_t                                        hovered_id_      = 0;
    float                                                toggle_duration_ = 0.2f;
};

}   // anonymous namespace

// ─── Tests ──────────────────────────────────────────────────────────────────

class LegendInteractionTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        axes_ = std::make_unique<Axes>();
        axes_->xlim(0.0f, 10.0f);
        axes_->ylim(0.0f, 10.0f);

        std::vector<float> x  = {0.0f, 5.0f, 10.0f};
        std::vector<float> y1 = {0.0f, 5.0f, 0.0f};
        std::vector<float> y2 = {10.0f, 5.0f, 10.0f};
        std::vector<float> y3 = {5.0f, 5.0f, 5.0f};

        axes_->line(x, y1).label("series_a").color(colors::red);
        axes_->line(x, y2).label("series_b").color(colors::blue);
        axes_->line(x, y3).label("series_c").color(colors::green);
    }

    std::unique_ptr<Axes> axes_;
};

TEST_F(LegendInteractionTest, InitialStateAllVisible)
{
    TestLegendLogic legend;
    for (auto& s : axes_->series())
    {
        EXPECT_TRUE(legend.is_series_visible(s.get()));
        EXPECT_FLOAT_EQ(legend.series_opacity(s.get()), 1.0f);
    }
}

TEST_F(LegendInteractionTest, ToggleHidesSeries)
{
    TestLegendLogic legend;
    Series*         s = axes_->series_mut()[0].get();

    legend.toggle(s);

    EXPECT_FALSE(legend.is_series_visible(s));
    EXPECT_FALSE(s->visible());
    auto& state = legend.get_state(s);
    EXPECT_FLOAT_EQ(state.target_opacity, 0.15f);
}

TEST_F(LegendInteractionTest, ToggleTwiceRestoresVisibility)
{
    TestLegendLogic legend;
    Series*         s = axes_->series_mut()[0].get();

    legend.toggle(s);
    legend.toggle(s);

    EXPECT_TRUE(legend.is_series_visible(s));
    EXPECT_TRUE(s->visible());
    auto& state = legend.get_state(s);
    EXPECT_FLOAT_EQ(state.target_opacity, 1.0f);
}

TEST_F(LegendInteractionTest, OpacityAnimatesOverTime)
{
    TestLegendLogic legend;
    legend.set_toggle_duration(0.2f);
    Series* s = axes_->series_mut()[0].get();

    legend.toggle(s);   // target = 0.15

    // Opacity should start at 1.0 and decrease toward 0.15
    float prev = legend.series_opacity(s);
    EXPECT_FLOAT_EQ(prev, 1.0f);

    // Simulate several frames
    for (int i = 0; i < 60; ++i)
    {
        legend.update(0.016f);   // ~60fps
    }

    float after = legend.series_opacity(s);
    EXPECT_LT(after, prev);
    EXPECT_NEAR(after, 0.15f, 0.1f);
}

TEST_F(LegendInteractionTest, OpacityConvergesToTarget)
{
    TestLegendLogic legend;
    legend.set_toggle_duration(0.1f);
    Series* s = axes_->series_mut()[0].get();

    legend.toggle(s);

    // Run enough frames to fully converge
    for (int i = 0; i < 100; ++i)
    {
        legend.update(0.016f);
    }

    EXPECT_NEAR(legend.series_opacity(s), 0.15f, 0.01f);
}

TEST_F(LegendInteractionTest, MultipleSeriesIndependent)
{
    TestLegendLogic legend;
    Series*         s0 = axes_->series_mut()[0].get();
    Series*         s1 = axes_->series_mut()[1].get();
    Series*         s2 = axes_->series_mut()[2].get();

    legend.toggle(s0);   // Hide first series

    EXPECT_FALSE(legend.is_series_visible(s0));
    EXPECT_TRUE(legend.is_series_visible(s1));
    EXPECT_TRUE(legend.is_series_visible(s2));
}

TEST_F(LegendInteractionTest, UntrackedSeriesDefaultsToVisible)
{
    TestLegendLogic legend;
    Series*         s = axes_->series_mut()[0].get();

    // Before any interaction, opacity should be 1.0
    EXPECT_FLOAT_EQ(legend.series_opacity(s), 1.0f);
    EXPECT_TRUE(legend.is_series_visible(s));
}

TEST_F(LegendInteractionTest, NullSeriesHandledGracefully)
{
    TestLegendLogic legend;
    EXPECT_FLOAT_EQ(legend.series_opacity(nullptr), 1.0f);
    EXPECT_TRUE(legend.is_series_visible(nullptr));
}

TEST_F(LegendInteractionTest, TrackedCountIncreasesOnInteraction)
{
    TestLegendLogic legend;
    EXPECT_EQ(legend.tracked_count(), 0u);

    legend.get_state(axes_->series()[0].get());
    EXPECT_EQ(legend.tracked_count(), 1u);

    legend.get_state(axes_->series()[1].get());
    EXPECT_EQ(legend.tracked_count(), 2u);

    // Same series again — no increase
    legend.get_state(axes_->series()[0].get());
    EXPECT_EQ(legend.tracked_count(), 2u);
}

TEST_F(LegendInteractionTest, ZeroDurationSnapsQuickly)
{
    TestLegendLogic legend;
    legend.set_toggle_duration(0.0f);
    Series* s = axes_->series_mut()[0].get();

    legend.toggle(s);
    // Exponential lerp with speed=inf still needs a few frames to converge
    // because each step moves by diff * min(1, speed*dt) = diff * 1.0
    // which halves the remaining distance each frame.
    for (int i = 0; i < 20; ++i)
    {
        legend.update(0.016f);
    }

    EXPECT_NEAR(legend.series_opacity(s), 0.15f, 0.01f);
}

TEST_F(LegendInteractionTest, ToggleAllSeries)
{
    TestLegendLogic legend;

    // Hide all
    for (auto& s : axes_->series_mut())
    {
        legend.toggle(s.get());
    }

    for (auto& s : axes_->series())
    {
        EXPECT_FALSE(legend.is_series_visible(s.get()));
        EXPECT_FALSE(s->visible());
    }

    // Show all
    for (auto& s : axes_->series_mut())
    {
        legend.toggle(s.get());
    }

    for (auto& s : axes_->series())
    {
        EXPECT_TRUE(legend.is_series_visible(s.get()));
        EXPECT_TRUE(s->visible());
    }
}

TEST_F(LegendInteractionTest, RapidToggleDoesNotCorrupt)
{
    TestLegendLogic legend;
    Series*         s = axes_->series_mut()[0].get();

    // Rapid toggle 10 times
    for (int i = 0; i < 10; ++i)
    {
        legend.toggle(s);
    }

    // Even number of toggles → should be back to visible
    EXPECT_TRUE(legend.is_series_visible(s));
    EXPECT_TRUE(s->visible());
}

TEST_F(LegendInteractionTest, AnimationMidwayInterrupt)
{
    TestLegendLogic legend;
    legend.set_toggle_duration(0.5f);
    Series* s = axes_->series_mut()[0].get();

    legend.toggle(s);   // Start hiding

    // Animate partway
    for (int i = 0; i < 5; ++i)
    {
        legend.update(0.016f);
    }

    float mid_opacity = legend.series_opacity(s);
    EXPECT_GT(mid_opacity, 0.15f);
    EXPECT_LT(mid_opacity, 1.0f);

    // Toggle back before animation completes
    legend.toggle(s);

    auto& state = legend.get_state(s);
    EXPECT_FLOAT_EQ(state.target_opacity, 1.0f);

    // Animate to completion
    for (int i = 0; i < 100; ++i)
    {
        legend.update(0.016f);
    }

    EXPECT_NEAR(legend.series_opacity(s), 1.0f, 0.01f);
}

// A removed series' ID is never reused: a series added at its place starts
// with a clean legend state (not hidden, not hovered, not soloed).
TEST_F(LegendInteractionTest, NewSeriesDoesNotInheritRemovedSeriesState)
{
    TestLegendLogic legend;
    Series*         a = axes_->series_mut()[0].get();

    legend.toggle(a);        // hidden in the legend state
    legend.set_hovered(a);   // hovered in the last frame
    LegendSolo solo;
    ASSERT_TRUE(solo.toggle(*axes_, *a));   // soloed

    ASSERT_TRUE(axes_->remove_series(0));   // a is destroyed
    std::vector<float> x = {0.0f, 1.0f};
    std::vector<float> y = {1.0f, 2.0f};
    auto&              d = axes_->line(x, y).label("series_d");

    EXPECT_TRUE(legend.is_series_visible(&d));
    EXPECT_FLOAT_EQ(legend.series_opacity(&d), 1.0f);
    EXPECT_FALSE(legend.is_hovered(&d));
    EXPECT_EQ(solo.soloed(*axes_), nullptr);
    EXPECT_TRUE(d.visible());
}

// Un-soloing after a saved series was removed: no crash, the remaining
// series get their saved visibility back (the removed one is skipped).
TEST_F(LegendInteractionTest, UnSoloAfterSavedSeriesRemovedRestoresRemaining)
{
    Series* a = axes_->series_mut()[0].get();
    Series* b = axes_->series_mut()[1].get();
    b->visible(false);   // hidden before the solo: stays hidden after restore

    LegendSolo solo;
    ASSERT_TRUE(solo.toggle(*axes_, *a));          // saved: a visible, b hidden, c visible
    EXPECT_FALSE(axes_->series()[2]->visible());   // c hidden while soloed

    ASSERT_TRUE(axes_->remove_series(1));   // b (saved) is destroyed

    EXPECT_FALSE(solo.toggle(*axes_, *a));   // un-solo: restore, skipping b
    EXPECT_TRUE(a->visible());
    EXPECT_TRUE(axes_->series()[1]->visible());   // c: saved visibility back
    EXPECT_EQ(solo.soloed(*axes_), nullptr);
}

// A soloed axes cleared and filled again: soloing a new series takes a fresh
// snapshot, so un-soloing it shows its peers again.
TEST_F(LegendInteractionTest, SoloAfterAxesRefilledRestoresNewSeries)
{
    LegendSolo solo;
    ASSERT_TRUE(solo.toggle(*axes_, *axes_->series_mut()[0]));

    axes_->clear_series();
    std::vector<float> x = {0.0f, 1.0f};
    std::vector<float> y = {1.0f, 2.0f};
    auto&              e = axes_->line(x, y).label("series_e");
    auto&              f = axes_->line(x, y).label("series_f");

    ASSERT_TRUE(solo.toggle(*axes_, e));
    EXPECT_FALSE(f.visible());
    EXPECT_FALSE(solo.toggle(*axes_, e));   // un-solo
    EXPECT_TRUE(e.visible());
    EXPECT_TRUE(f.visible());
    EXPECT_EQ(solo.soloed(*axes_), nullptr);
}

TEST(LegendSoloTwinY, SoloIncludesAndRestoresTwinYSeries)
{
    Figure             fig;
    auto&              ax = fig.subplot(1, 1, 1);
    std::vector<float> x  = {0.0f, 1.0f};
    std::vector<float> y1 = {1.0f, 2.0f};
    std::vector<float> y2 = {10.0f, 20.0f};
    auto&              s1 = ax.line(x, y1).label("left");
    auto&              tx = ax.twinx();
    auto&              s2 = tx.line(x, y2).label("right");

    LegendSolo solo;
    EXPECT_TRUE(solo.toggle(ax, s2));
    EXPECT_FALSE(s1.visible());
    EXPECT_TRUE(s2.visible());

    EXPECT_FALSE(solo.toggle(ax, s2));
    EXPECT_TRUE(s1.visible());
    EXPECT_TRUE(s2.visible());
}
