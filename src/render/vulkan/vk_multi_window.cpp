// vk_multi_window.cpp — Multi-window context init, destroy, swapchain recreation.
// Split from vk_backend.cpp for focused module ownership.

#include "vk_backend.hpp"

#include <spectra/logger.hpp>

#include <stdexcept>

#include "platform/window_system/surface_host.hpp"

#ifdef SPECTRA_USE_GLFW
    #define GLFW_INCLUDE_NONE
    #define GLFW_INCLUDE_VULKAN
    #include <GLFW/glfw3.h>
#endif

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #ifdef SPECTRA_USE_GLFW
        #include <imgui_impl_glfw.h>
    #elif defined(SPECTRA_USE_SDL3)
        #include <imgui_impl_sdl3.h>
    #endif
    #include <imgui_impl_vulkan.h>
#endif

namespace spectra
{

bool VulkanBackend::recreate_swapchain_for(WindowContext& wctx, uint32_t width, uint32_t height)
{
    auto* prev_active = active_window_;
    active_window_    = &wctx;
    bool ok           = recreate_swapchain(width, height);
    active_window_    = prev_active;
    return ok;
}

bool VulkanBackend::init_window_context(WindowContext& wctx, uint32_t width, uint32_t height)
{
    if (!wctx.native_window)
    {
        SPECTRA_LOG_ERROR("vulkan", "init_window_context: no native window set");
        return false;
    }
    if (!surface_host_)
    {
        SPECTRA_LOG_ERROR("vulkan", "init_window_context: no surface host configured");
        return false;
    }

    // Save and restore active window so callers don't need to worry about it
    auto* prev_active = active_window_;

    try
    {
        if (!surface_host_->create_surface(ctx_.instance, wctx.native_window, wctx.surface))
        {
            SPECTRA_LOG_ERROR("vulkan",
                              "init_window_context: surface creation failed for host "
                                  + std::string(surface_host_->name()));
            active_window_ = prev_active;
            return false;
        }

        // Create swapchain for this window
        auto vk_msaa   = static_cast<VkSampleCountFlagBits>(msaa_samples_);
        wctx.swapchain = vk::create_swapchain(
            ctx_.device,
            ctx_.physical_device,
            wctx.surface,
            width,
            height,
            ctx_.queue_families.graphics.value(),
            ctx_.queue_families.present.value_or(ctx_.queue_families.graphics.value()),
            VK_NULL_HANDLE,
            VK_NULL_HANDLE,
            vk_msaa,
            VK_FORMAT_UNDEFINED,
            nullptr,
            wctx.never_wait_for_display);

        // Allocate command buffers and sync objects for this window
        create_command_buffers_for(wctx);
        create_sync_objects_for(wctx);

        active_window_ = prev_active;

        SPECTRA_LOG_DEBUG("vulkan",
                          "Window context " + std::to_string(wctx.id)
                              + " initialized: " + std::to_string(wctx.swapchain.extent.width) + "x"
                              + std::to_string(wctx.swapchain.extent.height));
        return true;
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("vulkan", "init_window_context failed: " + std::string(e.what()));
        // Tear down everything created so far (sync objects, command buffers,
        // swapchain) BEFORE the surface: a surface must not be destroyed while
        // a swapchain still uses it (VUID-vkDestroySurfaceKHR-surface-01266).
        // destroy_window_context is null-safe for the parts never created.
        destroy_window_context(wctx);
        active_window_ = prev_active;
        return false;
    }
}

void VulkanBackend::wait_window_fences(WindowContext& wctx) const
{
    if (ctx_.device == VK_NULL_HANDLE || wctx.in_flight_fences.empty())
        return;
    static constexpr uint64_t FENCE_TIMEOUT_NS = 100'000'000;   // 100ms
    vkWaitForFences(ctx_.device,
                    static_cast<uint32_t>(wctx.in_flight_fences.size()),
                    wctx.in_flight_fences.data(),
                    VK_TRUE,
                    FENCE_TIMEOUT_NS);
}

void VulkanBackend::destroy_window_context(WindowContext& wctx)
{
    // A capture aimed at this window can never run once it is gone.
    if (pending_capture_.target_window == &wctx)
        cancel_pending_capture();
    give_up_acquired_image(wctx);

    // Wait for ALL GPU work to complete before destroying sync objects.
    // vkWaitForFences alone is insufficient — semaphores may still be
    // referenced by pending vkQueueSubmit/vkQueuePresentKHR operations.
    if (ctx_.device != VK_NULL_HANDLE)
    {
        if (wait_for_queues() == VK_SUCCESS)
            note_all_submissions_completed();
    }

#if defined(SPECTRA_USE_IMGUI) && (defined(SPECTRA_USE_GLFW) || defined(SPECTRA_USE_SDL3))
    // Destroy per-window ImGui context (if this window had one).
    // Must happen before Vulkan resource teardown since ImGui holds
    // Vulkan descriptor sets and pipeline references.
    if (wctx.imgui_context)
    {
        auto* prev_ctx = ImGui::GetCurrentContext();
        auto* this_ctx = static_cast<ImGuiContext*>(wctx.imgui_context);
        ImGui::SetCurrentContext(this_ctx);
        if (wctx.before_imgui_shutdown)
            wctx.before_imgui_shutdown();
        ImGui_ImplVulkan_Shutdown();
    #ifdef SPECTRA_USE_GLFW
        ImGui_ImplGlfw_Shutdown();
    #elif defined(SPECTRA_USE_SDL3)
        ImGui_ImplSDL3_Shutdown();
    #endif
        ImGui::DestroyContext(this_ctx);
        wctx.imgui_context = nullptr;

        // Restore previous context (unless it was the one we just destroyed)
        ImGui::SetCurrentContext(prev_ctx != this_ctx ? prev_ctx : nullptr);

        SPECTRA_LOG_INFO(
            "imgui",
            "Per-window ImGui context destroyed for window " + std::to_string(wctx.id));
    }
#endif

    // Destroy sync objects
    destroy_sync_objects_for(wctx);

    // Free command buffers back to the shared pool
    if (!wctx.command_buffers.empty() && command_pool_ != VK_NULL_HANDLE)
    {
        vkFreeCommandBuffers(ctx_.device,
                             command_pool_,
                             static_cast<uint32_t>(wctx.command_buffers.size()),
                             wctx.command_buffers.data());
        wctx.command_buffers.clear();
    }
    wctx.current_cmd = VK_NULL_HANDLE;

    // Destroy swapchain
    wctx.frame_copies.clear();
    free_retired_swapchains(wctx, /*idle=*/true);
    vk::destroy_swapchain(ctx_.device, wctx.swapchain);

    // Destroy surface
    destroy_surface_for(wctx);

    SPECTRA_LOG_DEBUG("vulkan", "Window context " + std::to_string(wctx.id) + " destroyed");
}

void VulkanBackend::create_command_buffers_for(WindowContext& wctx)
{
    // Free existing command buffers before allocating new ones
    if (!wctx.command_buffers.empty() && command_pool_ != VK_NULL_HANDLE)
    {
        vkFreeCommandBuffers(ctx_.device,
                             command_pool_,
                             static_cast<uint32_t>(wctx.command_buffers.size()),
                             wctx.command_buffers.data());
    }
    // Drop freed handles so a failed allocation below cannot double-free them.
    wctx.command_buffers.clear();
    wctx.current_cmd = VK_NULL_HANDLE;

    const uint32_t count = headless_ ? 1 : MAX_FRAMES_IN_FLIGHT;
    wctx.command_buffers.resize(count);

    VkCommandBufferAllocateInfo info{};
    info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool        = command_pool_;
    info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = count;

    if (vkAllocateCommandBuffers(ctx_.device, &info, wctx.command_buffers.data()) != VK_SUCCESS)
    {
        wctx.command_buffers.clear();
        throw std::runtime_error("Failed to allocate command buffers for window "
                                 + std::to_string(wctx.id));
    }
}

void VulkanBackend::create_sync_objects_for(WindowContext& wctx)
{
    wctx.image_available_semaphores.resize(MAX_FRAMES_IN_FLIGHT);
    wctx.in_flight_fences.resize(MAX_FRAMES_IN_FLIGHT);
    wctx.fence_submit_index.assign(MAX_FRAMES_IN_FLIGHT, 0);
    wctx.render_finished_semaphores.resize(wctx.swapchain.images.size());

    VkSemaphoreCreateInfo sem_info{};
    sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    bool ok = true;
    for (auto& sem : wctx.image_available_semaphores)
        ok = ok && vkCreateSemaphore(ctx_.device, &sem_info, nullptr, &sem) == VK_SUCCESS;
    for (auto& sem : wctx.render_finished_semaphores)
        ok = ok && vkCreateSemaphore(ctx_.device, &sem_info, nullptr, &sem) == VK_SUCCESS;
    for (auto& fence : wctx.in_flight_fences)
        ok = ok && vkCreateFence(ctx_.device, &fence_info, nullptr, &fence) == VK_SUCCESS;
    if (!ok)
        throw std::runtime_error("Failed to create sync objects for window "
                                 + std::to_string(wctx.id));
}

}   // namespace spectra
