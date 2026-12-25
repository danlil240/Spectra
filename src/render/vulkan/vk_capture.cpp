// vk_capture.cpp — Framebuffer readback and capture operations.
// Split from vk_backend.cpp for focused module ownership.

#include "vk_backend.hpp"

#include <spectra/logger.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>
#include <vector>

#include "vk_frame_utils.hpp"

namespace spectra
{

namespace
{
// A buffer for the CPU to read.  From memory that is not cached that takes tens
// of milliseconds for a window.
vk::GpuBuffer create_readback_buffer(const vk::DeviceContext& ctx, VkDeviceSize size)
{
    constexpr VkMemoryPropertyFlags MAPPED =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const auto create = [&](VkMemoryPropertyFlags properties)
    {
        return vk::GpuBuffer::create(ctx.device,
                                     ctx.physical_device,
                                     size,
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     properties);
    };
    try
    {
        return create(MAPPED | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
    catch (const std::exception&)
    {
        return create(MAPPED);
    }
}
}   // namespace

bool VulkanBackend::readback_framebuffer(uint8_t* out_rgba, uint32_t width, uint32_t height)
{
    // Determine source image and its current layout
    VkImage       src_image  = VK_NULL_HANDLE;
    VkImageLayout src_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (!out_rgba || device_lost_ || !active_window_)
        return false;

    // The caller's buffer is laid out as requested_w x requested_h.  The copy
    // may be clamped to a smaller surface below; rows are then re-strided to
    // the caller's width and the remainder zero-filled.
    const uint32_t requested_w = width;
    const uint32_t requested_h = height;

    if (headless_)
    {
        src_image  = offscreen_.color_image;
        src_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        // Clamp to actual offscreen extent to prevent out-of-bounds copy
        if (width > offscreen_.extent.width)
            width = offscreen_.extent.width;
        if (height > offscreen_.extent.height)
            height = offscreen_.extent.height;
    }
    else
    {
        if (active_window_->swapchain.images.empty())
            return false;
        // Use last_presented_image_idx — current_image_index may already point
        // to the next acquired (unrendered) image when called between frames
        // (e.g. from automation poll() inside app.step()).
        src_image  = active_window_->swapchain.images[active_window_->last_presented_image_idx];
        src_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        // Clamp to actual swapchain extent to prevent out-of-bounds copy
        // (caller may pass stale dimensions from before a resize)
        if (width > active_window_->swapchain.extent.width)
            width = active_window_->swapchain.extent.width;
        if (height > active_window_->swapchain.extent.height)
            height = active_window_->swapchain.extent.height;
    }

    if (width == 0 || height == 0)
        return false;

    if (src_image == VK_NULL_HANDLE)
        return false;

    vkQueueWaitIdle(ctx_.graphics_queue);

    VkDeviceSize buffer_size = static_cast<VkDeviceSize>(width) * height * 4;

    // Reuse persistent staging buffer when possible (headless path).
    // This avoids alloc+free every frame which is the main readback bottleneck.
    VkBuffer staging_buf  = VK_NULL_HANDLE;
    void*    mapped_ptr   = nullptr;
    bool     owns_staging = false;

    if (headless_ && offscreen_.readback_buffer != VK_NULL_HANDLE
        && offscreen_.readback_capacity >= buffer_size)
    {
        // Reuse existing persistent staging buffer
        staging_buf = offscreen_.readback_buffer;
        mapped_ptr  = offscreen_.readback_mapped_ptr;
    }
    else if (headless_)
    {
        // Grow persistent staging buffer
        auto release_readback = [this]()
        {
            if (offscreen_.readback_mapped_ptr != nullptr)
                vkUnmapMemory(ctx_.device, offscreen_.readback_memory);
            if (offscreen_.readback_buffer != VK_NULL_HANDLE)
                vkDestroyBuffer(ctx_.device, offscreen_.readback_buffer, nullptr);
            if (offscreen_.readback_memory != VK_NULL_HANDLE)
                vkFreeMemory(ctx_.device, offscreen_.readback_memory, nullptr);
            offscreen_.readback_buffer     = VK_NULL_HANDLE;
            offscreen_.readback_memory     = VK_NULL_HANDLE;
            offscreen_.readback_mapped_ptr = nullptr;
            offscreen_.readback_capacity   = 0;
        };
        release_readback();

        VkBufferCreateInfo buf_ci{};
        buf_ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buf_ci.size  = buffer_size;
        buf_ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(ctx_.device, &buf_ci, nullptr, &offscreen_.readback_buffer)
            != VK_SUCCESS)
        {
            offscreen_.readback_buffer = VK_NULL_HANDLE;
            SPECTRA_LOG_ERROR("vulkan", "readback_framebuffer: failed to create staging buffer");
            return false;
        }

        VkMemoryRequirements mem_req;
        vkGetBufferMemoryRequirements(ctx_.device, offscreen_.readback_buffer, &mem_req);

        VkPhysicalDeviceMemoryProperties mem_props;
        vkGetPhysicalDeviceMemoryProperties(ctx_.physical_device, &mem_props);
        // The CPU reads every byte of this buffer each frame, so prefer
        // HOST_CACHED memory: uncached host-visible memory (the first match
        // on NVIDIA/AMD) makes CPU reads an order of magnitude slower.
        auto find_type = [&](VkMemoryPropertyFlags want) -> uint32_t
        {
            for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i)
            {
                if ((mem_req.memoryTypeBits & (1u << i))
                    && (mem_props.memoryTypes[i].propertyFlags & want) == want)
                    return i;
            }
            return UINT32_MAX;
        };
        constexpr VkMemoryPropertyFlags VISIBLE  = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        constexpr VkMemoryPropertyFlags CACHED   = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        constexpr VkMemoryPropertyFlags COHERENT = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t                        mem_type = find_type(VISIBLE | CACHED | COHERENT);
        if (mem_type == UINT32_MAX)
            mem_type = find_type(VISIBLE | CACHED);
        if (mem_type == UINT32_MAX)
            mem_type = find_type(VISIBLE | COHERENT);

        if (mem_type == UINT32_MAX)
        {
            release_readback();
            SPECTRA_LOG_ERROR("vulkan", "readback_framebuffer: no host-visible memory type");
            return false;
        }

        VkMemoryAllocateInfo alloc{};
        alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize  = mem_req.size;
        alloc.memoryTypeIndex = mem_type;
        if (vkAllocateMemory(ctx_.device, &alloc, nullptr, &offscreen_.readback_memory)
            != VK_SUCCESS)
        {
            offscreen_.readback_memory = VK_NULL_HANDLE;
            release_readback();
            SPECTRA_LOG_ERROR("vulkan", "readback_framebuffer: staging allocation failed");
            return false;
        }
        if (vkBindBufferMemory(ctx_.device,
                               offscreen_.readback_buffer,
                               offscreen_.readback_memory,
                               0)
                != VK_SUCCESS
            || vkMapMemory(ctx_.device,
                           offscreen_.readback_memory,
                           0,
                           buffer_size,
                           0,
                           &offscreen_.readback_mapped_ptr)
                   != VK_SUCCESS
            || offscreen_.readback_mapped_ptr == nullptr)
        {
            offscreen_.readback_mapped_ptr = nullptr;
            release_readback();
            SPECTRA_LOG_ERROR("vulkan", "readback_framebuffer: staging bind/map failed");
            return false;
        }

        offscreen_.readback_capacity = buffer_size;
        offscreen_.readback_coherent =
            (mem_props.memoryTypes[mem_type].propertyFlags & COHERENT) != 0;
        staging_buf = offscreen_.readback_buffer;
        mapped_ptr  = offscreen_.readback_mapped_ptr;
    }
    else
    {
        // Non-headless: use temporary GpuBuffer (rare path — screenshot only)
        owns_staging = true;
    }

