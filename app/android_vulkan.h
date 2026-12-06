// Android Vulkan driver choice (app/android_vulkan.cpp).
#pragma once
#ifdef __ANDROID__
#include <string>

namespace tz::android {
// Picks the Vulkan driver DXVK will use (the system's or Turnip) before the renderer starts.
void selectVulkanDriver();
// Why no driver can run the game, or empty.
const std::string& vulkanProblem();
}  // namespace tz::android
#endif
