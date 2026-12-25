#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <spectra/color.hpp>
#include <spectra/series.hpp>

#include "pixel_scale.hpp"

namespace spectra
{

class FrameProfiler;

/// Primitive topology of a plugin-provided custom pipeline.
///
/// These values are the stable plugin ABI (SpectraPrimitiveTopology in
/// ui/workspace/plugin_api.hpp) and are NOT VkPrimitiveTopology values: each
/// backend maps them explicitly.  0 is a triangle list, as the ABI has always
/// documented.  Values 1-5 coincide with the Vulkan enum, so a descriptor that
/// passed a raw Vulkan value other than POINT_LIST keeps its meaning
/// (3 = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST is accepted as a triangle list).
enum class CustomTopology : uint32_t
{
    TriangleList       = 0,
    LineList           = 1,
    LineStrip          = 2,
    TriangleListVulkan = 3,   // Alias of TriangleList (raw Vulkan value)
    TriangleStrip      = 4,
    TriangleFan        = 5,
    PointList          = 6,
};

/// Pipeline creation descriptor for plugin-provided custom series types.
/// Uses raw SPIR-V bytecodes; vertex formats are Vulkan-compatible values.
struct CustomPipelineDesc
{
    const uint8_t* vert_spirv      = nullptr;
    size_t         vert_spirv_size = 0;
    const uint8_t* frag_spirv      = nullptr;
    size_t         frag_spirv_size = 0;
    uint32_t       topology        = 0;   // CustomTopology value (0 = triangle list)

    struct VertexBinding
    {
        uint32_t binding;
        uint32_t stride;
        uint32_t input_rate;   // 0 = per-vertex, 1 = per-instance
    };
    struct VertexAttribute
    {
        uint32_t location;
        uint32_t binding;
        uint32_t format;   // VkFormat value
        uint32_t offset;
    };
    const VertexBinding*   vertex_bindings        = nullptr;
    uint32_t               vertex_binding_count   = 0;
    const VertexAttribute* vertex_attributes      = nullptr;
    uint32_t               vertex_attribute_count = 0;

