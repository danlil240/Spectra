#include <cmath>
#include <gtest/gtest.h>
#include <string>
#include <vector>

#include "ui/animation/timeline_editor.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;

// ─── Construction ────────────────────────────────────────────────────────────

// A long recording: ticks apart from one another, on whole minutes and hours.
TEST(TimelineEditorRuler, LongRangesKeepTheirTicksApart)
{
    for (float span : {60.0f, 600.0f, 3000.0f, 7200.0f, 40000.0f})
    {
        const float px_per_s = 1200.0f / span;
        EXPECT_GE(TimelineEditor::tick_spacing(px_per_s) * px_per_s, 18.0f) << span;
        EXPECT_LE(TimelineEditor::tick_spacing(px_per_s) * px_per_s, 400.0f) << span;
    }
    EXPECT_FLOAT_EQ(TimelineEditor::tick_spacing(120.0f), 1.0f);
}

TEST(TimelineEditorRuler, TimesCanBeNamedOtherwise)
{
    TimelineEditor te;
    EXPECT_EQ(te.time_text(1.5f), "1.50s");
    te.set_time_text([](float t) { return "T+" + std::to_string(static_cast<int>(t)); });
    EXPECT_EQ(te.time_text(3.0f), "T+3");
}

TEST(TimelineEditorConstruction, DefaultState)
{
    TimelineEditor te;
    EXPECT_EQ(te.playback_state(), PlaybackState::Stopped);
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
    EXPECT_FLOAT_EQ(te.duration(), 10.0f);
    EXPECT_FLOAT_EQ(te.fps(), 60.0f);
    EXPECT_EQ(te.loop_mode(), LoopMode::None);
    EXPECT_EQ(te.snap_mode(), SnapMode::Frame);
}

TEST(TimelineEditorConstruction, DefaultViewRange)
{
    TimelineEditor te;
    EXPECT_FLOAT_EQ(te.view_start(), 0.0f);
    EXPECT_FLOAT_EQ(te.view_end(), 10.0f);
    EXPECT_FLOAT_EQ(te.zoom(), 100.0f);
}

// ─── Playback ────────────────────────────────────────────────────────────────

TEST(TimelineEditorPlayback, PlayPauseStop)
{
    TimelineEditor te;

    te.play();
    EXPECT_EQ(te.playback_state(), PlaybackState::Playing);
    EXPECT_TRUE(te.is_playing());

    te.pause();
    EXPECT_EQ(te.playback_state(), PlaybackState::Paused);
    EXPECT_FALSE(te.is_playing());

    te.play();
    EXPECT_TRUE(te.is_playing());

    te.stop();
    EXPECT_EQ(te.playback_state(), PlaybackState::Stopped);
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
}

// What goes along when an animation moves to another window.
TEST(TimelineEditorPlayback, AnotherTimelineGoesOnTheSameWay)
{
    TimelineEditor from;
    from.set_duration(8.0f);
    from.set_fps(25.0f);
    from.set_playback_speed(2.0f);
    from.set_loop_mode(LoopMode::PingPong);
    from.set_loop_region(1.0f, 3.0f);
    from.set_playhead(2.9f);
    from.play();
    from.advance(0.1f);   // turns at 3 s
    ASSERT_NEAR(from.playhead(), 2.9f, 1e-4f);

    TimelineEditor to;
    to.set_playback(from.playback());
    EXPECT_FLOAT_EQ(to.playhead(), 0.0f) << "the time is the animation's own";
    to.set_playhead(from.playhead());
    EXPECT_TRUE(to.is_playing());
    EXPECT_FLOAT_EQ(to.duration(), 8.0f);
    EXPECT_FLOAT_EQ(to.fps(), 25.0f);
    EXPECT_FLOAT_EQ(to.loop_in(), 1.0f);
    EXPECT_FLOAT_EQ(to.loop_out(), 3.0f);
    from.advance(0.1f);
    to.advance(0.1f);
    EXPECT_NEAR(to.playhead(), 2.7f, 1e-4f) << "backwards, at twice the speed";
    EXPECT_FLOAT_EQ(to.playhead(), from.playhead());
}

