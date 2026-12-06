// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
// MAGE v1 - headless Vulkan 1.2+ compute context with hardware ray tracing
// (VK_KHR_acceleration_structure + VK_KHR_ray_query). Engine-internal: not exported.

#include <volk.h>
#include <vk_mem_alloc.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mage::vk {

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
};

struct AccelerationStructure {
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    Buffer storage;
    VkDeviceAddress address = 0;
};

enum class MemoryKind { GpuOnly, Upload, Readback };

// How the shared device is created. The default (RayTracing::Required, no graphics) is the headless
// path tracer device; the raster renderer asks for graphics (+ optional swapchain) and treats ray queries
// as optional so it also runs on GPUs / drivers without them (AMD pre-RDNA2, Intel, MoltenVK).
enum class RayTracing { Required, Optional, Off };
struct InitOptions {
    RayTracing rayTracing = RayTracing::Required;
    bool graphics = false;                       // graphics + compute queue, dynamic rendering, multi-draw indirect
    bool swapchain = false;                      // VK_KHR_swapchain (needs instanceExtensions from the windowing system)
    std::vector<std::string> instanceExtensions; // e.g. glfwGetRequiredInstanceExtensions
    // Optional: can this queue family present to the window? (glfwGetPhysicalDevicePresentationSupport)
    std::function<bool(VkInstance, VkPhysicalDevice, uint32_t)> presentationSupport;
};

class Context {
public:
    bool Init(std::string& error) { return Init(error, InitOptions{}); }
    bool Init(std::string& error, const InitOptions& options);
    void Shutdown();
    bool Valid() const { return device != VK_NULL_HANDLE; }

    Buffer CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, MemoryKind kind, VkDeviceSize alignment = 0);
    void DestroyBuffer(Buffer& buffer);
    Image CreateImage(uint32_t width, uint32_t height, VkFormat format);
    Image CreateTexture(uint32_t width, uint32_t height, uint32_t mips, VkFormat format);
    void DestroyImage(Image& image);
    void DestroyAccelerationStructure(AccelerationStructure& as);

    VkCommandBuffer BeginOneShot();
    void EndOneShot(VkCommandBuffer cmd);

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VmaAllocator allocator = nullptr;
    std::string deviceName;
    float timestampPeriodNs = 1.0f;
    VkDeviceSize scratchAlignment = 256;
    bool rayTracing = false;      // ray query + acceleration structures were enabled
    bool graphics = false;        // graphics queue + dynamic rendering were enabled
    bool swapchain = false;
    bool validation = false;
    uint32_t apiVersion = 0;
    VkDeviceSize minUniformAlignment = 256;
    VkDeviceSize minStorageAlignment = 16;
    float maxAnisotropy = 1.0f;
};

} // namespace mage::vk
