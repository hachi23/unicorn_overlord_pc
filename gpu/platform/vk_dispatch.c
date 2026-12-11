/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Android dynamic Vulkan trampoline dispatch.
 * Compiled only on Android where libmain.so does NOT link against system libvulkan.so,
 * ensuring 100% of Vulkan calls (including custom Mesa Turnip via libadrenotools)
 * route through the single selected vkGetInstanceProcAddr loader. */
#if defined(__ANDROID__)

#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

static void *g_sys_vulkan_handle = NULL;
static PFN_vkGetInstanceProcAddr g_gipa = NULL;
static int g_is_custom_loader = 0;

/* Global procs */
static PFN_vkCreateInstance pfn_vkCreateInstance;
static PFN_vkEnumerateInstanceExtensionProperties pfn_vkEnumerateInstanceExtensionProperties;
static PFN_vkEnumerateInstanceLayerProperties pfn_vkEnumerateInstanceLayerProperties;
static PFN_vkEnumerateInstanceVersion pfn_vkEnumerateInstanceVersion;

/* Instance procs */
static PFN_vkDestroyInstance pfn_vkDestroyInstance;
static PFN_vkEnumeratePhysicalDevices pfn_vkEnumeratePhysicalDevices;
static PFN_vkEnumerateDeviceExtensionProperties pfn_vkEnumerateDeviceExtensionProperties;
static PFN_vkGetPhysicalDeviceProperties pfn_vkGetPhysicalDeviceProperties;
static PFN_vkGetPhysicalDeviceProperties2 pfn_vkGetPhysicalDeviceProperties2;
static PFN_vkGetPhysicalDeviceFeatures pfn_vkGetPhysicalDeviceFeatures;
static PFN_vkGetPhysicalDeviceFeatures2 pfn_vkGetPhysicalDeviceFeatures2;
static PFN_vkGetPhysicalDeviceMemoryProperties pfn_vkGetPhysicalDeviceMemoryProperties;
static PFN_vkGetPhysicalDeviceMemoryProperties2 pfn_vkGetPhysicalDeviceMemoryProperties2;
static PFN_vkGetPhysicalDeviceQueueFamilyProperties pfn_vkGetPhysicalDeviceQueueFamilyProperties;
static PFN_vkCreateDevice pfn_vkCreateDevice;
static PFN_vkGetDeviceProcAddr pfn_vkGetDeviceProcAddr;
static PFN_vkCreateAndroidSurfaceKHR pfn_vkCreateAndroidSurfaceKHR;
static PFN_vkDestroySurfaceKHR pfn_vkDestroySurfaceKHR;
static PFN_vkGetPhysicalDeviceSurfaceSupportKHR pfn_vkGetPhysicalDeviceSurfaceSupportKHR;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pfn_vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
static PFN_vkGetPhysicalDeviceSurfaceFormatsKHR pfn_vkGetPhysicalDeviceSurfaceFormatsKHR;
static PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pfn_vkGetPhysicalDeviceSurfacePresentModesKHR;

