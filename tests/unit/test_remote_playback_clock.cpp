// Multiproc timeline sync: the window agent's timeline transport travels to
// the app as DiffOp::SET_ANIM_PLAYBACK and drives the app-side animation
// clock (ui/app/remote_playback_clock.hpp).

#include <gtest/gtest.h>
#include <set>

#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "ui/app/remote_playback_clock.hpp"

using namespace spectra;

// ─── RemotePlaybackClock (app side) ─────────────────────────────────────────

TEST(RemotePlaybackClock, UnsyncedUntilFirstUpdate)
{
    RemotePlaybackClock c;
    EXPECT_FALSE(c.synced());
    c.apply(RemotePlaybackState::Playing, 0.0, 10.0);
    EXPECT_TRUE(c.synced());
}

TEST(RemotePlaybackClock, PlayingExtrapolatesFromLastUpdate)
{
    RemotePlaybackClock c;
    c.apply(RemotePlaybackState::Playing, 2.0, 100.0);
    EXPECT_DOUBLE_EQ(c.time(100.0), 2.0);
    EXPECT_DOUBLE_EQ(c.time(100.5), 2.5);
    EXPECT_TRUE(c.playing());
}

TEST(RemotePlaybackClock, PausedAndStoppedHoldThePlayhead)
{
    RemotePlaybackClock c;
    c.apply(RemotePlaybackState::Paused, 3.25, 100.0);
    EXPECT_DOUBLE_EQ(c.time(105.0), 3.25);
    EXPECT_FALSE(c.playing());

    c.apply(RemotePlaybackState::Stopped, 0.0, 106.0);
    EXPECT_DOUBLE_EQ(c.time(200.0), 0.0);
}

TEST(RemotePlaybackClock, ScrubBackwardWhilePlayingJumpsBack)
{
    RemotePlaybackClock c;
    c.apply(RemotePlaybackState::Playing, 5.0, 100.0);
    EXPECT_DOUBLE_EQ(c.time(101.0), 6.0);
    c.apply(RemotePlaybackState::Playing, 0.5, 101.0);   // scrub / loop wrap
    EXPECT_DOUBLE_EQ(c.time(101.0), 0.5);
    EXPECT_DOUBLE_EQ(c.time(101.25), 0.75);
}

TEST(RemotePlaybackClock, NeverRunsBackwardsOrNegative)
{
    RemotePlaybackClock c;
    c.apply(RemotePlaybackState::Playing, -1.0, 100.0);
    EXPECT_DOUBLE_EQ(c.time(100.0), 0.0);
    EXPECT_DOUBLE_EQ(c.time(99.0), 0.0);   // clock read before the update
}

// ─── PlaybackSendFilter (agent side) ────────────────────────────────────────

TEST(PlaybackSendFilter, SendsFirstFrameAndStateChanges)
{
    PlaybackSendFilter f;
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Stopped, 0.0, 0.0));
    EXPECT_FALSE(f.should_send(100, RemotePlaybackState::Stopped, 0.0, 0.016));
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Playing, 0.0, 0.032));
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Paused, 0.016, 0.048));
}

TEST(PlaybackSendFilter, SteadyPlaybackIsNotResent)
{
    PlaybackSendFilter f;
    double             t = 0.0, ph = 0.0;
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Playing, ph, t));
    int sent = 0;
    for (int i = 0; i < 50; ++i)   // 0.8 s of 60 fps, below the resync interval
    {
        t += 1.0 / 60.0;
        ph += 1.0 / 60.0;
        sent += f.should_send(100, RemotePlaybackState::Playing, ph, t) ? 1 : 0;
    }
    EXPECT_EQ(sent, 0);
}

TEST(PlaybackSendFilter, PeriodicResyncWhilePlaying)
{
    PlaybackSendFilter f;
    double             t = 0.0, ph = 0.0;
    f.should_send(100, RemotePlaybackState::Playing, ph, t);
    int sent = 0;
    for (int i = 0; i < 180; ++i)   // 3 s
    {
        t += 1.0 / 60.0;
        ph += 1.0 / 60.0;
        sent += f.should_send(100, RemotePlaybackState::Playing, ph, t) ? 1 : 0;
    }
    EXPECT_GE(sent, 2);
    EXPECT_LE(sent, 3);
}

TEST(PlaybackSendFilter, JumpWhilePlayingIsSent)
{
    PlaybackSendFilter f;
    f.should_send(100, RemotePlaybackState::Playing, 4.0, 10.0);
    EXPECT_FALSE(f.should_send(100, RemotePlaybackState::Playing, 4.016, 10.016));
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Playing, 0.5, 10.032));   // scrub/loop
}

