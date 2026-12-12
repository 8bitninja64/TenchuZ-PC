// Android Vulkan driver choice (issues #13, #17; docs/ANDROID_PORT.md).
//
// DXVK 3.x needs Vulkan 1.3, shaderInt64, 8-bit integers, robustness2 (robustBufferAccess2 +
// nullDescriptor) and geometry shaders. Qualcomm's own drivers on many phones fail that (Adreno 650/725 report Vulkan
// 1.1, Adreno 740 has no shaderInt64), and DXVK then found no adapter. On Adreno the APK carries
// Turnip (Mesa's Vulkan driver), loaded with libadrenotools as in Zandatsu (dfdx047/Zandatsu,
// patch 0009) and the Android emulators: its vkGetInstanceProcAddr goes to DXVK through
// DXVK_ANDROID_VK_GET_INSTANCE_PROC_ADDR (tools/patches/dxvk-android.patch).
//
// TENCHU_VULKAN_DRIVER (env.txt): auto (default: the system driver when it can run the game, else
// Turnip on Adreno, else lavapipe when the APK has it), system, turnip, lavapipe (Mesa's CPU driver,
// x86_64 APK for the emulator: app/android_soft_present.cpp).
#include "android_vulkan.h"

#ifdef __ANDROID__
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if TENCHU_ADRENOTOOLS
#include <adrenotools/driver.h>
#endif

namespace tz::android {
namespace {

constexpr uint32_t kQualcomm = 0x5143;
std::string problem;  // why no driver can run the game ("" = one can)

struct Probe {
    bool ok = false;
    bool adreno = false;
    std::string device;  // "Adreno (TM) 650, Vulkan 1.1.128"
    std::string missing;  // what DXVK needs that this driver lacks
};

std::string versionText(uint32_t version) {
    return std::to_string(VK_API_VERSION_MAJOR(version)) + "." + std::to_string(VK_API_VERSION_MINOR(version)) + "." +
           std::to_string(VK_API_VERSION_PATCH(version));
}

// Checks the first GPU of a driver against what DXVK 3.1 requires.
Probe probe(PFN_vkGetInstanceProcAddr gipa) {
    Probe result;
    auto enumerateVersion =
        reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(nullptr, "vkEnumerateInstanceVersion"));
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    if (!createInstance) {
        result.missing = "no vkCreateInstance";
        return result;
    }
    uint32_t instanceVersion = VK_API_VERSION_1_0;
    if (enumerateVersion) enumerateVersion(&instanceVersion);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Tenchu Z Recomp driver check";
    app.apiVersion = instanceVersion >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (createInstance(&info, nullptr, &instance) != VK_SUCCESS) {
        result.missing = "the Vulkan instance could not be created";
        return result;
    }
    auto get = [&](const char* name) { return gipa(instance, name); };
    auto destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(get("vkDestroyInstance"));
    auto enumerateDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get("vkEnumeratePhysicalDevices"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(get("vkGetPhysicalDeviceProperties"));
    auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(get("vkGetPhysicalDeviceFeatures2"));
    auto extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        get("vkEnumerateDeviceExtensionProperties"));
    uint32_t count = 1;
    VkPhysicalDevice device = VK_NULL_HANDLE;
    const VkResult enumerated = enumerateDevices ? enumerateDevices(instance, &count, &device) : VK_ERROR_UNKNOWN;
    if ((enumerated != VK_SUCCESS && enumerated != VK_INCOMPLETE) || count == 0 || !device || !properties) {
        result.missing = "no GPU";
        if (destroyInstance) destroyInstance(instance, nullptr);
        return result;
    }
    VkPhysicalDeviceProperties props{};
    properties(device, &props);
    result.adreno = props.vendorID == kQualcomm;
    result.device = std::string(props.deviceName) + ", Vulkan " + versionText(props.apiVersion) + ", driver " +
                    versionText(props.driverVersion);
    std::vector<std::string> missing;
    if (props.apiVersion < VK_API_VERSION_1_3) missing.push_back("Vulkan 1.3");
    bool robustness2 = false;
    if (extensions) {
        uint32_t extensionCount = 0;
        extensions(device, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> list(extensionCount);
        extensions(device, nullptr, &extensionCount, list.data());
        auto has = [&](const char* name) {
            for (const auto& extension : list)
                if (!std::strcmp(extension.extensionName, name)) return true;
            return false;
        };
        robustness2 = has("VK_EXT_robustness2") || has("VK_KHR_robustness2");
        // The other device extensions DXVK 3.1.1 requires (dxvk_device_info.cpp, ENABLE_EXT(..., true)).
        // DXVK checks them by name even where Vulkan 1.4 made them core; Mesa built with android-strict
        // hides the KHR ones below API level 35 (issue #17: Turnip on an Adreno 725).
        for (const char* name : {"VK_KHR_load_store_op_none", "VK_KHR_maintenance5", "VK_KHR_maintenance6",
                                 "VK_EXT_depth_clip_enable", "VK_KHR_swapchain"})
            if (!has(name)) missing.push_back(name);
    }
    if (features2 && props.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceRobustness2FeaturesEXT robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
        // DXVK 3.1 also requires 8-bit integers in shaders (dxvk_device_info.cpp). Its 8/16-bit storage
        // requirement is patched out (only D3D9 uses it, dxvk#6102): Turnip has 8-bit storage on Adreno
        // 7xx only, and an Adreno 650 with Turnip used to be refused for it (#17).
        VkPhysicalDeviceVulkan12Features vk12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        const bool hasVk12 = props.apiVersion >= VK_API_VERSION_1_2;
        if (hasVk12) features.pNext = &vk12;
        if (robustness2) (hasVk12 ? vk12.pNext : features.pNext) = &robust;
        features2(device, &features);
        if (!features.features.shaderInt64) missing.push_back("shaderInt64");
        if (hasVk12 && !vk12.shaderInt8) missing.push_back("shaderInt8");
        if (!features.features.geometryShader) missing.push_back("geometry shaders");
        if (!robustness2 || !robust.robustBufferAccess2 || !robust.nullDescriptor) missing.push_back("robustness2");
    } else if (missing.empty()) {
        missing.push_back("Vulkan 1.1");
    }
    for (size_t i = 0; i < missing.size(); ++i) result.missing += (i ? ", " : "") + missing[i];
    result.ok = missing.empty();
    if (destroyInstance) destroyInstance(instance, nullptr);
    return result;
}

// The folder of the APK's native libraries (libmain.so's own folder), with a trailing slash.
std::string nativeLibraryDirectory() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&nativeLibraryDirectory), &info) || !info.dli_fname) return {};
    std::string path = info.dli_fname;
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