    bool enable_depth_test    = false;
    bool enable_depth_write   = false;
    bool enable_backface_cull = false;
    bool enable_blending      = true;
};

enum class BufferUsage
{
    Vertex,
    Index,
    Uniform,
    Storage,
    Staging,
};

enum class PipelineType
{
    Line,
    Scatter,
    ScatterColormap,
    Grid,
    Heatmap,
    // 3D pipeline types
    Line3D,
    Scatter3D,
    Mesh3D,
    Surface3D,
    Grid3D,
    GridOverlay3D,   // Grid3D with depth test but no depth write (3D back-pane grid)
    // Wireframe 3D pipeline variants (line topology with vertex buffer)
    SurfaceWireframe3D,
    SurfaceWireframe3D_Transparent,
    // Transparent 3D pipeline variants (depth test ON, depth write OFF)
    Line3D_Transparent,
    Scatter3D_Transparent,
    Mesh3D_Transparent,
    Surface3D_Transparent,
    // Screen-space filled overlay (triangle list, vec2, same shaders as Grid)
    Overlay,
    // Statistical series fill (triangle list, vec2+float alpha, per-vertex gradient)
    StatFill,
    // 3D filled overlay (triangle list, vec3, depth test ON, grid3d shaders)
    Arrow3D,
    // Text rendering pipeline (screen-space textured quads)
    Text,
    // Text with depth test (for 3D labels occluded by geometry)
    TextDepth,
    // 3D marker primitives (cubes, spheres, cylinders — used by ROS display plugins)
    Marker3D,
    Marker3D_Transparent,
    // Point cloud rendering (per-point color from SSBO)
    PointCloud,
    PointCloud_Transparent,
    // 3D textured quad (camera image billboard in scene)
    Image3D,
    // 3D scene polylines and segment lists: {x, y, z, rgba} points in an SSBO,
    // model matrix in the push constants (see render/scene_pipelines.hpp)
    SceneLine3D,
    SceneLine3D_Transparent,
    // 2D image quad in data space (ImageSeries): value texture (set 1) +
    // colormap lookup table (set 2), no vertex input
    Image2D,
};

struct BufferHandle
{
    uint64_t id = 0;
    explicit operator bool() const { return id != 0; }
};

struct PipelineHandle
{
    uint64_t id = 0;
    explicit operator bool() const { return id != 0; }
};

struct TextureHandle
{
    uint64_t id = 0;
    explicit operator bool() const { return id != 0; }
};

struct FrameUBO
{
    float projection[16]{};   // mat4 — orthographic (2D) or perspective/ortho (3D)
    float view[16]{};         // mat4 — identity (2D) or camera view matrix (3D)
    float model[16]{};        // mat4 — identity (2D) or per-series transform (3D)
    float viewport_width  = 0.0f;
    float viewport_height = 0.0f;
    float time            = 0.0f;
    float _pad0           = 0.0f;
    // 3D-specific fields (std140 aligned)
    float camera_pos[3]{};   // Eye position (for lighting)
    float near_plane = 0.01f;
    float light_dir[3]{};   // Directional light
    float far_plane = 1000.0f;
    // Viewport origin (logical px, framebuffer top-left) and framebuffer px per
    // logical px: lets the 2D line shader map gl_FragCoord to viewport space.
    float viewport_x  = 0.0f;
    float viewport_y  = 0.0f;
    float pixel_scale = 1.0f;
    float _pad1       = 0.0f;
    // 3D depth cue (series depth shade, Axes3D::fog): colour far fragments
    // fade towards (the plot background), the axes-wide fog strength, and
    // the view-space distance range of the axes box (near / far corner) the
    // fade is spread over.
    float depth_cue_color[3]{};
    float fog            = 0.0f;
    float depth_cue_near = 0.0f;
    float depth_cue_far  = 0.0f;
    float _pad2[2]{};
};

struct SeriesPushConstants
{
    float color[4]{};
    float line_width    = 2.0f;
    float point_size    = 4.0f;
    float data_offset_x = 0.0f;
    float data_offset_y = 0.0f;
    // Plot style fields (line dash pattern + marker shape)
    uint32_t line_style  = 1;   // 0=None, 1=Solid, 2=Dashed, 3=Dotted, 4=DashDot, 5=DashDotDot
    uint32_t marker_type = 0;   // 0=None, 1=Point, 2=Circle, ... (matches MarkerStyle enum)
    float    marker_size = 6.0f;
    float    opacity     = 1.0f;
    // Dash pattern (up to 4 on/off pairs)
    float dash_pattern[8]{};
    float dash_total = 0.0f;
    int   dash_count = 0;
    // Pipeline-specific extras.  The 2D line pipeline reads these as two
    // uints: the polyline's point range (see render/line_geometry.hpp).
    float _pad2[2]{};
};

// Frames of one window that may be in flight at once.  Per-frame GPU resources
// (see Backend::current_flight_frame()) are kept in this many copies.
inline constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;

class Backend;

// The draw-state calls of a render pass: what a series draw issues.  The
// Backend runs them at once; a GpuCommandList (gpu_command_list.hpp) records
// them and replays them into a Backend later, so the code that builds a
// frame's draws and the code that issues them can be apart.
class GpuCommandSink
{
   public:
    virtual ~GpuCommandSink() = default;

