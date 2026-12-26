#pragma once

// A Backend without a GPU that remembers every draw call with the state its
// pipeline reads: the bound buffers and textures, and the push constants the
// pipeline's shaders use.  Two renderers that draw the same picture give the
// same log, whatever the order of their bind calls.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "render/backend.hpp"

namespace spectra::test
{

struct LoggedDraw
{
    PipelineType        pipeline       = PipelineType::Line;
    uint32_t            vertices       = 0;
    uint32_t            first          = 0;
    uint32_t            instances      = 0;   // 0: not instanced
    uint32_t            first_instance = 0;
    uint64_t            buffer         = 0;
    uint64_t            textures[2]    = {};
    SeriesPushConstants pc{};
    int64_t             scissor[4]  = {};
    float               line_width  = 1.0f;
    bool                indexed     = false;   // vertices / first: of the index buffer
    uint64_t            indices     = 0;       // the index buffer
    float               light[3]    = {};      // FrameUBO::light_dir
    float               viewport[4] = {};      // FrameUBO's x, y, width, height
    float               pixel_scale = 1.0f;    // FrameUBO::pixel_scale
    float               proj[16]    = {};      // FrameUBO::projection
    std::string         geometry;              // the vertices drawn (DrawLogBackend::log_geometry)
};

class DrawLogBackend : public Backend
{
   public:
    std::vector<LoggedDraw> draws;
    std::string             uploads;   // one line per buffer / texture upload, with a content hash
    // Grid lines, filled overlays and text are screen-space vertices: with this
    // set each draw of them records its vertices as text, and any other draw a
    // hash of what its buffer holds.
    bool log_geometry = false;
    // Buffers and textures that did not exist when a draw used them.  The real
    // backends forget a handle as soon as it is destroyed.
    size_t dead_handles = 0;

    // What a buffer holds (with log_geometry).
    [[nodiscard]] std::vector<float> floats(uint64_t buffer) const
    {
        const auto it = content_.find(buffer);
        if (it == content_.end())
            return {};
        std::vector<float> out(it->second.size() / sizeof(float));
        std::memcpy(out.data(), it->second.data(), out.size() * sizeof(float));
        return out;
    }

    // The draws that go through one of the pipelines a 2D series uses.
    [[nodiscard]] std::vector<LoggedDraw> series_draws() const
    {
        std::vector<LoggedDraw> out;
        for (const auto& d : draws)
            if (!name(d.pipeline).empty())
                out.push_back(d);
        return out;
    }

    // One line per series draw: the fields the pipeline's shaders read.
    [[nodiscard]] std::string series_log() const
    {
        std::string out;
        for (const auto& d : series_draws())
        {
            const auto& pc = d.pc;
            out +=
                std::format("{} n={} first={} inst={}+{} buf={} rgba={},{},{},{} op={} off={},{}",
                            name(d.pipeline),
                            d.vertices,
                            d.first,
                            d.instances,
                            d.first_instance,
                            d.buffer,
                            pc.color[0],
                            pc.color[1],
                            pc.color[2],
                            pc.color[3],
                            pc.opacity,
                            pc.data_offset_x,
                            pc.data_offset_y);
            uint32_t pad[2];
            std::memcpy(pad, pc._pad2, sizeof(pad));
            switch (d.pipeline)
            {
                case PipelineType::Line:
                    out += std::format(" w={} poly={:x},{:x} dash={}/{}",
                                       pc.line_width,
                                       pad[0],
                                       pad[1],
                                       pc.dash_count,
                                       pc.dash_total);
                    for (int i = 0; i < pc.dash_count && i < 8; ++i)
                        out += std::format(",{}", pc.dash_pattern[i]);
                    break;
                case PipelineType::Scatter:
                case PipelineType::ScatterColormap:
                    out += std::format(" size={} marker={} edge={}",
                                       pc.point_size,
                                       pc.marker_type,
                                       pc._pad2[1]);
                    if (pc._pad2[0] > 0.5f && pc.dash_count > 0)
                        out += std::format(" range={},{}", pc.dash_pattern[0], pc.dash_pattern[1]);
                    if (d.pipeline == PipelineType::ScatterColormap)
                        out += std::format(" lut={}", d.textures[1]);
                    break;
                case PipelineType::Image2D:
                    out += std::format(" flags={} tex={},{}",
                                       pc.dash_count,
                                       d.textures[0],
                                       d.textures[1]);
                    for (int i = 0; i < 6; ++i)
                        out += std::format(",{}", pc.dash_pattern[i]);
                    break;
                default:
                    break;
            }
            out += '\n';
        }
        return out;
    }

