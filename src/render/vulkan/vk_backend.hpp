#pragma once

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <vector>

#include "../backend.hpp"
#include "vk_buffer.hpp"
#include "vk_device.hpp"
#include "vk_frame_utils.hpp"
#include "vk_pipeline.hpp"
#include "vk_swapchain.hpp"
#include "window_context.hpp"

// shader_spirv.hpp included in .cpp

struct VmaAllocator_T;
using VmaAllocator = VmaAllocator_T*;

namespace spectra
{

class FrameProfiler;
namespace platform
{
class SurfaceHost;
}

class VulkanBackend : public Backend
{
   public:
    VulkanBackend();
    ~VulkanBackend() override;

    // Backend interface
    bool init(bool headless) override;
    void shutdown() override;
    void wait_idle() override;

    // Configure the platform surface host used for Vulkan instance extensions
    // and VkSurface creation. Passing nullptr clears the current host.
    void set_surface_host(const platform::SurfaceHost* host) { surface_host_ = host; }
    const platform::SurfaceHost* surface_host() const { return surface_host_; }
    // Adopt an externally owned VkInstance before init(). The backend will not
    // destroy an external instance on shutdown().
    void set_external_instance(VkInstance instance) { external_instance_ = instance; }

    // Draw on the device of @p owner, on a queue of its own, instead of making a
    // device in init(): while a driver makes one, every other thread that draws
    // may have to wait (55 to 115 ms on NVIDIA).  @p owner must outlive this
    // backend, can be drawing on another thread, and lends its device to one
    // backend at a time.  False when its device has no second queue.
    bool share_device(const VulkanBackend& owner);
    bool query_framebuffer_size(void* native_window, uint32_t& width, uint32_t& height) const;
    bool query_window_framebuffer_size(const WindowContext& wctx,
                                       uint32_t&            width,
                                       uint32_t&            height) const;

    bool create_surface(void* native_window) override;
    bool create_swapchain(uint32_t width, uint32_t height) override;
    bool recreate_swapchain(uint32_t width, uint32_t height) override;

    bool create_offscreen_framebuffer(uint32_t width, uint32_t height) override;

    // The most samples the device has for color and depth, up to @p samples.
    void set_msaa_samples(uint32_t samples) override;
    // Buffers that stay the same are drawn from copies in the graphics card's own
    // memory: how much of it they may take (init() sets it, 0 where that memory is
    // no faster) and what they take now.
    void         set_device_copy_budget(VkDeviceSize bytes) { device_copy_budget_ = bytes; }
    VkDeviceSize device_copy_bytes() const { return device_copy_bytes_; }

    PipelineHandle create_pipeline(PipelineType type) override;
    PipelineHandle create_custom_pipeline(const CustomPipelineDesc& desc) override;
    void           destroy_pipeline(PipelineHandle handle) override;

    BufferHandle create_buffer(BufferUsage usage, size_t size_bytes) override;
    void         destroy_buffer(BufferHandle handle) override;
    void         upload_buffer(BufferHandle handle,
                               const void*  data,
                               size_t       size_bytes,
                               size_t       offset) override;

    TextureHandle create_texture(uint32_t       width,
                                 uint32_t       height,
                                 const uint8_t* rgba_data) override;
    void          destroy_texture(TextureHandle handle) override;
    bool          update_texture(TextureHandle  handle,
                                 uint32_t       width,
                                 uint32_t       height,
                                 const uint8_t* rgba_data) override;
    uint64_t      imgui_texture_id(TextureHandle handle) const override;
    TextureHandle create_data_texture(uint32_t     width,
                                      uint32_t     height,
                                      const float* values) override;

    // Expose Vulkan handles for a texture (used by ImGui texture registration)
    bool texture_vulkan_handles(TextureHandle handle,
                                VkSampler*    out_sampler,
                                VkImageView*  out_view) const;

    bool begin_frame(FrameProfiler* profiler = nullptr) override;

