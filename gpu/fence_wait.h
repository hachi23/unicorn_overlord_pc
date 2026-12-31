/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

/* A timeout does not release a frame slot. Only success permits reuse.
 * Both the flip and replay threads route terminal failures to their GPU error handler. */
typedef struct {
    uint64_t submitted, completed;
    int slot;
    void (*on_first_timeout)(void *user);
    void *user;
} VwFenceContext;

static inline VkResult vw_wait_fence_context(VkDevice device, const VkFence *fence, const char *file,
                                             int line, const VwFenceContext *context) {
    unsigned timeouts = 0;
    for (;;) {
        const VkResult result = vkWaitForFences(device, 1, fence, VK_TRUE, UINT64_C(5000000000));
        if (result != VK_TIMEOUT) return result;
        /* Saturate even on an indefinite hang. Keep waiting after the final report. */
        if (timeouts == 12) continue;
        ++timeouts;
        if (timeouts != 1 && timeouts != 3 && timeouts != 6 && timeouts != 12) continue;
        const char *status = timeouts == 12 ? "retrying silently" : "retrying";
        if (context) {
            fprintf(stderr, "GPU: vkWaitForFences timed out (at least %us) at %s:%d, "
                    "submitted=%llu completed=%llu slot=%d, %s\n", timeouts * 5, file, line,
                    (unsigned long long)context->submitted, (unsigned long long)context->completed,
                    context->slot, status);
            if (timeouts == 1 && context->on_first_timeout)
                context->on_first_timeout(context->user);
        } else {
            fprintf(stderr, "GPU: vkWaitForFences timed out (at least %us) at %s:%d, %s\n",
                    timeouts * 5, file, line, status);
        }
    }
}

static inline VkResult vw_wait_fence(VkDevice device, const VkFence *fence, const char *file, int line) {
    return vw_wait_fence_context(device, fence, file, line, NULL);
}
