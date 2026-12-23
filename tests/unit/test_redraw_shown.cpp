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
