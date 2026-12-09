// Android Vulkan driver choice (app/android_vulkan.cpp).
#pragma once
#ifdef __ANDROID__
#include <string>

namespace tz::android {
// Picks the Vulkan driver DXVK will use (the system's or Turnip) before the renderer starts.
void selectVulkanDriver();
// Why no driver can run the game, or empty.
const std::string& vulkanProblem();
// lavapipe behind a wrapper that presents into the ANativeWindow (app/android_soft_present.cpp): its
// vkGetInstanceProcAddr, or nullptr when the APK has no libvulkan_lvp.so.
void* openSoftwareVulkan(const std::string& libraryDirectory);
// Our own presentation (a GPU copy into the ANativeWindow) over a driver's vkGetInstanceProcAddr:
// the wrapper's vkGetInstanceProcAddr. TENCHU_PRESENT=copy, for frames that never reach the screen.
void* wrapWithCopyPresent(void* gipa);
}  // namespace tz::android
#endif