TEST(TimelineEditorPlayback, TogglePlay)
{
    TimelineEditor te;

    te.toggle_play();
    EXPECT_TRUE(te.is_playing());

    te.toggle_play();
    EXPECT_EQ(te.playback_state(), PlaybackState::Paused);

    te.toggle_play();
    EXPECT_TRUE(te.is_playing());
}

// Play goes on from the place the user chose, also after a stop; at the end it
// starts again.
TEST(TimelineEditorPlayback, PlayStartsAtThePlayhead)
{
    TimelineEditor te;
    te.set_playhead(5.0f);
    te.play();
    EXPECT_FLOAT_EQ(te.playhead(), 5.0f);
    te.stop();
    te.scrub_to(3.0f);
    te.toggle_play();
    EXPECT_FLOAT_EQ(te.playhead(), 3.0f);

    EXPECT_FALSE(te.advance(100.0f));   // to the end
    te.toggle_play();
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
    te.pause();
    te.set_playhead(te.duration());
    te.play();
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);

    // A loop goes on from its end by itself.
    te.stop();
    te.set_loop_mode(LoopMode::PingPong);
    te.set_playhead(te.duration());
    te.play();
    te.advance(1.0f);
    EXPECT_FLOAT_EQ(te.playhead(), te.duration() - 1.0f);
}

TEST(TimelineEditorPlayback, PausePreservesPlayhead)
{
    TimelineEditor te;
    te.play();
    te.advance(2.5f);
    te.pause();
    EXPECT_NEAR(te.playhead(), 2.5f, 0.01f);
}

TEST(TimelineEditorPlayback, PlaybackCallback)
{
    TimelineEditor te;
    int            call_count = 0;
    PlaybackState  last_state = PlaybackState::Stopped;

    te.set_on_playback_change(
        [&](PlaybackState s)
        {
            call_count++;
            last_state = s;
        });

    te.play();
    EXPECT_EQ(call_count, 1);
    EXPECT_EQ(last_state, PlaybackState::Playing);

    te.pause();
    EXPECT_EQ(call_count, 2);
    EXPECT_EQ(last_state, PlaybackState::Paused);

    te.stop();
    EXPECT_EQ(call_count, 3);
    EXPECT_EQ(last_state, PlaybackState::Stopped);
}

// ─── Playhead & Advance ─────────────────────────────────────────────────────

TEST(TimelineEditorPlayhead, SetAndClamp)
{
    TimelineEditor te;
    te.set_duration(5.0f);

    te.set_playhead(3.0f);
    EXPECT_FLOAT_EQ(te.playhead(), 3.0f);

    te.set_playhead(100.0f);
    EXPECT_FLOAT_EQ(te.playhead(), 5.0f);

    te.set_playhead(-10.0f);
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
}

TEST(TimelineEditorPlayhead, AdvanceNoLoop)
{
    TimelineEditor te;
    te.set_duration(2.0f);
    te.play();

    bool active = te.advance(1.0f);
    EXPECT_TRUE(active);
    EXPECT_NEAR(te.playhead(), 1.0f, 0.01f);

    active = te.advance(1.5f);
    EXPECT_FALSE(active);
    EXPECT_FLOAT_EQ(te.playhead(), 2.0f);
    EXPECT_EQ(te.playback_state(), PlaybackState::Stopped);
}

TEST(TimelineEditorPlayhead, AdvanceLoop)
{
    TimelineEditor te;
    te.set_duration(2.0f);
    te.set_loop_mode(LoopMode::Loop);
    te.play();

    te.advance(1.5f);
    EXPECT_NEAR(te.playhead(), 1.5f, 0.01f);

    bool active = te.advance(1.0f);
    EXPECT_TRUE(active);
    // Should wrap: 1.5 + 1.0 = 2.5 -> 0.5
    EXPECT_NEAR(te.playhead(), 0.5f, 0.01f);
    EXPECT_TRUE(te.is_playing());
}

