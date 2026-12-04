#include "scene/scene_gpu_cache.hpp"

#include <algorithm>
#include <utility>

namespace spectra::adapters::ros2
{

void SceneBufferCache::begin_frame(const Backend& backend)
{
    ++frame_;
    frames_in_flight_ = std::max<uint64_t>(1, backend.max_frames_in_flight());
}

BufferHandle SceneBufferCache::acquire(Backend&        backend,
                                       SceneResourceId id,
                                       BufferUsage     usage,
                                       const void*     data,
                                       size_t          size_bytes)
{
    if (size_bytes == 0 || data == nullptr)
        return {};

    Entry& entry    = entries_[Key{id.key, usage}];
    entry.last_used = frame_;

    // Geometry without an identity: never reused, gone after the frame.
    const bool anonymous = id.key == 0;

    for (Slot& slot : entry.slots)
    {
        if (!anonymous && slot.generation == id.generation)
        {
            slot.last_used = frame_;
            return slot.buffer;
        }
    }

    // A buffer last drawn at frame N is free again once frame
    // N + frames_in_flight starts: its fence has been waited for.  One much
    // larger than needed is left to be trimmed.
    Slot* target = nullptr;
    for (Slot& slot : entry.slots)
    {
        if (!anonymous && slot.last_used + frames_in_flight_ <= frame_
            && slot.capacity >= size_bytes && slot.capacity / 4 <= size_bytes)
        {
            target = &slot;
            break;
        }
    }
    if (target == nullptr)
    {
        // Head room, so that a stream of slightly different sizes settles.
        Slot slot;
        slot.capacity = size_bytes + size_bytes / 4;
        slot.buffer   = backend.create_buffer(usage, slot.capacity);
        if (!slot.buffer)
            return {};
        entry.slots.push_back(slot);
        target = &entry.slots.back();
    }

    backend.upload_buffer(target->buffer, data, size_bytes);
    target->generation = id.generation;
    target->last_used  = frame_;
    ++upload_count_;
    uploaded_bytes_ += size_bytes;
    return target->buffer;
}

void SceneBufferCache::end_frame(Backend& backend)
{
    // Spare buffers of a key that has stopped changing.
    constexpr uint64_t kSpareFrames = 30;

    for (auto it = entries_.begin(); it != entries_.end();)
    {
        Entry&     entry = it->second;
        const bool gone  = entry.last_used != frame_;
        const auto keep  = it->first.key == 0 ? uint64_t{1} : kSpareFrames;
        std::erase_if(entry.slots,
                      [&](const Slot& slot)
                      {
                          if (!gone && slot.last_used + keep > frame_)
                              return false;
                          backend.destroy_buffer(slot.buffer);
                          return true;
                      });
        it = entry.slots.empty() ? entries_.erase(it) : std::next(it);
    }
}

void SceneBufferCache::release_all(Backend& backend)
{
    for (auto& [key, entry] : entries_)
    {
        for (const Slot& slot : entry.slots)
            backend.destroy_buffer(slot.buffer);
    }
    entries_.clear();
}

size_t SceneBufferCache::buffer_count() const
{
    size_t count = 0;
    for (const auto& [key, entry] : entries_)
        count += entry.slots.size();
    return count;
}

void SceneImageStore::request(SceneResourceId id, std::shared_ptr<const SceneImageData> data)
{
    if (id.key == 0 || !data || data->width == 0 || data->height == 0
        || data->rgba.size() < static_cast<size_t>(data->width) * data->height * 4)
        return;
    Entry& entry       = entries_[id.key];
    entry.wanted       = id.generation;
    entry.data         = std::move(data);
    entry.last_request = sync_count_;
}

void SceneImageStore::sync(Backend& backend)
{
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        Entry& entry = it->second;
        if (entry.last_request + kKeepFrames < sync_count_)
        {
            if (entry.texture)
                backend.destroy_texture(entry.texture);
            it = entries_.erase(it);
            continue;
        }
        if (entry.data && (!entry.has_upload || entry.uploaded != entry.wanted))
        {
            const SceneImageData& image    = *entry.data;
            const bool            in_place = entry.texture && entry.width == image.width
                                  && entry.height == image.height
                                  && backend.update_texture(entry.texture,
                                                            image.width,
                                                            image.height,
                                                            image.rgba.data());
            if (!in_place)
            {
                if (entry.texture)
                    backend.destroy_texture(entry.texture);
                entry.texture =
                    backend.create_texture(image.width, image.height, image.rgba.data());
                entry.width    = image.width;
                entry.height   = image.height;
                entry.imgui_id = backend.imgui_texture_id(entry.texture);
            }
            entry.uploaded   = entry.wanted;
            entry.has_upload = true;
            ++upload_count_;
        }
        entry.data.reset();   // on the GPU now; the owner keeps its own reference
        ++it;
    }
    ++sync_count_;
}

void SceneImageStore::release_all(Backend& backend)
{
    for (auto& [key, entry] : entries_)
    {
        if (entry.texture)
            backend.destroy_texture(entry.texture);
    }
    entries_.clear();
}

uint64_t SceneImageStore::imgui_texture_id(uint64_t key) const
{
    const auto it = entries_.find(key);
    return it == entries_.end() ? 0 : it->second.imgui_id;
}

TextureHandle SceneImageStore::texture(uint64_t key) const
{
    const auto it = entries_.find(key);
    return it == entries_.end() ? TextureHandle{} : it->second.texture;
}

size_t SceneImageStore::texture_count() const
{
    size_t count = 0;
    for (const auto& [key, entry] : entries_)
        count += entry.texture ? 1u : 0u;
    return count;
}

}   // namespace spectra::adapters::ros2