TEST(PlaybackSendFilter, ScrubWhilePausedIsSent)
{
    PlaybackSendFilter f;
    f.should_send(100, RemotePlaybackState::Paused, 1.0, 0.0);
    EXPECT_FALSE(f.should_send(100, RemotePlaybackState::Paused, 1.0, 0.5));
    EXPECT_TRUE(f.should_send(100, RemotePlaybackState::Paused, 1.5, 0.6));
}

TEST(PlaybackSendFilter, FigureSwitchIsSent)
{
    PlaybackSendFilter f;
    f.should_send(100, RemotePlaybackState::Playing, 1.0, 0.0);
    EXPECT_TRUE(f.should_send(101, RemotePlaybackState::Playing, 1.016, 0.016));
}

// ─── TimelineAutoplay (agent side) ──────────────────────────────────────────

TEST(TimelineAutoplay, PlaysWithAnAnimationAndStopsWithIt)
{
    using Action = TimelineAutoplay::Action;
    using State  = RemotePlaybackState;
    TimelineAutoplay   autoplay;
    std::set<uint64_t> live;
    const auto         animated = [&](uint64_t id) { return live.count(id) > 0; };

    EXPECT_EQ(autoplay.update(1, State::Stopped, animated), Action::None);
    live = {1};
    EXPECT_EQ(autoplay.update(1, State::Stopped, animated), Action::Play);
    EXPECT_EQ(autoplay.update(1, State::Playing, animated), Action::None);
    // A playing timeline used to keep the window drawing after the animation.
    live = {};
    EXPECT_EQ(autoplay.update(1, State::Playing, animated), Action::Stop);
    EXPECT_EQ(autoplay.update(1, State::Stopped, animated), Action::None);
    live = {1};
    EXPECT_EQ(autoplay.update(1, State::Stopped, animated), Action::Play);
}

TEST(TimelineAutoplay, StopsWithTheLastAnimatedFigureOnly)
{
    using Action = TimelineAutoplay::Action;
    using State  = RemotePlaybackState;
    TimelineAutoplay   autoplay;
    std::set<uint64_t> live{1, 2};
    const auto         animated = [&](uint64_t id) { return live.count(id) > 0; };

    EXPECT_EQ(autoplay.update(1, State::Stopped, animated), Action::Play);
    EXPECT_EQ(autoplay.update(2, State::Playing, animated), Action::None);
    live = {2};
    EXPECT_EQ(autoplay.update(1, State::Playing, animated), Action::None);
    live = {};   // also when another figure, or none, is in front
    EXPECT_EQ(autoplay.update(0, State::Playing, animated), Action::Stop);
}

TEST(TimelineAutoplay, StopsWhatTheWindowWasMadeWith)
{
    using Action = TimelineAutoplay::Action;
    using State  = RemotePlaybackState;
    std::set<uint64_t> live{1};
    const auto         animated = [&](uint64_t id) { return live.count(id) > 0; };

    TimelineAutoplay autoplay(true);
    EXPECT_EQ(autoplay.update(1, State::Playing, animated), Action::None);
    live = {};
    EXPECT_EQ(autoplay.update(1, State::Playing, animated), Action::Stop);

    // The animation can end before the first frame.
    TimelineAutoplay late(true);
    EXPECT_EQ(late.update(1, State::Playing, animated), Action::Stop);

    // From here on it is the user's.
    live = {1};
    TimelineAutoplay taken_over(true);
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
    EXPECT_EQ(taken_over.update(1, State::Stopped, animated), Action::None);
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
    live = {};
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
}

TEST(TimelineAutoplay, LeavesTheUsersTimelineAlone)
{
    using Action = TimelineAutoplay::Action;
    using State  = RemotePlaybackState;
    std::set<uint64_t> live;
    const auto         animated = [&](uint64_t id) { return live.count(id) > 0; };

    // It plays already when the figure becomes animated, and goes on after it.
    TimelineAutoplay already;
    EXPECT_EQ(already.update(1, State::Playing, animated), Action::None);
    live = {1};
    EXPECT_EQ(already.update(1, State::Playing, animated), Action::None);
    live = {};
    EXPECT_EQ(already.update(1, State::Playing, animated), Action::None);
    // The next animation finds it stopped, and plays it again.
    live = {1};
    EXPECT_EQ(already.update(1, State::Stopped, animated), Action::Play);

    // The user stops the one that an animation started, which does not play it
    // again, and then plays it.
    TimelineAutoplay taken_over;
    EXPECT_EQ(taken_over.update(1, State::Stopped, animated), Action::Play);
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
    EXPECT_EQ(taken_over.update(1, State::Stopped, animated), Action::None);
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
    live = {};
    EXPECT_EQ(taken_over.update(1, State::Playing, animated), Action::None);
}

