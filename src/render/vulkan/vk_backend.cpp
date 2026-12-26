#include "vk_backend.hpp"

#include "vk_frame_utils.hpp"

#include <spectra/logger.hpp>

#include "shader_spirv.hpp"
#include "platform/window_system/surface_host.hpp"

#ifdef SPECTRA_USE_GLFW
    #include "platform/window_system/glfw_surface_host.hpp"
#endif
#ifdef SPECTRA_USE_SDL3
    #include "platform/window_system/sdl3_surface_host.hpp"
#endif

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

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>

#include "../../anim/frame_profiler.hpp"
#include "../scene_pipelines.hpp"

namespace spectra
{

static bool has_device_extension(VkPhysicalDevice physical_device, const char* extension_name)
{
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &count, extensions.data());

    return std::any_of(extensions.begin(),
                       extensions.end(),
                       [extension_name](const VkExtensionProperties& ext)
                       { return std::strcmp(ext.extensionName, extension_name) == 0; });
}

std::unique_ptr<WindowContext> VulkanBackend::create_window_context()
{
    return std::make_unique<WindowContext>();
}

VulkanBackend::VulkanBackend()
    : initial_window_(std::make_unique<WindowContext>()), active_window_(initial_window_.get())
{
#ifdef SPECTRA_USE_GLFW
    static const platform::GlfwSurfaceHost k_default_glfw_surface_host;
    surface_host_ = &k_default_glfw_surface_host;
#elif defined(SPECTRA_USE_SDL3)
    static const platform::Sdl3SurfaceHost k_default_sdl3_surface_host;
    surface_host_ = &k_default_sdl3_surface_host;
#endif
}

VulkanBackend::~VulkanBackend()
{
    try
    {
        shutdown();
    }
    catch (...)
    {
        // Swallow exceptions — destructor is noexcept.
    }
}