PFN_vkGetInstanceProcAddr openSoftwareVulkanDriver() {
    const std::string libraries = nativeLibraryDirectory();
    return libraries.empty() ? nullptr : reinterpret_cast<PFN_vkGetInstanceProcAddr>(openSoftwareVulkan(libraries));
}

// TENCHU_PRESENT=copy (launcher: Drivers > Presentation): our own swapchain, copied into the window
// (app/android_soft_present.cpp), instead of Android's (#13, #20: black screen on Adreno 7xx + Turnip).
bool copyPresent() {
    const char* setting = std::getenv("TENCHU_PRESENT");
    return setting && std::string(setting) == "copy";
}

// Hands a driver's vkGetInstanceProcAddr to DXVK (tools/patches/dxvk-android.patch).
void useDriver(PFN_vkGetInstanceProcAddr gipa, bool wrapped = false) {
    if (copyPresent() && !wrapped) {
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(wrapWithCopyPresent(reinterpret_cast<void*>(gipa)));
        std::fprintf(stderr, "[vulkan] presentation: copy (our own swapchain, copied into the window)\n");
    }
    char address[32];
    std::snprintf(address, sizeof(address), "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gipa)));
    setenv("DXVK_ANDROID_VK_GET_INSTANCE_PROC_ADDR", address, 1);
}

// lavapipe: the last resort (the emulator). Returns true when it can run the game.
bool trySoftware(bool forced) {
    PFN_vkGetInstanceProcAddr software = openSoftwareVulkanDriver();
    if (!software) {
        if (forced) problem = "This APK has no software Vulkan driver (lavapipe is in the x86_64 APK only).";
        return false;
    }
    const Probe result = probe(software);
    std::fprintf(stderr, "[vulkan] lavapipe: %s%s%s\n", result.device.empty() ? "?" : result.device.c_str(),
                 result.ok ? "" : "; missing: ", result.ok ? "" : result.missing.c_str());
    if (!result.ok && !forced) return false;
    useDriver(software, true);
    std::fprintf(stderr, "[vulkan] using lavapipe (software rendering, slow: for testing)\n");
    if (!result.ok) problem = "lavapipe (" + result.device + ") lacks " + result.missing + ".";
    else problem.clear();
    return true;
}

#if TENCHU_ADRENOTOOLS
// The bundled Turnip, or TENCHU_TURNIP_LIBRARY: a driver the player imported in the launcher
// (Drivers page; an AdrenoTools package's library in app storage).
PFN_vkGetInstanceProcAddr openTurnip() {
    const std::string libraries = nativeLibraryDirectory();
    if (libraries.empty()) return nullptr;
    std::string driverDirectory = libraries, driverName = "libvulkan_freedreno.so";
    if (const char* debug = std::getenv("TU_DEBUG"); debug && *debug)
        std::fprintf(stderr, "[vulkan] Turnip compatibility mode: %s\n", debug);
    if (const char* custom = std::getenv("TENCHU_TURNIP_LIBRARY"); custom && *custom) {
        const std::string path = custom;
        const size_t slash = path.rfind('/');
        if (slash != std::string::npos) {
            driverDirectory = path.substr(0, slash + 1);
            driverName = path.substr(slash + 1);
            std::fprintf(stderr, "[vulkan] imported driver: %s\n", path.c_str());
        }
    }
    void* handle = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, libraries.c_str(),
                                              driverDirectory.c_str(), driverName.c_str(), nullptr, nullptr);
    if (!handle) {
        const char* error = dlerror();
        std::fprintf(stderr, "[vulkan] Turnip could not be loaded: %s\n", error ? error : "no detail");
        return nullptr;
    }
    // Kept open for the life of the process: DXVK uses it.
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(handle, "vkGetInstanceProcAddr"));
}
#endif

}  // namespace

