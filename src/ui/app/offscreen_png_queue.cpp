#include "offscreen_png_queue.hpp"

#include <utility>

namespace spectra
{

void OffscreenPngQueue::push(Image image, Render render, std::function<void()> wake)
{
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this]() { return waiting_.size() < MAX_WAITING; });
    waiting_.push_back({std::move(image), std::move(render), std::move(wake)});
    if (!thread_.joinable())
        thread_ = std::thread([this]() { run(); });
    lock.unlock();
    changed_.notify_all();
}

std::vector<OffscreenPngQueue::Image> OffscreenPngQueue::take_finished()
{
    std::lock_guard lock(mutex_);
    return std::exchange(finished_, {});
}

bool OffscreenPngQueue::busy()
{
    std::lock_guard lock(mutex_);
    return rendering_ || !waiting_.empty();
}

void OffscreenPngQueue::finish()
{
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable())
        thread_.join();
    stop_ = false;
}

void OffscreenPngQueue::run()
{
    std::unique_lock lock(mutex_);
    for (;;)
    {
        changed_.wait(lock, [this]() { return stop_ || !waiting_.empty(); });
        if (waiting_.empty())
            return;   // stop_, and nothing left to render
        Job job = std::move(waiting_.front());
        waiting_.pop_front();
        rendering_ = true;
        lock.unlock();
        changed_.notify_all();   // room for the next one
        job.render(job.image);
        lock.lock();
        finished_.push_back(std::move(job.image));
        rendering_ = false;
        if (job.wake)
        {
            lock.unlock();
            job.wake();
            lock.lock();
        }
    }
}

}   // namespace spectra
