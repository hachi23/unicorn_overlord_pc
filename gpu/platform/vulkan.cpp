// SPDX-License-Identifier: GPL-2.0-or-later
// The Vulkan instance, window surface and device that the native renderer and the presenter
// share (one graphics queue). The device turns on every core feature the GPU offers except
// robust buffer access (slow, and nothing here reads out of bounds), plus swapchains, push
// descriptors (the post passes) and the memory budget (the performance overlay) when present.
#ifdef __ANDROID__
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#endif
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include "platform.h"
#include "sdl_window.h"

#ifdef __ANDROID__
#include <cctype>
#include <android/native_window.h>
#include "vk_dispatch.h"
extern "C" PFN_vkGetInstanceProcAddr vw_android_custom_vk_proc_addr(void) __attribute__((weak));
#endif

namespace Platform {

Vulkan vk;
std::mutex queue_mutex;
Frontend::WindowSDL* window;

namespace {
VkPhysicalDeviceMemoryProperties memory_properties;

#ifdef __ANDROID__
bool ContainsCaseInsensitive(const char* haystack, const char* needle) {
    if (!haystack || !needle) return false;
    const size_t nlen = std::strlen(needle);
    for (; *haystack; ++haystack) {
        size_t i = 0;
        while (i < nlen && haystack[i] &&
               std::tolower(static_cast<unsigned char>(haystack[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool IsSupportedAndroidGpu(const VkPhysicalDeviceProperties& p) {
    // Snapdragon Adreno GPUs (Qualcomm vendorID 0x5143, or Mesa Turnip / Freedreno driver).
    if (p.vendorID == 0x5143u || ContainsCaseInsensitive(p.deviceName, "adreno") ||
        ContainsCaseInsensitive(p.deviceName, "turnip") || ContainsCaseInsensitive(p.deviceName, "freedreno")) {
        return true;
    }
    // Allow Android Emulator GPUs (SwiftShader / ANGLE / Lavapipe / Goldfish) for PC testing.
    // VW_ANDROID_ALLOW_EMULATOR=0 disables emulator GPUs to enforce strict Adreno-only testing.
    const char* allow_emu = std::getenv("VW_ANDROID_ALLOW_EMULATOR");
    const bool emu_allowed = (!allow_emu || allow_emu[0] != '0');
    if (emu_allowed && (ContainsCaseInsensitive(p.deviceName, "swiftshader") ||
                        ContainsCaseInsensitive(p.deviceName, "llvmpipe") ||
                        ContainsCaseInsensitive(p.deviceName, "lavapipe") ||
                        ContainsCaseInsensitive(p.deviceName, "emulator") ||
                        ContainsCaseInsensitive(p.deviceName, "goldfish") ||
                        ContainsCaseInsensitive(p.deviceName, "angle") ||
                        ContainsCaseInsensitive(p.deviceName, "radeon") ||
                        ContainsCaseInsensitive(p.deviceName, "geforce") ||
                        ContainsCaseInsensitive(p.deviceName, "virtio"))) {
        std::printf("Vulkan: allowing Android Emulator GPU '%s' (vendor 0x%04x) for testing\n",
                    p.deviceName, p.vendorID);
        return true;
    }
    return false;
}
#endif

bool HasExtension(VkPhysicalDevice gpu, const char* name) {
    u32 count = 0;
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> all(count);
    vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, all.data());
    for (const auto& e : all)
        if (!std::strcmp(e.extensionName, name)) return true;
    return false;
}

bool CanPresent(VkPhysicalDevice gpu, u32& family) {
    u32 count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
    for (u32 i = 0; i < count; ++i) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, vk.surface, &present);
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
            family = i;
            return true;
        }
    }
    return false;
}
} // namespace

bool CreateVulkanAttempt(Frontend::WindowSDL& w, bool use_custom_driver) {
    std::vector<const char*> extensions;
#ifdef __ANDROID__
    PFN_vkGetInstanceProcAddr custom_gipa =
        (use_custom_driver && vw_android_custom_vk_proc_addr) ? vw_android_custom_vk_proc_addr() : nullptr;
    if (!vw_vk_dispatch_init(custom_gipa)) {
        std::printf("Vulkan: failed to initialize %s loader\n", custom_gipa ? "custom Turnip" : "system libvulkan.so");
        return false;
    }
    extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
#else
    (void)use_custom_driver;
    Uint32 extension_count = 0;
    const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
    if (!sdl_extensions) {
        std::printf("Vulkan: no window surface support (%s)\n", SDL_GetError());
        return false;
    }
    extensions.assign(sdl_extensions, sdl_extensions + extension_count);
#endif
    std::vector<const char*> layers;
    if (const char* v = std::getenv("VW_VK_VALIDATION"); v && *v == '1') {
        layers.push_back("VK_LAYER_KHRONOS_validation");
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                .pApplicationName = "Unicorn Overlord",
                                .pEngineName = "vwport",
                                .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo instance_info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                             .pApplicationInfo = &app,
                                             .enabledLayerCount = u32(layers.size()),
                                             .ppEnabledLayerNames = layers.data(),
                                             .enabledExtensionCount = u32(extensions.size()),
                                             .ppEnabledExtensionNames = extensions.data()};
    const VkResult inst_res = vkCreateInstance(&instance_info, nullptr, &vk.instance);
    if (inst_res != VK_SUCCESS) {
        std::printf("Vulkan: vkCreateInstance failed (%d)\n", int(inst_res));
        vk.instance = VK_NULL_HANDLE;
        return false;
    }
    auto cleanup_partial = [] {
        if (vk.surface && vk.instance) {
            vkDestroySurfaceKHR(vk.instance, vk.surface, nullptr);
            vk.surface = VK_NULL_HANDLE;
        }
        if (vk.instance) {
            vkDestroyInstance(vk.instance, nullptr);
            vk.instance = VK_NULL_HANDLE;
        }
        vk.physical = VK_NULL_HANDLE;
        vk.device = VK_NULL_HANDLE;
        vk.queue = VK_NULL_HANDLE;
    };
#ifdef __ANDROID__
    if (!vw_vk_dispatch_load_instance(vk.instance)) {
        std::printf("Vulkan: failed to load instance procs\n");
        cleanup_partial();
        return false;
    }
    ANativeWindow* anw = nullptr;
    for (int tries = 0; tries < 20 && !anw; ++tries) {
        anw = static_cast<ANativeWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(w.GetSDLWindow()),
                                   SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        if (!anw) SDL_Delay(25);
    }
    if (!anw) {
        std::printf("Vulkan: SDL window has no ANativeWindow\n");
        cleanup_partial();
        return false;
    }
    const VkAndroidSurfaceCreateInfoKHR surf_info{
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = anw,
    };
    const VkResult surf_res = vkCreateAndroidSurfaceKHR(vk.instance, &surf_info, nullptr, &vk.surface);
    if (surf_res != VK_SUCCESS) {
        std::printf("Vulkan: vkCreateAndroidSurfaceKHR failed (%d)\n", int(surf_res));
        cleanup_partial();
        return false;
    }
#else
    if (!SDL_Vulkan_CreateSurface(w.GetSDLWindow(), vk.instance, nullptr, &vk.surface)) {
        std::printf("Vulkan: no window surface (%s)\n", SDL_GetError());
        cleanup_partial();
        return false;
    }
#endif

    // The GPU: VW_GPU_ID (an index), else the first discrete one with Vulkan 1.3 that can show
    // the window (laptops list the integrated GPU first), else the first that can.
    u32 count = 0;
    vkEnumeratePhysicalDevices(vk.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    if (count) vkEnumeratePhysicalDevices(vk.instance, &count, gpus.data());
    std::printf("Vulkan: enumerated %u physical device(s)\n", count);
    const char* pick = std::getenv("VW_GPU_ID");
    const int wanted = pick && *pick && std::atoi(pick) >= 0 ? std::atoi(pick) : -1;
    for (u32 i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(gpus[i], &p);
        u32 fam = 0;
        const bool can_present = CanPresent(gpus[i], fam);
        std::printf("Vulkan:   [%u] %s (vendor=0x%04x, device=0x%04x, type=%d, api=%u.%u.%u, present=%d)\n",
                    i, p.deviceName, p.vendorID, p.deviceID, int(p.deviceType),
                    VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
                    VK_API_VERSION_PATCH(p.apiVersion), int(can_present));
    }
    int chosen = -1;
    for (int pass = 0; pass < 2 && chosen < 0; ++pass) {
        for (u32 i = 0; i < count && chosen < 0; ++i) {
            if (wanted >= 0 && int(i) != wanted) continue;
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(gpus[i], &p);
            u32 family;
            if (p.apiVersion < VK_API_VERSION_1_3 || !CanPresent(gpus[i], family)) continue;
            if (pass == 0 && wanted < 0 && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
            chosen = int(i);
            vk.family = family;
        }
    }
    if (chosen < 0) {
        std::printf("Vulkan: no GPU with Vulkan 1.3 can show the window%s\n",
                    wanted >= 0 ? " (VW_GPU_ID)" : "");
        cleanup_partial();
        return false;
    }
    vk.physical = gpus[chosen];
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(vk.physical, &properties);
#ifdef __ANDROID__
    if (!IsSupportedAndroidGpu(properties)) {
        std::printf("Vulkan: %s (vendor 0x%04x) is not a Snapdragon Adreno GPU; Mali/PowerVR GPUs are not supported\n",
                    properties.deviceName, properties.vendorID);
        cleanup_partial();
        return false;
    }
#endif
    vk.api_version = std::min<u32>(properties.apiVersion, VK_API_VERSION_1_3);
    vk.gpu_name = properties.deviceName;
    vkGetPhysicalDeviceMemoryProperties(vk.physical, &memory_properties);

    // Query supported features and explicitly enable ONLY what vwport / native_vk.c actually use.
    // Blindly echoing every queried feature back into vkCreateDevice triggers slow paths and
    // driver validation issues on mobile Adreno/Turnip drivers.
    VkPhysicalDeviceVulkan13Features avail13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features avail12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &avail13};
    VkPhysicalDeviceVulkan11Features avail11{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &avail12};
    VkPhysicalDeviceFeatures2 avail{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &avail11};
    vkGetPhysicalDeviceFeatures2(vk.physical, &avail);

    VkPhysicalDeviceVulkan13Features f13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    if (!avail13.synchronization2 || !avail13.dynamicRendering) {
        std::printf("Vulkan: %s lacks required Vulkan 1.3 features (synchronization2=%u, dynamicRendering=%u)\n",
                    properties.deviceName, avail13.synchronization2, avail13.dynamicRendering);
        cleanup_partial();
        return false;
    }
    f13.synchronization2 = avail13.synchronization2;
    f13.dynamicRendering = avail13.dynamicRendering;
    f13.shaderDemoteToHelperInvocation = avail13.shaderDemoteToHelperInvocation;
    f13.maintenance4 = avail13.maintenance4;

    VkPhysicalDeviceVulkan12Features f12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
    f12.bufferDeviceAddress = avail12.bufferDeviceAddress;
    f12.runtimeDescriptorArray = avail12.runtimeDescriptorArray;
    f12.shaderSampledImageArrayNonUniformIndexing = avail12.shaderSampledImageArrayNonUniformIndexing;
    f12.descriptorBindingPartiallyBound = avail12.descriptorBindingPartiallyBound;
    f12.descriptorBindingSampledImageUpdateAfterBind = avail12.descriptorBindingSampledImageUpdateAfterBind;
    f12.descriptorBindingUpdateUnusedWhilePending = avail12.descriptorBindingUpdateUnusedWhilePending;
    f12.descriptorIndexing = avail12.descriptorIndexing;
    f12.samplerMirrorClampToEdge = avail12.samplerMirrorClampToEdge;
    f12.scalarBlockLayout = avail12.scalarBlockLayout;
    f12.timelineSemaphore = avail12.timelineSemaphore;
    f12.hostQueryReset = avail12.hostQueryReset;
    f12.shaderFloat16 = avail12.shaderFloat16;
    f12.shaderInt8 = avail12.shaderInt8;
    f12.storageBuffer8BitAccess = avail12.storageBuffer8BitAccess;
    f12.uniformAndStorageBuffer8BitAccess = avail12.uniformAndStorageBuffer8BitAccess;

    VkPhysicalDeviceVulkan11Features f11{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
    f11.storageBuffer16BitAccess = avail11.storageBuffer16BitAccess;
    f11.uniformAndStorageBuffer16BitAccess = avail11.uniformAndStorageBuffer16BitAccess;

    VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f11};
    features.features.shaderInt64 = avail.features.shaderInt64;
    features.features.shaderInt16 = avail.features.shaderInt16;
    features.features.multiDrawIndirect = avail.features.multiDrawIndirect;
    features.features.drawIndirectFirstInstance = avail.features.drawIndirectFirstInstance;
    features.features.shaderSampledImageArrayDynamicIndexing = avail.features.shaderSampledImageArrayDynamicIndexing;
    features.features.textureCompressionBC = avail.features.textureCompressionBC;
    features.features.dualSrcBlend = avail.features.dualSrcBlend;
    features.features.independentBlend = avail.features.independentBlend;
    features.features.samplerAnisotropy = avail.features.samplerAnisotropy;
    features.features.fragmentStoresAndAtomics = avail.features.fragmentStoresAndAtomics;
    features.features.vertexPipelineStoresAndAtomics = avail.features.vertexPipelineStoresAndAtomics;
    features.features.shaderStorageImageExtendedFormats = avail.features.shaderStorageImageExtendedFormats;
    features.features.shaderClipDistance = avail.features.shaderClipDistance;
    features.features.depthClamp = avail.features.depthClamp;
    features.features.fillModeNonSolid = avail.features.fillModeNonSolid;
    features.features.logicOp = avail.features.logicOp;

    std::vector<const char*> device_extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    // VW_NO_PUSH_DESCRIPTOR=1 forces the descriptor-pool fallback path for testing.
    const char* no_push = std::getenv("VW_NO_PUSH_DESCRIPTOR");
    const bool force_no_push = no_push && no_push[0] == '1';
    vk.push_descriptor = !force_no_push && HasExtension(vk.physical, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    if (vk.push_descriptor) {
        device_extensions.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    } else {
        std::printf("Vulkan: %s has no %s; presenter using descriptor pool fallback\n",
                    properties.deviceName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
    }
    vk.memory_budget = HasExtension(vk.physical, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (vk.memory_budget) device_extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                             .queueFamilyIndex = vk.family,
                                             .queueCount = 1,
                                             .pQueuePriorities = &priority};
    const VkDeviceCreateInfo device_info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                         .pNext = &features,
                                         .queueCreateInfoCount = 1,
                                         .pQueueCreateInfos = &queue_info,
                                         .enabledExtensionCount = u32(device_extensions.size()),
                                         .ppEnabledExtensionNames = device_extensions.data()};
    if (const VkResult r = vkCreateDevice(vk.physical, &device_info, nullptr, &vk.device); r != VK_SUCCESS) {
        std::printf("Vulkan: no device on %s (%d)\n", properties.deviceName, int(r));
        cleanup_partial();
        return false;
    }
#ifdef __ANDROID__
    if (!vw_vk_dispatch_load_device(vk.device)) {
        std::printf("Vulkan: driver lacks Vulkan 1.3 dynamic rendering / synchronization2 procs\n");
        vkDestroyDevice(vk.device, nullptr);
        vk.device = VK_NULL_HANDLE;
        cleanup_partial();
        return false;
    }
    vkGetDeviceQueue(vk.device, vk.family, 0, &vk.queue);
    VkPhysicalDeviceDriverProperties driver_props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 props2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver_props};
    vkGetPhysicalDeviceProperties2(vk.physical, &props2);
    std::printf("Vulkan: %s, Vulkan %u.%u.%u | Driver: %s (%s) [%s]\n",
                properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
                VK_API_VERSION_MINOR(properties.apiVersion), VK_API_VERSION_PATCH(properties.apiVersion),
                driver_props.driverName, driver_props.driverInfo,
                vw_vk_dispatch_is_custom() ? "custom Turnip" : "system");
#else
    vkGetDeviceQueue(vk.device, vk.family, 0, &vk.queue);
    std::printf("Vulkan: %s, Vulkan %u.%u.%u\n", properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
                VK_API_VERSION_MINOR(properties.apiVersion), VK_API_VERSION_PATCH(properties.apiVersion));
#endif
    return true;
}

bool CreateVulkan(Frontend::WindowSDL& w) {
#ifdef __ANDROID__
    const bool has_custom = vw_android_custom_vk_proc_addr && vw_android_custom_vk_proc_addr() != nullptr;
    if (has_custom) {
        if (CreateVulkanAttempt(w, true)) return true;
        std::printf("Vulkan: custom Turnip driver could not initialize this GPU; retrying automatically with system driver\n");
    }
    return CreateVulkanAttempt(w, false);
#else
    return CreateVulkanAttempt(w, false);
#endif
}

u32 MemoryType(u32 bits, VkMemoryPropertyFlags flags) {
    for (u32 i = 0; i < memory_properties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory_properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    /* Never return a non-HOST_VISIBLE type for a host-mapped allocation if HOST_CACHED is absent. */
    if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        const VkMemoryPropertyFlags min_host =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (u32 i = 0; i < memory_properties.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memory_properties.memoryTypes[i].propertyFlags & min_host) == min_host) return i;
        for (u32 i = 0; i < memory_properties.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memory_properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                return i;
    }
    for (u32 i = 0; i < memory_properties.memoryTypeCount; ++i)
        if (bits & (1u << i)) return i;
    return 0;
}

void MemoryUsage(u64& used, u64& budget) {
    used = budget = 0;
    if (!vk.memory_budget) return;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &b};
    vkGetPhysicalDeviceMemoryProperties2(vk.physical, &p);
    for (u32 i = 0; i < p.memoryProperties.memoryHeapCount; ++i) {
        if (!(p.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        used += b.heapUsage[i];
        budget += b.heapBudget[i];
    }
}

} // namespace Platform