bool VulkanBackend::init(bool headless)
{
    headless_ = headless;

    SPECTRA_LOG_INFO(
        "vulkan",
        "Initializing Vulkan backend (headless: " + std::string(headless ? "true" : "false") + ")");

    try
    {
        // Validation layers add several seconds to startup on some drivers
        // (notably ~6s on NVIDIA).  They are now opt-in even in debug builds:
        // set SPECTRA_VALIDATION=1 to enable.  The legacy SPECTRA_NO_VALIDATION
        // variable is still honored for back-compat.
        bool enable_validation = false;
        if (const char* env = std::getenv("SPECTRA_VALIDATION"); env && env[0] == '1')
            enable_validation = true;
        if (const char* env = std::getenv("SPECTRA_NO_VALIDATION"); env && env[0] == '1')
            enable_validation = false;

        SPECTRA_LOG_INFO("vulkan",
                         std::string("Validation layers: ")
                             + (enable_validation ? "enabled" : "disabled")
                             + " (set SPECTRA_VALIDATION=1 to enable)");

        if (shared_device_)
        {
            ctx_           = *shared_device_;
            owns_instance_ = false;
        }
        else if (external_instance_ != VK_NULL_HANDLE)
        {
            ctx_.instance  = external_instance_;
            owns_instance_ = false;
        }
        else
        {
            ctx_.instance  = vk::create_instance(enable_validation, headless_, surface_host_);
            owns_instance_ = true;
        }

        if (enable_validation && owns_instance_)
        {
            ctx_.debug_messenger = vk::create_debug_messenger(ctx_.instance);
            SPECTRA_LOG_DEBUG("vulkan", "Debug messenger created");
        }

        // For headless, pick device without surface
        if (!shared_device_)
        {
            ctx_.physical_device = vk::pick_physical_device(ctx_.instance, active_window_->surface);
            ctx_.queue_families =
                vk::find_queue_families(ctx_.physical_device, active_window_->surface);
        }

        // When not headless, force swapchain extension even though surface doesn't exist yet
        // (surface is created later by GLFW adapter, but device needs the extension at creation
        // time). Also pick a graphics queue family that supports presentation for windows
        // created by the active surface host, so the later surface-based verification matches
        // and we don't have to fall back to using the graphics queue for present.
        if (!headless_)
        {
            if (surface_host_ && ctx_.queue_families.graphics.has_value()
                && !surface_host_->query_presentation_support(ctx_.instance,
                                                              ctx_.physical_device,
                                                              ctx_.queue_families.graphics.value()))
            {
                uint32_t count = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physical_device, &count, nullptr);
                std::vector<VkQueueFamilyProperties> families(count);
                vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physical_device,
                                                         &count,
                                                         families.data());
                for (uint32_t i = 0; i < count; ++i)
                {
                    if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
                        && surface_host_->query_presentation_support(ctx_.instance,
                                                                     ctx_.physical_device,
                                                                     i))
                    {
                        ctx_.queue_families.graphics = i;
                        if (!ctx_.queue_families.transfer.has_value())
                            ctx_.queue_families.transfer = i;
                        break;
                    }
                }
            }
            ctx_.queue_families.present = ctx_.queue_families.graphics;
        }
        if (!shared_device_)
            ctx_.device = vk::create_logical_device(ctx_.physical_device, ctx_.queue_families);
        {
            // create_logical_device enables wideLines exactly when supported.
            VkPhysicalDeviceFeatures supported{};
            vkGetPhysicalDeviceFeatures(ctx_.physical_device, &supported);
            ctx_.wide_lines_enabled = supported.wideLines == VK_TRUE;
        }

        if (!shared_device_)
        {
            vkGetDeviceQueue(ctx_.device,
                             ctx_.queue_families.graphics.value(),
                             0,
                             &ctx_.graphics_queue);
            if (vk::graphics_queue_count(ctx_.physical_device, ctx_.queue_families) > 1)
                vkGetDeviceQueue(ctx_.device,
                                 ctx_.queue_families.graphics.value(),
                                 1,
                                 &ctx_.spare_queue);
        }
        if (ctx_.queue_families.has_present())
        {
            vkGetDeviceQueue(ctx_.device,
                             ctx_.queue_families.present.value(),
                             0,
                             &ctx_.present_queue);
        }

        vkGetPhysicalDeviceProperties(ctx_.physical_device, &ctx_.properties);
        vkGetPhysicalDeviceMemoryProperties(ctx_.physical_device, &ctx_.memory_properties);
        if (ctx_.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        {
            // A quarter of its memory; the rest is for textures, windows and others.
            for (uint32_t i = 0; i < ctx_.memory_properties.memoryHeapCount; ++i)
                if (ctx_.memory_properties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                    device_copy_budget_ = std::max(device_copy_budget_,
                                                   ctx_.memory_properties.memoryHeaps[i].size / 4);
        }
        memory_budget_extension_enabled_ =
            has_device_extension(ctx_.physical_device, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

        VmaAllocatorCreateInfo allocator_info{};
        allocator_info.physicalDevice   = ctx_.physical_device;
        allocator_info.device           = ctx_.device;
        allocator_info.instance         = ctx_.instance;
        allocator_info.vulkanApiVersion = VK_API_VERSION_1_2;
        if (memory_budget_extension_enabled_)
        {
            allocator_info.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
        }
        VkResult allocator_result = vmaCreateAllocator(&allocator_info, &vma_allocator_);
        if (allocator_result != VK_SUCCESS)
        {
            vma_allocator_ = nullptr;
            SPECTRA_LOG_WARN("vulkan",
                             "VMA allocator creation failed; GPU budget telemetry disabled");
        }

        // Query alignment for dynamic UBO offsets — round up FrameUBO size
        // to the device's minUniformBufferOffsetAlignment
        {
            VkDeviceSize align = ctx_.properties.limits.minUniformBufferOffsetAlignment;
            if (align == 0)
                align = 1;
            ubo_slot_alignment_ = (sizeof(FrameUBO) + align - 1) & ~(align - 1);
        }

        create_command_pool();
        create_descriptor_pool();

        // Create descriptor set layouts and pipeline layouts
        frame_desc_layout_  = vk::create_frame_descriptor_layout(ctx_.device);
        series_desc_layout_ = vk::create_series_descriptor_layout(ctx_.device);
        pipeline_layout_ =
            vk::create_pipeline_layout(ctx_.device, {frame_desc_layout_, series_desc_layout_});

        // Texture descriptor set layout (combined image sampler at binding 0)
        {
            VkDescriptorSetLayoutBinding sampler_binding{};
            sampler_binding.binding         = 0;
            sampler_binding.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            sampler_binding.descriptorCount = 1;
            sampler_binding.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

            VkDescriptorSetLayoutCreateInfo layout_info{};
            layout_info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            layout_info.bindingCount = 1;
            layout_info.pBindings    = &sampler_binding;

            if (vkCreateDescriptorSetLayout(ctx_.device,
                                            &layout_info,
                                            nullptr,
                                            &texture_desc_layout_)
                != VK_SUCCESS)
            {
                throw std::runtime_error("Failed to create texture descriptor set layout");
            }
        }

        // Text pipeline layout: set 0 = frame UBO, set 1 = texture sampler
        text_pipeline_layout_ =
            vk::create_pipeline_layout(ctx_.device, {frame_desc_layout_, texture_desc_layout_});
        image_pipeline_layout_ = vk::create_pipeline_layout(
            ctx_.device,
            {frame_desc_layout_, texture_desc_layout_, texture_desc_layout_});
        colormap_pipeline_layout_ = vk::create_pipeline_layout(
            ctx_.device,
            {frame_desc_layout_, series_desc_layout_, texture_desc_layout_});

        return true;
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("vulkan", "Backend init failed: {}", e.what());
        return false;
    }
}

bool VulkanBackend::share_device(const VulkanBackend& owner)
{
    if (owner.ctx_.device == VK_NULL_HANDLE || owner.ctx_.spare_queue == VK_NULL_HANDLE)
        return false;
    vk::DeviceContext& shared = shared_device_.emplace();
    shared.instance           = owner.ctx_.instance;
    shared.physical_device    = owner.ctx_.physical_device;
    shared.device             = owner.ctx_.device;
    shared.graphics_queue     = owner.ctx_.spare_queue;
    shared.queue_families     = vk::find_queue_families(shared.physical_device, VK_NULL_HANDLE);
    shared.queue_families.graphics = owner.ctx_.queue_families.graphics;
    return true;
}

VkResult VulkanBackend::wait_for_queues()
{
    const VkResult result = vkQueueWaitIdle(ctx_.graphics_queue);
    if (result == VK_SUCCESS && ctx_.present_queue != VK_NULL_HANDLE
        && ctx_.present_queue != ctx_.graphics_queue)
        return vkQueueWaitIdle(ctx_.present_queue);
    return result;
}

void VulkanBackend::wait_idle()
{
    if (ctx_.device != VK_NULL_HANDLE)
    {
        if (wait_for_queues() == VK_SUCCESS)
            note_all_submissions_completed();
    }
}

void VulkanBackend::shutdown()
{
    if (ctx_.device == VK_NULL_HANDLE)
        return;

    wait_for_queues();

    // GPU is fully idle — flush all deferred buffer deletions
    flush_pending_buffer_frees(/*force_all=*/true);

    // Destroy pipelines
    for (auto& [id, pipeline] : pipelines_)
    {
        vkDestroyPipeline(ctx_.device, pipeline, nullptr);
    }
    pipelines_.clear();

    // Destroy buffers (GpuBuffer destructors handle Vulkan cleanup)
    buffers_.clear();

    // Destroy textures
    for (auto& [id, tex] : textures_)
    {
        destroy_texture_entry_now(tex);
    }
    textures_.clear();

    // Destroy sync objects and per-window Vulkan resources.
    // If the window was released to WindowManager, it already cleaned up.
    if (active_window_)
    {
        for (auto sem : active_window_->image_available_semaphores)
            vkDestroySemaphore(ctx_.device, sem, nullptr);
        for (auto sem : active_window_->render_finished_semaphores)
            vkDestroySemaphore(ctx_.device, sem, nullptr);
        for (auto fence : active_window_->in_flight_fences)
            vkDestroyFence(ctx_.device, fence, nullptr);
        active_window_->image_available_semaphores.clear();
        active_window_->render_finished_semaphores.clear();
        active_window_->in_flight_fences.clear();
        active_window_->fence_submit_index.clear();
    }

    // Destroy layouts
    if (text_pipeline_layout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(ctx_.device, text_pipeline_layout_, nullptr);
    if (image_pipeline_layout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(ctx_.device, image_pipeline_layout_, nullptr);
    image_pipeline_layout_ = VK_NULL_HANDLE;
    if (colormap_pipeline_layout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(ctx_.device, colormap_pipeline_layout_, nullptr);
    colormap_pipeline_layout_ = VK_NULL_HANDLE;
    if (pipeline_layout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(ctx_.device, pipeline_layout_, nullptr);
    if (texture_desc_layout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(ctx_.device, texture_desc_layout_, nullptr);
    if (series_desc_layout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(ctx_.device, series_desc_layout_, nullptr);
    if (frame_desc_layout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(ctx_.device, frame_desc_layout_, nullptr);
    if (descriptor_pool_ != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(ctx_.device, descriptor_pool_, nullptr);
    descriptor_pool_ = VK_NULL_HANDLE;
    for (auto pool : extra_descriptor_pools_)
        vkDestroyDescriptorPool(ctx_.device, pool, nullptr);
    extra_descriptor_pools_.clear();

    if (command_pool_ != VK_NULL_HANDLE)
        vkDestroyCommandPool(ctx_.device, command_pool_, nullptr);

    vk::destroy_offscreen(ctx_.device, offscreen_);

    if (active_window_)
    {
        active_window_->frame_copies.clear();
        free_retired_swapchains(*active_window_, /*idle=*/true);
        vk::destroy_swapchain(ctx_.device, active_window_->swapchain);
        destroy_surface_for(*active_window_);
    }

    if (vma_allocator_ != nullptr)
    {
        vmaDestroyAllocator(vma_allocator_);
        vma_allocator_ = nullptr;
    }

    if (!shared_device_)
        vkDestroyDevice(ctx_.device, nullptr);

    if (ctx_.debug_messenger != VK_NULL_HANDLE)
        vk::destroy_debug_messenger(ctx_.instance, ctx_.debug_messenger);

    if (owns_instance_ && ctx_.instance != VK_NULL_HANDLE)
        vk::release_instance(ctx_.instance);

    ctx_                             = {};
    owns_instance_                   = true;
    memory_budget_extension_enabled_ = false;
}

bool VulkanBackend::create_surface(void* native_window)
{
    if (!native_window || !active_window_)
        return false;
    if (!surface_host_)
        return false;

    active_window_->native_window = native_window;
    if (!surface_host_->create_surface(ctx_.instance, native_window, active_window_->surface))
    {
        SPECTRA_LOG_ERROR(
            "vulkan",
            "Failed to create Vulkan surface with host: " + std::string(surface_host_->name()));
        return false;
    }

    // Re-query present support for the created surface, but keep device-created queue
    // family indices stable. The logical device was created before surface creation,
    // so it may not contain a separately discovered present family index.
    const auto surface_families =
        vk::find_queue_families(ctx_.physical_device, active_window_->surface);
    if (surface_families.has_present()
        && surface_families.present.value() == ctx_.queue_families.graphics.value())
    {
        ctx_.queue_families.present = ctx_.queue_families.graphics;
        vkGetDeviceQueue(ctx_.device, ctx_.queue_families.present.value(), 0, &ctx_.present_queue);
    }
    else
    {
        if (surface_families.has_present())
        {
            SPECTRA_LOG_WARN("vulkan",
                             "Surface present queue family differs from device queue family; "
                             "falling back to graphics queue for present operations");
        }
        ctx_.queue_families.present = ctx_.queue_families.graphics;
        ctx_.present_queue          = ctx_.graphics_queue;
    }

    // Ensure present queue is always valid.
    if (ctx_.present_queue == VK_NULL_HANDLE)
    {
        ctx_.present_queue = ctx_.graphics_queue;
    }

    return true;
}

void VulkanBackend::destroy_surface_for(WindowContext& wctx)
{
    if (wctx.surface == VK_NULL_HANDLE || ctx_.instance == VK_NULL_HANDLE)
    {
        return;
    }

    if (surface_host_)
    {
        surface_host_->destroy_surface(ctx_.instance, wctx.surface);
    }
    else
    {
        vkDestroySurfaceKHR(ctx_.instance, wctx.surface, nullptr);
    }

    wctx.surface = VK_NULL_HANDLE;
}

bool VulkanBackend::query_framebuffer_size(void*     native_window,
                                           uint32_t& width,
                                           uint32_t& height) const
{
    width  = 0;
    height = 0;

    if (!surface_host_ || !native_window)
    {
        return false;
    }

    platform::SurfaceSize size{};
    if (!surface_host_->framebuffer_size(native_window, size))
    {
        return false;
    }

    width  = size.width;
    height = size.height;
    return width > 0 && height > 0;
}

bool VulkanBackend::query_window_framebuffer_size(const WindowContext& wctx,
                                                  uint32_t&            width,
                                                  uint32_t&            height) const
{
    if (query_framebuffer_size(wctx.native_window, width, height))
    {
        return true;
    }

    if (wctx.swapchain.extent.width > 0 && wctx.swapchain.extent.height > 0)
    {
        width  = wctx.swapchain.extent.width;
        height = wctx.swapchain.extent.height;
        return true;
    }

    width  = wctx.pending_width;
    height = wctx.pending_height;
    return width > 0 && height > 0;
}

bool VulkanBackend::create_swapchain(uint32_t width, uint32_t height)
{
    if (active_window_->surface == VK_NULL_HANDLE)
        return false;

    try
    {
        auto vk_msaa              = static_cast<VkSampleCountFlagBits>(msaa_samples_);
        active_window_->swapchain = vk::create_swapchain(
            ctx_.device,
            ctx_.physical_device,
            active_window_->surface,
            width,
            height,
            ctx_.queue_families.graphics.value(),
            ctx_.queue_families.present.value_or(ctx_.queue_families.graphics.value()),
            VK_NULL_HANDLE,
            VK_NULL_HANDLE,
            vk_msaa,
            VK_FORMAT_UNDEFINED,
            nullptr,
            active_window_->never_wait_for_display);
        create_command_buffers();
        create_sync_objects();
        return true;
    }
    catch (const std::exception& e)
    {
        if (give_up_msaa(e.what()))
            return create_swapchain(width, height);
        SPECTRA_LOG_ERROR("vulkan", "Swapchain creation failed: {}", e.what());
        return false;
    }
}

bool VulkanBackend::recreate_swapchain(uint32_t width, uint32_t height)
{
    SPECTRA_LOG_DEBUG(
        "vulkan",
        "recreate_swapchain called: " + std::to_string(width) + "x" + std::to_string(height));

    if (device_lost_ || !active_window_)
        return false;
    give_up_acquired_image(*active_window_);

    // A resize replaces the swapchain once per frame, so it must not wait for the
    // frames in flight: the old one is retired and freed when they are done.
    // Repeated resizes without a frame in between, a lost surface and presents on
    // another queue (whose progress no fence tells) take the way that waits.
    free_retired_swapchains(*active_window_);
    constexpr size_t MAX_RETIRED = 3;
    const bool       can_retire  = !active_window_->surface_lost
                            && ctx_.graphics_queue == ctx_.present_queue
                            && active_window_->swapchain.swapchain != VK_NULL_HANDLE
                            && active_window_->retired_swapchains.size() < MAX_RETIRED;

    auto drain = [&]() -> bool
    {
        if (vkQueueWaitIdle(ctx_.present_queue) == VK_ERROR_DEVICE_LOST
            || (ctx_.graphics_queue != ctx_.present_queue
                && vkQueueWaitIdle(ctx_.graphics_queue) == VK_ERROR_DEVICE_LOST))
        {
            device_lost_ = true;
            SPECTRA_LOG_ERROR("vulkan", "recreate_swapchain: device lost while draining queues");
            return false;
        }
        return true;
    };

    // Wait only on in-flight fences instead of vkDeviceWaitIdle (much faster)
    if (!can_retire && !active_window_->in_flight_fences.empty())
    {
        SPECTRA_LOG_DEBUG("vulkan",
                          "Waiting for " + std::to_string(active_window_->in_flight_fences.size())
                              + " in-flight fences before swapchain recreation");
        auto     wait_start = std::chrono::high_resolution_clock::now();
        VkResult wait_result =
            vkWaitForFences(ctx_.device,
                            static_cast<uint32_t>(active_window_->in_flight_fences.size()),
                            active_window_->in_flight_fences.data(),
                            VK_TRUE,
                            UINT64_MAX);
        if (wait_result == VK_ERROR_DEVICE_LOST)
        {
            device_lost_ = true;
            SPECTRA_LOG_ERROR("vulkan", "recreate_swapchain: device lost while waiting on fences");
            return false;
        }
        if (wait_result == VK_SUCCESS)
        {
            for (uint32_t i = 0; i < active_window_->in_flight_fences.size(); ++i)
                note_fence_completed(*active_window_, i);
        }
        auto wait_end = std::chrono::high_resolution_clock::now();
        auto wait_duration =
            std::chrono::duration_cast<std::chrono::milliseconds>(wait_end - wait_start);
        SPECTRA_LOG_DEBUG(
            "vulkan",
            "Fence wait completed in " + std::to_string(wait_duration.count()) + "ms");
    }

    SPECTRA_LOG_DEBUG("vulkan", "Starting swapchain recreation...");
    VkSwapchainKHR old_swapchain = active_window_->swapchain.swapchain;
    // Reuse the render pass (pipelines are built against it).  create_swapchain
    // keeps the same color format so the reused render pass stays compatible.
    VkRenderPass reuse_rp   = active_window_->swapchain.render_pass;
    VkFormat     reuse_fmt  = active_window_->swapchain.image_format;
    VkFormat     req_format = (reuse_rp != VK_NULL_HANDLE) ? reuse_fmt : VK_FORMAT_UNDEFINED;

    // Surface lost (compositor restart, display change): the surface itself
    // is dead, so the old swapchain cannot be reused as oldSwapchain and the
    // surface must be recreated from the native window before the new
    // swapchain is created.  Fences were already waited above.
    if (active_window_->surface_lost)
    {
        SPECTRA_LOG_WARN("vulkan", "Surface lost — recreating surface before swapchain");

        if (!drain())
            return false;
        free_retired_swapchains(*active_window_, /*idle=*/true);

        // Destroy the old swapchain first (it belongs to the dead surface).
        // Operate on the live context so no destroyed handle stays behind if
        // surface recreation fails below.
        release_swapchain_keep_render_pass(*active_window_);
        old_swapchain = VK_NULL_HANDLE;

        destroy_surface_for(*active_window_);
        // create_surface() also re-queries present-queue support for the new surface
        if (!create_surface(active_window_->native_window))
        {
            SPECTRA_LOG_ERROR("vulkan", "Surface recreation failed after SURFACE_LOST");
            return false;
        }
        active_window_->surface_lost = false;
    }

    vk::SwapchainContext new_swapchain;
    try
    {
        SPECTRA_LOG_DEBUG("vulkan", "Creating new swapchain...");
        auto vk_msaa  = static_cast<VkSampleCountFlagBits>(msaa_samples_);
        new_swapchain = vk::create_swapchain(
            ctx_.device,
            ctx_.physical_device,
            active_window_->surface,
            width,
            height,
            ctx_.queue_families.graphics.value(),
            ctx_.queue_families.present.value_or(ctx_.queue_families.graphics.value()),
            old_swapchain,
            reuse_rp,
            vk_msaa,
            req_format,
            &active_window_->swapchain,
            active_window_->never_wait_for_display);
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("vulkan", "Swapchain recreation failed: " + std::string(e.what()));
        // vkCreateSwapchainKHR retires oldSwapchain even when it fails, so the
        // old swapchain must not be used (or passed as oldSwapchain) again.
        // Drop it now; the window stays invalidated until a retry succeeds.
        if (!drain())
            return false;
        release_swapchain_keep_render_pass(*active_window_);
        active_window_->swapchain_invalidated = true;
        active_window_->swapchain_dirty       = true;
        return false;
    }

    SPECTRA_LOG_DEBUG("vulkan",
                      "New swapchain created: " + std::to_string(new_swapchain.extent.width) + "x"
                          + std::to_string(new_swapchain.extent.height));

    // Destroy the old swapchain context (skip render pass — we reused it).
    // No-op if it was already released in the surface-lost path above.
    // The in-flight fences cover submitted command buffers but not queued
    // presents, which still use the old swapchain's images: drain the queues
    // first (VUID-vkDestroySwapchainKHR-swapchain-01282).
    const bool retire =
        can_retire
        && active_window_->render_finished_semaphores.size() == new_swapchain.images.size()
        && !active_window_->in_flight_fences.empty() && !active_window_->command_buffers.empty();
    std::vector<VkSemaphore> new_semaphores;
    if (retire)
    {
        // The new images need semaphores that no queued present still waits on.
        VkSemaphoreCreateInfo sem_info{};
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (size_t i = 0; i < new_swapchain.images.size(); ++i)
        {
            VkSemaphore sem = VK_NULL_HANDLE;
            if (vkCreateSemaphore(ctx_.device, &sem_info, nullptr, &sem) != VK_SUCCESS)
                break;
            new_semaphores.push_back(sem);
        }
    }
    if (retire && new_semaphores.size() == new_swapchain.images.size())
    {
        active_window_->swapchain.render_pass = VK_NULL_HANDLE;   // lives on in the new one
        active_window_->retired_swapchains.push_back(
            {std::move(active_window_->swapchain),
             std::move(active_window_->render_finished_semaphores),
             frame_counter_});
        active_window_->render_finished_semaphores = std::move(new_semaphores);
        active_window_->swapchain                  = std::move(new_swapchain);
        active_window_->swapchain_invalidated      = false;
        return true;
    }
    for (auto sem : new_semaphores)
        vkDestroySemaphore(ctx_.device, sem, nullptr);
    if (active_window_->swapchain.swapchain != VK_NULL_HANDLE
        || !active_window_->retired_swapchains.empty())
    {
        if (!drain())
        {
            vk::destroy_swapchain(ctx_.device, new_swapchain, /*skip_render_pass=*/true);
            return false;
        }
        free_retired_swapchains(*active_window_, /*idle=*/true);
    }
    SPECTRA_LOG_DEBUG("vulkan", "Destroying old swapchain...");
    vk::destroy_swapchain(ctx_.device, active_window_->swapchain, /*skip_render_pass=*/true);
    active_window_->swapchain = std::move(new_swapchain);

    try
    {
        // Recreate sync objects and command buffers if the image count changed
        // (rare during resize) or a failed recreation left them empty.
        const size_t image_count = active_window_->swapchain.images.size();
        if (active_window_->render_finished_semaphores.size() != image_count
            || active_window_->in_flight_fences.empty() || active_window_->command_buffers.empty())
        {
            SPECTRA_LOG_DEBUG(
                "vulkan",
                "Image count changed "
                    + std::to_string(active_window_->render_finished_semaphores.size()) + " -> "
                    + std::to_string(image_count)
                    + ", recreating sync objects and command buffers");
            destroy_sync_objects_for(*active_window_);
            create_sync_objects();
            create_command_buffers();
        }
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("vulkan",
                          "Swapchain recreation: sync/command buffer allocation failed: "
                              + std::string(e.what()));
        // Leave the sync objects empty so begin_frame refuses to run and the
        // next recreate attempt rebuilds them.
        destroy_sync_objects_for(*active_window_);
        active_window_->swapchain_invalidated = true;
        active_window_->swapchain_dirty       = true;
        return false;
    }

    active_window_->current_flight_frame  = 0;
    active_window_->swapchain_invalidated = false;

    SPECTRA_LOG_DEBUG("vulkan", "Swapchain recreation completed successfully");
    return true;
}

void VulkanBackend::set_msaa_samples(uint32_t samples)
{
    VkSampleCountFlags supported = VK_SAMPLE_COUNT_1_BIT;
    if (ctx_.physical_device != VK_NULL_HANDLE)
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(ctx_.physical_device, &props);
        supported =
            props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    }
    uint32_t count = std::bit_floor(std::clamp(samples, 1u, 64u));
    while (count > 1 && !(supported & count))   // a count is its own flag bit
        count /= 2;
    if (count != samples)
        SPECTRA_LOG_WARN("vulkan", "MSAA {}x is not available; using {}x", samples, count);
    msaa_samples_ = count;
}

bool VulkanBackend::give_up_msaa(const char* reason)
{
    // Pipelines are for one number of samples: those of windows are shared with
    // other windows, and those of plugins cannot be made again here.
    const bool keep = std::any_of(pipelines_.begin(),
                                  pipelines_.end(),
                                  [&](const auto& p) {
                                      return p.second != VK_NULL_HANDLE
                                             && (!headless_ || !pipeline_types_.contains(p.first));
                                  });
    if (msaa_samples_ == 1 || keep)
        return false;
    SPECTRA_LOG_WARN("vulkan", "No {}x MSAA: {}", msaa_samples_, reason);
    msaa_samples_ = 1;
    for (auto& [id, pipeline] : pipelines_)
        if (VkPipeline old = std::exchange(pipeline, VK_NULL_HANDLE); old != VK_NULL_HANDLE)
            pending_pipeline_frees_.push_back({old, frame_counter_});
    return true;
}

uint32_t VulkanBackend::max_offscreen_edge() const
{
    const VkPhysicalDeviceLimits& limits = ctx_.properties.limits;
    return std::min({limits.maxImageDimension2D,
                     limits.maxFramebufferWidth,
                     limits.maxFramebufferHeight,
                     limits.maxViewportDimensions[0],
                     limits.maxViewportDimensions[1]});
}

bool VulkanBackend::create_offscreen_framebuffer(uint32_t width, uint32_t height)
{
    // Beyond the limits drivers draw a part of the picture and report no error.
    if (std::max(width, height) > max_offscreen_edge())
    {
        SPECTRA_LOG_ERROR("vulkan",
                          "A picture of {} x {} px is too large: this GPU draws at most {} px "
                          "per edge",
                          width,
                          height,
                          max_offscreen_edge());
        return false;
    }

    try
    {
        vk::destroy_offscreen(ctx_.device, offscreen_);
        auto vk_msaa = static_cast<VkSampleCountFlagBits>(msaa_samples_);
        offscreen_   = vk::create_offscreen_framebuffer(ctx_.device,
                                                      ctx_.physical_device,
                                                      width,
                                                      height,
                                                      vk_msaa);
        create_command_buffers();
        create_sync_objects();
        return true;
    }
    catch (const std::exception& e)
    {
        if (give_up_msaa(e.what()))
        {
            if (!create_offscreen_framebuffer(width, height))
                return false;
            ensure_pipelines();
            return true;
        }
        SPECTRA_LOG_ERROR("vulkan", "Offscreen framebuffer creation failed: {}", e.what());
        return false;
    }
}

PipelineHandle VulkanBackend::create_pipeline(PipelineType type)
{
    PipelineHandle h;
    h.id = next_pipeline_id_++;

    VkRenderPass rp = render_pass();
    if (rp == VK_NULL_HANDLE)
    {
        // Render pass not yet available — store placeholder, will be created lazily
        pipelines_[h.id]      = VK_NULL_HANDLE;
        pipeline_types_[h.id] = type;
        return h;
    }

    pipelines_[h.id]        = create_pipeline_for_type(type, rp);
    pipeline_layouts_[h.id] = layout_for_type(type);
    pipeline_types_[h.id]   = type;
    return h;
}

VkPipelineLayout VulkanBackend::layout_for_type(PipelineType type) const
{
    switch (type)
    {
        case PipelineType::Text:
        case PipelineType::TextDepth:
        case PipelineType::Image3D:
            return text_pipeline_layout_;
        case PipelineType::Image2D:
            return image_pipeline_layout_;
        case PipelineType::ScatterColormap:
        case PipelineType::Surface3D:
        case PipelineType::Surface3D_Transparent:
        case PipelineType::SurfaceWireframe3D:
        case PipelineType::SurfaceWireframe3D_Transparent:
            return colormap_pipeline_layout_;
        default:
            return pipeline_layout_;
    }
}

PipelineHandle VulkanBackend::create_custom_pipeline(const CustomPipelineDesc& desc)
{
    VkRenderPass rp = render_pass();
    if (rp == VK_NULL_HANDLE)
    {
        SPECTRA_LOG_WARN("vk_backend", "Cannot create custom pipeline — no render pass");
        return PipelineHandle{};
    }

    if (!desc.vert_spirv || desc.vert_spirv_size == 0 || !desc.frag_spirv
        || desc.frag_spirv_size == 0)
    {
        SPECTRA_LOG_WARN("vk_backend", "Custom pipeline missing SPIR-V shaders");
        return PipelineHandle{};
    }

    vk::PipelineConfig cfg;
    if (!vk::custom_topology_to_vk(desc.topology, cfg.topology))
    {
        SPECTRA_LOG_WARN("vk_backend", "Custom pipeline has unknown topology {}", desc.topology);
        return PipelineHandle{};
    }
    cfg.render_pass          = rp;
    cfg.pipeline_layout      = pipeline_layout_;
    cfg.vert_spirv           = desc.vert_spirv;
    cfg.vert_spirv_size      = desc.vert_spirv_size;
    cfg.frag_spirv           = desc.frag_spirv;
    cfg.frag_spirv_size      = desc.frag_spirv_size;
    cfg.enable_blending      = desc.enable_blending;
    cfg.enable_depth_test    = desc.enable_depth_test;
    cfg.enable_depth_write   = desc.enable_depth_write;
    cfg.enable_backface_cull = desc.enable_backface_cull;
    cfg.msaa_samples         = static_cast<VkSampleCountFlagBits>(msaa_samples_);

    // Convert vertex bindings
    for (uint32_t i = 0; i < desc.vertex_binding_count && desc.vertex_bindings; ++i)
    {
        const auto&                     b = desc.vertex_bindings[i];
        VkVertexInputBindingDescription vb{};
        vb.binding = b.binding;
        vb.stride  = b.stride;
        vb.inputRate =
            b.input_rate == 0 ? VK_VERTEX_INPUT_RATE_VERTEX : VK_VERTEX_INPUT_RATE_INSTANCE;
        cfg.vertex_bindings.push_back(vb);
    }

    // Convert vertex attributes
    for (uint32_t i = 0; i < desc.vertex_attribute_count && desc.vertex_attributes; ++i)
    {
        const auto&                       a = desc.vertex_attributes[i];
        VkVertexInputAttributeDescription va{};
        va.location = a.location;
        va.binding  = a.binding;
        va.format   = static_cast<VkFormat>(a.format);
        va.offset   = a.offset;
        cfg.vertex_attributes.push_back(va);
    }

    VkPipeline vk_pipeline = vk::create_graphics_pipeline(ctx_.device, cfg);
    if (vk_pipeline == VK_NULL_HANDLE)
    {
        return PipelineHandle{};
    }

    PipelineHandle h;
    h.id                    = next_pipeline_id_++;
    pipelines_[h.id]        = vk_pipeline;
    pipeline_layouts_[h.id] = pipeline_layout_;
    return h;
}

void VulkanBackend::destroy_pipeline(PipelineHandle handle)
{
    if (!handle)
        return;

    auto it = pipelines_.find(handle.id);
    if (it != pipelines_.end())
    {
        // Deferred like buffers and textures: frames being recorded or still
        // running, of any window, may use it (VUID-vkDestroyPipeline-pipeline-00765).
        if (it->second != VK_NULL_HANDLE)
            pending_pipeline_frees_.push_back({it->second, frame_counter_});
        pipelines_.erase(it);
        pipeline_types_.erase(handle.id);
        pipeline_layouts_.erase(handle.id);
    }
}

VkPipeline VulkanBackend::create_pipeline_for_type(PipelineType type, VkRenderPass rp)
{
    vk::PipelineConfig cfg;
    cfg.render_pass     = rp;
    cfg.pipeline_layout = layout_for_type(type);
    cfg.enable_blending = true;
    cfg.topology        = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    switch (type)
    {
        case PipelineType::Line:
            cfg.vert_spirv      = shaders::line_vert;
            cfg.vert_spirv_size = shaders::line_vert_size;
            cfg.frag_spirv      = shaders::line_frag;
            cfg.frag_spirv_size = shaders::line_frag_size;
            break;
        case PipelineType::Scatter:
            cfg.vert_spirv      = shaders::scatter_vert;
            cfg.vert_spirv_size = shaders::scatter_vert_size;
            cfg.frag_spirv      = shaders::scatter_frag;
            cfg.frag_spirv_size = shaders::scatter_frag_size;
            break;
        case PipelineType::ScatterColormap:
            cfg.vert_spirv      = shaders::scatter_colormap_vert;
            cfg.vert_spirv_size = shaders::scatter_colormap_vert_size;
            cfg.frag_spirv      = shaders::scatter_colormap_frag;
            cfg.frag_spirv_size = shaders::scatter_colormap_frag_size;
            break;
        case PipelineType::Grid:
            cfg.vert_spirv      = shaders::grid_vert;
            cfg.vert_spirv_size = shaders::grid_vert_size;
            cfg.frag_spirv      = shaders::grid_frag;
            cfg.frag_spirv_size = shaders::grid_frag_size;
            cfg.topology        = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            // Grid uses vec2 vertex attribute for line endpoints
            cfg.vertex_bindings.push_back({0, sizeof(float) * 2, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32_SFLOAT, 0});
            break;
        case PipelineType::Line3D:
            cfg.vert_spirv         = shaders::line3d_vert;
            cfg.vert_spirv_size    = shaders::line3d_vert_size;
            cfg.frag_spirv         = shaders::line3d_frag;
            cfg.frag_spirv_size    = shaders::line3d_frag_size;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            break;
        case PipelineType::Scatter3D:
            cfg.vert_spirv         = shaders::scatter3d_vert;
            cfg.vert_spirv_size    = shaders::scatter3d_vert_size;
            cfg.frag_spirv         = shaders::scatter3d_frag;
            cfg.frag_spirv_size    = shaders::scatter3d_frag_size;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            break;
        case PipelineType::Grid3D:
            cfg.vert_spirv         = shaders::grid3d_vert;
            cfg.vert_spirv_size    = shaders::grid3d_vert_size;
            cfg.frag_spirv         = shaders::grid3d_frag;
            cfg.frag_spirv_size    = shaders::grid3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // Grid3D uses vec3 vertex attribute for line endpoints
            cfg.vertex_bindings.push_back({0, sizeof(float) * 3, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            break;
        // Back-pane grid: hidden by geometry in front of it, but writes no
        // depth, so data lying on a back pane is never occluded by its grid.
        case PipelineType::GridOverlay3D:
            cfg.vert_spirv         = shaders::grid3d_vert;
            cfg.vert_spirv_size    = shaders::grid3d_vert_size;
            cfg.frag_spirv         = shaders::grid3d_frag;
            cfg.frag_spirv_size    = shaders::grid3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            cfg.vertex_bindings.push_back({0, sizeof(float) * 3, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            break;
        case PipelineType::Surface3D:
            cfg.vert_spirv         = shaders::surface3d_vert;
            cfg.vert_spirv_size    = shaders::surface3d_vert_size;
            cfg.frag_spirv         = shaders::surface3d_frag;
            cfg.frag_spirv_size    = shaders::surface3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // Surface vertex: {x,y,z, nx,ny,nz} = 6 floats per vertex, 2 attributes
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position
            cfg.vertex_attributes.push_back({1,
                                             0,
                                             VK_FORMAT_R32G32B32_SFLOAT,
                                             static_cast<uint32_t>(sizeof(float) * 3)});   // normal
            break;
        case PipelineType::Mesh3D:
            cfg.vert_spirv         = shaders::mesh3d_vert;
            cfg.vert_spirv_size    = shaders::mesh3d_vert_size;
            cfg.frag_spirv         = shaders::mesh3d_frag;
            cfg.frag_spirv_size    = shaders::mesh3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // Mesh vertex: same layout as surface {x,y,z, nx,ny,nz}
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position
            cfg.vertex_attributes.push_back({1,
                                             0,
                                             VK_FORMAT_R32G32B32_SFLOAT,
                                             static_cast<uint32_t>(sizeof(float) * 3)});   // normal
            break;
        // ── Wireframe 3D pipeline variants (line topology with vertex buffer) ──
        case PipelineType::SurfaceWireframe3D:
            cfg.vert_spirv         = shaders::surface3d_vert;
            cfg.vert_spirv_size    = shaders::surface3d_vert_size;
            cfg.frag_spirv         = shaders::surface3d_frag;
            cfg.frag_spirv_size    = shaders::surface3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});
            break;
        case PipelineType::SurfaceWireframe3D_Transparent:
            cfg.vert_spirv         = shaders::surface3d_vert;
            cfg.vert_spirv_size    = shaders::surface3d_vert_size;
            cfg.frag_spirv         = shaders::surface3d_frag;
            cfg.frag_spirv_size    = shaders::surface3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});
            break;
        // ── Transparent 3D pipeline variants (depth test ON, depth write OFF) ──
        case PipelineType::Line3D_Transparent:
            cfg.vert_spirv         = shaders::line3d_vert;
            cfg.vert_spirv_size    = shaders::line3d_vert_size;
            cfg.frag_spirv         = shaders::line3d_frag;
            cfg.frag_spirv_size    = shaders::line3d_frag_size;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;   // Don't write depth for transparent
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            break;
        case PipelineType::Scatter3D_Transparent:
            cfg.vert_spirv         = shaders::scatter3d_vert;
            cfg.vert_spirv_size    = shaders::scatter3d_vert_size;
            cfg.frag_spirv         = shaders::scatter3d_frag;
            cfg.frag_spirv_size    = shaders::scatter3d_frag_size;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            break;
        case PipelineType::Surface3D_Transparent:
            cfg.vert_spirv         = shaders::surface3d_vert;
            cfg.vert_spirv_size    = shaders::surface3d_vert_size;
            cfg.frag_spirv         = shaders::surface3d_frag;
            cfg.frag_spirv_size    = shaders::surface3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});
            break;
        case PipelineType::Mesh3D_Transparent:
            cfg.vert_spirv         = shaders::mesh3d_vert;
            cfg.vert_spirv_size    = shaders::mesh3d_vert_size;
            cfg.frag_spirv         = shaders::mesh3d_frag;
            cfg.frag_spirv_size    = shaders::mesh3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});
            break;
        case PipelineType::Heatmap:
            return VK_NULL_HANDLE;   // Not yet implemented
        // ── Image2D pipeline (2D image quad in data space, ImageSeries) ──
        case PipelineType::Image2D:
            cfg.pipeline_layout = image_pipeline_layout_;
            cfg.vert_spirv      = shaders::image2d_vert;
            cfg.vert_spirv_size = shaders::image2d_vert_size;
            cfg.frag_spirv      = shaders::image2d_frag;
            cfg.frag_spirv_size = shaders::image2d_frag_size;
            cfg.topology        = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            // No vertex input: the quad corners come from push constants.
            break;
        case PipelineType::Overlay:
            cfg.vert_spirv      = shaders::grid_vert;
            cfg.vert_spirv_size = shaders::grid_vert_size;
            cfg.frag_spirv      = shaders::grid_frag;
            cfg.frag_spirv_size = shaders::grid_frag_size;
            cfg.topology        = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            // Same vec2 vertex attribute as Grid, but triangle topology for filled shapes
            cfg.vertex_bindings.push_back({0, sizeof(float) * 2, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32_SFLOAT, 0});
            break;
        case PipelineType::StatFill:
            cfg.vert_spirv      = shaders::stat_fill_vert;
            cfg.vert_spirv_size = shaders::stat_fill_vert_size;
            cfg.frag_spirv      = shaders::stat_fill_frag;
            cfg.frag_spirv_size = shaders::stat_fill_frag_size;
            cfg.topology        = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            // vec2 position + float alpha = 3 floats per vertex
            cfg.vertex_bindings.push_back({0, sizeof(float) * 3, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32_SFLOAT, 0});   // position
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 2)});   // alpha
            break;
        case PipelineType::Arrow3D:
            cfg.vert_spirv         = shaders::arrow3d_vert;
            cfg.vert_spirv_size    = shaders::arrow3d_vert_size;
            cfg.frag_spirv         = shaders::arrow3d_frag;
            cfg.frag_spirv_size    = shaders::arrow3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // Arrow vertex: {x,y,z, nx,ny,nz} = 6 floats per vertex, 2 attributes
            cfg.vertex_bindings.push_back({0, sizeof(float) * 6, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position
            cfg.vertex_attributes.push_back({1,
                                             0,
                                             VK_FORMAT_R32G32B32_SFLOAT,
                                             static_cast<uint32_t>(sizeof(float) * 3)});   // normal
            break;
        case PipelineType::Text:
            cfg.pipeline_layout    = text_pipeline_layout_;
            cfg.vert_spirv         = shaders::text_vert;
            cfg.vert_spirv_size    = shaders::text_vert_size;
            cfg.frag_spirv         = shaders::text_frag;
            cfg.frag_spirv_size    = shaders::text_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = false;
            cfg.enable_depth_write = false;
            // TextVertex: {float x, y, z, float u, v, uint32_t col} = 24 bytes
            cfg.vertex_bindings.push_back(
                {0, sizeof(float) * 5 + sizeof(uint32_t), VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back(
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position (x, y, z)
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});   // uv
            cfg.vertex_attributes.push_back(
                {2, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(sizeof(float) * 5)});   // color
            break;
        case PipelineType::TextDepth:
            cfg.pipeline_layout    = text_pipeline_layout_;
            cfg.vert_spirv         = shaders::text_vert;
            cfg.vert_spirv_size    = shaders::text_vert_size;
            cfg.frag_spirv         = shaders::text_frag;
            cfg.frag_spirv_size    = shaders::text_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            // TextVertex: {float x, y, z, float u, v, uint32_t col} = 24 bytes
            cfg.vertex_bindings.push_back(
                {0, sizeof(float) * 5 + sizeof(uint32_t), VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back(
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position (x, y, z)
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});   // uv
            cfg.vertex_attributes.push_back(
                {2, 0, VK_FORMAT_R32_UINT, static_cast<uint32_t>(sizeof(float) * 5)});   // color
            break;
        // ── Scene meshes: instanced, per-instance transform and colour from an SSBO ──
        case PipelineType::Marker3D:
        case PipelineType::Marker3D_Transparent:
        {
            const bool transparent = type == PipelineType::Marker3D_Transparent;
            cfg.vert_spirv         = shaders::marker3d_vert;
            cfg.vert_spirv_size    = shaders::marker3d_vert_size;
            cfg.frag_spirv         = shaders::marker3d_frag;
            cfg.frag_spirv_size    = shaders::marker3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = !transparent;
            cfg.depth_compare_op   = transparent ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_LESS;
            cfg.vertex_bindings.push_back(
                {0, sizeof(SceneMeshVertex), VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back(
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(SceneMeshVertex, position)});
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(SceneMeshVertex, normal)});
            cfg.vertex_attributes.push_back(
                {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(SceneMeshVertex, rgba)});
            break;
        }
        // ── Scene polylines and segment lists (quads expanded from an SSBO) ──
        case PipelineType::SceneLine3D:
        case PipelineType::SceneLine3D_Transparent:
            cfg.vert_spirv         = shaders::scene_line3d_vert;
            cfg.vert_spirv_size    = shaders::scene_line3d_vert_size;
            cfg.frag_spirv         = shaders::scene_line3d_frag;
            cfg.frag_spirv_size    = shaders::scene_line3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = type == PipelineType::SceneLine3D;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            break;
        // ── Point cloud pipeline (per-point color from SSBO) ──
        case PipelineType::PointCloud:
            cfg.vert_spirv         = shaders::pointcloud_vert;
            cfg.vert_spirv_size    = shaders::pointcloud_vert_size;
            cfg.frag_spirv         = shaders::pointcloud_frag;
            cfg.frag_spirv_size    = shaders::pointcloud_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // No vertex attributes — reads from SSBO via gl_VertexIndex
            break;
        case PipelineType::PointCloud_Transparent:
            cfg.vert_spirv         = shaders::pointcloud_vert;
            cfg.vert_spirv_size    = shaders::pointcloud_vert_size;
            cfg.frag_spirv         = shaders::pointcloud_frag;
            cfg.frag_spirv_size    = shaders::pointcloud_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = false;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS_OR_EQUAL;
            break;
        // ── Image3D pipeline (textured 3D billboard quad for camera images) ──
        case PipelineType::Image3D:
            cfg.pipeline_layout    = text_pipeline_layout_;
            cfg.vert_spirv         = shaders::image3d_vert;
            cfg.vert_spirv_size    = shaders::image3d_vert_size;
            cfg.frag_spirv         = shaders::image3d_frag;
            cfg.frag_spirv_size    = shaders::image3d_frag_size;
            cfg.topology           = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            cfg.enable_depth_test  = true;
            cfg.enable_depth_write = true;
            cfg.depth_compare_op   = VK_COMPARE_OP_LESS;
            // Image3D vertex: {pos.xyz, uv.xy} = 5 floats per vertex
            cfg.vertex_bindings.push_back({0, sizeof(float) * 5, VK_VERTEX_INPUT_RATE_VERTEX});
            cfg.vertex_attributes.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});   // position
            cfg.vertex_attributes.push_back(
                {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(sizeof(float) * 3)});   // uv
            break;
    }

    // All pipelines must match the render pass sample count
    cfg.msaa_samples = static_cast<VkSampleCountFlagBits>(msaa_samples_);

    try
    {
        return vk::create_graphics_pipeline(ctx_.device, cfg);
    }
    catch (const std::exception& e)
    {
        SPECTRA_LOG_ERROR("vulkan", "Pipeline creation failed: {}", e.what());
        return VK_NULL_HANDLE;
    }
}

void VulkanBackend::ensure_pipelines()
{
    VkRenderPass rp = render_pass();
    if (rp == VK_NULL_HANDLE)
        return;

    for (auto& [id, pipeline] : pipelines_)
    {
        if (pipeline == VK_NULL_HANDLE)
        {
            auto it = pipeline_types_.find(id);
            if (it != pipeline_types_.end())
            {
                pipeline              = create_pipeline_for_type(it->second, rp);
                pipeline_layouts_[id] = layout_for_type(it->second);
            }
        }
    }
}

VulkanBackend::BufferMemory VulkanBackend::create_buffer_memory(BufferUsage  usage,
                                                                VkDeviceSize size_bytes,
                                                                bool         on_device)
{
    VkBufferUsageFlags    vk_usage  = 0;
    VkMemoryPropertyFlags mem_props = 0;

    switch (usage)
    {
        case BufferUsage::Vertex:
            vk_usage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            mem_props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            break;
        case BufferUsage::Index:
            vk_usage  = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            mem_props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            break;
        case BufferUsage::Uniform:
            vk_usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
            mem_props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            // Allocate enough room for UBO_MAX_SLOTS dynamic slots
            size_bytes = ubo_slot_alignment_ * UBO_MAX_SLOTS;
            break;
        case BufferUsage::Storage:
            vk_usage  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            mem_props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            break;
        case BufferUsage::Staging:
            vk_usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            mem_props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            break;
    }

    if (on_device)
    {
        vk_usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        mem_props = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }

    BufferMemory mem;
    mem.gpu_buffer =
        vk::GpuBuffer::create(ctx_.device, ctx_.physical_device, size_bytes, vk_usage, mem_props);
    mem.on_device = on_device;
    if (on_device)
        device_copy_bytes_ += size_bytes;

    // Allocate descriptor set for UBO or SSBO buffers
    if (usage == BufferUsage::Uniform)
    {
        mem.descriptor_set = allocate_descriptor_set(frame_desc_layout_, &mem.descriptor_pool);
        if (mem.descriptor_set != VK_NULL_HANDLE)
        {
            // Descriptor range = one aligned slot (dynamic offset selects the slot)
            update_ubo_descriptor(mem.descriptor_set, mem.gpu_buffer.buffer(), ubo_slot_alignment_);
        }
    }
    else if (usage == BufferUsage::Storage)
    {
        mem.descriptor_set = allocate_descriptor_set(series_desc_layout_, &mem.descriptor_pool);
        if (mem.descriptor_set != VK_NULL_HANDLE)
            update_ssbo_descriptor(mem.descriptor_set, mem.gpu_buffer.buffer(), size_bytes);
    }
    return mem;
}

void VulkanBackend::free_buffer_memory(BufferMemory& mem)
{
    // Free the descriptor set first (it references the buffer)
    free_descriptor_set(mem.descriptor_pool, mem.descriptor_set);
    mem.descriptor_set = VK_NULL_HANDLE;
    if (std::exchange(mem.on_device, false))
        device_copy_bytes_ -= mem.gpu_buffer.size();
    mem.gpu_buffer.destroy();
}

BufferHandle VulkanBackend::create_buffer(BufferUsage usage, size_t size_bytes)
{
    BufferEntry entry;
    try
    {
        static_cast<BufferMemory&>(entry) = create_buffer_memory(usage, size_bytes);
    }
    catch (const std::exception& e)
    {
        report_no_buffer_memory(size_bytes, e.what());
        return {};
    }
    entry.usage = usage;

    BufferHandle h;
    h.id = next_buffer_id_++;

    if ((usage == BufferUsage::Uniform || usage == BufferUsage::Storage)
        && entry.descriptor_set == VK_NULL_HANDLE)
    {
        SPECTRA_LOG_ERROR("vulkan",
                          "create_buffer: descriptor set allocation failed; buffer "
                              + std::to_string(h.id) + " cannot be bound");
    }

    buffers_.emplace(h.id, std::move(entry));
    return h;
}

void VulkanBackend::report_no_buffer_memory(VkDeviceSize size_bytes, const char* reason)
{
    // What failed is usually tried again for every frame.
    if (std::exchange(no_buffer_memory_logged_, true))
        return;
    SPECTRA_LOG_ERROR("vulkan",
                      "No GPU memory for a buffer of {} bytes ({}). What needs it is not drawn or "
                      "not updated. Further failures are not reported",
                      size_bytes,
                      reason);
}

void VulkanBackend::destroy_buffer(BufferHandle handle)
{
    auto it = buffers_.find(handle.id);
    if (it != buffers_.end())
    {
        // Defer both the VkBuffer destruction and descriptor set free.
        // The entry is stamped with the current frame counter and will only
        // be freed once a later submission has completed, guaranteeing
        // every in-flight command buffer has completed.
        // VUID-vkDestroyBuffer-buffer-00922 / VUID-vkFreeDescriptorSets-00309
        defer_free(std::move(it->second));
        buffers_.erase(it);
    }
}

void VulkanBackend::defer_free(BufferEntry&& entry)
{
    pending_buffer_bytes_ += bytes_of(entry);
    pending_buffer_frees_.push_back({std::move(entry), frame_counter_});
}

VkDeviceSize VulkanBackend::bytes_of(const BufferEntry& entry)
{
    VkDeviceSize bytes = entry.gpu_buffer.size();
    for (const BufferMemory& spare : entry.spares)
        bytes += spare.gpu_buffer.size();
    return bytes + (entry.device_copy ? entry.device_copy->gpu_buffer.size() : 0);
}

void VulkanBackend::flush_pending_buffer_frees(bool force_all)
{
    // An entry is freed only once a fence for a submission made after it was
    // queued has been observed signalled (see vk::deferred_free_is_safe).
    if (!pending_buffer_frees_.empty())
    {
        size_t write = 0;
        for (size_t read = 0; read < pending_buffer_frees_.size(); ++read)
        {
            auto& d = pending_buffer_frees_[read];
            if (force_all || vk::deferred_free_is_safe(d.frame_destroyed, completed_submit_))
            {
                // Destroy the buffer now; the slot may be overwritten later.
                pending_buffer_bytes_ -= bytes_of(d.entry);
                free_buffer_memory(d.entry);
                for (auto& spare : d.entry.spares)
                    free_buffer_memory(spare);
                if (d.entry.device_copy)
                    free_buffer_memory(*d.entry.device_copy);
            }
            else
            {
                // Keep this entry — not old enough yet
                if (write != read)
                    pending_buffer_frees_[write] = std::move(pending_buffer_frees_[read]);
                ++write;
            }
        }
        pending_buffer_frees_.resize(write);
    }

    if (!pending_upload_frees_.empty())
    {
        std::erase_if(
            pending_upload_frees_,
            [&](DeferredUploadFree& d)
            {
                if (!force_all && !vk::deferred_free_is_safe(d.frame_submitted, completed_submit_))
                    return false;
                vkFreeCommandBuffers(ctx_.device, command_pool_, 1, &d.cmd);
                d.staging.destroy();
                return true;
            });
    }

    if (!pending_texture_frees_.empty())
    {
        size_t write = 0;
        for (size_t read = 0; read < pending_texture_frees_.size(); ++read)
        {
            auto& d = pending_texture_frees_[read];
            if (force_all || vk::deferred_free_is_safe(d.frame_destroyed, completed_submit_))
            {
                destroy_texture_entry_now(d.entry);
            }
            else
            {
                if (write != read)
                    pending_texture_frees_[write] = pending_texture_frees_[read];
                ++write;
            }
        }
        pending_texture_frees_.resize(write);
    }

    std::erase_if(
        pending_pipeline_frees_,
        [&](const DeferredPipelineFree& d)
        {
            if (!force_all && !vk::deferred_free_is_safe(d.frame_destroyed, completed_submit_))
                return false;
            vkDestroyPipeline(ctx_.device, d.pipeline, nullptr);
            return true;
        });
}

void VulkanBackend::advance_deferred_deletion()
{
    // Progress is driven by successful GPU submissions in end_frame().
    // This call is kept as a lightweight periodic flush hook.
    flush_pending_buffer_frees();
}

void VulkanBackend::prepare_buffer_write(BufferEntry& entry, VkDeviceSize offset, VkDeviceSize size)
{
    const VkDeviceSize end = offset + size;
    drop_device_copy(entry);
    entry.unchanged_since = frame_counter_;
    if (entry.last_use > completed_submit_)
    {
        auto spare =
            std::find_if(entry.spares.begin(),
                         entry.spares.end(),
                         [&](const BufferMemory& m) { return m.last_use <= completed_submit_; });
        if (spare == entry.spares.end())
        {
            try
            {
                BufferMemory mem = create_buffer_memory(entry.usage, entry.gpu_buffer.size());
                mem.stale.add(0, entry.written);
                if (entry.descriptor_set == VK_NULL_HANDLE || mem.descriptor_set != VK_NULL_HANDLE)
                {
                    entry.spares.push_back(std::move(mem));
                    spare = entry.spares.end() - 1;
                }
            }
            catch (const std::exception& e)
            {
                report_no_buffer_memory(entry.gpu_buffer.size(), e.what());
            }
        }
        if (spare != entry.spares.end())
        {
            // Bring the spare up to date where this write does not.
            spare->stale.take_outside(
                offset,
                end,
                [&](VkDeviceSize from, VkDeviceSize to)
                {
                    spare->gpu_buffer.upload(
                        static_cast<const char*>(entry.gpu_buffer.mapped_data()) + from,
                        to - from,
                        from);
                });
            std::swap(static_cast<BufferMemory&>(entry), *spare);
        }
        else if (vkQueueWaitIdle(ctx_.graphics_queue) == VK_SUCCESS)
        {
            // Out of memory: at least let the submitted frames finish.  The write
            // still goes ahead when a draw of the frame being recorded uses this
            // memory: that draw is wrong for one frame, while a dropped write
            // would leave old data on screen until the next change, because the
            // caller takes it as uploaded.
            note_all_submissions_completed();
        }
    }
    for (auto& spare : entry.spares)
        spare.stale.add(offset, end);
    entry.written = std::max(entry.written, end);
}

void VulkanBackend::drop_device_copy(BufferEntry& entry)
{
    if (!entry.device_copy)
        return;
    // Freed like a destroyed buffer: frames may still read it.
    BufferEntry gone;
    static_cast<BufferMemory&>(gone) = std::move(*entry.device_copy);
    entry.device_copy.reset();
    defer_free(std::move(gone));
}

VulkanBackend::BufferMemory& VulkanBackend::memory_for_draw(BufferEntry& entry)
{
    entry.last_use = frame_counter_ + 1;   // the submission being recorded

    // Data that arrives a few times a second is not worth copying each time.
    constexpr uint64_t     UNCHANGED_FRAMES = 30;
    constexpr VkDeviceSize MIN_BYTES        = 64 * 1024;
    if (!entry.device_copy && entry.written >= MIN_BYTES
        && frame_counter_ - entry.unchanged_since >= UNCHANGED_FRAMES
        && device_copy_bytes_ + entry.written <= device_copy_budget_ && !copy_to_device(entry))
        entry.unchanged_since = frame_counter_;   // try again later
    return entry.device_copy ? *entry.device_copy : entry;
}

bool VulkanBackend::copy_to_device(BufferEntry& entry)
{
    BufferMemory copy;
    try
    {
        copy = create_buffer_memory(entry.usage, entry.written, true);
    }
    catch (const std::exception&)
    {
        return false;   // draws go on from host memory
    }
    VkCommandBuffer cmd  = VK_NULL_HANDLE;
    const auto      fail = [&]
    {
        if (cmd != VK_NULL_HANDLE)
            vkFreeCommandBuffers(ctx_.device, command_pool_, 1, &cmd);
        free_buffer_memory(copy);
        return false;
    };
    if (entry.descriptor_set != VK_NULL_HANDLE && copy.descriptor_set == VK_NULL_HANDLE)
        return fail();

    VkCommandBufferAllocateInfo cmd_alloc{};
    cmd_alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd_alloc.commandPool        = command_pool_;
    cmd_alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_alloc.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(ctx_.device, &cmd_alloc, &cmd) != VK_SUCCESS)
        return fail();

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    const VkBufferCopy region{0, 0, entry.written};
    vkCmdCopyBuffer(cmd, entry.gpu_buffer.buffer(), copy.gpu_buffer.buffer(), 1, &region);
    VkMemoryBarrier barrier{};
    barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask =
        VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                             | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0,
                         1,
                         &barrier,
                         0,
                         nullptr,
                         0,
                         nullptr);
    vkEndCommandBuffer(cmd);

    // Submitted ahead of the frame being recorded, which reads the copy; the
    // barrier orders the two on the queue.
    VkSubmitInfo submit{};
    submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers    = &cmd;
    const VkResult result     = vkQueueSubmit(ctx_.graphics_queue, 1, &submit, VK_NULL_HANDLE);
    if (result != VK_SUCCESS)
    {
        if (result == VK_ERROR_DEVICE_LOST)
            device_lost_ = true;
        return fail();
    }
    pending_upload_frees_.push_back({cmd, {}, frame_counter_});
    entry.device_copy = std::move(copy);
    // The writes that needed copies of the host memory are over.
    for (BufferMemory& spare : entry.spares)
    {
        BufferEntry gone;
        static_cast<BufferMemory&>(gone) = std::move(spare);
        defer_free(std::move(gone));
    }
    entry.spares.clear();
    return true;
}