    VkBuffer      copy_dst = staging_buf;
    vk::GpuBuffer temp_staging;
    if (owns_staging)
    {
        try
        {
            temp_staging = create_readback_buffer(ctx_, buffer_size);
        }
        catch (const std::exception& e)
        {
            report_no_buffer_memory(buffer_size, e.what());
            return false;
        }
        copy_dst = temp_staging.buffer();
    }

    // Record copy command
    VkCommandBuffer cmd = begin_capture_commands();
    if (cmd == VK_NULL_HANDLE)
        return false;

    // Transition source image to TRANSFER_SRC_OPTIMAL if needed
    if (src_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout                       = src_layout;
        barrier.newLayout                       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.image                           = src_image;
        barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel   = 0;
        barrier.subresourceRange.levelCount     = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount     = 1;
        barrier.srcAccessMask                   = VK_ACCESS_MEMORY_READ_BIT;
        barrier.dstAccessMask                   = VK_ACCESS_TRANSFER_READ_BIT;

        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &barrier);
    }

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent                 = {width, height, 1};

    vkCmdCopyImageToBuffer(cmd,
                           src_image,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           copy_dst,
                           1,
                           &region);

    // Make the copy visible to host reads of the mapped staging buffer.
    VkBufferMemoryBarrier host_barrier{};
    host_barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host_barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_barrier.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
    host_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_barrier.buffer              = copy_dst;
    host_barrier.offset              = 0;
    host_barrier.size                = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0,
                         0,
                         nullptr,
                         1,
                         &host_barrier,
                         0,
                         nullptr);

    // Transition back to original layout if we changed it
    if (src_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout                       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout                       = src_layout;
        barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.image                           = src_image;
        barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel   = 0;
        barrier.subresourceRange.levelCount     = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount     = 1;
        barrier.srcAccessMask                   = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask                   = VK_ACCESS_MEMORY_READ_BIT;

        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &barrier);
    }

    if (!finish_capture_commands(cmd))
        return false;

    // BGRA swapchain formats are swizzled to RGBA for PNG export; RGBA
    // formats (and the RGBA offscreen target) are copied as-is.
    const VkFormat fmt =
        headless_ ? VK_FORMAT_R8G8B8A8_UNORM : active_window_->swapchain.image_format;
    const bool swap_rb = fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB;
    const bool clamped = width != requested_w || height != requested_h;

    // Read back from staging buffer
    if (owns_staging)
    {
        if (clamped)
        {
            std::vector<uint8_t> tight(static_cast<size_t>(buffer_size));
            temp_staging.read(tight.data(), buffer_size);
            vk::copy_readback_rows(out_rgba,
                                   requested_w,
                                   requested_h,
                                   tight.data(),
                                   width,
                                   height,
                                   swap_rb);
        }
        else
        {
            temp_staging.read(out_rgba, buffer_size);
            vk::copy_readback_rows(out_rgba, width, height, out_rgba, width, height, swap_rb);
        }
        temp_staging.destroy();
    }
    else
    {
        if (!offscreen_.readback_coherent)
        {
            VkMappedMemoryRange range{};
            range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = offscreen_.readback_memory;
            range.offset = 0;
            range.size   = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(ctx_.device, 1, &range);
        }
        // Persistent buffer is already mapped — copy rows with the caller's stride
        vk::copy_readback_rows(out_rgba,
                               requested_w,
                               requested_h,
                               static_cast<const uint8_t*>(mapped_ptr),
                               width,
                               height,
                               swap_rb);
    }

    return true;
}

