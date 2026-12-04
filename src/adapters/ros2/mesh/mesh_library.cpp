#include "mesh/mesh_library.hpp"

#include <exception>

#include "resources/ros_package_resolver.hpp"

namespace spectra::adapters::ros2
{

namespace
{
MeshLoadResult load(const std::string& uri, bool ignore_up_axis)
{
    MeshLoadResult result;
    try
    {
        const PackageResolveResult resolved = resolve_ros_resource_uri(uri);
        if (!resolved.ok)
        {
            result.error = resolved.error;
            return result;
        }
        MeshLoadOptions options;
        options.ignore_up_axis = ignore_up_axis;
        return load_mesh_file(resolved.path, options);
    }
    catch (const std::exception& ex)   // out of memory
    {
        result       = {};
        result.error = std::string("Loading failed: ") + ex.what();
        return result;
    }
}
}   // namespace

MeshLibrary::~MeshLibrary()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable())
        worker_.join();
}

std::shared_ptr<const MeshAsset> MeshLibrary::request(const std::string& uri, bool ignore_up_axis)
{
    const Key                   key{uri, ignore_up_axis};
    std::lock_guard<std::mutex> lock(mutex_);

    std::shared_ptr<MeshAsset> asset;
    if (const auto it = assets_.find(key); it != assets_.end())
        asset = it->second.lock();
    if (asset && asset->state() == MeshState::Failed
        && std::chrono::steady_clock::now() - asset->requested_ > kRetryFailed)
        asset.reset();
    if (!asset)
    {
        std::erase_if(assets_, [](const auto& item) { return item.second.expired(); });
        asset = std::make_shared<MeshAsset>();
        if (queue_.size() >= kMaxQueued)
        {
            asset->result_.error = "Too many meshes are waiting to be loaded";
            asset->state_.store(MeshState::Failed, std::memory_order_release);
            return asset;
        }
        assets_[key] = asset;
        queue_.push_back({key, asset});
        if (!worker_.joinable())
            worker_ = std::thread([this] { run(); });
        wake_.notify_one();
    }

    std::erase(recent_, asset);
    recent_.push_front(asset);
    if (recent_.size() > kKeepRecent)
        recent_.pop_back();
    return asset;
}

void MeshLibrary::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    assets_.clear();
    recent_.clear();
}

void MeshLibrary::run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    while (true)
    {
        wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
        if (stop_)
            return;
        Job job = std::move(queue_.front());
        queue_.pop_front();
        if (job.asset.use_count() == 1)
            continue;   // nobody waits for it any more

        lock.unlock();
        job.asset->result_ = load(job.key.first, job.key.second);
        job.asset->state_.store(job.asset->result_.ok ? MeshState::Ready : MeshState::Failed,
                                std::memory_order_release);
        job = {};   // may free the mesh: not under the lock
        lock.lock();
    }
}

}   // namespace spectra::adapters::ros2