void VulkanBackend::upload_buffer(BufferHandle handle,
                                  const void*  data,
                                  size_t       size_bytes,
                                  size_t       offset)
{
    auto it = buffers_.find(handle.id);
    if (it == buffers_.end())
        return;

    auto& entry = it->second;
    auto& buf   = entry.gpu_buffer;

    // For dynamic UBO buffers, write to the next aligned slot
    if (entry.usage == BufferUsage::Uniform)
    {
        auto slot_size = static_cast<uint32_t>(ubo_slot_alignment_);
        if (ubo_next_offset_ + slot_size > slot_size * UBO_MAX_SLOTS)
        {
            ubo_next_offset_ = 0;   // wrap around
        }

        // Never overwrite a slot that a recorded or in-flight command buffer
        // still reads.  The write belongs to the next submission.
        if (ubo_slot_submit_.size() != UBO_MAX_SLOTS)
            ubo_slot_submit_.assign(UBO_MAX_SLOTS, 0);
        const uint32_t slot_index     = ubo_next_offset_ / slot_size;
        const uint64_t pending_submit = frame_counter_ + 1;
        switch (vk::classify_ubo_slot_reuse(ubo_slot_submit_[slot_index],
                                            pending_submit,
                                            completed_submit_))
        {
            case vk::UboSlotReuse::Free:
                break;
            case vk::UboSlotReuse::WaitForGpu:
                // The ring lapped an in-flight frame: wait for the GPU first.
                if (vkQueueWaitIdle(ctx_.graphics_queue) == VK_SUCCESS)
                    note_all_submissions_completed();
                break;
            case vk::UboSlotReuse::FrameOverflow:
                if (!ubo_overflow_logged_)
                {
                    ubo_overflow_logged_ = true;
                    SPECTRA_LOG_ERROR("vulkan",
                                      "upload_buffer: more than " + std::to_string(UBO_MAX_SLOTS)
                                          + " uniform uploads in one frame; projections will be"
                                            " overwritten");
                }
                break;
        }
        ubo_slot_submit_[slot_index] = pending_submit;

        ubo_bound_offset_ = ubo_next_offset_;
        buf.upload(data,
                   static_cast<VkDeviceSize>(size_bytes),
                   static_cast<VkDeviceSize>(ubo_next_offset_));
        ubo_next_offset_ += slot_size;
        return;
    }

    prepare_buffer_write(entry, offset, size_bytes);

    // For host-visible buffers, direct upload
    try
    {
        buf.upload(data, static_cast<VkDeviceSize>(size_bytes), static_cast<VkDeviceSize>(offset));
    }
    catch (...)
    {
        // For device-local buffers, use staging
        vk::staging_upload(ctx_.device,
                           ctx_.physical_device,
                           command_pool_,
                           ctx_.graphics_queue,
                           buf.buffer(),
                           data,
                           static_cast<VkDeviceSize>(size_bytes),
                           static_cast<VkDeviceSize>(offset));
    }
}

