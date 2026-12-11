/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Android dynamic Vulkan dispatch table.
 * Routes all Vulkan entry points in libmain.so (vulkan.cpp, presenter.cpp, native_vk.c,
 * and Dear ImGui) through a single PFN_vkGetInstanceProcAddr — either a custom Mesa Turnip
 * driver opened via libadrenotools or the system libvulkan.so loader. */
#ifndef VW_VK_DISPATCH_H
#define VW_VK_DISPATCH_H

#if defined(__ANDROID__)
#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Selects the Vulkan loader (pass NULL to fall back to system libvulkan.so).
 * Returns 1 on success, 0 if no vkGetInstanceProcAddr could be resolved. */
int vw_vk_dispatch_init(PFN_vkGetInstanceProcAddr custom_get_instance_proc_addr);

/* Populates instance-level Vulkan procs after vkCreateInstance. Returns 1 on success. */
int vw_vk_dispatch_load_instance(VkInstance instance);

/* Populates device-level Vulkan procs after vkCreateDevice (with KHR fallbacks for
 * dynamic rendering / synchronization2 / buffer device address). Returns 1 on success. */
int vw_vk_dispatch_load_device(VkDevice device);

/* Returns 1 when a custom Turnip/libadrenotools loader is currently active. */
int vw_vk_dispatch_is_custom(void);

#ifdef __cplusplus
}
#endif
#endif /* __ANDROID__ */
#endif /* VW_VK_DISPATCH_H */
