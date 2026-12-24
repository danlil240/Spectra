// A change of what the windows show gets frames of its own: it is made while a
// frame is built, after parts of that frame were drawn.

#include <gtest/gtest.h>

#include "ui/app/redraw_tracker.hpp"

using spectra::RedrawTracker;

namespace
{

int frames_until_idle(RedrawTracker& tracker, uint64_t shown)
{
    int frames = 0;
    while (tracker.needs_redraw() && frames < 100)
    {
        tracker.note_shown(shown);
        tracker.end_frame();
        ++frames;
    }
    return frames;
}

}   // namespace

// A click is handled in the first frame after its event.  The figure it opens is on
// screen in the frames after that one.
TEST(RedrawShown, AClickThatOpensAFigureGetsMoreFramesThanAPlainClick)
{
    const auto frames_after_click = [](uint64_t shown_after)
    {
        RedrawTracker tracker;
        frames_until_idle(tracker, 1);
        tracker.mark_dirty("click");
        tracker.end_frame();
        return frames_until_idle(tracker, shown_after);
    };
    EXPECT_GT(frames_after_click(2), frames_after_click(1));
}

TEST(RedrawShown, AnotherFigureIsDrawnInTheFramesAfterTheChange)
{
    RedrawTracker tracker;
    frames_until_idle(tracker, 1);
    ASSERT_TRUE(tracker.is_idle());

    // The last frame of an event switches the figure.
    tracker.note_shown(2);
    tracker.end_frame();
    EXPECT_TRUE(tracker.needs_redraw());
    EXPECT_GE(frames_until_idle(tracker, 2), 1);

    // The same figures: no frame.
    tracker.note_shown(2);
    tracker.end_frame();
    EXPECT_TRUE(tracker.is_idle());
}

TEST(RedrawTracker, OneWindowIsDrawnForItself)
{
    RedrawTracker tracker;
    frames_until_idle(tracker, 1);
    tracker.mark_dirty("pointer", 7);
    EXPECT_TRUE(tracker.needs_redraw(7));
    EXPECT_FALSE(tracker.needs_redraw(8));
    EXPECT_TRUE(tracker.will_redraw(7));
    EXPECT_FALSE(tracker.will_redraw(8));
    EXPECT_EQ(frames_until_idle(tracker, 1), 3);

    tracker.mark_dirty("click");
    EXPECT_TRUE(tracker.needs_redraw(8));
}

// A window whose display is busy misses a turn, not a frame.
TEST(RedrawTracker, AFramePutOffIsDrawnLater)
{
    RedrawTracker tracker;
    frames_until_idle(tracker, 1);
    tracker.mark_dirty("click");
    tracker.put_off(7);
    int others = 0;
    int mine   = 0;
    tracker.end_frame();
    while (tracker.needs_redraw() && mine < 100)
    {
        mine += tracker.needs_redraw(7);
        others += tracker.needs_redraw(8);
        tracker.end_frame();
    }
    EXPECT_EQ(others, 2);   // the third was the turn missed by window 7
    EXPECT_EQ(mine, 3);
}
