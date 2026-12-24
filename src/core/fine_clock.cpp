#include "core/fine_clock.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
// clang-format off
    #include <windows.h>   // before timeapi.h
    #include <timeapi.h>
// clang-format on

namespace spectra
{

FineClock::FineClock(int wait_ms) : fine_(wait_ms > 0 && wait_ms < 50)
{
    if (fine_)
        timeBeginPeriod(1);
}

FineClock::~FineClock()
{
    if (fine_)
        timeEndPeriod(1);
}

}   // namespace spectra
#endif