// --- Texture, frame lifecycle, capture, and multi-window methods are in
// ---   vk_texture.cpp, vk_frame.cpp, vk_capture.cpp, vk_multi_window.cpp

// --- Private helpers ---

void VulkanBackend::create_command_pool()
{
    VkCommandPoolCreateInfo info{};
    info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = ctx_.queue_families.graphics.value();

    if (vkCreateCommandPool(ctx_.device, &info, nullptr, &command_pool_) != VK_SUCCESS)
    {
        throw std::runtime_error("Failed to create command pool");
    }
}

void VulkanBackend::create_command_buffers()
{
    create_command_buffers_for(*active_window_);
}

void VulkanBackend::create_sync_objects()
{
    if (!headless_)
        create_sync_objects_for(*active_window_);
}

void VulkanBackend::create_descriptor_pool()
{
    VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 64},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32},
    };

    VkDescriptorPoolCreateInfo info{};
    info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    info.maxSets       = 256;
    info.poolSizeCount = 3;
    info.pPoolSizes    = pool_sizes;

    if (vkCreateDescriptorPool(ctx_.device, &info, nullptr, &descriptor_pool_) != VK_SUCCESS)
    {
        throw std::runtime_error("Failed to create descriptor pool");
    }
}

VkDescriptorPool VulkanBackend::create_extra_descriptor_pool()
{
    // Overflow pool used once descriptor_pool_ is full.  (ImGui contexts use
    // private pools; see render/vulkan/imgui_descriptor_pool.hpp.)
    VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 64},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64},
    };

    VkDescriptorPoolCreateInfo info{};
    info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    info.maxSets       = 256;
    info.poolSizeCount = 3;
    info.pPoolSizes    = pool_sizes;

    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(ctx_.device, &info, nullptr, &pool) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    extra_descriptor_pools_.push_back(pool);
    SPECTRA_LOG_DEBUG("vulkan",
                      "Descriptor pool exhausted; created overflow pool #"
                          + std::to_string(extra_descriptor_pools_.size()));
    return pool;
}

