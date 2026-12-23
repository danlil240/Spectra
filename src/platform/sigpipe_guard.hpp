#pragma once

#ifndef _WIN32
    #include <csignal>
#endif

namespace spectra::platform
{

// Ignores SIGPIPE in its scope.  Writing to a program that has ended (popen())
// raises it, and by default it ends the whole process; ignored, the write
// fails instead.  Do not start a program in the scope: it would inherit this.
class SigpipeGuard
{
   public:
#ifdef _WIN32
    SigpipeGuard()  = default;
    ~SigpipeGuard() = default;
#else
    SigpipeGuard() : previous_(std::signal(SIGPIPE, SIG_IGN)) {}
    ~SigpipeGuard() { std::signal(SIGPIPE, previous_); }
#endif
    SigpipeGuard(const SigpipeGuard&)            = delete;
    SigpipeGuard& operator=(const SigpipeGuard&) = delete;

   private:
#ifndef _WIN32
    void (*previous_)(int);
#endif
};

}   // namespace spectra::platform
