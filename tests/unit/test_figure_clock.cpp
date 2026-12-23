// The end of a figure's animation (AnimationBuilder::duration without loop).

#include <gtest/gtest.h>

#include "ui/app/figure_clock.hpp"

using namespace spectra;

TEST(FigureClock, OnlyAHeadlessAppEndsWithTheAnimation)
{
    FigureAnimState anim;
    anim.duration = 10.0f;
    EXPECT_FALSE(animation_end_ends_app(anim, /*headless=*/false, 11.0)) << "a window stays open";
    EXPECT_FALSE(animation_end_ends_app(anim, true, 9.9));
    EXPECT_TRUE(animation_end_ends_app(anim, true, 10.0));

    anim.loop = true;
    EXPECT_FALSE(animation_end_ends_app(anim, true, 11.0));
    anim.loop     = false;
    anim.duration = 0.0f;
    EXPECT_FALSE(animation_end_ends_app(anim, true, 11.0)) << "no end";
}

TEST(FigureClock, StopsAtTheEnd)
{
    FigureAnimState anim;
    anim.duration = 1.0f;
    advance_figure_clock(anim, 0.75f);
    EXPECT_FLOAT_EQ(anim.time, 0.75f);
    advance_figure_clock(anim, 0.75f);
    EXPECT_FLOAT_EQ(anim.time, 1.0f);

    anim.loop = true;
    advance_figure_clock(anim, 0.75f);
    EXPECT_FLOAT_EQ(anim.time, 1.75f);
}