// ─── Wire format ────────────────────────────────────────────────────────────

TEST(RemotePlaybackWire, SetAnimPlaybackRoundTrips)
{
    ipc::StateDiffPayload d;
    ipc::DiffOp           op;
    op.type         = ipc::DiffOp::Type::SET_ANIM_PLAYBACK;
    op.figure_id    = 101;
    op.series_index = static_cast<uint32_t>(RemotePlaybackState::Paused);
    op.f1           = 2.5;
    d.ops.push_back(op);

    auto back = ipc::decode_state_diff(ipc::encode_state_diff(d));
    ASSERT_TRUE(back.has_value());
    ASSERT_EQ(back->ops.size(), 1u);
    EXPECT_EQ(back->ops[0].type, ipc::DiffOp::Type::SET_ANIM_PLAYBACK);
    EXPECT_EQ(back->ops[0].figure_id, 101u);
    EXPECT_EQ(back->ops[0].series_index, static_cast<uint32_t>(RemotePlaybackState::Paused));
    EXPECT_DOUBLE_EQ(back->ops[0].f1, 2.5);
}

// The callback ran on the app's clock till the window opened, then from 0
// again: a streaming figure drew its first part twice.
TEST(PlaybackClocks, TheTimeOfACallbackNeverGoesBack)
{
    PlaybackClocks clocks(100.0);
    clocks.add(1, 0);
    EXPECT_FALSE(clocks.at(1, 100.0));
    EXPECT_FALSE(clocks.at(1, 100.3)) << "its window is still opening";
    clocks.apply(1, RemotePlaybackState::Playing, 0.02, 100.4);
    ASSERT_TRUE(clocks.at(1, 100.5));
    EXPECT_NEAR(clocks.at(1, 100.5)->seconds, 0.12, 1e-9);
    clocks.apply(1, RemotePlaybackState::Paused, 0.2, 100.6);
    EXPECT_FALSE(clocks.at(1, 101.0)->playing);
}

TEST(PlaybackClocks, AFigureBehindAnotherTabTakesItsWindowsTime)
{
    PlaybackClocks clocks(0.0);
    clocks.add(1, 1);
    clocks.add(2, 1);
    clocks.add(3, 2);   // in another window
    clocks.apply(1, RemotePlaybackState::Playing, 0.0, 1.0);
    ASSERT_TRUE(clocks.at(2, 1.5));
    EXPECT_NEAR(clocks.at(2, 1.5)->seconds, 0.5, 1e-9);
    EXPECT_FALSE(clocks.at(3, 1.5));
}

TEST(PlaybackClocks, AWindowWithoutATimelineRunsOnTheAppsClock)
{
    PlaybackClocks clocks(0.0);
    clocks.add(1, 0);
    EXPECT_FALSE(clocks.at(1, PlaybackClocks::LONGEST_WAIT_S - 0.1));
    ASSERT_TRUE(clocks.at(1, PlaybackClocks::LONGEST_WAIT_S + 0.5));
    EXPECT_NEAR(clocks.at(1, PlaybackClocks::LONGEST_WAIT_S + 0.5)->seconds, 0.5, 1e-9);
}

// Behind a tab without an animation nobody reported a time: the callback stood
// still for the longest wait, and began again at 0 when its tab was shown.
TEST(PlaybackClocks, AFigureBehindAStillTabRunsAtOnceAndGoesOnWhenItIsShown)
{
    PlaybackClocks clocks(100.0);
    clocks.add(2, 1, true);
    ASSERT_TRUE(clocks.at(2, 100.5));
    EXPECT_NEAR(clocks.at(2, 100.5)->seconds, 0.5, 1e-9);
    EXPECT_NEAR(clocks.at(2, 120.0)->seconds, 20.0, 1e-9);
    clocks.apply(2, RemotePlaybackState::Playing, 0.0, 120.1);
    EXPECT_NEAR(clocks.at(2, 120.1)->seconds, 20.0, 1e-9);
    EXPECT_NEAR(clocks.at(2, 121.1)->seconds, 21.0, 1e-9);
    clocks.apply(2, RemotePlaybackState::Paused, 1.5, 121.6);
    EXPECT_NEAR(clocks.at(2, 130.0)->seconds, 21.5, 1e-9);
}

TEST(PlaybackClocks, AnAnimationWithADurationBeginsWhenItIsShown)
{
    PlaybackClocks clocks(0.0);
    clocks.add(2, 1, true, false);
    EXPECT_NEAR(clocks.at(2, 20.0)->seconds, 20.0, 1e-9);
    clocks.apply(2, RemotePlaybackState::Playing, 0.0, 20.0);
    EXPECT_NEAR(clocks.at(2, 21.0)->seconds, 1.0, 1e-9);
}