/* Device procs */
static PFN_vkDestroyDevice pfn_vkDestroyDevice;
static PFN_vkDeviceWaitIdle pfn_vkDeviceWaitIdle;
static PFN_vkGetDeviceQueue pfn_vkGetDeviceQueue;
static PFN_vkQueueSubmit pfn_vkQueueSubmit;
static PFN_vkQueueWaitIdle pfn_vkQueueWaitIdle;
static PFN_vkQueuePresentKHR pfn_vkQueuePresentKHR;
static PFN_vkCreateSwapchainKHR pfn_vkCreateSwapchainKHR;
static PFN_vkDestroySwapchainKHR pfn_vkDestroySwapchainKHR;
static PFN_vkGetSwapchainImagesKHR pfn_vkGetSwapchainImagesKHR;
static PFN_vkAcquireNextImageKHR pfn_vkAcquireNextImageKHR;
static PFN_vkAllocateMemory pfn_vkAllocateMemory;
static PFN_vkFreeMemory pfn_vkFreeMemory;
static PFN_vkMapMemory pfn_vkMapMemory;
static PFN_vkUnmapMemory pfn_vkUnmapMemory;
static PFN_vkBindBufferMemory pfn_vkBindBufferMemory;
static PFN_vkBindImageMemory pfn_vkBindImageMemory;
static PFN_vkGetBufferMemoryRequirements pfn_vkGetBufferMemoryRequirements;
static PFN_vkGetImageMemoryRequirements pfn_vkGetImageMemoryRequirements;
static PFN_vkGetBufferDeviceAddress pfn_vkGetBufferDeviceAddress;
static PFN_vkCreateBuffer pfn_vkCreateBuffer;
static PFN_vkDestroyBuffer pfn_vkDestroyBuffer;
static PFN_vkCreateImage pfn_vkCreateImage;
static PFN_vkDestroyImage pfn_vkDestroyImage;
static PFN_vkCreateImageView pfn_vkCreateImageView;
static PFN_vkDestroyImageView pfn_vkDestroyImageView;
static PFN_vkCreateSampler pfn_vkCreateSampler;
static PFN_vkDestroySampler pfn_vkDestroySampler;
static PFN_vkCreateShaderModule pfn_vkCreateShaderModule;
static PFN_vkDestroyShaderModule pfn_vkDestroyShaderModule;
static PFN_vkCreatePipelineCache pfn_vkCreatePipelineCache;
static PFN_vkDestroyPipelineCache pfn_vkDestroyPipelineCache;
static PFN_vkGetPipelineCacheData pfn_vkGetPipelineCacheData;
static PFN_vkCreatePipelineLayout pfn_vkCreatePipelineLayout;
static PFN_vkDestroyPipelineLayout pfn_vkDestroyPipelineLayout;
static PFN_vkCreateGraphicsPipelines pfn_vkCreateGraphicsPipelines;
static PFN_vkCreateComputePipelines pfn_vkCreateComputePipelines;
static PFN_vkDestroyPipeline pfn_vkDestroyPipeline;
static PFN_vkCreateDescriptorSetLayout pfn_vkCreateDescriptorSetLayout;
static PFN_vkDestroyDescriptorSetLayout pfn_vkDestroyDescriptorSetLayout;
static PFN_vkCreateDescriptorPool pfn_vkCreateDescriptorPool;
static PFN_vkDestroyDescriptorPool pfn_vkDestroyDescriptorPool;
static PFN_vkResetDescriptorPool pfn_vkResetDescriptorPool;
static PFN_vkAllocateDescriptorSets pfn_vkAllocateDescriptorSets;
static PFN_vkFreeDescriptorSets pfn_vkFreeDescriptorSets;
static PFN_vkUpdateDescriptorSets pfn_vkUpdateDescriptorSets;
static PFN_vkCreateCommandPool pfn_vkCreateCommandPool;
static PFN_vkDestroyCommandPool pfn_vkDestroyCommandPool;
static PFN_vkAllocateCommandBuffers pfn_vkAllocateCommandBuffers;
static PFN_vkFreeCommandBuffers pfn_vkFreeCommandBuffers;
static PFN_vkBeginCommandBuffer pfn_vkBeginCommandBuffer;
static PFN_vkEndCommandBuffer pfn_vkEndCommandBuffer;
static PFN_vkResetCommandBuffer pfn_vkResetCommandBuffer;
static PFN_vkCreateFence pfn_vkCreateFence;
static PFN_vkDestroyFence pfn_vkDestroyFence;
static PFN_vkResetFences pfn_vkResetFences;
static PFN_vkWaitForFences pfn_vkWaitForFences;
static PFN_vkCreateSemaphore pfn_vkCreateSemaphore;
static PFN_vkDestroySemaphore pfn_vkDestroySemaphore;
static PFN_vkCmdBeginRendering pfn_vkCmdBeginRendering;
static PFN_vkCmdEndRendering pfn_vkCmdEndRendering;
static PFN_vkCmdPipelineBarrier pfn_vkCmdPipelineBarrier;
static PFN_vkCmdPipelineBarrier2 pfn_vkCmdPipelineBarrier2;
static PFN_vkCmdBindPipeline pfn_vkCmdBindPipeline;
static PFN_vkCmdBindDescriptorSets pfn_vkCmdBindDescriptorSets;
static PFN_vkCmdBindIndexBuffer pfn_vkCmdBindIndexBuffer;
static PFN_vkCmdPushConstants pfn_vkCmdPushConstants;
static PFN_vkCmdSetViewport pfn_vkCmdSetViewport;
static PFN_vkCmdSetScissor pfn_vkCmdSetScissor;
static PFN_vkCmdDraw pfn_vkCmdDraw;
static PFN_vkCmdDrawIndexedIndirect pfn_vkCmdDrawIndexedIndirect;
static PFN_vkCmdDispatch pfn_vkCmdDispatch;
static PFN_vkCmdCopyBufferToImage pfn_vkCmdCopyBufferToImage;
static PFN_vkCmdCopyImage pfn_vkCmdCopyImage;
static PFN_vkCmdCopyImageToBuffer pfn_vkCmdCopyImageToBuffer;
static PFN_vkCmdBlitImage pfn_vkCmdBlitImage;
static PFN_vkCmdClearColorImage pfn_vkCmdClearColorImage;
static PFN_vkCmdFillBuffer pfn_vkCmdFillBuffer;

