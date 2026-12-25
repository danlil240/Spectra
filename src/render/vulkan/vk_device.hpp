#pragma once

#include <cstdint>
#include <optional>
#include <vector>
#include <vulkan/vulkan.h>

namespace spectra::platform
{
class SurfaceHost;
}

namespace spectra::vk
{

struct QueueFamilyIndices
{
    std::optional<uint32_t> graphics;
    std::optional<uint32_t> present;
    std::optional<uint32_t> transfer;

    bool is_complete() const { return graphics.has_value(); }
    bool has_present() const { return present.has_value(); }
};

struct DeviceContext
{
    VkInstance               instance        = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT debug_messenger = VK_NULL_HANDLE;
    VkPhysicalDevice         physical_device = VK_NULL_HANDLE;
    VkDevice                 device          = VK_NULL_HANDLE;
    VkQueue                  graphics_queue  = VK_NULL_HANDLE;
    VkQueue                  present_queue   = VK_NULL_HANDLE;
    VkQueue                  spare_queue     = VK_NULL_HANDLE;   // a second graphics queue
    QueueFamilyIndices       queue_families;

    VkPhysicalDeviceProperties       properties{};
    VkPhysicalDeviceMemoryProperties memory_properties{};

    // True when the wideLines feature was enabled on the logical device.
    bool wide_lines_enabled = false;
};

// Instance creation.  Give the instance back with release_instance().
VkInstance create_instance(bool                         enable_validation,
                           bool                         headless     = false,
                           const platform::SurfaceHost* surface_host = nullptr);

// Destroys the instance, but for the first one of the process, which it keeps for the rest of
// the process.  The Vulkan loader unloads the drivers with the last instance, and NVIDIA's can
// be loaded only about 26 times: its libnvidia-tls needs static TLS, which glibc does not reuse.
void release_instance(VkInstance instance);

// Debug messenger
VkDebugUtilsMessengerEXT create_debug_messenger(VkInstance instance);
void destroy_debug_messenger(VkInstance instance, VkDebugUtilsMessengerEXT messenger);

// Physical device selection
VkPhysicalDevice pick_physical_device(VkInstance instance, VkSurfaceKHR surface = VK_NULL_HANDLE);

// Queue family discovery
QueueFamilyIndices find_queue_families(VkPhysicalDevice device,
                                       VkSurfaceKHR     surface = VK_NULL_HANDLE);

// Logical device creation
// Has a second graphics queue where the device offers one (graphics_queue_count).
VkDevice create_logical_device(VkPhysicalDevice physical_device, const QueueFamilyIndices& indices);

// Graphics queues that create_logical_device() asks for: 1 or 2.
uint32_t graphics_queue_count(VkPhysicalDevice physical_device, const QueueFamilyIndices& indices);

// Validation layer support check
bool check_validation_layer_support();

// Required device extensions
std::vector<const char*> get_required_device_extensions(VkPhysicalDevice physical_device,
                                                        bool             need_swapchain);

}   // namespace spectra::vk