    // The part of begin_frame() that waits: for the window's previous frame and
    // for its display to give an image back.  Done earlier, before the input is
    // read, the frame shows newer input.  Busy: not within `timeout_ns`.
    enum class FrameAcquire
    {
        Ready,
        Busy,
        Failed,
    };
    // Long enough for any display, short enough to go on without one.
    static constexpr uint64_t FRAME_WAIT_NS = 100'000'000;
    FrameAcquire              acquire_frame(WindowContext& wctx,
                                            uint64_t       timeout_ns,
                                            FrameProfiler* profiler = nullptr);
    void                      end_frame(FrameProfiler* profiler = nullptr) override;

    void begin_render_pass(const Color& clear_color) override;
    void end_render_pass() override;

    void bind_pipeline(PipelineHandle handle) override;
    void bind_buffer(BufferHandle handle, uint32_t binding) override;
    void bind_index_buffer(BufferHandle handle) override;
    void bind_texture(TextureHandle handle, uint32_t binding) override;
    void push_constants(const SeriesPushConstants& pc) override;
    void set_viewport(float x, float y, float width, float height) override;
    void set_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override;
    void set_line_width(float width) override;
    void draw(uint32_t vertex_count, uint32_t first_vertex) override;
    void draw_instanced(uint32_t vertex_count,
                        uint32_t instance_count,
                        uint32_t first_vertex,
                        uint32_t first_instance) override;
    void draw_indexed(uint32_t index_count, uint32_t first_index, int32_t vertex_offset) override;
    void draw_indexed_instanced(uint32_t index_count,
                                uint32_t instance_count,
                                uint32_t first_index,
                                int32_t  vertex_offset,
                                uint32_t first_instance) override;

    void  set_pixel_scale(float scale) override { pixel_scale_ = scale > 0.0f ? scale : 1.0f; }
    float pixel_scale() const override { return pixel_scale_; }

    bool readback_framebuffer(uint8_t* out_rgba, uint32_t width, uint32_t height) override;

    // Request a framebuffer capture during the next end_frame().
    // The copy happens after GPU submit but before present, when the
    // swapchain image content is guaranteed valid.
    void request_framebuffer_capture(uint8_t* out_rgba, uint32_t width, uint32_t height);
    void request_framebuffer_capture(uint8_t*       out_rgba,
                                     uint32_t       width,
                                     uint32_t       height,
                                     WindowContext* target_window);
    // Request a capture of the whole surface exactly as the executing frame
    // rendered it.  The size is resolved when the capture runs (not now), so a
    // resize between request and capture (window minimum size, user resize,
    // DPI change) never crops or pads the image.  Collect the result with
    // take_surface_capture().
    void request_surface_capture(WindowContext* target_window = nullptr);
    // Move a finished surface capture into @p out_rgba (tightly packed RGBA8,
    // @p width x @p height).  Returns false when no surface capture finished
    // (still pending, cancelled, or failed).
    bool take_surface_capture(std::vector<uint8_t>& out_rgba, uint32_t& width, uint32_t& height);
    // Drop a pending capture without running it.
    void cancel_pending_capture();
    bool has_pending_capture() const
    {
        return pending_capture_.buffer != nullptr || pending_capture_.fit_surface;
    }
    // True while a request_surface_capture() (window screenshot) waits for its frame.
    bool has_pending_surface_capture() const { return pending_capture_.fit_surface; }

    uint32_t swapchain_width() const override;
    uint32_t swapchain_height() const override;
    uint32_t current_flight_frame() const override;
    uint32_t max_frames_in_flight() const override;

    // Returns true if swapchain needs recreation (set by present OUT_OF_DATE)
    bool swapchain_needs_recreation() const { return active_window_->swapchain_dirty; }
    void clear_swapchain_dirty() { active_window_->swapchain_dirty = false; }

    // Multi-window support: set the active window context for frame operations.
    // All begin_frame/end_frame/render pass calls target the active context.
    void           set_active_window(WindowContext* ctx) { active_window_ = ctx; }
    WindowContext* active_window() const { return active_window_; }
    // Transfer ownership of the initial WindowContext to the caller.
    // After this call, initial_window_ is nullptr.
    // The caller MUST set_active_window() before any frame ops.
    std::unique_ptr<WindowContext> release_initial_window()
    {
        active_window_ = nullptr;
        return std::move(initial_window_);
    }

    // Allocate an empty WindowContext (no resources, not registered).
    static std::unique_ptr<WindowContext> create_window_context();