int vw_vk_dispatch_init(PFN_vkGetInstanceProcAddr custom_gipa) {
    if (custom_gipa) {
        g_gipa = custom_gipa;
        g_is_custom_loader = 1;
    } else {
        if (!g_sys_vulkan_handle) {
            g_sys_vulkan_handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!g_sys_vulkan_handle) {
            printf("Vulkan: dlopen(libvulkan.so) failed: %s\n", dlerror());
            return 0;
        }
        g_gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_sys_vulkan_handle, "vkGetInstanceProcAddr");
        g_is_custom_loader = 0;
    }
    if (!g_gipa) {
        printf("Vulkan: vkGetInstanceProcAddr could not be resolved\n");
        return 0;
    }
    pfn_vkCreateInstance = (PFN_vkCreateInstance)g_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    pfn_vkEnumerateInstanceExtensionProperties =
        (PFN_vkEnumerateInstanceExtensionProperties)g_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    pfn_vkEnumerateInstanceLayerProperties =
        (PFN_vkEnumerateInstanceLayerProperties)g_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties");
    pfn_vkEnumerateInstanceVersion =
        (PFN_vkEnumerateInstanceVersion)g_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    return pfn_vkCreateInstance != NULL;
}

int vw_vk_dispatch_is_custom(void) {
    return g_is_custom_loader;
}

#define LOAD_INST(name) pfn_##name = (PFN_##name)g_gipa(instance, #name)
#define LOAD_DEV(name) pfn_##name = (PFN_##name)pfn_vkGetDeviceProcAddr(device, #name)
#define LOAD_DEV_KHR(name, khr) do { \
    pfn_##name = (PFN_##name)pfn_vkGetDeviceProcAddr(device, #name); \
    if (!pfn_##name) pfn_##name = (PFN_##name)pfn_vkGetDeviceProcAddr(device, #khr); \
} while (0)