VkDescriptorSet VulkanBackend::allocate_descriptor_set(VkDescriptorSetLayout layout,
                                                       VkDescriptorPool*     out_pool)
{
    if (out_pool)
        *out_pool = VK_NULL_HANDLE;
    if (descriptor_pool_ == VK_NULL_HANDLE || layout == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;

    auto try_alloc = [&](VkDescriptorPool pool) -> VkDescriptorSet
    {
        VkDescriptorSetAllocateInfo alloc_info{};
        alloc_info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc_info.descriptorPool     = pool;
        alloc_info.descriptorSetCount = 1;
        alloc_info.pSetLayouts        = &layout;

        VkDescriptorSet set = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets(ctx_.device, &alloc_info, &set) != VK_SUCCESS)
            return VK_NULL_HANDLE;
        if (out_pool)
            *out_pool = pool;
        return set;
    };

    if (VkDescriptorSet set = try_alloc(descriptor_pool_); set != VK_NULL_HANDLE)
        return set;
    for (auto pool : extra_descriptor_pools_)
    {
        if (VkDescriptorSet set = try_alloc(pool); set != VK_NULL_HANDLE)
            return set;
    }

    VkDescriptorPool pool = create_extra_descriptor_pool();
    if (pool != VK_NULL_HANDLE)
    {
        if (VkDescriptorSet set = try_alloc(pool); set != VK_NULL_HANDLE)
            return set;
    }

    SPECTRA_LOG_ERROR("vulkan", "allocate_descriptor_set: all descriptor pools exhausted");
    return VK_NULL_HANDLE;
}