TEST(TimelineEditorPlayhead, AdvancePingPong)
{
    TimelineEditor te;
    te.set_duration(2.0f);
    te.set_loop_mode(LoopMode::PingPong);
    te.play();

    te.advance(1.8f);
    EXPECT_NEAR(te.playhead(), 1.8f, 0.01f);

    // Overshoot past end -> bounce back
    te.advance(0.5f);
    // 1.8 + 0.5 = 2.3 -> 2.0 - 0.3 = 1.7
    EXPECT_NEAR(te.playhead(), 1.7f, 0.01f);
    EXPECT_TRUE(te.is_playing());
}

TEST(TimelineEditorPlayhead, AdvanceWhileStopped)
{
    TimelineEditor te;
    bool           active = te.advance(1.0f);
    EXPECT_FALSE(active);
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
}

TEST(TimelineEditorPlayhead, Scrub)
{
    TimelineEditor te;
    float          scrubbed_time = -1.0f;
    te.set_on_scrub([&](float t) { scrubbed_time = t; });

    te.scrub_to(3.5f);
    EXPECT_FLOAT_EQ(te.playhead(), 3.5f);
    EXPECT_FLOAT_EQ(scrubbed_time, 3.5f);
}

TEST(TimelineEditorPlayhead, StepForwardBackward)
{
    TimelineEditor te;
    te.set_fps(30.0f);

    te.step_forward();
    EXPECT_NEAR(te.playhead(), 1.0f / 30.0f, 0.001f);

    te.step_forward();
    EXPECT_NEAR(te.playhead(), 2.0f / 30.0f, 0.001f);

    te.step_backward();
    EXPECT_NEAR(te.playhead(), 1.0f / 30.0f, 0.001f);
}

// ─── Duration & FPS ──────────────────────────────────────────────────────────

TEST(TimelineEditorDuration, SetDuration)
{
    TimelineEditor te;
    te.set_duration(5.0f);
    EXPECT_FLOAT_EQ(te.duration(), 5.0f);
}

TEST(TimelineEditorDuration, DurationClampsPlayhead)
{
    TimelineEditor te;
    te.set_playhead(8.0f);
    te.set_duration(3.0f);
    EXPECT_FLOAT_EQ(te.playhead(), 3.0f);
}

TEST(TimelineEditorDuration, NegativeDuration)
{
    TimelineEditor te;
    te.set_duration(-5.0f);
    EXPECT_FLOAT_EQ(te.duration(), 0.0f);
}

TEST(TimelineEditorFPS, SetFPS)
{
    TimelineEditor te;
    te.set_fps(30.0f);
    EXPECT_FLOAT_EQ(te.fps(), 30.0f);
}

TEST(TimelineEditorFPS, MinFPS)
{
    TimelineEditor te;
    te.set_fps(0.5f);
    EXPECT_FLOAT_EQ(te.fps(), 1.0f);
}

TEST(TimelineEditorFPS, FrameCount)
{
    TimelineEditor te;
    te.set_duration(2.0f);
    te.set_fps(30.0f);
    EXPECT_EQ(te.frame_count(), 60u);
}

TEST(TimelineEditorFPS, CurrentFrame)
{
    TimelineEditor te;
    te.set_fps(10.0f);
    te.set_playhead(1.5f);
    EXPECT_EQ(te.current_frame(), 15u);
}

TEST(TimelineEditorFPS, FrameTimeConversion)
{
    TimelineEditor te;
    te.set_fps(30.0f);
    EXPECT_NEAR(te.frame_to_time(30), 1.0f, 0.001f);
    EXPECT_EQ(te.time_to_frame(1.0f), 30u);
}

// ─── Loop ────────────────────────────────────────────────────────────────────

TEST(TimelineEditorLoop, LoopRegion)
{
    TimelineEditor te;
    te.set_duration(10.0f);
    te.set_loop_region(2.0f, 6.0f);

    EXPECT_FLOAT_EQ(te.loop_in(), 2.0f);
    EXPECT_FLOAT_EQ(te.loop_out(), 6.0f);
}