    // One line per draw of any pipeline, with the recorded vertices.
    [[nodiscard]] std::string full_log() const
    {
        std::string out;
        for (const auto& d : draws)
        {
            const auto& pc = d.pc;
            out += std::format("p{} n={} first={} inst={}+{} rgba={:.3f},{:.3f},{:.3f},{:.3f} w={}",
                               static_cast<int>(d.pipeline),
                               d.vertices,
                               d.first,
                               d.instances,
                               d.first_instance,
                               pc.color[0],
                               pc.color[1],
                               pc.color[2],
                               pc.color[3],
                               pc.line_width);
            if (is_3d(d.pipeline))
            {
                out += std::format(" op={} size={} extra={},{} params=",
                                   pc.opacity,
                                   pc.marker_size,
                                   pc._pad2[0],
                                   pc._pad2[1]);
                for (const float v : pc.dash_pattern)
                    out += std::format("{},", v);
            }
            out += std::format(" marker={}/{} dash={}/{} lw={} clip={},{},{},{}{}\n",
                               pc.marker_type,
                               pc.point_size,
                               pc.dash_count,
                               pc.dash_total,
                               d.line_width,
                               d.scissor[0],
                               d.scissor[1],
                               d.scissor[2],
                               d.scissor[3],
                               d.geometry);
        }
        return out;
    }

    // The vertices of the draws of one pipeline, e.g. every grid line and tick.
    [[nodiscard]] std::string geometry_of(PipelineType t) const
    {
        std::string out;
        for (const auto& d : draws)
            if (d.pipeline == t)
                out += d.geometry;
        return out;
    }

    static bool is_3d(PipelineType t)
    {
        return (t >= PipelineType::Line3D && t <= PipelineType::Surface3D_Transparent)
               || t == PipelineType::Arrow3D;
    }

    static std::string name(PipelineType t)
    {
        switch (t)
        {
            case PipelineType::Line:
                return "line";
            case PipelineType::Scatter:
                return "scatter";
            case PipelineType::ScatterColormap:
                return "scatter_colormap";
            case PipelineType::StatFill:
                return "fill";
            case PipelineType::Image2D:
                return "image";
            default:
                return {};
        }
    }

    bool init(bool) override { return true; }
    void shutdown() override {}
    void wait_idle() override {}
    bool create_surface(void*) override { return true; }
    bool create_swapchain(uint32_t, uint32_t) override { return true; }
    bool recreate_swapchain(uint32_t, uint32_t) override { return true; }
    bool create_offscreen_framebuffer(uint32_t, uint32_t) override { return true; }

    PipelineHandle create_pipeline(PipelineType type) override
    {
        const PipelineHandle h{next_id_++};
        pipelines_[h.id] = type;
        return h;
    }
    PipelineHandle create_custom_pipeline(const CustomPipelineDesc&) override
    {
        return PipelineHandle{next_id_++};
    }
    BufferHandle create_buffer(BufferUsage usage, size_t bytes) override
    {
        if (usage == BufferUsage::Uniform && bytes == sizeof(FrameUBO))
            ubos_[next_id_];
        live_.insert(next_id_);
        return BufferHandle{next_id_++};
    }
    void destroy_buffer(BufferHandle h) override { live_.erase(h.id); }
    void upload_buffer(BufferHandle h, const void* data, size_t bytes, size_t offset) override
    {
        uploads += std::format("buffer {} {}+{} {:x}\n", h.id, offset, bytes, hash(data, bytes));
        if (const auto ubo = ubos_.find(h.id);
            ubo != ubos_.end() && offset + bytes <= sizeof(FrameUBO))
            std::memcpy(reinterpret_cast<char*>(&ubo->second) + offset, data, bytes);
        if (!log_geometry)
            return;
        auto& content = content_[h.id];
        content.resize(std::max(content.size(), offset + bytes));
        std::memcpy(content.data() + offset, data, bytes);
    }
    TextureHandle create_texture(uint32_t w, uint32_t h, const uint8_t* rgba) override
    {
        const TextureHandle t{next_id_++};
        live_.insert(t.id);
        uploads += std::format("texture {} {}x{} {:x}\n",
                               t.id,
                               w,
                               h,
                               rgba ? hash(rgba, size_t{w} * h * 4) : 0);
        return t;
    }
    TextureHandle create_data_texture(uint32_t w, uint32_t h, const float* values) override
    {
        const TextureHandle t{next_id_++};
        live_.insert(t.id);
        uploads += std::format("data texture {} {}x{} {:x}\n",
                               t.id,
                               w,
                               h,
                               hash(values, size_t{w} * h * sizeof(float)));
        return t;
    }
    void destroy_texture(TextureHandle h) override { live_.erase(h.id); }

    bool begin_frame(FrameProfiler*) override { return true; }
    void end_frame(FrameProfiler*) override {}
    void begin_render_pass(const Color&) override {}
    void end_render_pass() override {}

