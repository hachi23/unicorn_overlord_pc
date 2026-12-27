/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

/* A timeout does not release a frame slot. Only success permits reuse.
 * Both the flip and replay threads route terminal failures to their GPU error handler. */
static inline VkResult vw_wait_fence(VkDevice device, const VkFence *fence, const char *file, int line) {
    for (unsigned timeouts = 0;;) {
        const VkResult result = vkWaitForFences(device, 1, fence, VK_TRUE, UINT64_C(5000000000));
        if (result != VK_TIMEOUT) return result;
        if (++timeouts <= 3 || timeouts % 6 == 0)
            printf("GPU: vkWaitForFences timed out (%us) at %s:%d, retrying\n", timeouts * 5, file, line);
    }
}
