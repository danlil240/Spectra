#pragma once

// socket_watcher.hpp — wakes a main loop that rests until something arrives on
// its socket.  A thread of its own waits on the socket; it never reads from it.

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace spectra::agent
{

class SocketWatcher
{
   public:
    // @p wake runs on the watcher's thread.  Nothing is watched before arm().
    SocketWatcher(int fd, std::function<void()> wake);
    ~SocketWatcher() { stop(); }

    SocketWatcher(const SocketWatcher&)            = delete;
    SocketWatcher& operator=(const SocketWatcher&) = delete;

    // The owner has read all there was: wake it once when the next message (or
    // the end of the connection) arrives.  Data that is there already counts.
    void arm();

    // Joins the thread; call before the socket is closed.
    void stop();

   private:
    void run();

    int                     fd_;
    std::function<void()>   wake_;
    std::mutex              mutex_;
    std::condition_variable changed_;
    bool                    armed_ = false;
    bool                    stop_  = false;
    std::thread             thread_;   // last: uses the members above
};

}   // namespace spectra::agent