TEST(TimelineEditorLoop, ClearLoopRegion)
{
    TimelineEditor te;
    te.set_loop_region(2.0f, 6.0f);
    te.clear_loop_region();

    EXPECT_FLOAT_EQ(te.loop_in(), 0.0f);
    EXPECT_FLOAT_EQ(te.loop_out(), 10.0f);   // Falls back to duration
}

TEST(TimelineEditorLoop, LoopRegionAdvance)
{
    TimelineEditor te;
    te.set_duration(10.0f);
    te.set_loop_mode(LoopMode::Loop);
    te.set_loop_region(2.0f, 4.0f);
    te.play();

    te.advance(3.5f);
    // 0 + 3.5 = 3.5 (within [2, 4])
    EXPECT_NEAR(te.playhead(), 3.5f, 0.01f);

    te.advance(1.0f);
    // 3.5 + 1.0 = 4.5 -> wraps to 2.0 + 0.5 = 2.5
    EXPECT_NEAR(te.playhead(), 2.5f, 0.01f);
}

// ─── Snap ────────────────────────────────────────────────────────────────────

TEST(TimelineEditorSnap, FrameSnap)
{
    TimelineEditor te;
    te.set_fps(10.0f);
    te.set_snap_mode(SnapMode::Frame);

    EXPECT_NEAR(te.snap_time(0.34f), 0.3f, 0.001f);
    EXPECT_NEAR(te.snap_time(0.36f), 0.4f, 0.001f);
}

TEST(TimelineEditorSnap, BeatSnap)
{
    TimelineEditor te;
    te.set_snap_mode(SnapMode::Beat);
    te.set_snap_interval(0.25f);

    EXPECT_NEAR(te.snap_time(0.37f), 0.25f, 0.001f);
    EXPECT_NEAR(te.snap_time(0.63f), 0.75f, 0.001f);
}

TEST(TimelineEditorSnap, NoSnap)
{
    TimelineEditor te;
    te.set_snap_mode(SnapMode::None);
    EXPECT_FLOAT_EQ(te.snap_time(0.37f), 0.37f);
}

// ─── Zoom & Scroll ───────────────────────────────────────────────────────────

TEST(TimelineEditorView, SetViewRange)
{
    TimelineEditor te;
    te.set_view_range(2.0f, 8.0f);
    EXPECT_FLOAT_EQ(te.view_start(), 2.0f);
    EXPECT_FLOAT_EQ(te.view_end(), 8.0f);
}

TEST(TimelineEditorView, ViewRangeClamp)
{
    TimelineEditor te;
    te.set_view_range(-5.0f, 3.0f);
    EXPECT_FLOAT_EQ(te.view_start(), 0.0f);
}

TEST(TimelineEditorView, SetZoom)
{
    TimelineEditor te;
    te.set_zoom(200.0f);
    EXPECT_FLOAT_EQ(te.zoom(), 200.0f);
}

TEST(TimelineEditorView, ZoomClamp)
{
    TimelineEditor te;
    te.set_zoom(5.0f);
    EXPECT_FLOAT_EQ(te.zoom(), 10.0f);

    te.set_zoom(50000.0f);
    EXPECT_FLOAT_EQ(te.zoom(), 10000.0f);
}

TEST(TimelineEditorView, ZoomInOut)
{
    TimelineEditor te;
    float          initial = te.zoom();

    te.zoom_in();
    EXPECT_GT(te.zoom(), initial);

    float after_in = te.zoom();
    te.zoom_out();
    EXPECT_LT(te.zoom(), after_in);
}

TEST(TimelineEditorView, ScrollToPlayhead)
{
    TimelineEditor te;
    te.set_duration(20.0f);
    te.set_playhead(15.0f);
    te.set_view_range(0.0f, 5.0f);

    te.scroll_to_playhead();
    // Playhead should be roughly centered in view
    float mid = (te.view_start() + te.view_end()) / 2.0f;
    EXPECT_NEAR(mid, 15.0f, 0.1f);
}

