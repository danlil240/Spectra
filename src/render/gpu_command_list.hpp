#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "render/backend.hpp"

namespace spectra
{

// The draw-state calls of part of a frame, recorded to be replayed into a
// Backend later, in the same order with the same arguments.
class GpuCommandList final : public GpuCommandSink
{
   public:
    void bind_pipeline(PipelineHandle handle) override;
    void bind_buffer(BufferHandle handle, uint32_t binding) override;
    void bind_index_buffer(BufferHandle handle) override;
    void bind_texture(TextureHandle handle, uint32_t binding) override;
    void push_constants(const SeriesPushConstants& pc) override;
    void set_viewport(float x, float y, float width, float height) override;
    void set_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override;
    void set_line_width(float width) override;
    void draw(uint32_t vertex_count, uint32_t first_vertex = 0) override;
    void draw_instanced(uint32_t vertex_count,
                        uint32_t instance_count,
                        uint32_t first_vertex   = 0,
                        uint32_t first_instance = 0) override;
    void draw_indexed(uint32_t index_count,
                      uint32_t first_index   = 0,
                      int32_t  vertex_offset = 0) override;
    // Recorded as its own command (not the base class draw_indexed fallback):
    // replay calls Backend::draw_indexed_instanced with all five arguments.
    void draw_indexed_instanced(uint32_t index_count,
                                uint32_t instance_count,
                                uint32_t first_index    = 0,
                                int32_t  vertex_offset  = 0,
                                uint32_t first_instance = 0) override;
    void with_backend(std::function<void(Backend&)> fn) override;

    // The recorded calls, in order, into `out`.
    void replay(Backend& out) const;
    // Drops every command, keeps the capacity: one list is reused every frame.
    void   clear();
    size_t size() const;
    bool   empty() const;

   private:
    struct Command
    {
        enum class Kind : uint8_t
        {
            BindPipeline,
            BindBuffer,
            BindIndexBuffer,
            BindTexture,
            PushConstants,
            SetViewport,
            SetScissor,
            SetLineWidth,
            Draw,
            DrawInstanced,
            DrawIndexed,
            DrawIndexedInstanced,
            WithBackend,
        };
        Kind kind = Kind::Draw;
        union Args
        {
            int32_t  i[5];   // draw_indexed_instanced: five integers
            uint32_t u[5];
            float    f[5];   // set_viewport: four floats, set_line_width: one
            uint64_t h[2];   // pipeline/buffer/texture handle id; h[0] spans
                             // i[0]-i[1], so a command with a handle plus a
                             // word stores the word in u[2] or beyond
        } args;
    };

    std::vector<Command>                       commands_;
    std::vector<SeriesPushConstants>           push_constants_;
    std::vector<std::function<void(Backend&)>> functions_;
};

}   // namespace spectra