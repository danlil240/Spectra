#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <vulkan/vulkan.h>

namespace spectra::vk
{

class GpuBuffer
{
   public:
    GpuBuffer() = default;
    ~GpuBuffer();

    GpuBuffer(const GpuBuffer&)            = delete;
    GpuBuffer& operator=(const GpuBuffer&) = delete;
    GpuBuffer(GpuBuffer&& other) noexcept;
    GpuBuffer& operator=(GpuBuffer&& other) noexcept;

    static GpuBuffer create(VkDevice              device,
                            VkPhysicalDevice      physical_device,
                            VkDeviceSize          size,
                            VkBufferUsageFlags    usage,
                            VkMemoryPropertyFlags memory_properties);

    void upload(const void* data, VkDeviceSize size, VkDeviceSize offset = 0);
    void destroy();

    void read(void* dst, VkDeviceSize size, VkDeviceSize offset = 0) const;

    VkBuffer     buffer() const { return buffer_; }
    VkDeviceSize size() const { return size_; }
    bool         valid() const { return buffer_ != VK_NULL_HANDLE; }
    void*        mapped_data() const { return mapped_; }

   private:
    VkDevice       device_ = VK_NULL_HANDLE;
    VkBuffer       buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkDeviceSize   size_   = 0;
    void*          mapped_ = nullptr;
};

// Staging upload helper: create a staging buffer, copy data, submit transfer
void staging_upload(VkDevice         device,
                    VkPhysicalDevice physical_device,
                    VkCommandPool    command_pool,
                    VkQueue          queue,
                    VkBuffer         dst_buffer,
                    const void*      data,
                    VkDeviceSize     size,
                    VkDeviceSize     dst_offset = 0);

}   // namespace spectra::vk