bool VulkanBackend::record_window_copy()
{
    WindowContext& w = *active_window_;
    if (w.copy_frames_until == std::chrono::steady_clock::time_point{})
        return false;
    if (std::chrono::steady_clock::now() > w.copy_frames_until)
    {
        for (auto& copy : w.frame_copies)
            pending_upload_frees_.push_back(
                {VK_NULL_HANDLE, std::move(copy.buffer), frame_counter_});
        w.frame_copies.clear();
        w.copy_frames_until = {};
        return false;
    }

    // The frame before in this slot has completed (acquire_frame).
    if (w.frame_copies.size() <= w.current_flight_frame)
        w.frame_copies.resize(w.current_flight_frame + size_t{1});
    WindowContext::FrameCopy& copy = w.frame_copies[w.current_flight_frame];
    copy.submit                    = 0;
    copy.extent                    = w.swapchain.extent;
    const VkDeviceSize size        = VkDeviceSize{copy.extent.width} * copy.extent.height * 4;
    if (!copy.buffer.valid() || copy.buffer.size() < size)
    {
        copy.buffer.destroy();
        try
        {
            copy.buffer = create_readback_buffer(ctx_, size);
        }
        catch (const std::exception& e)
        {
            report_no_buffer_memory(size, e.what());
            return false;
        }
    }

    VkImageMemoryBarrier image{};
    image.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    image.oldLayout                   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    image.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    image.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    image.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    image.image                       = w.swapchain.images[w.current_image_index];
    image.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    image.subresourceRange.levelCount = 1;
    image.subresourceRange.layerCount = 1;
    image.srcAccessMask               = VK_ACCESS_MEMORY_WRITE_BIT;
    image.dstAccessMask               = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(w.current_cmd,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0,
                         0,
                         nullptr,
                         0,
                         nullptr,
                         1,
                         &image);

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent                 = {copy.extent.width, copy.extent.height, 1};
    vkCmdCopyImageToBuffer(w.current_cmd,
                           image.image,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           copy.buffer.buffer(),
                           1,
                           &region);

    VkBufferMemoryBarrier host{};
    host.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask       = VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer              = copy.buffer.buffer();
    host.size                = VK_WHOLE_SIZE;
    std::swap(image.oldLayout, image.newLayout);
    image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    image.dstAccessMask = 0;
    vkCmdPipelineBarrier(w.current_cmd,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0,
                         0,
                         nullptr,
                         1,
                         &host,
                         1,
                         &image);
    return true;
}