    // Initialize Vulkan resources for a secondary WindowContext.
    // Creates surface from native_window, swapchain, command buffers, and sync objects.
    // The WindowContext must have a valid native_window pointer set before calling.
    bool init_window_context(WindowContext& wctx, uint32_t width, uint32_t height);

    // Initialize Vulkan resources AND a per-window ImGui context for a secondary
    // WindowContext.  Enforces Section 3F render pass compatibility constraints:
    //   1. set_active_window(wctx) before ImGui init so render_pass() returns
    //      the correct per-window render pass.
    //   2. Assert swapchain image format matches primary (log warning + force
    //      primary format on mismatch).
    //   3. Use per-window ImageCount for ImGui_ImplVulkan_InitInfo.
    //   4. Per-window on_swapchain_recreated() (only that window's ImGui updated).
    // The WindowContext must have a valid native_window pointer set before calling.
    // On success, wctx.ui_ctx is NOT set here — caller (WindowManager) owns that.
    // Returns false on failure (Vulkan or ImGui init error).
    bool init_window_context_with_imgui(WindowContext& wctx, uint32_t width, uint32_t height);

    // Destroy all Vulkan resources owned by a WindowContext.
    // Waits for in-flight fences before cleanup.
    void destroy_window_context(WindowContext& wctx);

    // Allocate command buffers for a specific WindowContext from the shared pool.
    void create_command_buffers_for(WindowContext& wctx);

    // Create sync objects (semaphores + fences) for a specific WindowContext.
    void create_sync_objects_for(WindowContext& wctx);

    // Recreate swapchain for a specific WindowContext (saves/restores active_window_).
    bool recreate_swapchain_for(WindowContext& wctx, uint32_t width, uint32_t height);

    // Recreate swapchain for a WindowContext that has a per-window ImGui context.
    // After swapchain recreation, updates the window's ImGui Vulkan backend with
    // the new render pass and image count (Section 3F constraint 4).
    // Falls back to recreate_swapchain_for() if the window has no ImGui context.
    bool recreate_swapchain_for_with_imgui(WindowContext& wctx, uint32_t width, uint32_t height);

    // Wait for all in-flight fences of a specific WindowContext.
    // Used before writing to shared GPU resources (text vertex buffers, overlay
    // scratch buffers) to prevent a second window's uploads from corrupting
    // data still being read by the first window's submitted command buffer.
    void wait_window_fences(WindowContext& wctx) const;

    // Returns true if the Vulkan device has been lost (unrecoverable)
    bool is_device_lost() const override { return device_lost_; }
    bool draws_on_cpu() const override
    {
        return ctx_.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    }

    struct GpuMemoryStats
    {
        uint64_t total_usage_bytes         = 0;
        uint64_t total_budget_bytes        = 0;
        uint64_t device_local_usage_bytes  = 0;
        uint64_t device_local_budget_bytes = 0;
        uint32_t heap_count                = 0;
        bool     budget_extension_enabled  = false;
    };
    bool query_gpu_memory_stats(GpuMemoryStats& stats) const;

    // Vulkan-specific accessors
    VkDevice         device() const { return ctx_.device; }
    VkPhysicalDevice physical_device() const { return ctx_.physical_device; }
    VkInstance       instance() const { return ctx_.instance; }
    VkQueue          graphics_queue() const { return ctx_.graphics_queue; }
    uint32_t      graphics_queue_family() const { return ctx_.queue_families.graphics.value_or(0); }
    VkRenderPass  render_pass() const;
    VkCommandPool command_pool() const { return command_pool_; }
    VkDescriptorPool descriptor_pool() const { return descriptor_pool_; }
    uint32_t         image_count() const
    {
        return headless_ ? 1 : static_cast<uint32_t>(active_window_->swapchain.images.size());
    }
    uint32_t        min_image_count() const { return headless_ ? 1 : 2; }
    VkCommandBuffer current_command_buffer() const { return active_window_->current_cmd; }

   private:
    void             create_command_pool();
    void             create_command_buffers();
    void             create_sync_objects();
    void             create_descriptor_pool();
    VkDescriptorPool create_extra_descriptor_pool();
    void             destroy_surface_for(WindowContext& wctx);

