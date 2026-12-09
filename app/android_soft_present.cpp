// Copy presentation: our own Android swapchain over any Vulkan driver (docs/ANDROID_PORT.md
// "Emulator rendering", docs/ANDROID_STABILIZATION.md "Copy presentation").
//
// Two users. (1) The Android emulator: its Vulkan (gfxstream) lacks robustness2, maintenance5/6 and
// load_store_op_none, which DXVK 3.1 requires; Mesa's lavapipe (CPU Vulkan 1.4) has them all but no
// Android window system integration. (2) Phones whose frames never reach the screen through
// Android's own WSI (#13, #20: Adreno 7xx with Turnip draws 600+ frames without an error, the screen
// stays black): TENCHU_PRESENT=copy takes the platform swapchain, gralloc buffers and the compositor's
// alpha out of the picture.
// The wrapper sits between DXVK and the driver: it passes everything through except
// VK_KHR_surface / VK_KHR_android_surface / VK_KHR_swapchain, which it implements itself. Swapchain
// images are ordinary optimal-tiled images; at present a command buffer copies the image into a
// host-visible buffer, and the CPU copies that into the ANativeWindow (ANativeWindow_lock, RGBX so
// alpha never hides the picture).
#include "android_vulkan.h"

#if defined(__ANDROID__)
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <android/native_window.h>
#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace tz::android {
namespace {

PFN_vkGetInstanceProcAddr driverGipa = nullptr;
PFN_vkGetDeviceProcAddr driverGdpa = nullptr;
// The newest instance: functions below instance level must be looked up through a live instance
// (Mesa returns nullptr for them without one, and checks the instance's enabled extensions).
VkInstance g_instance = VK_NULL_HANDLE;
std::mutex queueMutex;  // our acquire submits race DXVK's submits otherwise

// Instance/device extensions the wrapper hides from the driver's lists (it provides its own).
bool presentationExtension(const char* name) {
    static const char* const kHidden[] = {
        "VK_KHR_surface", "VK_KHR_android_surface", "VK_KHR_get_surface_capabilities2", "VK_EXT_surface_maintenance1",
        "VK_EXT_headless_surface", "VK_KHR_display", "VK_KHR_get_display_properties2", "VK_EXT_direct_mode_display",
        "VK_EXT_acquire_drm_display", "VK_EXT_display_surface_counter", "VK_KHR_surface_protected_capabilities",
        "VK_EXT_swapchain_colorspace", "VK_KHR_swapchain", "VK_EXT_swapchain_maintenance1", "VK_KHR_present_id",
        "VK_KHR_present_wait", "VK_KHR_present_id2", "VK_KHR_present_wait2", "VK_KHR_swapchain_mutable_format",
        "VK_KHR_incremental_present", "VK_EXT_display_control", "VK_GOOGLE_display_timing", "VK_KHR_display_swapchain",
        "VK_EXT_full_screen_exclusive", "VK_EXT_hdr_metadata", "VK_EXT_present_mode_fifo_latest_ready",
        "VK_KHR_swapchain_maintenance1", "VK_KHR_present_mode_fifo_latest_ready"};
    for (const char* hidden : kHidden)
        if (!std::strcmp(name, hidden)) return true;
    return false;
}

VkResult listExtensions(std::vector<VkExtensionProperties> list, const std::vector<const char*>& added,
                        uint32_t* count, VkExtensionProperties* out) {
    list.erase(std::remove_if(list.begin(), list.end(),
                              [](const VkExtensionProperties& e) { return presentationExtension(e.extensionName); }),
               list.end());
    for (const char* name : added) {
        VkExtensionProperties extension{};
        std::snprintf(extension.extensionName, sizeof(extension.extensionName), "%s", name);
        extension.specVersion = 1;
        list.push_back(extension);
    }
    if (!out) {
        *count = uint32_t(list.size());
        return VK_SUCCESS;
    }
    const uint32_t n = std::min<uint32_t>(*count, uint32_t(list.size()));
    std::copy_n(list.begin(), n, out);
    *count = n;
    return n < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

std::vector<const char*> withoutPresentation(uint32_t count, const char* const* names) {
    std::vector<const char*> kept;
    for (uint32_t i = 0; i < count; ++i)
        if (!presentationExtension(names[i])) kept.push_back(names[i]);
    return kept;
}

// ---- instance ----

VKAPI_ATTR VkResult VKAPI_CALL enumerateInstanceExtensions(const char* layer, uint32_t* count,
                                                           VkExtensionProperties* out) {
    auto next = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        driverGipa(nullptr, "vkEnumerateInstanceExtensionProperties"));
    if (layer) return next(layer, count, out);
    uint32_t n = 0;
    next(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> list(n);
    next(nullptr, &n, list.data());
    list.resize(n);
    return listExtensions(std::move(list), {"VK_KHR_surface", "VK_KHR_android_surface"}, count, out);
}

VKAPI_ATTR VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator,
                                              VkInstance* instance) {
    auto next = reinterpret_cast<PFN_vkCreateInstance>(driverGipa(nullptr, "vkCreateInstance"));
    VkInstanceCreateInfo copy = *info;
    const auto names = withoutPresentation(info->enabledExtensionCount, info->ppEnabledExtensionNames);
    copy.enabledExtensionCount = uint32_t(names.size());
    copy.ppEnabledExtensionNames = names.data();
    const VkResult result = next(&copy, allocator, instance);
    if (result == VK_SUCCESS) g_instance = *instance;
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
    auto next = reinterpret_cast<PFN_vkDestroyInstance>(driverGipa(instance, "vkDestroyInstance"));
    if (g_instance == instance) g_instance = VK_NULL_HANDLE;
    next(instance, allocator);
}

struct Surface {
    ANativeWindow* window;
};

// A window whose BufferQueue was abandoned (the app went to the background) answers size queries
// with an error. DXVK makes a new surface (from SDL's current window) only after SURFACE_LOST.
bool windowLost(const Surface* surface) {
    return ANativeWindow_getWidth(surface->window) <= 0 || ANativeWindow_getHeight(surface->window) <= 0;
}

VKAPI_ATTR VkResult VKAPI_CALL createAndroidSurface(VkInstance, const VkAndroidSurfaceCreateInfoKHR* info,
                                                    const VkAllocationCallbacks*, VkSurfaceKHR* surface) {
    ANativeWindow_acquire(info->window);
    *surface = reinterpret_cast<VkSurfaceKHR>(new Surface{info->window});
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroySurface(VkInstance, VkSurfaceKHR surface, const VkAllocationCallbacks*) {
    if (auto* s = reinterpret_cast<Surface*>(surface)) {
        ANativeWindow_release(s->window);
        delete s;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL surfaceSupport(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* supported) {
    *supported = VK_TRUE;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL surfaceCapabilities(VkPhysicalDevice, VkSurfaceKHR surface,
                                                   VkSurfaceCapabilitiesKHR* caps) {
    auto* s = reinterpret_cast<Surface*>(surface);
    *caps = {};
    if (windowLost(s)) return VK_ERROR_SURFACE_LOST_KHR;
    caps->minImageCount = 2;
    caps->maxImageCount = 8;
    caps->currentExtent = {uint32_t(std::max(1, ANativeWindow_getWidth(s->window))),
                           uint32_t(std::max(1, ANativeWindow_getHeight(s->window)))};
    caps->minImageExtent = {1, 1};
    caps->maxImageExtent = {16384, 16384};
    caps->maxImageArrayLayers = 1;
    caps->supportedTransforms = caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                VK_IMAGE_USAGE_STORAGE_BIT;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL surfaceFormats(VkPhysicalDevice, VkSurfaceKHR, uint32_t* count,
                                              VkSurfaceFormatKHR* out) {
    static const VkSurfaceFormatKHR kFormats[] = {{VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
                                                  {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
                                                  {VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
                                                  {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};
    if (!out) {
        *count = 4;
        return VK_SUCCESS;
    }
    const uint32_t n = std::min<uint32_t>(*count, 4);
    std::copy_n(kFormats, n, out);
    *count = n;
    return n < 4 ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL surfacePresentModes(VkPhysicalDevice, VkSurfaceKHR, uint32_t* count,
                                                   VkPresentModeKHR* out) {
    static const VkPresentModeKHR kModes[] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR,
                                              VK_PRESENT_MODE_MAILBOX_KHR};
    if (!out) {
        *count = 3;
        return VK_SUCCESS;
    }
    const uint32_t n = std::min<uint32_t>(*count, 3);
    std::copy_n(kModes, n, out);
    *count = n;
    return n < 3 ? VK_INCOMPLETE : VK_SUCCESS;
}

// ---- device ----

struct DeviceFunctions {
    VkPhysicalDevice physical;
    VkQueue queue = VK_NULL_HANDLE;
    PFN_vkQueueSubmit queueSubmit;
    PFN_vkQueueSubmit2 queueSubmit2;
    PFN_vkQueueWaitIdle queueWaitIdle;
    PFN_vkDeviceWaitIdle deviceWaitIdle;
    PFN_vkQueueBindSparse queueBindSparse;
    PFN_vkCreateImage createImage;
    PFN_vkDestroyImage destroyImage;
    PFN_vkGetImageMemoryRequirements imageRequirements;
    PFN_vkAllocateMemory allocateMemory;
    PFN_vkFreeMemory freeMemory;
    PFN_vkBindImageMemory bindImageMemory;
    PFN_vkMapMemory mapMemory;
    PFN_vkGetImageSubresourceLayout subresourceLayout;
    PFN_vkCreateFence createFence;
    PFN_vkDestroyFence destroyFence;
    PFN_vkWaitForFences waitForFences;
    PFN_vkResetFences resetFences;
    PFN_vkGetDeviceQueue getDeviceQueue;
    PFN_vkCreateBuffer createBuffer;
    PFN_vkDestroyBuffer destroyBuffer;
    PFN_vkGetBufferMemoryRequirements bufferRequirements;
    PFN_vkBindBufferMemory bindBufferMemory;
    PFN_vkInvalidateMappedMemoryRanges invalidateRanges;
    PFN_vkCreateCommandPool createCommandPool;
    PFN_vkDestroyCommandPool destroyCommandPool;
    PFN_vkAllocateCommandBuffers allocateCommandBuffers;
    PFN_vkResetCommandBuffer resetCommandBuffer;
    PFN_vkBeginCommandBuffer beginCommandBuffer;
    PFN_vkEndCommandBuffer endCommandBuffer;
    PFN_vkCmdPipelineBarrier cmdPipelineBarrier;
    PFN_vkCmdCopyImageToBuffer cmdCopyImageToBuffer;
    uint32_t queueFamily = 0;
    VkPhysicalDeviceMemoryProperties memory{};
};
std::unordered_map<VkDevice, DeviceFunctions> devices;
std::unordered_map<VkQueue, VkDevice> queueOwners;
std::mutex deviceMutex;

DeviceFunctions& functionsOf(VkDevice device) {
    std::lock_guard lock(deviceMutex);
    return devices.at(device);
}

VKAPI_ATTR VkResult VKAPI_CALL enumerateDeviceExtensions(VkPhysicalDevice physical, const char* layer,
                                                         uint32_t* count, VkExtensionProperties* out) {
    auto next = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        driverGipa(g_instance, "vkEnumerateDeviceExtensionProperties"));
    if (layer) return next(physical, layer, count, out);
    uint32_t n = 0;
    next(physical, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> list(n);
    next(physical, nullptr, &n, list.data());
    list.resize(n);
    return listExtensions(std::move(list), {"VK_KHR_swapchain"}, count, out);
}

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto next = reinterpret_cast<PFN_vkCreateDevice>(driverGipa(g_instance, "vkCreateDevice"));
    VkDeviceCreateInfo copy = *info;
    const auto names = withoutPresentation(info->enabledExtensionCount, info->ppEnabledExtensionNames);
    copy.enabledExtensionCount = uint32_t(names.size());
    copy.ppEnabledExtensionNames = names.data();
    const VkResult result = next(physical, &copy, allocator, device);
    if (result != VK_SUCCESS) return result;
    DeviceFunctions f{};
    f.physical = physical;
    auto get = [&](const char* name) { return driverGdpa(*device, name); };
#define TZ_LOAD(member, name) f.member = reinterpret_cast<decltype(f.member)>(get(name))
    TZ_LOAD(queueSubmit, "vkQueueSubmit");
    TZ_LOAD(queueSubmit2, "vkQueueSubmit2");
    TZ_LOAD(queueWaitIdle, "vkQueueWaitIdle");
    TZ_LOAD(deviceWaitIdle, "vkDeviceWaitIdle");
    TZ_LOAD(queueBindSparse, "vkQueueBindSparse");
    TZ_LOAD(createImage, "vkCreateImage");
    TZ_LOAD(destroyImage, "vkDestroyImage");
    TZ_LOAD(imageRequirements, "vkGetImageMemoryRequirements");
    TZ_LOAD(allocateMemory, "vkAllocateMemory");
    TZ_LOAD(freeMemory, "vkFreeMemory");
    TZ_LOAD(bindImageMemory, "vkBindImageMemory");
    TZ_LOAD(mapMemory, "vkMapMemory");
    TZ_LOAD(subresourceLayout, "vkGetImageSubresourceLayout");
    TZ_LOAD(createFence, "vkCreateFence");
    TZ_LOAD(destroyFence, "vkDestroyFence");
    TZ_LOAD(waitForFences, "vkWaitForFences");
    TZ_LOAD(resetFences, "vkResetFences");
    TZ_LOAD(getDeviceQueue, "vkGetDeviceQueue");
    TZ_LOAD(createBuffer, "vkCreateBuffer");
    TZ_LOAD(destroyBuffer, "vkDestroyBuffer");
    TZ_LOAD(bufferRequirements, "vkGetBufferMemoryRequirements");
    TZ_LOAD(bindBufferMemory, "vkBindBufferMemory");
    TZ_LOAD(invalidateRanges, "vkInvalidateMappedMemoryRanges");
    TZ_LOAD(createCommandPool, "vkCreateCommandPool");
    TZ_LOAD(destroyCommandPool, "vkDestroyCommandPool");
    TZ_LOAD(allocateCommandBuffers, "vkAllocateCommandBuffers");
    TZ_LOAD(resetCommandBuffer, "vkResetCommandBuffer");
    TZ_LOAD(beginCommandBuffer, "vkBeginCommandBuffer");
    TZ_LOAD(endCommandBuffer, "vkEndCommandBuffer");
    TZ_LOAD(cmdPipelineBarrier, "vkCmdPipelineBarrier");
    TZ_LOAD(cmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
#undef TZ_LOAD
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        driverGipa(g_instance, "vkGetPhysicalDeviceMemoryProperties"))(physical, &f.memory);
    // Every queue the device has, for the submit lock and the present's own submits.
    for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
        for (uint32_t q = 0; q < info->pQueueCreateInfos[i].queueCount; ++q) {
            VkQueue queue = VK_NULL_HANDLE;
            f.getDeviceQueue(*device, info->pQueueCreateInfos[i].queueFamilyIndex, q, &queue);
            if (!f.queue) {
                f.queue = queue;
                f.queueFamily = info->pQueueCreateInfos[i].queueFamilyIndex;
            }
            std::lock_guard lock(deviceMutex);
            queueOwners[queue] = *device;
        }
    std::lock_guard lock(deviceMutex);
    devices[*device] = f;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    VkDevice device;
    {
        std::lock_guard lock(deviceMutex);
        device = queueOwners.at(queue);
    }
    std::lock_guard lock(queueMutex);
    return functionsOf(device).queueSubmit(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits,
                                            VkFence fence) {
    VkDevice device;
    {
        std::lock_guard lock(deviceMutex);
        device = queueOwners.at(queue);
    }
    std::lock_guard lock(queueMutex);
    return functionsOf(device).queueSubmit2(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL queueWaitIdle(VkQueue queue) {
    VkDevice device;
    {
        std::lock_guard lock(deviceMutex);
        device = queueOwners.at(queue);
    }
    std::lock_guard lock(queueMutex);
    return functionsOf(device).queueWaitIdle(queue);
}

VKAPI_ATTR VkResult VKAPI_CALL queueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo* info,
                                               VkFence fence) {
    VkDevice device;
    {
        std::lock_guard lock(deviceMutex);
        device = queueOwners.at(queue);
    }
    std::lock_guard lock(queueMutex);
    return functionsOf(device).queueBindSparse(queue, count, info, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL deviceWaitIdle(VkDevice device) {
    std::lock_guard lock(queueMutex);
    return functionsOf(device).deviceWaitIdle(device);
}

// ---- swapchain ----

struct SwapImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct Swapchain {
    VkDevice device;
    Surface* surface;
    VkFormat format;
    VkExtent2D extent;
    std::vector<SwapImage> images;
    uint32_t next = 0;
    VkFence fence = VK_NULL_HANDLE;
    // The present's copy: image -> this host-visible buffer (tightly packed rows) -> the window.
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
    const uint8_t* pixels = nullptr;
    bool coherent = true;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    int windowWidth = 0, windowHeight = 0;
};

// The first memory type in `bits` with all of `wanted`, preferring one that also has `preferred`.
uint32_t memoryType(const DeviceFunctions& f, uint32_t bits, VkMemoryPropertyFlags wanted,
                    VkMemoryPropertyFlags preferred) {
    uint32_t fallback = UINT32_MAX;
    for (uint32_t t = 0; t < f.memory.memoryTypeCount; ++t) {
        const VkMemoryPropertyFlags flags = f.memory.memoryTypes[t].propertyFlags;
        if (!(bits & (1u << t)) || (flags & wanted) != wanted) continue;
        if ((flags & preferred) == preferred) return t;
        if (fallback == UINT32_MAX) fallback = t;
    }
    return fallback;
}

void destroyChain(DeviceFunctions& f, VkDevice device, Swapchain& chain) {
    for (auto& image : chain.images) {
        if (image.image) f.destroyImage(device, image.image, nullptr);
        if (image.memory) f.freeMemory(device, image.memory, nullptr);
    }
    chain.images.clear();
    if (chain.buffer) f.destroyBuffer(device, chain.buffer, nullptr);
    if (chain.bufferMemory) f.freeMemory(device, chain.bufferMemory, nullptr);
    if (chain.pool) f.destroyCommandPool(device, chain.pool, nullptr);  // frees the command buffer
    if (chain.fence) f.destroyFence(device, chain.fence, nullptr);
}

VkResult createChain(DeviceFunctions& f, VkDevice device, const VkSwapchainCreateInfoKHR* info, Swapchain& chain) {
    const uint32_t count = std::max(2u, info->minImageCount);
    for (uint32_t i = 0; i < count; ++i) {
        SwapImage image;
        VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        create.imageType = VK_IMAGE_TYPE_2D;
        create.format = info->imageFormat;
        create.extent = {info->imageExtent.width, info->imageExtent.height, 1};
        create.mipLevels = 1;
        create.arrayLayers = 1;
        create.samples = VK_SAMPLE_COUNT_1_BIT;
        create.tiling = VK_IMAGE_TILING_OPTIMAL;
        create.usage = info->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = f.createImage(device, &create, nullptr, &image.image);
        chain.images.push_back(image);
        if (result != VK_SUCCESS) return result;
        VkMemoryRequirements requirements{};
        f.imageRequirements(device, image.image, &requirements);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = memoryType(f, requirements.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        result = f.allocateMemory(device, &allocate, nullptr, &chain.images.back().memory);
        if (result != VK_SUCCESS) return result;
        result = f.bindImageMemory(device, image.image, chain.images.back().memory, 0);
        if (result != VK_SUCCESS) return result;
    }
    VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufferInfo.size = VkDeviceSize(info->imageExtent.width) * info->imageExtent.height * 4;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult result = f.createBuffer(device, &bufferInfo, nullptr, &chain.buffer);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements requirements{};
    f.bufferRequirements(device, chain.buffer, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    // Cached memory: the CPU reads every pixel of it each frame.
    allocate.memoryTypeIndex = memoryType(f, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (allocate.memoryTypeIndex == UINT32_MAX) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    chain.coherent = f.memory.memoryTypes[allocate.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    result = f.allocateMemory(device, &allocate, nullptr, &chain.bufferMemory);
    if (result != VK_SUCCESS) return result;
    result = f.bindBufferMemory(device, chain.buffer, chain.bufferMemory, 0);
    if (result != VK_SUCCESS) return result;
    void* mapped = nullptr;
    result = f.mapMemory(device, chain.bufferMemory, 0, VK_WHOLE_SIZE, 0, &mapped);
    if (result != VK_SUCCESS) return result;
    chain.pixels = static_cast<const uint8_t*>(mapped);
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = f.queueFamily;
    result = f.createCommandPool(device, &poolInfo, nullptr, &chain.pool);
    if (result != VK_SUCCESS) return result;
    VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    commandInfo.commandPool = chain.pool;
    commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandInfo.commandBufferCount = 1;
    result = f.allocateCommandBuffers(device, &commandInfo, &chain.commands);
    if (result != VK_SUCCESS) return result;
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return f.createFence(device, &fenceInfo, nullptr, &chain.fence);
}

VKAPI_ATTR VkResult VKAPI_CALL createSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                               const VkAllocationCallbacks*, VkSwapchainKHR* out) {
    DeviceFunctions& f = functionsOf(device);
    if (windowLost(reinterpret_cast<Surface*>(info->surface))) return VK_ERROR_SURFACE_LOST_KHR;
    auto* chain = new Swapchain{device, reinterpret_cast<Surface*>(info->surface), info->imageFormat,
                                info->imageExtent};
    const VkResult result = createChain(f, device, info, *chain);
    if (result != VK_SUCCESS) {
        destroyChain(f, device, *chain);
        delete chain;
        std::fprintf(stderr, "[vulkan] copy present: swapchain failed (%d)\n", int(result));
        return result;
    }
    *out = reinterpret_cast<VkSwapchainKHR>(chain);
    std::fprintf(stderr, "[vulkan] copy present: %ux%u, %zu images, format %d\n", info->imageExtent.width,
                 info->imageExtent.height, chain->images.size(), int(info->imageFormat));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroySwapchain(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks*) {
    auto* chain = reinterpret_cast<Swapchain*>(swapchain);
    if (!chain) return;
    DeviceFunctions& f = functionsOf(device);
    {
        std::lock_guard lock(queueMutex);
        f.deviceWaitIdle(device);
    }
    destroyChain(f, device, *chain);
    delete chain;
}

VKAPI_ATTR VkResult VKAPI_CALL swapchainImages(VkDevice, VkSwapchainKHR swapchain, uint32_t* count, VkImage* out) {
    auto* chain = reinterpret_cast<Swapchain*>(swapchain);
    const uint32_t total = uint32_t(chain->images.size());
    if (!out) {
        *count = total;
        return VK_SUCCESS;
    }
    const uint32_t n = std::min(*count, total);
    for (uint32_t i = 0; i < n; ++i) out[i] = chain->images[i].image;
    *count = n;
    return n < total ? VK_INCOMPLETE : VK_SUCCESS;
}

// Signals the acquire semaphore/fence with an empty submit (the image is free: presents copy synchronously).
VKAPI_ATTR VkResult VKAPI_CALL acquireNextImage(VkDevice device, VkSwapchainKHR swapchain, uint64_t,
                                                VkSemaphore semaphore, VkFence fence, uint32_t* index) {
    auto* chain = reinterpret_cast<Swapchain*>(swapchain);
    DeviceFunctions& f = functionsOf(device);
    if (windowLost(chain->surface)) return VK_ERROR_SURFACE_LOST_KHR;
    const int width = ANativeWindow_getWidth(chain->surface->window),
              height = ANativeWindow_getHeight(chain->surface->window);
    *index = chain->next;
    chain->next = (chain->next + 1) % uint32_t(chain->images.size());
    if (semaphore || fence) {
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.signalSemaphoreCount = semaphore ? 1 : 0;
        submit.pSignalSemaphores = &semaphore;
        std::lock_guard lock(queueMutex);
        const VkResult result = f.queueSubmit(f.queue, 1, &submit, fence);
        if (result != VK_SUCCESS) return result;
    }
    const bool resized = width > 0 && height > 0 &&
                         (uint32_t(width) != chain->extent.width || uint32_t(height) != chain->extent.height);
    return resized ? VK_SUBOPTIMAL_KHR : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL acquireNextImage2(VkDevice device, const VkAcquireNextImageInfoKHR* info,
                                                 uint32_t* index) {
    return acquireNextImage(device, info->swapchain, info->timeout, info->semaphore, info->fence, index);
}

// Records image -> chain.buffer for the present's submit. DXVK leaves presented images in
// PRESENT_SRC_KHR; they go back to it after the copy.
bool recordCopy(DeviceFunctions& f, Swapchain& chain, VkImage image) {
    f.resetCommandBuffer(chain.commands, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (f.beginCommandBuffer(chain.commands, &begin) != VK_SUCCESS) return false;
    VkImageMemoryBarrier toCopy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    toCopy.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    toCopy.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toCopy.srcQueueFamilyIndex = toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCopy.image = image;
    toCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f.cmdPipelineBarrier(chain.commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &toCopy);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {chain.extent.width, chain.extent.height, 1};
    f.cmdCopyImageToBuffer(chain.commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, chain.buffer, 1, &region);
    VkBufferMemoryBarrier toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    toHost.srcQueueFamilyIndex = toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toHost.buffer = chain.buffer;
    toHost.size = VK_WHOLE_SIZE;
    VkImageMemoryBarrier back = toCopy;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = 0;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    f.cmdPipelineBarrier(chain.commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 1, &toHost,
                         1, &back);
    return f.endCommandBuffer(chain.commands) == VK_SUCCESS;
}

// False when the window is gone (the app went to the background: its BufferQueue is abandoned).
bool copyToWindow(DeviceFunctions& f, VkDevice device, Swapchain& chain) {
    if (!chain.coherent) {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = chain.bufferMemory;
        range.size = VK_WHOLE_SIZE;
        f.invalidateRanges(device, 1, &range);
    }
    ANativeWindow* window = chain.surface->window;
    const int width = int(chain.extent.width), height = int(chain.extent.height);
    if (chain.windowWidth != width || chain.windowHeight != height) {
        // RGBX: the compositor ignores alpha, so a picture with alpha 0 cannot vanish.
        ANativeWindow_setBuffersGeometry(window, width, height, AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM);
        chain.windowWidth = width;
        chain.windowHeight = height;
    }
    ANativeWindow_Buffer buffer{};
    if (ANativeWindow_lock(window, &buffer, nullptr) != 0) return false;
    const bool bgra = chain.format == VK_FORMAT_B8G8R8A8_UNORM || chain.format == VK_FORMAT_B8G8R8A8_SRGB;
    const int rows = std::min(height, buffer.height), columns = std::min(width, buffer.width);
    for (int y = 0; y < rows; ++y) {
        const uint8_t* source = chain.pixels + size_t(y) * size_t(width) * 4;
        auto* target = static_cast<uint8_t*>(buffer.bits) + size_t(y) * size_t(buffer.stride) * 4;
        if (!bgra) {
            std::memcpy(target, source, size_t(columns) * 4);
            continue;
        }
        for (int x = 0; x < columns; ++x) {
            target[x * 4 + 0] = source[x * 4 + 2];
            target[x * 4 + 1] = source[x * 4 + 1];
            target[x * 4 + 2] = source[x * 4 + 0];
            target[x * 4 + 3] = 255;
        }
    }
    ANativeWindow_unlockAndPost(window);
    return true;
}

VKAPI_ATTR VkResult VKAPI_CALL queuePresent(VkQueue queue, const VkPresentInfoKHR* info) {
    VkDevice device;
    {
        std::lock_guard lock(deviceMutex);
        device = queueOwners.at(queue);
    }
    DeviceFunctions& f = functionsOf(device);
    VkResult overall = VK_SUCCESS;
    for (uint32_t i = 0; i < info->swapchainCount; ++i) {
        auto* chain = reinterpret_cast<Swapchain*>(info->pSwapchains[i]);
        // The copy waits for the rendering (the present's semaphores); a fence tells the CPU it is done.
        std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (i == 0) {
            submit.waitSemaphoreCount = info->waitSemaphoreCount;
            submit.pWaitSemaphores = info->pWaitSemaphores;
            submit.pWaitDstStageMask = stages.data();
        }
        VkResult result = recordCopy(f, *chain, chain->images[info->pImageIndices[i]].image)
                              ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &chain->commands;
        if (result == VK_SUCCESS) {
            std::lock_guard lock(queueMutex);
            result = f.queueSubmit(queue, 1, &submit, chain->fence);
        }
        if (result == VK_SUCCESS) result = f.waitForFences(device, 1, &chain->fence, VK_TRUE, UINT64_MAX);
        f.resetFences(device, 1, &chain->fence);
        // A lost window is reported as such: DXVK then makes a new surface from SDL's current window
        // (none while in the background, the new one after resume), as with Android's own swapchain.
        if (result == VK_SUCCESS && !copyToWindow(f, device, *chain)) result = VK_ERROR_SURFACE_LOST_KHR;
        if (info->pResults) info->pResults[i] = result;
        if (result != VK_SUCCESS) overall = result;
    }
    return overall;
}

// Test aid (env TENCHU_TEST_ADRENO6XX=1): report the driver's features with no 8/16-bit storage and no
// 8/16-bit push constants, as Turnip on Adreno 6xx gen1/2 does, so the emulator exercises that path
// (DXVK then lowers 16-bit push data to dword loads). A plain feature query, no behaviour change otherwise.
void hideSmallStorage(VkPhysicalDeviceFeatures2* features) {
    static const bool enabled = [] {
        const char* value = std::getenv("TENCHU_TEST_ADRENO6XX");
        return value && *value == '1';
    }();
    if (!enabled) return;
    for (auto* next = static_cast<VkBaseOutStructure*>(features->pNext); next; next = next->pNext) {
        switch (next->sType) {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES: {
                auto* vk11 = reinterpret_cast<VkPhysicalDeviceVulkan11Features*>(next);
                vk11->storageBuffer16BitAccess = vk11->uniformAndStorageBuffer16BitAccess = VK_FALSE;
                vk11->storagePushConstant16 = vk11->storageInputOutput16 = VK_FALSE;
            } break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES: {
                auto* vk12 = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(next);
                vk12->storageBuffer8BitAccess = vk12->uniformAndStorageBuffer8BitAccess = VK_FALSE;
                vk12->storagePushConstant8 = VK_FALSE;
            } break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES: {
                auto* s16 = reinterpret_cast<VkPhysicalDevice16BitStorageFeatures*>(next);
                s16->storageBuffer16BitAccess = s16->uniformAndStorageBuffer16BitAccess = VK_FALSE;
                s16->storagePushConstant16 = s16->storageInputOutput16 = VK_FALSE;
            } break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES: {
                auto* s8 = reinterpret_cast<VkPhysicalDevice8BitStorageFeatures*>(next);
                s8->storageBuffer8BitAccess = s8->uniformAndStorageBuffer8BitAccess = VK_FALSE;
                s8->storagePushConstant8 = VK_FALSE;
            } break;
            default: break;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL physicalDeviceFeatures2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
    const auto driver = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        driverGipa(g_instance, "vkGetPhysicalDeviceFeatures2"));
    driver(device, features);
    hideSmallStorage(features);
}

PFN_vkVoidFunction wrapped(const char* name);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getDeviceProcAddr(VkDevice device, const char* name) {
    if (PFN_vkVoidFunction own = wrapped(name)) return own;
    return driverGdpa(device, name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getInstanceProcAddr(VkInstance instance, const char* name) {
    if (PFN_vkVoidFunction own = wrapped(name)) return own;
    return driverGipa(instance, name);
}

PFN_vkVoidFunction wrapped(const char* name) {
#define TZ_WRAP(vkName, function) \
    if (!std::strcmp(name, vkName)) return reinterpret_cast<PFN_vkVoidFunction>(&function)
    TZ_WRAP("vkGetInstanceProcAddr", getInstanceProcAddr);
    TZ_WRAP("vkGetDeviceProcAddr", getDeviceProcAddr);
    TZ_WRAP("vkEnumerateInstanceExtensionProperties", enumerateInstanceExtensions);
    TZ_WRAP("vkCreateInstance", createInstance);
    TZ_WRAP("vkDestroyInstance", destroyInstance);
    TZ_WRAP("vkCreateAndroidSurfaceKHR", createAndroidSurface);
    TZ_WRAP("vkDestroySurfaceKHR", destroySurface);
    TZ_WRAP("vkGetPhysicalDeviceSurfaceSupportKHR", surfaceSupport);
    TZ_WRAP("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", surfaceCapabilities);
    TZ_WRAP("vkGetPhysicalDeviceSurfaceFormatsKHR", surfaceFormats);
    TZ_WRAP("vkGetPhysicalDeviceSurfacePresentModesKHR", surfacePresentModes);
    TZ_WRAP("vkEnumerateDeviceExtensionProperties", enumerateDeviceExtensions);
    TZ_WRAP("vkCreateDevice", createDevice);
    TZ_WRAP("vkGetPhysicalDeviceFeatures2", physicalDeviceFeatures2);
    TZ_WRAP("vkGetPhysicalDeviceFeatures2KHR", physicalDeviceFeatures2);
    TZ_WRAP("vkQueueSubmit", queueSubmit);
    TZ_WRAP("vkQueueSubmit2", queueSubmit2);
    TZ_WRAP("vkQueueSubmit2KHR", queueSubmit2);
    TZ_WRAP("vkQueueWaitIdle", queueWaitIdle);
    TZ_WRAP("vkQueueBindSparse", queueBindSparse);
    TZ_WRAP("vkDeviceWaitIdle", deviceWaitIdle);
    TZ_WRAP("vkCreateSwapchainKHR", createSwapchain);
    TZ_WRAP("vkDestroySwapchainKHR", destroySwapchain);
    TZ_WRAP("vkGetSwapchainImagesKHR", swapchainImages);
    TZ_WRAP("vkAcquireNextImageKHR", acquireNextImage);
    TZ_WRAP("vkAcquireNextImage2KHR", acquireNextImage2);
    TZ_WRAP("vkQueuePresentKHR", queuePresent);
#undef TZ_WRAP
    return nullptr;
}

}  // namespace

// Our presentation over a driver's vkGetInstanceProcAddr (a loader's or a bare ICD's): returns the
// wrapper's vkGetInstanceProcAddr. One driver per process.
void* wrapWithCopyPresent(void* gipa) {
    driverGipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa);
    if (!driverGipa) return nullptr;
    // vkGetDeviceProcAddr is an instance-level lookup in ICDs: fetched once an instance exists.
    driverGdpa = [](VkDevice device, const char* name) -> PFN_vkVoidFunction {
        static PFN_vkGetDeviceProcAddr real = nullptr;
        if (!real) real = reinterpret_cast<PFN_vkGetDeviceProcAddr>(driverGipa(g_instance, "vkGetDeviceProcAddr"));
        return real ? real(device, name) : nullptr;
    };
    return reinterpret_cast<void*>(&getInstanceProcAddr);
}

// Loads lavapipe (libvulkan_lvp.so in the APK's library folder) and returns the wrapper's
// vkGetInstanceProcAddr, or nullptr when the APK has no lavapipe.
void* openSoftwareVulkan(const std::string& libraryDirectory) {
    void* handle = dlopen((libraryDirectory + "libvulkan_lvp.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) return nullptr;
    return wrapWithCopyPresent(dlsym(handle, "vk_icdGetInstanceProcAddr"));
}

}  // namespace tz::android
#endif
