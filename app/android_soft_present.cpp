// Software Vulkan for the Android emulator (docs/ANDROID_PORT.md "Emulator rendering").
//
// The emulator's Vulkan (gfxstream, host GPU or SwiftShader) lacks robustness2, maintenance5/6 and
// load_store_op_none, which DXVK 3.1 requires. Mesa's lavapipe (CPU Vulkan 1.4) has them all, but it
// has no Android window system integration. This wrapper sits between DXVK and lavapipe: it passes
// everything through except VK_KHR_surface / VK_KHR_android_surface / VK_KHR_swapchain, which it
// implements itself with linear host-visible images copied into the ANativeWindow at present
// (ANativeWindow_lock, a CPU copy: lavapipe renders on the CPU anyway). Testing aid only.
#include "android_vulkan.h"

#if defined(__ANDROID__)
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <android/native_window.h>
#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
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
#undef TZ_LOAD
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        driverGipa(g_instance, "vkGetPhysicalDeviceMemoryProperties"))(physical, &f.memory);
    // Every queue the device has, for the submit lock and the present's own submits.
    for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
        for (uint32_t q = 0; q < info->pQueueCreateInfos[i].queueCount; ++q) {
            VkQueue queue = VK_NULL_HANDLE;
            f.getDeviceQueue(*device, info->pQueueCreateInfos[i].queueFamilyIndex, q, &queue);
            if (!f.queue) f.queue = queue;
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
    uint8_t* pixels = nullptr;
    VkDeviceSize rowPitch = 0, offset = 0;
};

struct Swapchain {
    VkDevice device;
    Surface* surface;
    VkFormat format;
    VkExtent2D extent;
    std::vector<SwapImage> images;
    uint32_t next = 0;
    VkFence fence = VK_NULL_HANDLE;
    int windowWidth = 0, windowHeight = 0;
};

void destroyImages(DeviceFunctions& f, VkDevice device, Swapchain& chain) {
    for (auto& image : chain.images) {
        if (image.image) f.destroyImage(device, image.image, nullptr);
        if (image.memory) f.freeMemory(device, image.memory, nullptr);
    }
    chain.images.clear();
}

VKAPI_ATTR VkResult VKAPI_CALL createSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                               const VkAllocationCallbacks*, VkSwapchainKHR* out) {
    DeviceFunctions& f = functionsOf(device);
    auto* chain = new Swapchain{device, reinterpret_cast<Surface*>(info->surface), info->imageFormat,
                                info->imageExtent};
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
        create.tiling = VK_IMAGE_TILING_LINEAR;
        create.usage = info->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkResult result = f.createImage(device, &create, nullptr, &image.image);
        VkMemoryRequirements requirements{};
        if (result == VK_SUCCESS) f.imageRequirements(device, image.image, &requirements);
        uint32_t type = UINT32_MAX;
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t t = 0; t < f.memory.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((requirements.memoryTypeBits & (1u << t)) && (f.memory.memoryTypes[t].propertyFlags & wanted) == wanted)
                type = t;
        if (result == VK_SUCCESS && type == UINT32_MAX) result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        if (result == VK_SUCCESS) {
            VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocate.allocationSize = requirements.size;
            allocate.memoryTypeIndex = type;
            result = f.allocateMemory(device, &allocate, nullptr, &image.memory);
        }
        if (result == VK_SUCCESS) result = f.bindImageMemory(device, image.image, image.memory, 0);
        void* mapped = nullptr;
        if (result == VK_SUCCESS) result = f.mapMemory(device, image.memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS) {
            chain->images.push_back(image);
            destroyImages(f, device, *chain);
            delete chain;
            std::fprintf(stderr, "[vulkan] software present: swapchain image failed (%d)\n", int(result));
            return result;
        }
        VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout{};
        f.subresourceLayout(device, image.image, &subresource, &layout);
        image.pixels = static_cast<uint8_t*>(mapped);
        image.offset = layout.offset;
        image.rowPitch = layout.rowPitch;
        chain->images.push_back(image);
    }
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    f.createFence(device, &fenceInfo, nullptr, &chain->fence);
    *out = reinterpret_cast<VkSwapchainKHR>(chain);
    std::fprintf(stderr, "[vulkan] software present: %ux%u, %zu images, format %d\n", info->imageExtent.width,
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
    destroyImages(f, device, *chain);
    if (chain->fence) f.destroyFence(device, chain->fence, nullptr);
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

void copyToWindow(Swapchain& chain, const SwapImage& image) {
    ANativeWindow* window = chain.surface->window;
    const int width = int(chain.extent.width), height = int(chain.extent.height);
    if (chain.windowWidth != width || chain.windowHeight != height) {
        ANativeWindow_setBuffersGeometry(window, width, height, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM);
        chain.windowWidth = width;
        chain.windowHeight = height;
    }
    ANativeWindow_Buffer buffer{};
    if (ANativeWindow_lock(window, &buffer, nullptr) != 0) return;
    const bool bgra = chain.format == VK_FORMAT_B8G8R8A8_UNORM || chain.format == VK_FORMAT_B8G8R8A8_SRGB;
    const int rows = std::min(height, buffer.height), columns = std::min(width, buffer.width);
    for (int y = 0; y < rows; ++y) {
        const uint8_t* source = image.pixels + image.offset + VkDeviceSize(y) * image.rowPitch;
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
        // Wait for the rendering: an empty submit waiting on the present's semaphores, with a fence.
        std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (i == 0) {
            submit.waitSemaphoreCount = info->waitSemaphoreCount;
            submit.pWaitSemaphores = info->pWaitSemaphores;
            submit.pWaitDstStageMask = stages.data();
        }
        VkResult result;
        {
            std::lock_guard lock(queueMutex);
            result = f.queueSubmit(queue, 1, &submit, chain->fence);
        }
        if (result == VK_SUCCESS) result = f.waitForFences(device, 1, &chain->fence, VK_TRUE, UINT64_MAX);
        f.resetFences(device, 1, &chain->fence);
        if (result == VK_SUCCESS) copyToWindow(*chain, chain->images[info->pImageIndices[i]]);
        if (info->pResults) info->pResults[i] = result;
        if (result != VK_SUCCESS) overall = result;
    }
    return overall;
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

// Loads lavapipe (libvulkan_lvp.so in the APK's library folder) and returns the wrapper's
// vkGetInstanceProcAddr, or nullptr when the APK has no lavapipe.
void* openSoftwareVulkan(const std::string& libraryDirectory) {
    void* handle = dlopen((libraryDirectory + "libvulkan_lvp.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) return nullptr;
    driverGipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vk_icdGetInstanceProcAddr"));
    if (!driverGipa) return nullptr;
    // vkGetDeviceProcAddr is an instance-level lookup in ICDs: fetched once an instance exists.
    driverGdpa = [](VkDevice device, const char* name) -> PFN_vkVoidFunction {
        static PFN_vkGetDeviceProcAddr real = nullptr;
        if (!real) real = reinterpret_cast<PFN_vkGetDeviceProcAddr>(driverGipa(g_instance, "vkGetDeviceProcAddr"));
        return real ? real(device, name) : nullptr;
    };
    return reinterpret_cast<void*>(&getInstanceProcAddr);
}

}  // namespace tz::android
#endif