    // Destroy and clear a window's semaphores/fences (null-safe).
    void destroy_sync_objects_for(WindowContext& wctx);
    // Destroy every swapchain-owned resource of a window except the render
    // pass (shared with pipelines), leaving the context empty but reusable.
    void release_swapchain_keep_render_pass(WindowContext& wctx);
    // Free the replaced swapchains the GPU is done with, or all of them when it
    // is known to be idle.
    void free_retired_swapchains(WindowContext& wctx, bool idle = false);
    // Replace `wctx`'s fence for `slot` with a new, signalled one.
    // Used when a submit that should have signalled it failed.
    void replace_fence_signaled(WindowContext& wctx, uint32_t slot);
    // An image was acquired (its image_available semaphore has a pending
    // signal) but no rendering will be submitted for it.  Consume the signal
    // with an empty batch that also signals the slot's fence, so the
    // semaphore can be reused safely.
    void consume_unused_acquire(WindowContext& wctx);
    // The same for an image that acquire_frame() got and no frame was drawn into.
    void give_up_acquired_image(WindowContext& wctx);
    // Record that the submission tracked by `wctx`'s fence `slot` completed.
    void note_fence_completed(const WindowContext& wctx, uint32_t slot);
    // Record that every submission so far has completed (queue/device idle).
    void       note_all_submissions_completed() { completed_submit_ = frame_counter_; }
    VkPipeline create_pipeline_for_type(PipelineType type, VkRenderPass rp);

   public:
    void ensure_pipelines();
    bool is_headless() const { return headless_; }

   private:
    vk::DeviceContext    ctx_;
    vk::OffscreenContext offscreen_;
    // After render targets could not be made: true when it is worth trying again
    // without MSAA, whose images need most of the memory.
    bool give_up_msaa(const char* reason);

    bool  headless_    = false;
    bool  device_lost_ = false;   // set on VK_ERROR_DEVICE_LOST — unrecoverable
    float pixel_scale_ = 1.0f;    // framebuffer px per logical px (HiDPI export)
    const platform::SurfaceHost* surface_host_                    = nullptr;
    VmaAllocator                 vma_allocator_                   = nullptr;
    bool                         memory_budget_extension_enabled_ = false;

    // Initial window context (heap-allocated for uniform ownership).
    // All per-window resources (surface, swapchain, command buffers, sync
    // objects) live here.  active_window_ points to the context that
    // begin_frame/end_frame currently target.
    std::unique_ptr<WindowContext> initial_window_;
    WindowContext*                 active_window_ = nullptr;

    VkCommandPool command_pool_ = VK_NULL_HANDLE;

    // Descriptor management
    VkDescriptorPool      descriptor_pool_      = VK_NULL_HANDLE;
    VkDescriptorSetLayout frame_desc_layout_    = VK_NULL_HANDLE;
    VkDescriptorSetLayout series_desc_layout_   = VK_NULL_HANDLE;
    VkDescriptorSetLayout texture_desc_layout_  = VK_NULL_HANDLE;
    VkPipelineLayout      pipeline_layout_      = VK_NULL_HANDLE;
    VkPipelineLayout      text_pipeline_layout_ = VK_NULL_HANDLE;
    // Image2D layout: set 0 = frame UBO, set 1 = values, set 2 = colormap LUT
    VkPipelineLayout image_pipeline_layout_ = VK_NULL_HANDLE;
    // Colormapped scatter / surface layout: set 0 = frame UBO, set 1 = series
    // SSBO, set 2 = colormap LUT (sets 0-1 compatible with pipeline_layout_).
    VkPipelineLayout colormap_pipeline_layout_ = VK_NULL_HANDLE;
    // Pipeline layout a pipeline of this type is created with.
    VkPipelineLayout layout_for_type(PipelineType type) const;

    // Resource tracking
    uint64_t next_buffer_id_   = 1;
    uint64_t next_pipeline_id_ = 1;
    uint64_t next_texture_id_  = 1;