    virtual void bind_pipeline(PipelineHandle handle)               = 0;
    virtual void bind_buffer(BufferHandle handle, uint32_t binding) = 0;
    virtual void bind_index_buffer(BufferHandle handle)             = 0;
    // Binds a texture's descriptor set as set 1 + binding (the Image2D
    // pipeline reads its colormap lookup table from binding 1 = set 2).
    virtual void bind_texture(TextureHandle handle, uint32_t binding)               = 0;
    virtual void push_constants(const SeriesPushConstants& pc)                      = 0;
    virtual void set_viewport(float x, float y, float width, float height)          = 0;
    virtual void set_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) = 0;
    virtual void set_line_width(float width)                                        = 0;
    virtual void draw(uint32_t vertex_count, uint32_t first_vertex = 0)             = 0;
    virtual void draw_instanced(uint32_t vertex_count,
                                uint32_t instance_count,
                                uint32_t first_vertex   = 0,
                                uint32_t first_instance = 0)                        = 0;
    virtual void draw_indexed(uint32_t index_count,
                              uint32_t first_index   = 0,
                              int32_t  vertex_offset = 0)                            = 0;
    // Draws instance_count copies of an indexed mesh.  Backends without it draw
    // a single instance.
    virtual void draw_indexed_instanced(uint32_t index_count,
                                        uint32_t instance_count,
                                        uint32_t first_index    = 0,
                                        int32_t  vertex_offset  = 0,
                                        uint32_t first_instance = 0)
    {
        (void)first_instance;
        if (instance_count > 0)
            draw_indexed(index_count, first_index, vertex_offset);
    }
    // Code that needs the Backend itself (a plugin series' draw function):
    // the Backend calls `fn` at once, a recording calls it at replay, in order
    // with the calls around it.
    virtual void with_backend(std::function<void(Backend&)> fn) = 0;
};

class Backend : public GpuCommandSink
{
   public:
    virtual ~Backend() = default;

    void with_backend(std::function<void(Backend&)> fn) override { fn(*this); }

    // Lifecycle
    virtual bool init(bool headless) = 0;
    virtual void shutdown()          = 0;
    virtual void wait_idle()         = 0;

    // Surface / swapchain (windowed mode)
    virtual bool create_surface(void* native_window)                 = 0;
    virtual bool create_swapchain(uint32_t width, uint32_t height)   = 0;
    virtual bool recreate_swapchain(uint32_t width, uint32_t height) = 0;

    // Offscreen framebuffer (headless mode).  False when the device cannot make one of this
    // size: then nothing can be drawn or read back.
    virtual bool create_offscreen_framebuffer(uint32_t width, uint32_t height) = 0;
    // The longest edge that it can have.
    virtual uint32_t max_offscreen_edge() const { return UINT32_MAX; }

    // Pipeline management
    virtual PipelineHandle create_pipeline(PipelineType type) = 0;

    // Custom pipeline from plugin-provided SPIR-V and config.
    // Default implementation returns an invalid handle (no-op for backends that
    // do not support custom pipelines).
    virtual PipelineHandle create_custom_pipeline(const CustomPipelineDesc& desc)
    {
        (void)desc;
        return PipelineHandle{};
    }
    virtual void destroy_pipeline(PipelineHandle handle) { (void)handle; }

    // Buffer management
    virtual BufferHandle create_buffer(BufferUsage usage, size_t size_bytes) = 0;
    virtual void         destroy_buffer(BufferHandle handle)                 = 0;
    // Draws recorded before this call keep the old contents; bind the buffer
    // again after it to draw with the new ones.
    virtual void upload_buffer(BufferHandle handle,
                               const void*  data,
                               size_t       size_bytes,
                               size_t       offset = 0) = 0;

    // Texture management
    virtual TextureHandle create_texture(uint32_t       width,
                                         uint32_t       height,
                                         const uint8_t* rgba_data) = 0;
    virtual void          destroy_texture(TextureHandle handle)    = 0;

    // Replace the pixels of a texture made by create_texture() without stalling
    // the GPU.  width and height must be the size it was created with.  Returns
    // false when the backend cannot update in place: the caller then destroys
    // the texture and creates a new one.
    virtual bool update_texture(TextureHandle /*handle*/,
                                uint32_t /*width*/,
                                uint32_t /*height*/,
                                const uint8_t* /*rgba_data*/)
    {
        return false;
    }

    // The value to hand to ImGui::Image() for a texture (an ImTextureID), or 0
    // when the backend's textures cannot be drawn by ImGui.  Valid until the
    // texture is destroyed.
    virtual uint64_t imgui_texture_id(TextureHandle /*handle*/) const { return 0; }