// ─── Edge Cases ──────────────────────────────────────────────────────────────

TEST(TimelineEditorEdgeCases, ZeroDuration)
{
    TimelineEditor te;
    te.set_duration(0.0f);
    EXPECT_FLOAT_EQ(te.duration(), 0.0f);
    EXPECT_FLOAT_EQ(te.playhead(), 0.0f);
}

TEST(TimelineEditorEdgeCases, RapidPlayPause)
{
    TimelineEditor te;
    for (int i = 0; i < 100; ++i)
    {
        te.toggle_play();
    }
    // Should not crash; even number of toggles = paused
    EXPECT_EQ(te.playback_state(), PlaybackState::Paused);
}

TEST(TimelineEditorEdgeCases, PingPongBounceAtStart)
{
    TimelineEditor te;
    te.set_duration(2.0f);
    te.set_loop_mode(LoopMode::PingPong);
    te.play();

    // Advance to near end, bounce back, then bounce at start
    te.advance(1.9f);
    te.advance(0.3f);   // 1.9+0.3=2.2 -> bounce to 1.8
    EXPECT_NEAR(te.playhead(), 1.8f, 0.05f);

    // Continue backward
    te.advance(2.0f);   // 1.8 - 2.0 = -0.2 -> bounce to 0.2
    EXPECT_NEAR(te.playhead(), 0.2f, 0.05f);
    EXPECT_TRUE(te.is_playing());
}

#ifdef SPECTRA_USE_IMGUI
// ─── Mouse on the drawn ruler ────────────────────────────────────────────────

// The ruler is drawn 1000 px wide at x = 0 and shows 0..10 s: 100 px per second.
class TimelineRuler : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        ctx_           = ImGui::CreateContext();
        ImGuiIO& io    = ImGui::GetIO();
        io.DeltaTime   = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1000.0f, 200.0f);
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            tw = 0, th = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &tw, &th);
        themes_.ensure_initialized();
        ui::ThemeManager::set_current(&themes_);
        te_.set_view_range(0.0f, 10.0f);
        te_.set_on_scrub([this](float) { ++scrubs_; });
        frame(300.0f);
        frame(300.0f);
    }

    void TearDown() override
    {
        ui::ThemeManager::set_current(nullptr);
        ImGui::DestroyContext(ctx_);
    }

    // One frame with the mouse at `x`.
    void frame(float x)
    {
        ImGui::GetIO().AddMousePosEvent(x, 40.0f);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(1000, 200));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("timeline_test", nullptr, ImGuiWindowFlags_NoDecoration);
        te_.draw(1000.0f, 100.0f);
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::Render();
    }

    void drag(int button, float from, float to)
    {
        frame(from);
        ImGui::GetIO().AddMouseButtonEvent(button, true);
        frame(from);
        frame(to);
        ImGui::GetIO().AddMouseButtonEvent(button, false);
        frame(to);
        frame(to);
    }

    ImGuiContext*    ctx_ = nullptr;
    ui::ThemeManager themes_;
    TimelineEditor   te_;
    int              scrubs_ = 0;
};

TEST_F(TimelineRuler, DragScrubsAndSnapsUnlessAltIsHeld)
{
    te_.set_fps(10.0f);
    te_.set_snap_mode(SnapMode::Frame);
    drag(ImGuiMouseButton_Left, 300.0f, 524.0f);
    EXPECT_NEAR(te_.playhead(), 5.2f, 1e-3f);
    EXPECT_GT(scrubs_, 0);
    EXPECT_FLOAT_EQ(te_.view_start(), 0.0f);

    ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, true);
    drag(ImGuiMouseButton_Left, 300.0f, 524.0f);
    EXPECT_NEAR(te_.playhead(), 5.24f, 0.015f);
    EXPECT_GT(te_.playhead(), 5.21f);

    // The mouse alone moves nothing.
    const float at = te_.playhead();
    frame(800.0f);
    EXPECT_FLOAT_EQ(te_.playhead(), at);
}