    struct BufferMemory
    {
        vk::GpuBuffer    gpu_buffer;
        VkDescriptorSet  descriptor_set  = VK_NULL_HANDLE;
        VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;   // pool the set came from
        // Submission index that last bound this memory (0 = never).
        uint64_t last_use = 0;
        // The bytes that may differ from the buffer's current memory.
        vk::StaleRange stale;
        bool           on_device = false;   // counted in device_copy_bytes_
    };
    // The memory a buffer handle currently refers to, plus copies that earlier
    // draws may still read.  Static buffers have none; one that is rewritten
    // every frame settles at about one per frame in flight.
    struct BufferEntry : BufferMemory
    {
        BufferUsage               usage   = BufferUsage::Vertex;
        VkDeviceSize              written = 0;   // end of the bytes written so far
        std::vector<BufferMemory> spares;
        // A copy in the graphics card's own memory, for draws, once the contents
        // have stayed the same for a while.  Gone with the next write.
        std::optional<BufferMemory> device_copy;
        uint64_t                    unchanged_since = 0;   // frame_counter_ of the last write
    };
    // Creates the buffer and its descriptor set.  Throws when out of memory.
    BufferMemory create_buffer_memory(BufferUsage  usage,
                                      VkDeviceSize size_bytes,
                                      bool         on_device = false);
    void         free_buffer_memory(BufferMemory& mem);
    // Make `entry`'s current memory safe to write: when a recorded or in-flight
    // command buffer may still read it, continue in a spare with the same
    // contents outside [offset, offset + size).
    void prepare_buffer_write(BufferEntry& entry, VkDeviceSize offset, VkDeviceSize size);
    // The memory a draw reads `entry` from.  Host memory is fine for data that
    // changes, but a discrete GPU reads all of it over the bus in every frame, so
    // this makes and returns the device copy when that is worth it.
    BufferMemory&                                  memory_for_draw(BufferEntry& entry);
    bool                                           copy_to_device(BufferEntry& entry);
    void                                           drop_device_copy(BufferEntry& entry);
    VkDeviceSize                                   device_copy_budget_ = 0;
    VkDeviceSize                                   device_copy_bytes_  = 0;
    std::unordered_map<uint64_t, BufferEntry>      buffers_;
    std::unordered_map<uint64_t, VkPipeline>       pipelines_;
    std::unordered_map<uint64_t, PipelineType>     pipeline_types_;
    std::unordered_map<uint64_t, VkPipelineLayout> pipeline_layouts_;

    // Deferred buffer+descriptor deletion.  Each entry is stamped with the
    // submission counter at destruction time and is freed only after a fence
    // for a later submission has been observed signalled (completed_submit_).
    // All windows submit to one graphics queue, so this is safe across
    // windows, unlike counting frames of whichever window submits.
    struct DeferredBufferFree
    {
        BufferEntry entry;
        uint64_t    frame_destroyed;   // value of frame_counter_ when queued
    };
    std::vector<DeferredBufferFree> pending_buffer_frees_;
    uint64_t                        frame_counter_ = 0;   // number of successful submissions
    // Highest submission index known to have completed on the GPU.
    uint64_t completed_submit_ = 0;
    // Frees deferred buffers, textures and pipelines whose last possible use
    // completed.
    void flush_pending_buffer_frees(bool force_all = false);

    // Deferred pipeline deletion (same rules as pending_buffer_frees_).
    struct DeferredPipelineFree
    {
        VkPipeline pipeline;
        uint64_t   frame_destroyed;
    };
    std::vector<DeferredPipelineFree> pending_pipeline_frees_;

   public:
    // Lightweight periodic flush hook. Frame progression for deferred
    // deletion is driven by successful submissions in end_frame().
    void advance_deferred_deletion();

   private:
    // Allocates from descriptor_pool_, falling back to (and growing) a list of
    // extra pools when it is exhausted.  `out_pool` receives the owning pool.
    VkDescriptorSet               allocate_descriptor_set(VkDescriptorSetLayout layout,
                                                          VkDescriptorPool*     out_pool = nullptr);
    void                          free_descriptor_set(VkDescriptorPool pool, VkDescriptorSet set);
    std::vector<VkDescriptorPool> extra_descriptor_pools_;
    void update_ubo_descriptor(VkDescriptorSet set, VkBuffer buffer, VkDeviceSize size) const;
    void update_ssbo_descriptor(VkDescriptorSet set, VkBuffer buffer, VkDeviceSize size) const;