    // Single-channel 32-bit float texture (one value per texel, no mipmaps),
    // read with texelFetch by the Image2D pipeline.  Destroyed with
    // destroy_texture().  Backends without float textures return an invalid
    // handle, as does any backend for a size above its 2D texture limit.
    virtual TextureHandle create_data_texture(uint32_t /*width*/,
                                              uint32_t /*height*/,
                                              const float* /*values*/)
    {
        return TextureHandle{};
    }

    // Frame rendering
    virtual bool begin_frame(FrameProfiler* profiler = nullptr) = 0;
    virtual void end_frame(FrameProfiler* profiler = nullptr)   = 0;

    // True once the GPU device is lost (unrecoverable).  begin_frame() then
    // keeps returning false, so frame loops must check this and shut down.
    virtual bool is_device_lost() const { return false; }

    // True when the processor draws (a software driver), not a GPU.
    virtual bool draws_on_cpu() const { return false; }

    // Render pass
    virtual void begin_render_pass(const Color& clear_color = colors::white) = 0;
    virtual void end_render_pass()                                           = 0;

    // Drawing: the GpuCommandSink calls (bind_*, push_constants, set_*, draw*).

    // Readback (for offscreen/export)
    virtual bool readback_framebuffer(uint8_t* out_rgba, uint32_t width, uint32_t height) = 0;

    // What the active window shows, for a video or a screenshot of it.  Its
    // frames leave a copy of themselves from the first call on, until 2 s after
    // the last one: false until the first copy is there, which takes a frame.
    virtual bool read_window_copy(uint8_t* out_rgba, uint32_t width, uint32_t height)
    {
        return readback_framebuffer(out_rgba, width, height);
    }

    // MSAA configuration (must be set before creating swapchain/offscreen framebuffer)
    virtual void     set_msaa_samples(uint32_t samples) { msaa_samples_ = samples; }
    virtual uint32_t msaa_samples() const { return msaa_samples_; }

    // Framebuffer pixels per logical (figure) pixel.  set_viewport(), set_scissor()
    // and set_line_width() take logical pixels and the backend multiplies them by
    // this factor, so a figure laid out at its own size renders into a larger
    // framebuffer with every line width, marker and glyph scaled with it (HiDPI
    // export).  Backends that do not support it ignore the call and stay at 1.
    virtual void  set_pixel_scale(float /*scale*/) {}
    virtual float pixel_scale() const { return 1.0f; }

    // Keeps what is drawn next inside this part of the surface (logical pixels):
    // every set_scissor() is cut to it until clear_clip().  Panes of a split view.
    void set_clip(const Rect& area) { clip_ = area; }
    void clear_clip() { clip_.reset(); }

    // Queries
    virtual uint32_t swapchain_width() const  = 0;
    virtual uint32_t swapchain_height() const = 0;

    // Clip-space Y convention.  Vulkan clip Y points down (true),
    // WebGPU/OpenGL clip Y points up (false).  Used by the renderer
    // to build correct orthographic projection matrices.
    virtual bool clip_y_down() const { return true; }

    // Returns the current in-flight frame slot index [0, max_frames_in_flight).
    // Used by renderers to ring-buffer per-frame GPU resources (vertex buffers,
    // UBOs) so that frame N+1's CPU upload doesn't overwrite data that frame N's
    // GPU commands still reference.
    virtual uint32_t current_flight_frame() const { return 0; }
    virtual uint32_t max_frames_in_flight() const { return 1; }

   protected:
    // The part of a scissor rectangle inside the clip.
    PixelRect clip_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) const
    {
        PixelRect r{x, y, width, height};
        if (clip_)
            r = intersect(
                r,
                covering_pixels(clip_->x, clip_->y, clip_->x + clip_->w, clip_->y + clip_->h));
        return r;
    }

    uint32_t            msaa_samples_ = 1;   // 1 = no MSAA, 4 = MSAA 4x
    std::optional<Rect> clip_;
};

}   // namespace spectra
