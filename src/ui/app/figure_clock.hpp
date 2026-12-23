#pragma once

#include <spectra/figure.hpp>

#include <algorithm>

namespace spectra
{

// True for an animation with an end: a duration, and no looping.
inline bool animation_ends(const FigureAnimState& anim)
{
    return anim.duration > 0.0f && !anim.loop;
}

// Whether the app closes when the active figure's animation is over.  With a
// window the figure stays there at its last frame: the user may look at it,
// edit it or play it again.  Without one nothing is left to do.
inline bool animation_end_ends_app(const FigureAnimState& anim, bool headless, double elapsed)
{
    return headless && animation_ends(anim) && elapsed >= anim.duration;
}

// Advances the clock of a figure that plays; it stops at the end.
inline void advance_figure_clock(FigureAnimState& anim, float dt)
{
    anim.time += dt;
    if (animation_ends(anim))
        anim.time = std::min(anim.time, anim.duration);
}

}   // namespace spectra