void VulkanBackend::free_descriptor_set(VkDescriptorPool pool, VkDescriptorSet set)
{
    if (set == VK_NULL_HANDLE || ctx_.device == VK_NULL_HANDLE)
        return;
    if (pool == VK_NULL_HANDLE)
        pool = descriptor_pool_;   // entries created before pool tracking
    if (pool == VK_NULL_HANDLE)
        return;
    vkFreeDescriptorSets(ctx_.device, pool, 1, &set);
}

void VulkanBackend::destroy_sync_objects_for(WindowContext& wctx)
{
    for (auto sem : wctx.image_available_semaphores)
        if (sem != VK_NULL_HANDLE)
            vkDestroySemaphore(ctx_.device, sem, nullptr);
    for (auto sem : wctx.render_finished_semaphores)
        if (sem != VK_NULL_HANDLE)
            vkDestroySemaphore(ctx_.device, sem, nullptr);
    for (auto fence : wctx.in_flight_fences)
        if (fence != VK_NULL_HANDLE)
            vkDestroyFence(ctx_.device, fence, nullptr);
    wctx.image_available_semaphores.clear();
    wctx.render_finished_semaphores.clear();
    wctx.in_flight_fences.clear();
    wctx.fence_submit_index.clear();
}

void VulkanBackend::release_swapchain_keep_render_pass(WindowContext& wctx)
{
    VkRenderPass rp = wctx.swapchain.render_pass;
    vk::destroy_swapchain(ctx_.device, wctx.swapchain, /*skip_render_pass=*/true);
    wctx.swapchain.images.clear();
    wctx.swapchain.render_pass = rp;
}