TEST_F(TimelineRuler, ShiftOrMiddleDragPansWithoutScrubbing)
{
    te_.set_duration(60.0f);
    te_.set_view_range(0.0f, 10.0f);
    te_.set_playhead(1.0f);
    drag(ImGuiMouseButton_Middle, 800.0f, 500.0f);
    EXPECT_NEAR(te_.view_start(), 3.0f, 0.02f);
    EXPECT_NEAR(te_.view_end() - te_.view_start(), 10.0f, 1e-3f);

    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    drag(ImGuiMouseButton_Left, 500.0f, 700.0f);
    EXPECT_NEAR(te_.view_start(), 1.0f, 0.02f);
    drag(ImGuiMouseButton_Left, 100.0f, 900.0f);
    EXPECT_FLOAT_EQ(te_.view_start(), 0.0f) << "the view starts at 0 at the earliest";
    EXPECT_FLOAT_EQ(te_.playhead(), 1.0f);
    EXPECT_EQ(scrubs_, 0);
}

TEST_F(TimelineRuler, CtrlWheelZoomsAroundTheCursor)
{
    ImGuiIO& io = ImGui::GetIO();
    te_.set_duration(60.0f);
    for (const bool mac : {false, true})
    {
        SCOPED_TRACE(mac ? "macOS keys" : "other keys");
        // ImGui swaps Cmd and Ctrl on macOS: there the key is Cmd.
        io.ConfigMacOSXBehaviors = mac;
        const ImGuiKey ctrl      = mac ? ImGuiMod_Super : ImGuiMod_Ctrl;
        te_.set_view_range(10.0f, 20.0f);
        io.AddKeyEvent(ctrl, true);
        frame(300.0f);
        io.AddMouseWheelEvent(0.0f, 1.0f);
        frame(300.0f);
        frame(300.0f);
        const float span = te_.view_end() - te_.view_start();
        EXPECT_LT(span, 9.5f);
        EXPECT_NEAR(te_.view_start() + 0.3f * span, 13.0f, 0.02f);
        io.AddKeyEvent(ctrl, false);
        frame(300.0f);
    }
}

// A log starts at any time, but the plots count from their own zero.
TEST_F(TimelineRuler, RecordedDataHasTicksAtRoundTimesAndNoFrames)
{
    te_.set_duration(1000.0f);
    te_.set_view_range(0.0f, 1000.0f);
    te_.set_recorded(true, -1.35);
    std::vector<float> named;
    te_.set_time_text(
        [&](float t)
        {
            named.push_back(t - 1.35f);
            return std::string("x");
        });
    frame(300.0f);
    ASSERT_GE(named.size(), 4u);
    for (const float t : named)
        EXPECT_NEAR(std::remainder(t, 300.0f), 0.0f, 2e-3f) << t;
    EXPECT_NEAR(named[1] - named[0], named[2] - named[1], 2e-3f);

    te_.set_fps(1.0f);
    te_.set_snap_mode(SnapMode::Frame);
    EXPECT_FLOAT_EQ(te_.snap_time(6.7f), 6.7f);
    te_.set_recorded(false);
    EXPECT_FLOAT_EQ(te_.snap_time(6.7f), 7.0f);
}

TEST_F(TimelineRuler, MarksOfARecordingAreDrawnBelowTheRuler)
{
    const auto drawn = [&]
    {
        frame(5000.0f);   // away from the ruler: no tooltip
        frame(5000.0f);
        return ImGui::GetDrawData()->TotalVtxCount;
    };
    const int before = drawn();
    te_.set_marks({{2.0f, 6.0f, Color{1.0f, 0.0f, 0.0f}, "Position"},
                   {7.0f, 7.0f, Color{0.0f, 1.0f, 0.0f}, "Armed"}});
    const int with = drawn();
    EXPECT_GT(with, before);
    te_.set_marks({{20.0f, 30.0f, Color{1.0f, 0.0f, 0.0f}, "Position"}});   // out of view
    EXPECT_EQ(drawn(), before);
}
#endif
