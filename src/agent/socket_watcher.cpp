#include "socket_watcher.hpp"

#include <utility>

#include "../ipc/transport.hpp"

namespace spectra::agent
{

namespace
{
// How long stop() may have to wait; the thread does nothing in between.
constexpr int POLL_TIMEOUT_MS = 100;
}   // namespace

SocketWatcher::SocketWatcher(int fd, std::function<void()> wake)
    : fd_(fd), wake_(std::move(wake)), thread_([this]() { run(); })
{
}

void SocketWatcher::arm()
{
    {
        std::lock_guard lock(mutex_);
        if (armed_)
            return;
        armed_ = true;
    }
    changed_.notify_one();
}

void SocketWatcher::stop()
{
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_one();
    if (thread_.joinable())
        thread_.join();
}

void SocketWatcher::run()
{
    std::unique_lock lock(mutex_);
    for (;;)
    {
        changed_.wait(lock, [this]() { return armed_ || stop_; });
        if (stop_)
            return;
        lock.unlock();
        ipc::PollSocket socket{.fd = fd_};
        const int       ready = ipc::poll_sockets({&socket, 1}, POLL_TIMEOUT_MS);
        lock.lock();
        if (ready == 0)
            continue;   // still armed
        // One wake per arm(): unread data must not spin this thread.
        armed_ = false;
        lock.unlock();
        wake_();
        lock.lock();
    }
}

}   // namespace spectra::agent
