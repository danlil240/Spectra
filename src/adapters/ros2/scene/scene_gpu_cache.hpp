#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "render/backend.hpp"
#include "scene/scene_geometry.hpp"

namespace spectra::adapters::ros2
{

// GPU buffers by SceneResourceId.
//
// A buffer is written once per generation.  Recorded draws may still reference
// the previous content when a new generation arrives, in the frame being
// recorded or in one the GPU has not finished, so a key owns a few buffers: a
// new generation goes into one no frame in flight can use, or into a new one.
class SceneBufferCache
{
   public:
    // Call once per rendered frame, around the acquire() calls.  end_frame()
    // frees the buffers of keys that were not acquired in this frame.
    void begin_frame(const Backend& backend);
    void end_frame(Backend& backend);

    // The buffer holding this generation; uploads `size_bytes` from `data` if
    // it is not on the GPU yet.  The contents of a key's generation must not
    // change.  A key may be used with several usages (a mesh has two buffers).
    BufferHandle acquire(Backend&        backend,
                         SceneResourceId id,
                         BufferUsage     usage,
                         const void*     data,
                         size_t          size_bytes);

    // Frees everything (deferred by the backend until the GPU is done).
    void release_all(Backend& backend);

    size_t   buffer_count() const;
    uint64_t upload_count() const { return upload_count_; }
    uint64_t uploaded_bytes() const { return uploaded_bytes_; }

   private:
    struct Slot
    {
        BufferHandle buffer;
        size_t       capacity{0};
        uint64_t     generation{0};
        uint64_t     last_used{0};   // frame_
    };
    struct Key
    {
        uint64_t    key{0};
        BufferUsage usage{BufferUsage::Storage};

        bool operator==(const Key&) const = default;
    };
    struct KeyHash
    {
        size_t operator()(const Key& key) const noexcept
        {
            return std::hash<uint64_t>{}(key.key * 8u + static_cast<uint64_t>(key.usage));
        }
    };
    struct Entry
    {
        std::vector<Slot> slots;
        uint64_t          last_used{0};
    };

    std::unordered_map<Key, Entry, KeyHash> entries_;
    uint64_t                                frame_{0};
    uint64_t                                frames_in_flight_{1};
    uint64_t                                upload_count_{0};
    uint64_t                                uploaded_bytes_{0};
};

// Textures by SceneResourceId, shared by the 2D image panels and the 3D scene.
//
// Anything that shows an image calls request() in every frame it wants to draw
// it.  sync(), called once per frame on the render thread while a frame is
// being recorded, uploads new generations and frees textures that are no
// longer requested.  A new image therefore has an ImGui id one frame after its
// first request.
class SceneImageStore
{
   public:
    // Frames a texture survives without a request.
    static constexpr uint64_t kKeepFrames = 3;

    void request(SceneResourceId id, std::shared_ptr<const SceneImageData> data);
    void sync(Backend& backend);
    void release_all(Backend& backend);

    // 0 until the texture exists, or when the backend has no ImGui textures.
    uint64_t      imgui_texture_id(uint64_t key) const;
    TextureHandle texture(uint64_t key) const;

    size_t   texture_count() const;
    uint64_t upload_count() const { return upload_count_; }

   private:
    struct Entry
    {
        std::shared_ptr<const SceneImageData> data;
        uint64_t                              wanted{0};
        uint64_t                              last_request{0};   // sync_count_
        TextureHandle                         texture;
        uint64_t                              uploaded{0};
        bool                                  has_upload{false};
        uint32_t                              width{0};
        uint32_t                              height{0};
        uint64_t                              imgui_id{0};
    };

    std::unordered_map<uint64_t, Entry> entries_;
    uint64_t                            sync_count_{0};
    uint64_t                            upload_count_{0};
};

}   // namespace spectra::adapters::ros2