bool VulkanBackend::read_window_copy(uint8_t* out_rgba, uint32_t width, uint32_t height)
{
    if (headless_)
        return readback_framebuffer(out_rgba, width, height);
    if (!out_rgba || device_lost_ || !active_window_)
        return false;
    WindowContext& w    = *active_window_;
    w.copy_frames_until = std::chrono::steady_clock::now() + std::chrono::seconds(2);

    const auto newest =
        std::ranges::max_element(w.frame_copies, {}, &WindowContext::FrameCopy::submit);
    if (newest == w.frame_copies.end() || newest->submit == 0)
        return false;
    if (newest->submit > completed_submit_)
    {
        const auto slot = static_cast<uint32_t>(newest - w.frame_copies.begin());
        if (slot >= w.in_flight_fences.size()
            || vkWaitForFences(ctx_.device, 1, &w.in_flight_fences[slot], VK_TRUE, 1'000'000'000)
                   != VK_SUCCESS)
            return false;
        note_fence_completed(w, slot);
    }
    const VkFormat format = w.swapchain.image_format;
    vk::copy_readback_rows(out_rgba,
                           width,
                           height,
                           static_cast<const uint8_t*>(newest->buffer.mapped_data()),
                           newest->extent.width,
                           newest->extent.height,
                           format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB);
    return true;
}

VkCommandBuffer VulkanBackend::begin_capture_commands()
{
    VkCommandBufferAllocateInfo alloc_info{};
    alloc_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.commandPool        = command_pool_;
    alloc_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkResult        r   = vkAllocateCommandBuffers(ctx_.device, &alloc_info, &cmd);
    if (r == VK_SUCCESS)
    {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r           = vkBeginCommandBuffer(cmd, &begin);
        if (r == VK_SUCCESS)
            return cmd;
        vkFreeCommandBuffers(ctx_.device, command_pool_, 1, &cmd);
    }
    SPECTRA_LOG_ERROR("vulkan",
                      "The image cannot be read back: no command buffer (VkResult {})",
                      static_cast<int>(r));
    return VK_NULL_HANDLE;
}

bool VulkanBackend::finish_capture_commands(VkCommandBuffer cmd)
{
    bool     submitted = false;
    VkResult r         = vkEndCommandBuffer(cmd);
    if (r == VK_SUCCESS)
    {
        VkSubmitInfo submit{};
        submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers    = &cmd;
        r                         = vkQueueSubmit(ctx_.graphics_queue, 1, &submit, VK_NULL_HANDLE);
        submitted                 = r == VK_SUCCESS;
        if (submitted)
            r = vkQueueWaitIdle(ctx_.graphics_queue);
    }
    if (r == VK_ERROR_DEVICE_LOST)
        device_lost_ = true;
    if (r != VK_SUCCESS)
        SPECTRA_LOG_ERROR("vulkan",
                          "The image cannot be read back: the GPU copy failed (VkResult {})",
                          static_cast<int>(r));
    // Still running when only the wait failed: left to its pool then.
    if (!submitted || r == VK_SUCCESS || device_lost_)
        vkFreeCommandBuffers(ctx_.device, command_pool_, 1, &cmd);
    return r == VK_SUCCESS;
}

void VulkanBackend::request_framebuffer_capture(uint8_t*       out_rgba,
                                                uint32_t       width,
                                                uint32_t       height,
                                                WindowContext* target_window)
{
    cancel_pending_capture();
    pending_capture_.buffer        = out_rgba;
    pending_capture_.width         = width;
    pending_capture_.height        = height;
    pending_capture_.target_window = target_window;
}

void VulkanBackend::request_surface_capture(WindowContext* target_window)
{
    cancel_pending_capture();
    pending_capture_.fit_surface   = true;
    pending_capture_.target_window = target_window;
}

bool VulkanBackend::take_surface_capture(std::vector<uint8_t>& out_rgba,
                                         uint32_t&             width,
                                         uint32_t&             height)
{
    if (!pending_capture_.surface_done)
        return false;
    out_rgba = std::move(pending_capture_.surface_pixels);
    width    = pending_capture_.surface_width;
    height   = pending_capture_.surface_height;
    pending_capture_.surface_pixels.clear();
    pending_capture_.surface_done   = false;
    pending_capture_.surface_width  = 0;
    pending_capture_.surface_height = 0;
    return true;
}

void VulkanBackend::cancel_pending_capture()
{
    pending_capture_.buffer        = nullptr;
    pending_capture_.width         = 0;
    pending_capture_.height        = 0;
    pending_capture_.done          = false;
    pending_capture_.target_window = nullptr;
    pending_capture_.fit_surface   = false;
    pending_capture_.surface_done  = false;
    pending_capture_.surface_pixels.clear();
    pending_capture_.surface_width  = 0;
    pending_capture_.surface_height = 0;
}

bool VulkanBackend::do_capture_before_present()
{
    if (!has_pending_capture())
        return false;
    if (device_lost_)
    {
        cancel_pending_capture();
        return false;
    }

    // If a target window is specified, only capture when active_window_ matches
    if (pending_capture_.target_window && active_window_ != pending_capture_.target_window)
        return false;

    const bool fit_surface = pending_capture_.fit_surface;
    uint32_t   width       = pending_capture_.width;
    uint32_t   height      = pending_capture_.height;
    if (fit_surface)
    {
        // Resolve the size now, from the image this frame actually rendered.
        const VkExtent2D extent = headless_ ? offscreen_.extent : active_window_->swapchain.extent;
        width                   = extent.width;
        height                  = extent.height;
    }
    // The capture buffer is laid out as requested; a clamped copy is re-strided.
    const uint32_t requested_w = width;
    const uint32_t requested_h = height;

    VkImage       src_image  = VK_NULL_HANDLE;
    VkImageLayout src_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (headless_)
    {
        src_image  = offscreen_.color_image;
        src_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        if (width > offscreen_.extent.width)
            width = offscreen_.extent.width;
        if (height > offscreen_.extent.height)
            height = offscreen_.extent.height;
    }
    else
    {
        if (active_window_->swapchain.images.empty())
        {
            cancel_pending_capture();
            return false;
        }
        src_image  = active_window_->swapchain.images[active_window_->current_image_index];
        src_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        if (width > active_window_->swapchain.extent.width)
            width = active_window_->swapchain.extent.width;
        if (height > active_window_->swapchain.extent.height)
            height = active_window_->swapchain.extent.height;
    }

    if (width == 0 || height == 0 || src_image == VK_NULL_HANDLE)
    {
        cancel_pending_capture();
        return false;
    }

    if (fit_surface)
    {
        pending_capture_.surface_pixels.resize(static_cast<size_t>(width) * height * 4);
        pending_capture_.buffer = pending_capture_.surface_pixels.data();
    }

    // Wait for rendering to complete before reading back
    vkQueueWaitIdle(ctx_.graphics_queue);

    VkDeviceSize  buffer_size = static_cast<VkDeviceSize>(width) * height * 4;
    vk::GpuBuffer staging;
    try
    {
        staging = create_readback_buffer(ctx_, buffer_size);
    }
    catch (const std::exception& e)
    {
        report_no_buffer_memory(buffer_size, e.what());
        cancel_pending_capture();
        return false;
    }

    VkCommandBuffer cmd = begin_capture_commands();
    if (cmd == VK_NULL_HANDLE)
    {
        cancel_pending_capture();
        return false;
    }

    if (src_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout                       = src_layout;
        barrier.newLayout                       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.image                           = src_image;
        barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel   = 0;
        barrier.subresourceRange.levelCount     = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount     = 1;
        barrier.srcAccessMask                   = VK_ACCESS_MEMORY_READ_BIT;
        barrier.dstAccessMask                   = VK_ACCESS_TRANSFER_READ_BIT;

        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &barrier);
    }

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent                 = {width, height, 1};

    vkCmdCopyImageToBuffer(cmd,
                           src_image,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           staging.buffer(),
                           1,
                           &region);

    if (src_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout                       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout                       = src_layout;
        barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        barrier.image                           = src_image;
        barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel   = 0;
        barrier.subresourceRange.levelCount     = 1;
        barrier.subresourceRange.baseArrayLayer = 0;
        barrier.subresourceRange.layerCount     = 1;
        barrier.srcAccessMask                   = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask                   = VK_ACCESS_MEMORY_READ_BIT;

        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             1,
                             &barrier);
    }

    if (!finish_capture_commands(cmd))
    {
        cancel_pending_capture();
        return false;
    }

    // Swizzle BGRA → RGBA if needed
    VkFormat   fmt = headless_ ? VK_FORMAT_R8G8B8A8_UNORM : active_window_->swapchain.image_format;
    const bool swap_rb = fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB;

    if (width != requested_w || height != requested_h)
    {
        std::vector<uint8_t> tight(static_cast<size_t>(buffer_size));
        staging.read(tight.data(), buffer_size);
        vk::copy_readback_rows(pending_capture_.buffer,
                               requested_w,
                               requested_h,
                               tight.data(),
                               width,
                               height,
                               swap_rb);
    }
    else
    {
        staging.read(pending_capture_.buffer, buffer_size);
        vk::copy_readback_rows(pending_capture_.buffer,
                               width,
                               height,
                               pending_capture_.buffer,
                               width,
                               height,
                               swap_rb);
    }

    staging.destroy();

    pending_capture_.done   = true;
    pending_capture_.buffer = nullptr;
    if (fit_surface)
    {
        pending_capture_.fit_surface    = false;
        pending_capture_.surface_done   = true;
        pending_capture_.surface_width  = width;
        pending_capture_.surface_height = height;
    }
    pending_capture_.target_window = nullptr;
    return true;
}

}   // namespace spectra
