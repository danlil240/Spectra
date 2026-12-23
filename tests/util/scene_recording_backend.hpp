#pragma once

// A Backend that records what the 3D scene code does with it, for tests.

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <vector>

#include <gtest/gtest.h>

#include "render/backend.hpp"

namespace scene_test
{

// Keeps buffer contents the way a host-visible Vulkan buffer does: a draw reads
// what the buffer holds when the GPU runs, not when the draw was recorded.
class RecordingBackend : public spectra::Backend
{
   public:
    struct Buffer
    {
        spectra::BufferUsage usage{};
        std::vector<uint8_t> bytes;
        int                  uploads{0};
    };
    struct Texture
    {
        uint32_t             width{0};
        uint32_t             height{0};
        std::vector<uint8_t> rgba;
    };
    struct Draw
    {
        spectra::PipelineType        pipeline{};
        uint64_t                     storage{0};
        uint64_t                     vertices{0};
        uint64_t                     indices{0};
        uint64_t                     texture{0};
        uint32_t                     count{0};
        uint32_t                     instances{1};
        uint32_t                     first{0};
        spectra::SeriesPushConstants pc{};
    };

    std::map<uint64_t, Buffer>  buffers;
    std::map<uint64_t, Texture> textures;
    std::vector<Draw>           draws;
    uint32_t                    slots{2};
    bool                        updates_in_place{true};
    int                         created_textures{0};
    int                         updated_textures{0};
    int                         wait_idles{0};
    std::vector<uint64_t>       destroyed_buffers;
    std::vector<uint64_t>       destroyed_pipelines;
    std::vector<uint64_t>       destroyed_textures;

    // Ends the frame and starts the next one.
    void next_frame()
    {
        slot_ = (slot_ + 1) % slots;
        draws.clear();
        for (auto& [id, buffer] : buffers)
            buffer.uploads = 0;
    }

    int uploads(spectra::BufferUsage usage) const
    {
        int count = 0;
        for (const auto& [id, buffer] : buffers)
            count += buffer.usage == usage ? buffer.uploads : 0;
        return count;
    }

    std::vector<Draw> draws_of(spectra::PipelineType pipeline) const
    {
        std::vector<Draw> found;
        std::copy_if(draws.begin(),
                     draws.end(),
                     std::back_inserter(found),
                     [&](const Draw& draw) { return draw.pipeline == pipeline; });
        return found;
    }

    bool init(bool) override { return true; }
    void shutdown() override {}
    void wait_idle() override { ++wait_idles; }
    bool create_surface(void*) override { return true; }
    bool create_swapchain(uint32_t, uint32_t) override { return true; }
    bool recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }

    spectra::PipelineHandle create_pipeline(spectra::PipelineType type) override
    {
        spectra::PipelineHandle handle;
        handle.id             = ++next_id_;
        pipelines_[handle.id] = type;
        return handle;
    }
    bool out_of_memory = false;   // no buffer can be created

    spectra::BufferHandle create_buffer(spectra::BufferUsage usage, size_t size) override
    {
        spectra::BufferHandle handle;
        if (out_of_memory)
            return handle;
        handle.id          = ++next_id_;
        buffers[handle.id] = {usage, std::vector<uint8_t>(size), 0};
        return handle;
    }
    void destroy_buffer(spectra::BufferHandle handle) override
    {
        destroyed_buffers.push_back(handle.id);
        buffers.erase(handle.id);
    }
    void destroy_pipeline(spectra::PipelineHandle handle) override
    {
        destroyed_pipelines.push_back(handle.id);
        pipelines_.erase(handle.id);
    }
    size_t live_pipelines() const { return pipelines_.size(); }
    void   upload_buffer(spectra::BufferHandle handle,
                         const void*           data,
                         size_t                size,
                         size_t                offset) override
    {
        Buffer& buffer = buffers.at(handle.id);
        ASSERT_LE(offset + size, buffer.bytes.size());
        std::memcpy(buffer.bytes.data() + offset, data, size);
        ++buffer.uploads;
    }
    spectra::TextureHandle create_texture(uint32_t       width,
                                          uint32_t       height,
                                          const uint8_t* rgba) override
    {
        spectra::TextureHandle handle;
        handle.id           = ++next_id_;
        textures[handle.id] = {width,
                               height,
                               {rgba, rgba + static_cast<size_t>(width) * height * 4}};
        ++created_textures;
        return handle;
    }
    void destroy_texture(spectra::TextureHandle handle) override
    {
        destroyed_textures.push_back(handle.id);
        textures.erase(handle.id);
    }
    bool update_texture(spectra::TextureHandle handle,
                        uint32_t               width,
                        uint32_t               height,
                        const uint8_t*         rgba) override
    {
        if (!updates_in_place)
            return false;
        textures.at(handle.id).rgba.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
        ++updated_textures;
        return true;
    }
    uint64_t imgui_texture_id(spectra::TextureHandle handle) const override
    {
        return handle.id + 1'000'000;
    }

    bool begin_frame(spectra::FrameProfiler*) override { return true; }
    void end_frame(spectra::FrameProfiler*) override {}
    void begin_render_pass(const spectra::Color&) override {}
    void end_render_pass() override {}

    void bind_pipeline(spectra::PipelineHandle handle) override
    {
        state_.pipeline = pipelines_.at(handle.id);
    }
    void bind_buffer(spectra::BufferHandle handle, uint32_t) override
    {
        const auto usage = buffers.at(handle.id).usage;
        if (usage == spectra::BufferUsage::Storage)
            state_.storage = handle.id;
        else if (usage == spectra::BufferUsage::Vertex)
            state_.vertices = handle.id;
    }
    void bind_index_buffer(spectra::BufferHandle handle) override { state_.indices = handle.id; }
    void bind_texture(spectra::TextureHandle handle, uint32_t) override
    {
        state_.texture = handle.id;
    }
    void push_constants(const spectra::SeriesPushConstants& pc) override { state_.pc = pc; }
    void set_viewport(float, float, float, float) override {}
    void set_scissor(int32_t, int32_t, uint32_t, uint32_t) override {}
    void set_line_width(float) override {}
    void draw(uint32_t count, uint32_t first) override { record(count, 1, first); }
    void draw_instanced(uint32_t count, uint32_t instances, uint32_t first, uint32_t) override
    {
        record(count, instances, first);
    }
    void draw_indexed(uint32_t count, uint32_t, int32_t) override { record(count, 1, 0); }
    void draw_indexed_instanced(uint32_t count,
                                uint32_t instances,
                                uint32_t,
                                int32_t,
                                uint32_t first_instance) override
    {
        record(count, instances, first_instance);
    }

    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 800; }
    uint32_t swapchain_height() const override { return 600; }
    uint32_t current_flight_frame() const override { return slot_; }
    uint32_t max_frames_in_flight() const override { return slots; }

   private:
    void record(uint32_t count, uint32_t instances, uint32_t first)
    {
        Draw draw      = state_;
        draw.count     = count;
        draw.instances = instances;
        draw.first     = first;
        draws.push_back(draw);
    }

    uint64_t                                  next_id_{0};
    uint32_t                                  slot_{0};
    std::map<uint64_t, spectra::PipelineType> pipelines_;
    Draw                                      state_;
};

}   // namespace scene_test
