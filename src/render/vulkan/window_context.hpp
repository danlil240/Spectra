#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <spectra/fwd.hpp>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>

#include "../backend.hpp"
#include "vk_buffer.hpp"
#include "vk_swapchain.hpp"

namespace spectra
{

// Frees a window's UI bundle.  Filled in where the bundle is handed over (from
// a std::unique_ptr, whose type is complete there), so the backend can own and
// free it without knowing the type.
struct WindowUIDeleter
{
    WindowUIDeleter() = default;
    template <typename T>
    WindowUIDeleter(std::default_delete<T>)
        : destroy([](WindowUIContext* ui) { std::default_delete<T>{}(ui); })
    {
    }
    void operator()(WindowUIContext* ui) const { destroy(ui); }

    void (*destroy)(WindowUIContext*) = nullptr;
};

// Per-window Vulkan resources.
// Everything that is tied to a specific OS window lives here.
// Shared resources (VkInstance, VkDevice, pipelines, descriptor pool,
// series GPU buffers) remain in VulkanBackend.
struct WindowContext
{
    WindowContext() = default;

    // Non-copyable (owns unique_ptrs)
    WindowContext(const WindowContext&)            = delete;
    WindowContext& operator=(const WindowContext&) = delete;
    WindowContext(WindowContext&&)                 = default;
    WindowContext& operator=(WindowContext&&)      = default;

    // Identity
    uint32_t id = 0;

    // Platform-native window handle used for Vulkan surface creation.
    // This is adapter-defined (GLFWwindow*, QWindow*, etc).
    void* native_window = nullptr;

    // Legacy GLFW window handle used by existing ImGui/GLFW paths.
    // Kept during transition to adapter-neutral windowing.
    void* glfw_window = nullptr;

    // Vulkan surface + swapchain (tied to OS window handle)
    VkSurfaceKHR         surface = VK_NULL_HANDLE;
    vk::SwapchainContext swapchain;

    // Swapchains that a resize replaced while frames of them were in flight,
    // with the semaphores their presents wait on.  Freed by the submission
    // counter (vk::deferred_free_is_safe).
    struct RetiredSwapchain
    {
        vk::SwapchainContext     swapchain;
        std::vector<VkSemaphore> render_finished_semaphores;
        uint64_t                 retired_at = 0;
    };
    std::vector<RetiredSwapchain> retired_swapchains;

    // Per-window command buffers (one per frame in flight, 1 for headless)
    std::vector<VkCommandBuffer> command_buffers;
    VkCommandBuffer              current_cmd              = VK_NULL_HANDLE;
    uint32_t                     current_image_index      = 0;
    uint32_t                     last_presented_image_idx = 0;

    // Per-window sync objects: one per frame in flight, except
    // render_finished_semaphores, which has one per swapchain image because the
    // presentation engine holds it until that image is acquired again.
    std::vector<VkSemaphore> image_available_semaphores;
    std::vector<VkSemaphore> render_finished_semaphores;
    std::vector<VkFence>     in_flight_fences;
    // Backend-wide submission index last submitted with each in-flight fence
    // (0 = none).  Used to learn which submissions have completed on the GPU.
    std::vector<uint64_t> fence_submit_index;
    uint32_t              current_flight_frame = 0;
    // The next frame's image is there (VulkanBackend::acquire_frame).
    bool image_acquired = false;

    // Copies of the frames shown last, one per frame in flight, made while
    // somebody reads them (VulkanBackend::read_window_copy).
    struct FrameCopy
    {
        vk::GpuBuffer buffer;
        VkExtent2D    extent{};
        uint64_t      submit = 0;   // the submission that fills it, 0 = none
    };
    std::vector<FrameCopy>                frame_copies;
    std::chrono::steady_clock::time_point copy_frames_until{};

    // Swapchain state
    bool swapchain_dirty = false;
    bool swapchain_invalidated =
        false;   // present returned OUT_OF_DATE — must recreate before next acquire
    bool surface_lost =
        false;   // acquire/present returned SURFACE_LOST — surface itself must be recreated
    // A frame may be for a window that has just gone from the screen, which on
    // Wayland would wait for ever.  Windows holds up a window that moves until the
    // display has shown the frames that wait for it: 120 fps became 77.  Then the
    // session keeps to the display's rate.  Counts from the next swapchain on.
#ifdef _WIN32
    bool never_wait_for_display = true;
#else
    bool never_wait_for_display = false;
#endif
    // Created hidden; WindowManager::show_new_window() shows it.
    bool awaiting_first_frame = false;
    bool positioned           = false;   // at a place we chose, not the window system
    // Minimised at the last look (SessionRuntime::tick): updated, not drawn.
    bool minimized    = false;
    bool should_close = false;

    // Of the display it is on, and when that was asked (WindowManager::refresh_rate).
    float                                 refresh_rate = 0.0f;
    std::chrono::steady_clock::time_point refresh_rate_at;

    // Window state
    bool     is_focused = false;
    bool     is_preview = false;   // Tearoff preview window (borderless, floating)
    bool     is_panel   = false;   // Detached panel window (undecorated, custom title bar)
    uint64_t z_order    = 0;   // Monotonic counter — higher = more recently focused (frontmost)

    // Custom title bar drag state (for undecorated panel windows)
    bool   titlebar_dragging = false;
    double drag_offset_x     = 0.0;
    double drag_offset_y     = 0.0;

    // Figure assignment: FigureId from FigureRegistry that this window renders.
    // INVALID_FIGURE_ID means "use the primary window's active figure" (default).
    FigureId assigned_figure_index = INVALID_FIGURE_ID;

    // Multi-figure support: ordered list of figures assigned to this window.
    // Used by WindowUIContext for per-window tab management.
    std::vector<FigureId> assigned_figures;
    FigureId              active_figure_id = INVALID_FIGURE_ID;
    std::string           title;

    // Resize state
    bool                                  needs_resize   = false;
    uint32_t                              pending_width  = 0;
    uint32_t                              pending_height = 0;
    std::chrono::steady_clock::time_point resize_time;

    // Per-window ImGui context (nullptr if this window has no ImGui).
    // Owned by this WindowContext — destroyed in VulkanBackend::destroy_window_context().
    // For the primary window, ImGui context is managed by ImGuiIntegration::init/shutdown.
    void* imgui_context = nullptr;
    // Called with that context current, before its backends shut down: the UI closes
    // the OS windows of panels, which use both.
    void (*before_imgui_shutdown)() = nullptr;

    // Per-window UI subsystem bundle (owned by this window).
    // nullptr for legacy secondary windows that have no ImGui.
    // Set for windows created via WindowManager::create_window_with_ui().
    std::unique_ptr<WindowUIContext, WindowUIDeleter> ui_ctx;

    // Panel window: when set, session_runtime renders only this callback
    // instead of the full Spectra UI.  Used for detached panels.
    std::function<void()> panel_draw_callback;
};

}   // namespace spectra