void VulkanBackend::free_retired_swapchains(WindowContext& wctx, bool idle)
{
    std::erase_if(wctx.retired_swapchains,
                  [&](WindowContext::RetiredSwapchain& old)
                  {
                      if (!idle && !vk::deferred_free_is_safe(old.retired_at, completed_submit_))
                          return false;
                      vk::destroy_swapchain(ctx_.device, old.swapchain, /*skip_render_pass=*/true);
                      for (auto sem : old.render_finished_semaphores)
                          vkDestroySemaphore(ctx_.device, sem, nullptr);
                      return true;
                  });
}

void VulkanBackend::replace_fence_signaled(WindowContext& wctx, uint32_t slot)
{
    if (slot >= wctx.in_flight_fences.size())
        return;
    if (wctx.in_flight_fences[slot] != VK_NULL_HANDLE)
        vkDestroyFence(ctx_.device, wctx.in_flight_fences[slot], nullptr);
    wctx.in_flight_fences[slot] = VK_NULL_HANDLE;

    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateFence(ctx_.device, &fence_info, nullptr, &wctx.in_flight_fences[slot])
        != VK_SUCCESS)
    {
        wctx.in_flight_fences[slot] = VK_NULL_HANDLE;
        // begin_frame refuses to run with a missing fence; force a rebuild.
        destroy_sync_objects_for(wctx);
        wctx.swapchain_invalidated = true;
        wctx.swapchain_dirty       = true;
    }
}

