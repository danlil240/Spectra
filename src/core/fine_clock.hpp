#pragma once

namespace spectra
{

// Windows ends a wait at its next clock tick, 15.6 ms apart, unless the program
// asks for a finer clock.  Holds a 1 ms clock while it lives, for a wait of
// @p wait_ms.  Idle loops, which wait 50 ms or longer, do not need one.
class FineClock
{
   public:
#ifdef _WIN32
    explicit FineClock(int wait_ms);
    ~FineClock();
#else
    explicit FineClock(int /*wait_ms*/) {}
    ~FineClock() = default;
#endif
    FineClock(const FineClock&)            = delete;
    FineClock& operator=(const FineClock&) = delete;

#ifdef _WIN32
   private:
    bool fine_;
#endif
};

}   // namespace spectra
