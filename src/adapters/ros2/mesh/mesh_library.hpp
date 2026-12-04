#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "mesh/mesh_loader.hpp"
#include "scene/scene_manager.hpp"

namespace spectra::adapters::ros2
{

enum class MeshState : uint8_t
{
    Loading,
    Ready,
    Failed,
};

// A mesh file, loaded in the background.  The other functions may be used once
// state() is no longer Loading; what they return does not change after that.
class MeshAsset
{
   public:
    MeshState          state() const { return state_.load(std::memory_order_acquire); }
    const std::string& error() const { return result_.error; }
    bool               has_colors() const { return result_.has_colors; }

    // With the colours of the file, or white.  Every entity that shows the file
    // shares the same data and GPU buffers.
    SceneMesh mesh(bool file_colors) const
    {
        return file_colors || !result_.has_colors ? SceneMesh{colored_id_, result_.data}
                                                  : SceneMesh{plain_id_, result_.plain};
    }

   private:
    friend class MeshLibrary;

    std::atomic<MeshState>                state_{MeshState::Loading};
    std::chrono::steady_clock::time_point requested_{std::chrono::steady_clock::now()};
    MeshLoadResult                        result_;
    SceneResourceId                       colored_id_{next_scene_key(), 1};
    SceneResourceId                       plain_id_{next_scene_key(), 1};
};

// Loads mesh files on a thread of its own and shares them by URI.  All
// functions are thread safe.
class MeshLibrary
{
   public:
    MeshLibrary() = default;
    ~MeshLibrary();
    MeshLibrary(const MeshLibrary&)            = delete;
    MeshLibrary& operator=(const MeshLibrary&) = delete;

    // package://, file:// or a plain path.  Never waits for the file.
    std::shared_ptr<const MeshAsset> request(const std::string& uri, bool ignore_up_axis = false);

    // Forgets what was loaded, so that the next request() reads the files again.
    void clear();

   private:
    // Files nobody shows any more that are kept: a publisher often deletes its
    // markers just before it sends them again.
    static constexpr size_t kKeepRecent = 16;
    static constexpr size_t kMaxQueued  = 4096;
    // A file that could not be read is tried again when asked for after this time.
    static constexpr std::chrono::seconds kRetryFailed{5};

    using Key = std::pair<std::string, bool>;
    struct Job
    {
        Key                        key;
        std::shared_ptr<MeshAsset> asset;
    };

    void run();

    std::mutex                              mutex_;   // everything below
    std::condition_variable                 wake_;
    std::map<Key, std::weak_ptr<MeshAsset>> assets_;
    std::deque<std::shared_ptr<MeshAsset>>  recent_;   // newest first
    std::deque<Job>                         queue_;
    std::thread                             worker_;
    bool                                    stop_{false};
};

}   // namespace spectra::adapters::ros2