void VulkanBackend::consume_unused_acquire(WindowContext& wctx)
{
    const uint32_t slot = wctx.current_flight_frame;
    if (slot >= wctx.in_flight_fences.size() || slot >= wctx.image_available_semaphores.size())
        return;

    VkFence fence = wctx.in_flight_fences[slot];
    vkResetFences(ctx_.device, 1, &fence);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo         submit{};
    submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores    = &wctx.image_available_semaphores[slot];
    submit.pWaitDstStageMask  = &wait_stage;

    VkResult r = vkQueueSubmit(ctx_.graphics_queue, 1, &submit, fence);
    if (r == VK_SUCCESS)
        return;   // the fence wait before the slot's next use covers the semaphore
    if (r == VK_ERROR_DEVICE_LOST)
    {
        device_lost_ = true;
        SPECTRA_LOG_ERROR("vulkan", "consume_unused_acquire: device lost");
        return;
    }

    // Could not consume the signal: replace the (now unsignalled) fence and
    // the semaphore with fresh objects so neither is reused in a bad state.
    replace_fence_signaled(wctx, slot);
    if (slot < wctx.image_available_semaphores.size())
    {
        vkDestroySemaphore(ctx_.device, wctx.image_available_semaphores[slot], nullptr);
        wctx.image_available_semaphores[slot] = VK_NULL_HANDLE;
        VkSemaphoreCreateInfo sem_info{};
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(ctx_.device,
                              &sem_info,
                              nullptr,
                              &wctx.image_available_semaphores[slot])
            != VK_SUCCESS)
        {
            destroy_sync_objects_for(wctx);
            wctx.swapchain_invalidated = true;
            wctx.swapchain_dirty       = true;
        }
    }
}

void VulkanBackend::give_up_acquired_image(WindowContext& wctx)
{
    if (std::exchange(wctx.image_acquired, false) && !device_lost_)
        consume_unused_acquire(wctx);
}

void VulkanBackend::note_fence_completed(const WindowContext& wctx, uint32_t slot)
{
    if (slot < wctx.fence_submit_index.size())
        completed_submit_ = std::max(completed_submit_, wctx.fence_submit_index[slot]);
}

void VulkanBackend::update_ubo_descriptor(VkDescriptorSet set,
                                          VkBuffer        buffer,
                                          VkDeviceSize    size) const
{
    VkDescriptorBufferInfo buf_info{};
    buf_info.buffer = buffer;
    buf_info.offset = 0;
    buf_info.range  = size;

    VkWriteDescriptorSet write{};
    write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet          = set;
    write.dstBinding      = 0;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    write.pBufferInfo     = &buf_info;

    vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
}

void VulkanBackend::update_ssbo_descriptor(VkDescriptorSet set,
                                           VkBuffer        buffer,
                                           VkDeviceSize    size) const
{
    VkDescriptorBufferInfo buf_info{};
    buf_info.buffer = buffer;
    buf_info.offset = 0;
    buf_info.range  = size;

    VkWriteDescriptorSet write{};
    write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet          = set;
    write.dstBinding      = 0;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo     = &buf_info;

    vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
}

}   // namespace spectra
