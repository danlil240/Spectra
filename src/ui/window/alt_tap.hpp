#pragma once

namespace spectra
{

// Tells a tap of the left Alt key, which opens the menu bar, from every other use of the key:
// Alt+Tab, Alt+Shift (switches the keyboard language), Alt with the mouse or the wheel, and Alt
// held while measuring (no snap).  The right Alt key types characters on many layouts.
class AltTap
{
   public:
    static constexpr double MAX_SECONDS = 0.4;   // held longer it is not a tap

    // For every key event of the window, in GLFW's numbers.  True when it ends a tap.
    bool on_key(int key, int action, int mods, double now)
    {
        constexpr int LEFT_ALT = 342;
        constexpr int RELEASE = 0, PRESS = 1;
        constexpr int SHIFT_CTRL_SUPER = 0x0001 | 0x0002 | 0x0008;
        if (key != LEFT_ALT)
        {
            // Also the release of a key that was down before Alt: typing goes on.
            down_ = false;
            return false;
        }
        if (action == PRESS)
        {
            down_  = (mods & SHIFT_CTRL_SUPER) == 0;
            since_ = now;
            return false;
        }
        if (action != RELEASE)
            return false;   // a repeat while it is held
        const bool tap = down_ && now - since_ <= MAX_SECONDS;
        down_          = false;
        return tap;
    }

    // The mouse was used, or the window lost the focus, while Alt was down.
    void cancel() { down_ = false; }

   private:
    bool   down_  = false;
    double since_ = 0.0;
};

}   // namespace spectra