    void bind_pipeline(PipelineHandle h) override { state_.pipeline = pipelines_[h.id]; }
    void bind_buffer(BufferHandle h, uint32_t) override
    {
        check(h.id);
        state_.buffer = h.id;
        if (const auto ubo = ubos_.find(h.id); ubo != ubos_.end())
        {
            std::copy_n(ubo->second.light_dir, 3, state_.light);
            state_.viewport[0] = ubo->second.viewport_x;
            state_.viewport[1] = ubo->second.viewport_y;
            state_.viewport[2] = ubo->second.viewport_width;
            state_.viewport[3] = ubo->second.viewport_height;
            state_.pixel_scale = ubo->second.pixel_scale;
            std::copy_n(ubo->second.projection, 16, state_.proj);
        }
    }
    void bind_index_buffer(BufferHandle h) override
    {
        check(h.id);
        state_.indices = h.id;
    }
    void bind_texture(TextureHandle h, uint32_t binding) override
    {
        check(h.id);
        if (binding < 2)
            state_.textures[binding] = h.id;
    }
    void push_constants(const SeriesPushConstants& pc) override { state_.pc = pc; }
    void set_viewport(float, float, float, float) override {}
    void set_scissor(int32_t x, int32_t y, uint32_t w, uint32_t h) override
    {
        state_.scissor[0] = x;
        state_.scissor[1] = y;
        state_.scissor[2] = w;
        state_.scissor[3] = h;
    }
    void set_line_width(float w) override { state_.line_width = w; }
    void draw(uint32_t vertices, uint32_t first) override { add(vertices, first, 0, 0); }
    void draw_instanced(uint32_t vertices,
                        uint32_t instances,
                        uint32_t first,
                        uint32_t first_instance) override
    {
        add(vertices, first, instances, first_instance);
    }
    void draw_indexed(uint32_t indices, uint32_t first, int32_t) override
    {
        state_.indexed = true;
        add(indices, first, 0, 0);
        state_.indexed = false;
    }
    bool     readback_framebuffer(uint8_t*, uint32_t, uint32_t) override { return false; }
    uint32_t swapchain_width() const override { return 0; }
    uint32_t swapchain_height() const override { return 0; }

   private:
    void check(uint64_t id) { dead_handles += live_.contains(id) ? 0 : 1; }
    void add(uint32_t vertices, uint32_t first, uint32_t instances, uint32_t first_instance)
    {
        LoggedDraw d     = state_;
        d.vertices       = vertices;
        d.first          = first;
        d.instances      = instances;
        d.first_instance = first_instance;
        if (log_geometry)
            d.geometry = geometry(d);
        draws.push_back(d);
    }

    // " x,y" per vertex of a grid / overlay draw (" x,y,z" in 3D); " x,y,u,v,rgba"
    // per glyph corner (plus its depth in 3D); the hash of the bound buffers for
    // the other pipelines.
    std::string geometry(const LoggedDraw& d) const
    {
        const bool lines = d.pipeline == PipelineType::Grid || d.pipeline == PipelineType::Overlay;
        const bool lines3d =
            d.pipeline == PipelineType::Grid3D || d.pipeline == PipelineType::GridOverlay3D;
        const bool depth = d.pipeline == PipelineType::TextDepth;
        const bool text  = d.pipeline == PipelineType::Text || depth;
        const auto it    = content_.find(d.buffer);
        if (it == content_.end())
            return {};
        if (!lines && !lines3d && !text)
        {
            std::string data =
                std::format(" data={:x}", hash(it->second.data(), it->second.size()));
            const auto ix = content_.find(d.indices);
            if (d.indexed && ix != content_.end())
                data += std::format(" indices={:x}", hash(ix->second.data(), ix->second.size()));
            return data;
        }
        const size_t stride = text ? 24 : lines3d ? 12 : 8;   // TextVertex: x, y, z, u, v, rgba
        std::string  out;
        for (size_t v = d.first; v < size_t{d.first} + d.vertices; ++v)
        {
            if ((v + 1) * stride > it->second.size())
                break;
            float xy[2];
            std::memcpy(xy, it->second.data() + v * stride, sizeof(xy));
            if (lines3d)
            {
                float z = 0.0f;
                std::memcpy(&z, it->second.data() + v * stride + 8, sizeof(z));
                out += std::format(" {},{},{}", xy[0], xy[1], z);
                continue;
            }
            out += std::format(" {:.2f},{:.2f}", xy[0], xy[1]);
            if (depth)
            {
                float z = 0.0f;
                std::memcpy(&z, it->second.data() + v * stride + 8, sizeof(z));
                out += std::format("@{:.4f}", z);
            }
            if (text)
            {
                float    uv[2];
                uint32_t rgba = 0;
                std::memcpy(uv, it->second.data() + v * stride + 12, sizeof(uv));
                std::memcpy(&rgba, it->second.data() + v * stride + 20, sizeof(rgba));
                out += std::format(",{:.4f},{:.4f},{:x}", uv[0], uv[1], rgba);
            }
        }
        return out;
    }
    static uint64_t hash(const void* data, size_t bytes)   // FNV-1a
    {
        uint64_t    h = 1469598103934665603ull;
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < bytes; ++i)
            h = (h ^ p[i]) * 1099511628211ull;
        return h;
    }

    LoggedDraw                                         state_;
    std::unordered_map<uint64_t, PipelineType>         pipelines_;
    std::unordered_set<uint64_t>                       live_;   // buffers and textures
    uint64_t                                           next_id_ = 1;
    std::unordered_map<uint64_t, FrameUBO>             ubos_;
    std::unordered_map<uint64_t, std::vector<uint8_t>> content_;   // with log_geometry
};

}   // namespace spectra::test