    struct TextureEntry
    {
        VkImage          image           = VK_NULL_HANDLE;
        VkDeviceMemory   memory          = VK_NULL_HANDLE;
        VkImageView      view            = VK_NULL_HANDLE;
        VkSampler        sampler         = VK_NULL_HANDLE;
        VkDescriptorSet  descriptor_set  = VK_NULL_HANDLE;
        VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;   // pool the set came from
        uint32_t         width           = 0;
        uint32_t         height          = 0;
        uint32_t         mip_levels      = 0;   // 0: not updatable (data textures)
    };
    std::unordered_map<uint64_t, TextureEntry> textures_;

    // Copies a staging buffer into mip level 0 and rebuilds the other levels,
    // leaving the image ready for sampling.  in_use: earlier submissions may
    // still be sampling the image.
    static void record_texture_upload(VkCommandBuffer     cmd,
                                      const TextureEntry& tex,
                                      VkBuffer            staging,
                                      bool                in_use);
    // Submits that copy, ahead of the frame being recorded, without waiting for
    // it: from then on the image must not be destroyed at once.
    bool upload_texture(const TextureEntry& tex,
                        const void*         texels,
                        VkDeviceSize        size_bytes,
                        bool                in_use);

    // One-shot texture uploads submitted without waiting; the command buffer
    // and staging buffer are freed by the pending_buffer_frees_ rules.
    struct DeferredUploadFree
    {
        VkCommandBuffer cmd;
        vk::GpuBuffer   staging;
        uint64_t        frame_submitted;
    };
    std::vector<DeferredUploadFree> pending_upload_frees_;

    // Deferred texture deletion (same rules as pending_buffer_frees_).
    struct DeferredTextureFree
    {
        TextureEntry entry;
        uint64_t     frame_destroyed;
    };
    std::vector<DeferredTextureFree> pending_texture_frees_;
    void                             destroy_texture_entry_now(TextureEntry& tex);

    // Dynamic UBO state (per-draw projection slots)
    VkDeviceSize              ubo_slot_alignment_ = 256;   // minUniformBufferOffsetAlignment
    uint32_t                  ubo_next_offset_    = 0;     // next write offset in dynamic UBO
    uint32_t                  ubo_bound_offset_   = 0;     // offset of last-written slot (for bind)
    static constexpr uint32_t UBO_MAX_SLOTS       = 1024;
    // Submission index that last used each ring slot (0 = never).  Before a
    // slot is overwritten we make sure that submission has completed.
    std::vector<uint64_t> ubo_slot_submit_;
    bool                  ubo_overflow_logged_ = false;

    void report_no_buffer_memory(VkDeviceSize size_bytes, const char* reason);
    bool no_buffer_memory_logged_ = false;

    // Pending framebuffer capture (filled by end_frame between submit and present)
    struct PendingCapture
    {
        uint8_t*       buffer        = nullptr;
        uint32_t       width         = 0;
        uint32_t       height        = 0;
        bool           done          = false;
        WindowContext* target_window = nullptr;   // null = any window (first end_frame)
        // Surface capture: size resolved at capture time into surface_pixels.
        bool                 fit_surface  = false;
        bool                 surface_done = false;
        std::vector<uint8_t> surface_pixels;
        uint32_t             surface_width  = 0;
        uint32_t             surface_height = 0;
    };
    PendingCapture pending_capture_;
    bool           do_capture_before_present();
    // Begins a command buffer for a copy to the CPU; null (and logged) on failure.
    VkCommandBuffer begin_capture_commands();
    // Submits it, waits and frees it.  False when the copy did not run.
    bool finish_capture_commands(VkCommandBuffer cmd);

    // Current frame state
    VkPipelineLayout current_pipeline_layout_ = VK_NULL_HANDLE;
    // The buffer bound last does not exist, for example because there was no
    // memory for it: what would be drawn now is left out, as it would read the
    // buffer bound before.
    bool       geometry_missing_      = false;
    bool       indices_missing_       = false;
    bool       pipeline_reads_buffer_ = true;   // image quads do not
    VkInstance external_instance_     = VK_NULL_HANDLE;
    bool       owns_instance_         = true;
    // Set by share_device(): the device is another backend's.
    std::optional<vk::DeviceContext> shared_device_;

    // The queues of this backend only: vkDeviceWaitIdle() may not run while
    // another thread submits to the device.
    VkResult wait_for_queues();
};

}   // namespace spectra