void selectVulkanDriver() {
    const char* setting = std::getenv("TENCHU_VULKAN_DRIVER");
    const std::string mode = setting && *setting ? setting : "auto";
    if (mode == "lavapipe") {
        trySoftware(true);
        return;
    }
    Probe system;
    PFN_vkGetInstanceProcAddr systemGipa = nullptr;
    if (mode != "turnip") {
        if (void* loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL)) {
            systemGipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
            if (systemGipa) system = probe(systemGipa);
        } else {
            system.missing = "no libvulkan.so";
        }
        std::fprintf(stderr, "[vulkan] system driver: %s%s%s\n", system.device.empty() ? "?" : system.device.c_str(),
                     system.ok ? "" : "; missing: ", system.ok ? "" : system.missing.c_str());
        if (system.ok || mode == "system") {
            if (copyPresent() && systemGipa) useDriver(systemGipa);  // otherwise DXVK opens libvulkan.so itself
            if (!system.ok)
                problem = "The phone's Vulkan driver (" + system.device + ") lacks " + system.missing + ".";
            return;
        }
    }
#if TENCHU_ADRENOTOOLS
    if (mode == "turnip" || system.adreno) {
        if (PFN_vkGetInstanceProcAddr turnip = openTurnip()) {
            const Probe result = probe(turnip);
            std::fprintf(stderr, "[vulkan] Turnip: %s%s%s\n", result.device.empty() ? "?" : result.device.c_str(),
                         result.ok ? "" : "; missing: ", result.ok ? "" : result.missing.c_str());
            if (result.ok || mode == "turnip") {
                useDriver(turnip);
                std::fprintf(stderr, "[vulkan] using Turnip (Mesa) for this GPU\n");
                if (!result.ok) problem = "Turnip (" + result.device + ") lacks " + result.missing + ".";
                return;
            }
            problem = "Neither the phone's Vulkan driver (" + system.device + ": no " + system.missing +
                      ") nor Turnip (" + result.device + ": no " + result.missing + ") can run the game.";
            return;
        }
        problem = "The phone's Vulkan driver (" + system.device + ") lacks " + system.missing +
                  ", and Turnip could not be loaded.";
        return;
    }
#endif
    problem = "The phone's Vulkan driver (" + (system.device.empty() ? std::string("unknown GPU") : system.device) +
              ") lacks " + system.missing + ".";
    if (mode == "auto") {
        const std::string systemProblem = problem;
        if (!trySoftware(false)) problem = systemProblem;
    }
}

const std::string& vulkanProblem() { return problem; }

}  // namespace tz::android
#endif