int vw_vk_dispatch_load_instance(VkInstance instance) {
    if (!g_gipa || !instance) return 0;
    LOAD_INST(vkDestroyInstance);
    LOAD_INST(vkEnumeratePhysicalDevices);
    LOAD_INST(vkEnumerateDeviceExtensionProperties);
    LOAD_INST(vkGetPhysicalDeviceProperties);
    LOAD_INST(vkGetPhysicalDeviceProperties2);
    if (!pfn_vkGetPhysicalDeviceProperties2)
        pfn_vkGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)g_gipa(instance, "vkGetPhysicalDeviceProperties2KHR");
    LOAD_INST(vkGetPhysicalDeviceFeatures);
    LOAD_INST(vkGetPhysicalDeviceFeatures2);
    if (!pfn_vkGetPhysicalDeviceFeatures2)
        pfn_vkGetPhysicalDeviceFeatures2 = (PFN_vkGetPhysicalDeviceFeatures2)g_gipa(instance, "vkGetPhysicalDeviceFeatures2KHR");
    LOAD_INST(vkGetPhysicalDeviceMemoryProperties);
    LOAD_INST(vkGetPhysicalDeviceMemoryProperties2);
    if (!pfn_vkGetPhysicalDeviceMemoryProperties2)
        pfn_vkGetPhysicalDeviceMemoryProperties2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)g_gipa(instance, "vkGetPhysicalDeviceMemoryProperties2KHR");
    LOAD_INST(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(vkCreateDevice);
    LOAD_INST(vkGetDeviceProcAddr);
    LOAD_INST(vkCreateAndroidSurfaceKHR);
    LOAD_INST(vkDestroySurfaceKHR);
    LOAD_INST(vkGetPhysicalDeviceSurfaceSupportKHR);
    LOAD_INST(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_INST(vkGetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_INST(vkGetPhysicalDeviceSurfacePresentModesKHR);
    return pfn_vkEnumeratePhysicalDevices && pfn_vkCreateDevice && pfn_vkGetDeviceProcAddr && pfn_vkCreateAndroidSurfaceKHR;
}

int vw_vk_dispatch_load_device(VkDevice device) {
    if (!pfn_vkGetDeviceProcAddr || !device) return 0;
    LOAD_DEV(vkDestroyDevice);
    LOAD_DEV(vkDeviceWaitIdle);
    LOAD_DEV(vkGetDeviceQueue);
    LOAD_DEV(vkQueueSubmit);
    LOAD_DEV(vkQueueWaitIdle);
    LOAD_DEV(vkQueuePresentKHR);
    LOAD_DEV(vkCreateSwapchainKHR);
    LOAD_DEV(vkDestroySwapchainKHR);
    LOAD_DEV(vkGetSwapchainImagesKHR);
    LOAD_DEV(vkAcquireNextImageKHR);
    LOAD_DEV(vkAllocateMemory);
    LOAD_DEV(vkFreeMemory);
    LOAD_DEV(vkMapMemory);
    LOAD_DEV(vkUnmapMemory);
    LOAD_DEV(vkBindBufferMemory);
    LOAD_DEV(vkBindImageMemory);
    LOAD_DEV(vkGetBufferMemoryRequirements);
    LOAD_DEV(vkGetImageMemoryRequirements);
    LOAD_DEV_KHR(vkGetBufferDeviceAddress, vkGetBufferDeviceAddressKHR);
    LOAD_DEV(vkCreateBuffer);
    LOAD_DEV(vkDestroyBuffer);
    LOAD_DEV(vkCreateImage);
    LOAD_DEV(vkDestroyImage);
    LOAD_DEV(vkCreateImageView);
    LOAD_DEV(vkDestroyImageView);
    LOAD_DEV(vkCreateSampler);
    LOAD_DEV(vkDestroySampler);
    LOAD_DEV(vkCreateShaderModule);
    LOAD_DEV(vkDestroyShaderModule);
    LOAD_DEV(vkCreatePipelineCache);
    LOAD_DEV(vkDestroyPipelineCache);
    LOAD_DEV(vkGetPipelineCacheData);
    LOAD_DEV(vkCreatePipelineLayout);
    LOAD_DEV(vkDestroyPipelineLayout);
    LOAD_DEV(vkCreateGraphicsPipelines);
    LOAD_DEV(vkCreateComputePipelines);
    LOAD_DEV(vkDestroyPipeline);
    LOAD_DEV(vkCreateDescriptorSetLayout);
    LOAD_DEV(vkDestroyDescriptorSetLayout);
    LOAD_DEV(vkCreateDescriptorPool);
    LOAD_DEV(vkDestroyDescriptorPool);
    LOAD_DEV(vkResetDescriptorPool);
    LOAD_DEV(vkAllocateDescriptorSets);
    LOAD_DEV(vkFreeDescriptorSets);
    LOAD_DEV(vkUpdateDescriptorSets);
    LOAD_DEV(vkCreateCommandPool);
    LOAD_DEV(vkDestroyCommandPool);
    LOAD_DEV(vkAllocateCommandBuffers);
    LOAD_DEV(vkFreeCommandBuffers);
    LOAD_DEV(vkBeginCommandBuffer);
    LOAD_DEV(vkEndCommandBuffer);
    LOAD_DEV(vkResetCommandBuffer);
    LOAD_DEV(vkCreateFence);
    LOAD_DEV(vkDestroyFence);
    LOAD_DEV(vkResetFences);
    LOAD_DEV(vkWaitForFences);
    LOAD_DEV(vkCreateSemaphore);
    LOAD_DEV(vkDestroySemaphore);
    LOAD_DEV_KHR(vkCmdBeginRendering, vkCmdBeginRenderingKHR);
    LOAD_DEV_KHR(vkCmdEndRendering, vkCmdEndRenderingKHR);
    LOAD_DEV(vkCmdPipelineBarrier);
    LOAD_DEV_KHR(vkCmdPipelineBarrier2, vkCmdPipelineBarrier2KHR);
    LOAD_DEV(vkCmdBindPipeline);
    LOAD_DEV(vkCmdBindDescriptorSets);
    LOAD_DEV(vkCmdBindIndexBuffer);
    LOAD_DEV(vkCmdPushConstants);
    LOAD_DEV(vkCmdSetViewport);
    LOAD_DEV(vkCmdSetScissor);
    LOAD_DEV(vkCmdDraw);
    LOAD_DEV(vkCmdDrawIndexedIndirect);
    LOAD_DEV(vkCmdDispatch);
    LOAD_DEV(vkCmdCopyBufferToImage);
    LOAD_DEV(vkCmdCopyImage);
    LOAD_DEV(vkCmdCopyImageToBuffer);
    LOAD_DEV(vkCmdBlitImage);
    LOAD_DEV(vkCmdClearColorImage);
    LOAD_DEV(vkCmdFillBuffer);
    return pfn_vkCmdBeginRendering && pfn_vkCmdEndRendering && pfn_vkCmdPipelineBarrier2;
}

/* Exported C Vulkan entry points inside libmain.so */
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i, const char *n) {
    return g_gipa ? g_gipa(i, n) : NULL;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice d, const char *n) {
    return pfn_vkGetDeviceProcAddr ? pfn_vkGetDeviceProcAddr(d, n) : NULL;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *a, const VkAllocationCallbacks *b, VkInstance *c) {
    return pfn_vkCreateInstance(a, b, c);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char *a, uint32_t *b, VkExtensionProperties *c) {
    return pfn_vkEnumerateInstanceExtensionProperties(a, b, c);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *a, VkLayerProperties *b) {
    return pfn_vkEnumerateInstanceLayerProperties(a, b);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *a) {
    return pfn_vkEnumerateInstanceVersion ? pfn_vkEnumerateInstanceVersion(a) : VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance a, const VkAllocationCallbacks *b) { pfn_vkDestroyInstance(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance a, uint32_t *b, VkPhysicalDevice *c) { return pfn_vkEnumeratePhysicalDevices(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice a, const char *b, uint32_t *c, VkExtensionProperties *d) { return pfn_vkEnumerateDeviceExtensionProperties(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice a, VkPhysicalDeviceProperties *b) { pfn_vkGetPhysicalDeviceProperties(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice a, VkPhysicalDeviceProperties2 *b) { pfn_vkGetPhysicalDeviceProperties2(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice a, VkPhysicalDeviceFeatures *b) { pfn_vkGetPhysicalDeviceFeatures(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice a, VkPhysicalDeviceFeatures2 *b) { pfn_vkGetPhysicalDeviceFeatures2(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice a, VkPhysicalDeviceMemoryProperties *b) { pfn_vkGetPhysicalDeviceMemoryProperties(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice a, VkPhysicalDeviceMemoryProperties2 *b) { pfn_vkGetPhysicalDeviceMemoryProperties2(a, b); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice a, uint32_t *b, VkQueueFamilyProperties *c) { pfn_vkGetPhysicalDeviceQueueFamilyProperties(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice a, const VkDeviceCreateInfo *b, const VkAllocationCallbacks *c, VkDevice *d) { return pfn_vkCreateDevice(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateAndroidSurfaceKHR(VkInstance a, const VkAndroidSurfaceCreateInfoKHR *b, const VkAllocationCallbacks *c, VkSurfaceKHR *d) { return pfn_vkCreateAndroidSurfaceKHR(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroySurfaceKHR(VkInstance a, VkSurfaceKHR b, const VkAllocationCallbacks *c) { pfn_vkDestroySurfaceKHR(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice a, uint32_t b, VkSurfaceKHR c, VkBool32 *d) { return pfn_vkGetPhysicalDeviceSurfaceSupportKHR(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice a, VkSurfaceKHR b, VkSurfaceCapabilitiesKHR *c) { return pfn_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice a, VkSurfaceKHR b, uint32_t *c, VkSurfaceFormatKHR *d) { return pfn_vkGetPhysicalDeviceSurfaceFormatsKHR(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice a, VkSurfaceKHR b, uint32_t *c, VkPresentModeKHR *d) { return pfn_vkGetPhysicalDeviceSurfacePresentModesKHR(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice a, const VkAllocationCallbacks *b) { pfn_vkDestroyDevice(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice a) { return pfn_vkDeviceWaitIdle(a); }
VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice a, uint32_t b, uint32_t c, VkQueue *d) { pfn_vkGetDeviceQueue(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue a, uint32_t b, const VkSubmitInfo *c, VkFence d) { return pfn_vkQueueSubmit(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue a) { return pfn_vkQueueWaitIdle(a); }
VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue a, const VkPresentInfoKHR *b) { return pfn_vkQueuePresentKHR(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice a, const VkSwapchainCreateInfoKHR *b, const VkAllocationCallbacks *c, VkSwapchainKHR *d) { return pfn_vkCreateSwapchainKHR(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice a, VkSwapchainKHR b, const VkAllocationCallbacks *c) { pfn_vkDestroySwapchainKHR(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice a, VkSwapchainKHR b, uint32_t *c, VkImage *d) { return pfn_vkGetSwapchainImagesKHR(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice a, VkSwapchainKHR b, uint64_t c, VkSemaphore d, VkFence e, uint32_t *f) { return pfn_vkAcquireNextImageKHR(a, b, c, d, e, f); }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice a, const VkMemoryAllocateInfo *b, const VkAllocationCallbacks *c, VkDeviceMemory *d) { return pfn_vkAllocateMemory(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice a, VkDeviceMemory b, const VkAllocationCallbacks *c) { pfn_vkFreeMemory(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice a, VkDeviceMemory b, VkDeviceSize c, VkDeviceSize d, VkMemoryMapFlags e, void **f) { return pfn_vkMapMemory(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice a, VkDeviceMemory b) { pfn_vkUnmapMemory(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice a, VkBuffer b, VkDeviceMemory c, VkDeviceSize d) { return pfn_vkBindBufferMemory(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice a, VkImage b, VkDeviceMemory c, VkDeviceSize d) { return pfn_vkBindImageMemory(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice a, VkBuffer b, VkMemoryRequirements *c) { pfn_vkGetBufferMemoryRequirements(a, b, c); }
VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice a, VkImage b, VkMemoryRequirements *c) { pfn_vkGetImageMemoryRequirements(a, b, c); }
VKAPI_ATTR VkDeviceAddress VKAPI_CALL vkGetBufferDeviceAddress(VkDevice a, const VkBufferDeviceAddressInfo *b) { return pfn_vkGetBufferDeviceAddress(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice a, const VkBufferCreateInfo *b, const VkAllocationCallbacks *c, VkBuffer *d) { return pfn_vkCreateBuffer(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice a, VkBuffer b, const VkAllocationCallbacks *c) { pfn_vkDestroyBuffer(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice a, const VkImageCreateInfo *b, const VkAllocationCallbacks *c, VkImage *d) { return pfn_vkCreateImage(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice a, VkImage b, const VkAllocationCallbacks *c) { pfn_vkDestroyImage(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice a, const VkImageViewCreateInfo *b, const VkAllocationCallbacks *c, VkImageView *d) { return pfn_vkCreateImageView(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice a, VkImageView b, const VkAllocationCallbacks *c) { pfn_vkDestroyImageView(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice a, const VkSamplerCreateInfo *b, const VkAllocationCallbacks *c, VkSampler *d) { return pfn_vkCreateSampler(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice a, VkSampler b, const VkAllocationCallbacks *c) { pfn_vkDestroySampler(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice a, const VkShaderModuleCreateInfo *b, const VkAllocationCallbacks *c, VkShaderModule *d) { return pfn_vkCreateShaderModule(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice a, VkShaderModule b, const VkAllocationCallbacks *c) { pfn_vkDestroyShaderModule(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineCache(VkDevice a, const VkPipelineCacheCreateInfo *b, const VkAllocationCallbacks *c, VkPipelineCache *d) { return pfn_vkCreatePipelineCache(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineCache(VkDevice a, VkPipelineCache b, const VkAllocationCallbacks *c) { pfn_vkDestroyPipelineCache(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkGetPipelineCacheData(VkDevice a, VkPipelineCache b, size_t *c, void *d) { return pfn_vkGetPipelineCacheData(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice a, const VkPipelineLayoutCreateInfo *b, const VkAllocationCallbacks *c, VkPipelineLayout *d) { return pfn_vkCreatePipelineLayout(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice a, VkPipelineLayout b, const VkAllocationCallbacks *c) { pfn_vkDestroyPipelineLayout(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice a, VkPipelineCache b, uint32_t c, const VkGraphicsPipelineCreateInfo *d, const VkAllocationCallbacks *e, VkPipeline *f) { return pfn_vkCreateGraphicsPipelines(a, b, c, d, e, f); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice a, VkPipelineCache b, uint32_t c, const VkComputePipelineCreateInfo *d, const VkAllocationCallbacks *e, VkPipeline *f) { return pfn_vkCreateComputePipelines(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice a, VkPipeline b, const VkAllocationCallbacks *c) { pfn_vkDestroyPipeline(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice a, const VkDescriptorSetLayoutCreateInfo *b, const VkAllocationCallbacks *c, VkDescriptorSetLayout *d) { return pfn_vkCreateDescriptorSetLayout(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice a, VkDescriptorSetLayout b, const VkAllocationCallbacks *c) { pfn_vkDestroyDescriptorSetLayout(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice a, const VkDescriptorPoolCreateInfo *b, const VkAllocationCallbacks *c, VkDescriptorPool *d) { return pfn_vkCreateDescriptorPool(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice a, VkDescriptorPool b, const VkAllocationCallbacks *c) { pfn_vkDestroyDescriptorPool(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice a, VkDescriptorPool b, VkDescriptorPoolResetFlags c) { return pfn_vkResetDescriptorPool(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice a, const VkDescriptorSetAllocateInfo *b, VkDescriptorSet *c) { return pfn_vkAllocateDescriptorSets(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(VkDevice a, VkDescriptorPool b, uint32_t c, const VkDescriptorSet *d) { return pfn_vkFreeDescriptorSets(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice a, uint32_t b, const VkWriteDescriptorSet *c, uint32_t d, const VkCopyDescriptorSet *e) { pfn_vkUpdateDescriptorSets(a, b, c, d, e); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice a, const VkCommandPoolCreateInfo *b, const VkAllocationCallbacks *c, VkCommandPool *d) { return pfn_vkCreateCommandPool(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice a, VkCommandPool b, const VkAllocationCallbacks *c) { pfn_vkDestroyCommandPool(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice a, const VkCommandBufferAllocateInfo *b, VkCommandBuffer *c) { return pfn_vkAllocateCommandBuffers(a, b, c); }
VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(VkDevice a, VkCommandPool b, uint32_t c, const VkCommandBuffer *d) { pfn_vkFreeCommandBuffers(a, b, c, d); }
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer a, const VkCommandBufferBeginInfo *b) { return pfn_vkBeginCommandBuffer(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer a) { return pfn_vkEndCommandBuffer(a); }
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer a, VkCommandBufferResetFlags b) { return pfn_vkResetCommandBuffer(a, b); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice a, const VkFenceCreateInfo *b, const VkAllocationCallbacks *c, VkFence *d) { return pfn_vkCreateFence(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice a, VkFence b, const VkAllocationCallbacks *c) { pfn_vkDestroyFence(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice a, uint32_t b, const VkFence *c) { return pfn_vkResetFences(a, b, c); }
VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice a, uint32_t b, const VkFence *c, VkBool32 d, uint64_t e) { return pfn_vkWaitForFences(a, b, c, d, e); }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice a, const VkSemaphoreCreateInfo *b, const VkAllocationCallbacks *c, VkSemaphore *d) { return pfn_vkCreateSemaphore(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice a, VkSemaphore b, const VkAllocationCallbacks *c) { pfn_vkDestroySemaphore(a, b, c); }
VKAPI_ATTR void VKAPI_CALL vkCmdBeginRendering(VkCommandBuffer a, const VkRenderingInfo *b) { pfn_vkCmdBeginRendering(a, b); }
VKAPI_ATTR void VKAPI_CALL vkCmdEndRendering(VkCommandBuffer a) { pfn_vkCmdEndRendering(a); }
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer a, VkPipelineStageFlags b, VkPipelineStageFlags c, VkDependencyFlags d, uint32_t e, const VkMemoryBarrier *f, uint32_t g, const VkBufferMemoryBarrier *h, uint32_t i, const VkImageMemoryBarrier *j) { pfn_vkCmdPipelineBarrier(a, b, c, d, e, f, g, h, i, j); }
VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer a, const VkDependencyInfo *b) { pfn_vkCmdPipelineBarrier2(a, b); }
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer a, VkPipelineBindPoint b, VkPipeline c) { pfn_vkCmdBindPipeline(a, b, c); }
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer a, VkPipelineBindPoint b, VkPipelineLayout c, uint32_t d, uint32_t e, const VkDescriptorSet *f, uint32_t g, const uint32_t *h) { pfn_vkCmdBindDescriptorSets(a, b, c, d, e, f, g, h); }
VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer a, VkBuffer b, VkDeviceSize c, VkIndexType d) { pfn_vkCmdBindIndexBuffer(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer a, VkPipelineLayout b, VkShaderStageFlags c, uint32_t d, uint32_t e, const void *f) { pfn_vkCmdPushConstants(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer a, uint32_t b, uint32_t c, const VkViewport *d) { pfn_vkCmdSetViewport(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer a, uint32_t b, uint32_t c, const VkRect2D *d) { pfn_vkCmdSetScissor(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkCmdDraw(VkCommandBuffer a, uint32_t b, uint32_t c, uint32_t d, uint32_t e) { pfn_vkCmdDraw(a, b, c, d, e); }
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(VkCommandBuffer a, VkBuffer b, VkDeviceSize c, uint32_t d, uint32_t e) { pfn_vkCmdDrawIndexedIndirect(a, b, c, d, e); }
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer a, uint32_t b, uint32_t c, uint32_t d) { pfn_vkCmdDispatch(a, b, c, d); }
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer a, VkBuffer b, VkImage c, VkImageLayout d, uint32_t e, const VkBufferImageCopy *f) { pfn_vkCmdCopyBufferToImage(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer a, VkImage a2, VkImageLayout b, VkImage c, VkImageLayout d, uint32_t e, const VkImageCopy *f) { pfn_vkCmdCopyImage(a, a2, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer a, VkImage b, VkImageLayout c, VkBuffer d, uint32_t e, const VkBufferImageCopy *f) { pfn_vkCmdCopyImageToBuffer(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer a, VkImage b, VkImageLayout c, VkImage d, VkImageLayout e, uint32_t f, const VkImageBlit *g, VkFilter h) { pfn_vkCmdBlitImage(a, b, c, d, e, f, g, h); }
VKAPI_ATTR void VKAPI_CALL vkCmdClearColorImage(VkCommandBuffer a, VkImage b, VkImageLayout c, const VkClearColorValue *d, uint32_t e, const VkImageSubresourceRange *f) { pfn_vkCmdClearColorImage(a, b, c, d, e, f); }
VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer a, VkBuffer b, VkDeviceSize c, VkDeviceSize d, uint32_t e) { pfn_vkCmdFillBuffer(a, b, c, d, e); }

#endif /* __ANDROID__ */
