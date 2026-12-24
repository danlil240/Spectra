#include "adapters/px4/ui/px4_layout_loader.hpp"

#include <chrono>
#include <exception>
#include <utility>

namespace spectra::px4
{

Px4LayoutLoader::Px4LayoutLoader(std::vector<SubplotGroup> groups,
                                 Log                       log,
                                 std::optional<Log>        comparison,
                                 std::function<void()>     wake)
    : groups_(std::move(groups)), log_(std::move(log)), comparison_(std::move(comparison)),
      wake_(std::move(wake))
{
    log_.fields = log_.fields.with_euler_cache();
    if (comparison_)
        comparison_->fields = comparison_->fields.with_euler_cache();
    worker_ = std::async(std::launch::async, [this] { run(); });
}

Px4LayoutLoader::~Px4LayoutLoader()
{
    cancel_ = true;
}

void Px4LayoutLoader::run()
{
    const Px4PlotSources src{&log_.fields, comparison_ ? &comparison_->fields : nullptr, {}};
    for (size_t i = 0; i < groups_.size(); ++i)
    {
        // Held for one field, so that close() does not wait for a whole group.
        std::shared_lock<std::shared_mutex> own;
        std::shared_lock<std::shared_mutex> other;
        const auto                          stop = [&]
        {
            own   = {};
            other = {};
            if (cancel_)
                return true;
            own = std::shared_lock(log_.lease->reading_);
            if (comparison_)
                other = std::shared_lock(comparison_->lease->reading_);
            return log_.lease->closed_ || (comparison_ && comparison_->lease->closed_);
        };
        Ready r{i, {}};
        try
        {
            r.data = read_px4_group(groups_[i], src, stop);
        }
        catch (const std::exception& e)   // out of memory
        {
            r.data = {};
            r.data.warnings.push_back(groups_[i].title + ": " + e.what());
        }
        if (cancel_ || log_.lease->closed_ || (comparison_ && comparison_->lease->closed_))
            break;
        {
            const std::lock_guard lock(mutex_);
            ready_.push_back(std::move(r));
        }
        if (wake_)
            wake_();
    }
    if (wake_)
        wake_();
}

std::optional<Px4LayoutLoader::Ready> Px4LayoutLoader::take()
{
    const std::lock_guard lock(mutex_);
    if (ready_.empty())
        return std::nullopt;
    Ready r = std::move(ready_.front());
    ready_.erase(ready_.begin());
    return r;
}

bool Px4LayoutLoader::finished()
{
    if (worker_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return false;
    const std::lock_guard lock(mutex_);
    return ready_.empty();
}

}   // namespace spectra::px4
