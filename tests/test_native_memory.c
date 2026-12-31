/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the renderer's resource lifetime code with a deterministic Vulkan memory budget. */
#define _GNU_SOURCE
#include <assert.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#define vkAllocateMemory test_allocate_memory
#define vkGetBufferMemoryRequirements test_buffer_requirements
#define vkGetImageMemoryRequirements test_image_requirements
#define vkMapMemory test_map_memory
#define vkCreateBuffer test_create_buffer
#define vkBindBufferMemory test_bind_buffer
#define vkCreateImage test_create_image
#define vkBindImageMemory test_bind_image
#define vkCreateImageView test_create_image_view
#define vkUpdateDescriptorSets test_update_descriptors
#define vkCmdDrawIndexedIndirect test_draw_indirect
#define vkCmdBeginRendering test_begin_rendering
#define vkCmdEndRendering test_end_rendering
#define vkCmdPipelineBarrier test_pipeline_barrier
#define vkCmdCopyBufferToImage test_copy_buffer_to_image
#define vkCmdClearColorImage test_clear_color
#define vkCmdCopyImage test_copy_image
#define vkCreateShaderModule test_create_shader_module
#define vkGetBufferDeviceAddress test_buffer_address
#define vkDestroyPipeline test_destroy_pipeline
#define vkDestroyBuffer test_destroy_buffer
#define vkDestroyImageView test_destroy_image_view
#define vkDestroyImage test_destroy_image
#define vkFreeMemory test_free_memory
#define vkWaitForFences test_wait_for_fences
#include "../src/native_vk.c"

static unsigned reload_barriers, reload_copies;
static int trace_reload;
static VkDeviceSize available, freed;
static uint32_t waits, destroyed_images, destroyed_buffers, buffers_created, images_created, forced_oom_retries;
static VkResult forced_fail_code = VK_ERROR_OUT_OF_DEVICE_MEMORY;
static VkResult shader_module_result = VK_SUCCESS;
static uint8_t *mapped_buffer;
static const VkDeviceAddress chunk_address = 0x100000000ull;

static void reset_state(void) {
    memset(frames, 0, sizeof(frames));
    memset(targets, 0, sizeof(targets));
    memset(textures, 0, sizeof(textures));
    memset(&target_map, 0, sizeof(target_map));
    memset(&texture_map, 0, sizeof(texture_map));
    memset(&known_pipeline_map, 0, sizeof(known_pipeline_map));
    memset(presents, 0, sizeof(presents));
    memset(shown, 0, sizeof(shown));
    memset(&state, 0, sizeof(state));
    memset(&emitted, 0, sizeof(emitted));
    memset(skips, 0, sizeof(skips));
    free_targets = NULL;
    free_index_count = 0;
    image_count = 1;
    target_slots = texture_slots = target_count = texture_count = 0;
    known_pipeline_count = pipeline_count = warmed_count = 0;
    memset(&pipeline_map, 0, sizeof(pipeline_map));
    pipeline_cache_dirty = 0;
    present_next = shown_count = 0;
    shown_seq = 0;
    present_pending = -1;
    targets_created = textures_created = 0;
    texture_bytes = target_bytes = ring_bytes = ring_peak_bytes = 0;
    overflow_chunk_count = 0;
    low_memory_mode = 0;
    texture_soft_budget = 0;
    texture_trim_backoff_until = texture_trim_created_mark = 0;
    frame_number = completed_frame = texture_reloads = texture_evictions = skipped_draws = drawn_draws = 0;
    available = freed = 0;
    waits = destroyed_images = destroyed_buffers = buffers_created = images_created = 0;
    forced_oom_retries = 0;
    forced_fail_code = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    shader_module_result = VK_SUCCESS;
    frame = &frames[0];
}

VKAPI_ATTR VkResult VKAPI_CALL test_allocate_memory(VkDevice dev, const VkMemoryAllocateInfo *info,
        const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory) {
    (void)dev; (void)callbacks;
    if (forced_oom_retries) {
        --forced_oom_retries;
        return forced_fail_code;
    }
    if (info->allocationSize > available) return forced_fail_code;
    available -= info->allocationSize;
    *memory = (VkDeviceMemory)(uintptr_t)info->allocationSize;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL test_free_memory(VkDevice dev, VkDeviceMemory memory,
        const VkAllocationCallbacks *callbacks) {
    (void)dev; (void)callbacks;
    const VkDeviceSize size = (uintptr_t)memory;
    available += size;
    freed += size;
}

VKAPI_ATTR void VKAPI_CALL test_destroy_image(VkDevice dev, VkImage image, const VkAllocationCallbacks *callbacks) {
    (void)dev; (void)image; (void)callbacks;
    ++destroyed_images;
}

VKAPI_ATTR void VKAPI_CALL test_destroy_image_view(VkDevice dev, VkImageView view, const VkAllocationCallbacks *callbacks) {
    (void)dev; (void)view; (void)callbacks;
}

VKAPI_ATTR VkResult VKAPI_CALL test_create_image(VkDevice dev, const VkImageCreateInfo *info,
        const VkAllocationCallbacks *callbacks, VkImage *image) {
    (void)dev; (void)callbacks;
    *image = (VkImage)(uintptr_t)(++images_created + (info->extent.width << 8));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL test_image_requirements(VkDevice dev, VkImage image, VkMemoryRequirements *need) {
    (void)dev; (void)image;
    *need = (VkMemoryRequirements){.size = 64, .memoryTypeBits = 1};
}

VKAPI_ATTR VkResult VKAPI_CALL test_bind_image(VkDevice dev, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
    (void)dev; (void)image; (void)memory; (void)offset;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL test_create_image_view(VkDevice dev, const VkImageViewCreateInfo *info,
        const VkAllocationCallbacks *callbacks, VkImageView *view) {
    (void)dev; (void)info; (void)callbacks;
    *view = (VkImageView)(uintptr_t)(images_created + 1);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL test_update_descriptors(VkDevice dev, uint32_t writes, const VkWriteDescriptorSet *w,
        uint32_t copies, const VkCopyDescriptorSet *c) {
    (void)dev; (void)writes; (void)w; (void)copies; (void)c;
}

VKAPI_ATTR void VKAPI_CALL test_pipeline_barrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d,
        VkDependencyFlags f, uint32_t mc, const VkMemoryBarrier *mb, uint32_t bc, const VkBufferMemoryBarrier *bb,
        uint32_t ic, const VkImageMemoryBarrier *ib) {
    if (trace_reload) {
        assert(mc == 1);
        if (!reload_barriers) {
            assert(!reload_copies && mb->srcAccessMask == VK_ACCESS_SHADER_READ_BIT);
            assert(mb->dstAccessMask & VK_ACCESS_TRANSFER_WRITE_BIT);
        } else {
            assert(reload_copies == 2 && reload_barriers == 1);
            assert(mb->srcAccessMask & VK_ACCESS_TRANSFER_WRITE_BIT);
            assert(mb->dstAccessMask & VK_ACCESS_SHADER_READ_BIT);
        }
        ++reload_barriers;
    }
    (void)cb; (void)s; (void)d; (void)f; (void)mc; (void)mb; (void)bc; (void)bb; (void)ic; (void)ib;
}

VKAPI_ATTR void VKAPI_CALL test_copy_buffer_to_image(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout l,
        uint32_t count, const VkBufferImageCopy *regions) {
    if (trace_reload) {
        assert(reload_barriers == 1);
        ++reload_copies;
    }
    (void)cb; (void)src; (void)dst; (void)l; (void)count; (void)regions;
}

VKAPI_ATTR void VKAPI_CALL test_clear_color(VkCommandBuffer cb, VkImage image, VkImageLayout layout,
        const VkClearColorValue *color, uint32_t count, const VkImageSubresourceRange *ranges) {
    (void)cb; (void)image; (void)layout; (void)color; (void)count; (void)ranges;
}

VKAPI_ATTR void VKAPI_CALL test_copy_image(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst,
        VkImageLayout dl, uint32_t count, const VkImageCopy *regions) {
    (void)cb; (void)src; (void)sl; (void)dst; (void)dl; (void)count; (void)regions;
}

VKAPI_ATTR VkResult VKAPI_CALL test_create_shader_module(VkDevice dev, const VkShaderModuleCreateInfo *info,
        const VkAllocationCallbacks *callbacks, VkShaderModule *module) {
    (void)dev; (void)info; (void)callbacks;
    if (shader_module_result != VK_SUCCESS) return shader_module_result;
    *module = (VkShaderModule)(uintptr_t)0x51a0;
    return VK_SUCCESS;
}

static VkResult fence_result = VK_SUCCESS;
static int fence_timeouts;

VKAPI_ATTR VkResult VKAPI_CALL test_wait_for_fences(VkDevice dev, uint32_t count, const VkFence *fences,
        VkBool32 all, uint64_t timeout) {
    (void)dev; (void)all; (void)timeout;
    assert(count == 1 && fences == &frames[(frame_number - 1) % FRAMES].fence);
    ++waits;
    if (fence_timeouts) {
        --fence_timeouts;
        return VK_TIMEOUT;
    }
    return fence_result;
}

VKAPI_ATTR VkResult VKAPI_CALL test_create_buffer(VkDevice dev, const VkBufferCreateInfo *info,
        const VkAllocationCallbacks *callbacks, VkBuffer *buffer) {
    (void)dev; (void)callbacks;
    *buffer = (VkBuffer)(uintptr_t)info->size;
    ++buffers_created;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL test_buffer_requirements(VkDevice dev, VkBuffer buffer, VkMemoryRequirements *need) {
    (void)dev;
    *need = (VkMemoryRequirements){.size = (uintptr_t)buffer, .memoryTypeBits = 1};
}

VKAPI_ATTR VkResult VKAPI_CALL test_bind_buffer(VkDevice dev, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    (void)dev; (void)buffer; (void)memory; (void)offset;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL test_map_memory(VkDevice dev, VkDeviceMemory memory, VkDeviceSize offset,
        VkDeviceSize size, VkMemoryMapFlags flags, void **mapped) {
    (void)dev; (void)memory; (void)offset; (void)flags;
    mapped_buffer = malloc(size);
    assert(mapped_buffer);
    *mapped = mapped_buffer;
    return VK_SUCCESS;
}

VKAPI_ATTR VkDeviceAddress VKAPI_CALL test_buffer_address(VkDevice dev, const VkBufferDeviceAddressInfo *info) {
    (void)dev; (void)info;
    return chunk_address + (VkDeviceAddress)(buffers_created - 1) * 0x10000000ull;
}

VKAPI_ATTR void VKAPI_CALL test_destroy_buffer(VkDevice dev, VkBuffer buffer, const VkAllocationCallbacks *callbacks) {
    (void)dev; (void)buffer; (void)callbacks;
    ++destroyed_buffers;
}

/* These entry points belong to replay or initialization, outside these tests. */
static uint32_t dropped_present_images;
void vwgpu_presenter_drop_image(uint64_t vk_image) { (void)vk_image; ++dropped_present_images; }
void vwgpu_register_shutdown(void (*fn)(void)) { (void)fn; }
const uint32_t *vwgpu_blur_shader(uint32_t *bytes) {
    static const uint32_t dummy[] = {0x07230203};
    *bytes = sizeof(dummy);
    return dummy;
}
void vwgpu_queue_lock(void) { abort(); }
void vwgpu_queue_unlock(void) { abort(); }
void native_dump_frame(NativeList *lists, const char *path) { (void)lists; (void)path; abort(); }
void native_list_free(NativeList *list) { (void)list; abort(); }
int vwgpu_vulkan_handles(void **instance, void **physical, void **device, void **queue, uint32_t *family) {
    (void)instance; (void)physical; (void)device; (void)queue; (void)family;
    abort();
}
const char *runtime_file_user_dir(void) { abort(); }
const char *runtime_file_app_dir(void) { abort(); }
int ns_convert_all(const char *eboot, const char *out_dir) { (void)eboot; (void)out_dir; abort(); }

static Image test_image(uint32_t index, VkDeviceSize bytes) {
    return (Image){.image = (VkImage)(uintptr_t)1, .memory = (VkDeviceMemory)(uintptr_t)bytes,
                   .index = index, .bytes = bytes};
}

static unsigned pass_begins, pass_ends;
static VkRenderingAttachmentInfo attachment;
VKAPI_ATTR void VKAPI_CALL test_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *info) {
    (void)cb;
    assert(pass_begins == pass_ends);
    assert(info->renderArea.extent.width == 32 && info->renderArea.extent.height == 16);
    attachment = info->pColorAttachments[0];
    ++pass_begins;
}
VKAPI_ATTR void VKAPI_CALL test_end_rendering(VkCommandBuffer cb) {
    (void)cb;
    assert(pass_begins == pass_ends + 1);
    ++pass_ends;
}

static void test_clear_pass(void) {
    reset_state();
    targets[0] = (Target){.address = 0x1000, .width = 32, .height = 16, .image = test_image(1, 2048)};
    map_set(&target_map, targets[0].address, 1);
    struct { NativeCommand hdr; uint32_t w[6]; } fill = {
        .hdr = {.op = NC_FILL, .bytes = 24}, .w = {0x1000, 0, 512, 1, 0xff0080ff, 0}};
    NativeList list = {.data = (uint8_t *)&fill, .used = sizeof(fill)};
    replay(&list);
    assert(pass_begins == 1 && pass_ends == 1 && !state.rendering);
    assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && attachment.storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    const float *rgba = attachment.clearValue.color.float32;
    assert(rgba[0] == 1 && rgba[1] == 128 / 255.0f && rgba[2] == 0 && rgba[3] == 1);
    replay(&list);
    assert(pass_begins == 1 && pass_ends == 1);
    fill.w[4] = 0;
    replay(&list);
    assert(pass_begins == 2 && pass_ends == 2 && attachment.clearValue.color.float32[0] == 0);
    begin_rendering(targets, &attachment.clearValue.color);
    begin_rendering(targets, NULL);
    assert(pass_begins == 3 && pass_ends == 2);
    end_rendering();
    begin_rendering(targets, NULL);
    assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    end_rendering();
    replay(&list);
    assert(pass_begins == 5 && pass_ends == 5);
}

static void test_pressure(void) {
    reset_state();
    frame_number = 10;
    completed_frame = 8;
    frame = &frames[frame_number % FRAMES];
    texture_slots = texture_count = 3;
    texture_bytes = 30;
    for (uint32_t i = 0; i < texture_slots; ++i) {
        textures[i] = (Texture){.address = 0x1000 + i * 0x100, .used = 8 + i, .image = test_image(i, 10)};
        map_set(&texture_map, textures[i].address, i + 1);
    }
    Target *old = &targets[0];
    *old = (Target){.image = test_image(3, 20)};
    frames[9 % FRAMES].retired_targets = old;
    Ring *spill = calloc(1, sizeof(*spill));
    spill->buffer = (VkBuffer)(uintptr_t)5;
    spill->memory = (VkDeviceMemory)(uintptr_t)5;
    spill->size = 5;
    frames[9 % FRAMES].upload.next = spill;
    ring_bytes = 5;
    overflow_chunk_count = 1;
    target_count = 1;
    target_bytes = 20;

    VkMemoryAllocateInfo info = {.allocationSize = 10};
    VkDeviceMemory memory;
    allocate_device_memory(&info, &memory, "image");
    assert(freed == 10 && destroyed_images == 1 && waits == 0);
    assert(texture_count == 2 && texture_slot() == &textures[0]);
    assert(map_get(&texture_map, textures[0].address) == 0);
    assert(map_get(&texture_map, textures[2].address) == 3);

    /* Needs 35 bytes: waits on frame 9, reclaims retired target (20) + upload overflow (5) + texture[1] (10). */
    info.allocationSize = 35;
    allocate_device_memory(&info, &memory, "image");
    assert(freed == 45 && destroyed_images == 3 && destroyed_buffers == 1 && waits == 1);
    assert(completed_frame == 9);
    assert(target_count == 0 && !target_bytes && free_targets == old);
    assert(frames[9 % FRAMES].upload.next == NULL && overflow_chunk_count == 0 && ring_bytes == 0);
    assert(texture_count == 1 && texture_bytes == 10 && textures[2].image.image);
    assert(map_get(&texture_map, textures[2].address) == 3);
}

static uint32_t indirect_calls, indirect_counts[4], indirect_offsets[4];
VKAPI_ATTR void VKAPI_CALL test_draw_indirect(VkCommandBuffer cb, VkBuffer buffer, VkDeviceSize offset,
                                              uint32_t count, uint32_t stride) {
    (void)cb; (void)buffer;
    assert(indirect_calls < 4 && stride == sizeof(VkDrawIndexedIndirectCommand));
    indirect_offsets[indirect_calls] = offset / stride;
    indirect_counts[indirect_calls++] = count;
}

static void test_instanced_index_runs(void) {
    reset_state();
    VkDrawIndexedIndirectCommand commands[8] = {0};
    frame->indirect.mapped = (uint8_t *)commands;
    uint32_t uploaded[32] = {0};
    frame->index = (Ring){.mapped = (uint8_t *)uploaded, .size = sizeof(uploaded)};
    frame->index_chunk = &frame->index;
    const uint16_t a[] = {0, 1, 2}, b[] = {0, 1, 2}, c[] = {0, 1, 3};
    max_draw_indirect = 2;
    enqueue_draw(0, 3, (const uint8_t *)a, 2, 3, GNM_PRIM_LIST);
    enqueue_draw(1, 3, (const uint8_t *)b, 2, 3, GNM_PRIM_LIST);
    enqueue_draw(2, 3, (const uint8_t *)c, 2, 3, GNM_PRIM_LIST);
    enqueue_draw(3, 3, (const uint8_t *)c, 2, 3, GNM_PRIM_LIST);
    enqueue_draw(4, 3, (const uint8_t *)c, 2, 3, GNM_PRIM_FAN);
    flush_draws();
    assert(indirect_calls == 2 && indirect_counts[0] == 2 && indirect_counts[1] == 1);
    assert(indirect_offsets[0] == 0 && indirect_offsets[1] == 4);
    assert(commands[0].firstInstance == 0 && commands[0].instanceCount == 2 && commands[0].firstIndex == 0);
    assert(commands[1].firstInstance == 2 && commands[1].instanceCount == 2 && commands[1].firstIndex == 3);
    assert(commands[4].firstInstance == 4 && commands[4].instanceCount == 1);
    enqueue_draw(5, 3, (const uint8_t *)c, 2, 3, GNM_PRIM_FAN);
    flush_draws();
    assert(indirect_counts[2] == 1 && commands[5].firstInstance == 5 && commands[5].firstIndex == 9);
    assert(frame->index.used == 12 * sizeof(uint32_t));
    assert(uploaded[2] == 2 && uploaded[5] == 3 && uploaded[8] == 3);
    max_draw_indirect = 0;
}

static void test_untile_padded_rows(void) {
    /* Exercise all tile tails, adjacent full tiles, padding and odd last rows.
     * Build a reference one element at a time, independent of the fast path. */
    for (unsigned bytes = 1; bytes <= 16; bytes *= 2) {
        for (unsigned w = 1; w <= 25; ++w) {
            for (unsigned h = 1; h <= 17; ++h) {
                unsigned pitch = (w + 15) & ~7u;
                uint8_t src[40 * 24 * 16], dst[25 * 17 * 16 + 2];
                memset(src, 0xff, sizeof(src));
                memset(dst, 0xcc, sizeof(dst));
                for (unsigned y = 0; y < h; ++y)
                    for (unsigned x = 0; x < w; ++x) {
                        unsigned index = (y / 8 * (pitch / 8) + x / 8) * 64;
                        for (unsigned bit = 0; bit < 3; ++bit)
                            index |= (((x >> bit) & 1) | (((y >> bit) & 1) << 1)) << (2 * bit);
                        for (unsigned k = 0; k < bytes; ++k)
                            src[index * bytes + k] = (uint8_t)((y * w + x) * bytes + k);
                    }
                untile(src, dst + 1, w, h, pitch, bytes);
                assert(dst[0] == 0xcc && dst[1 + w * h * bytes] == 0xcc);
                for (unsigned i = 0; i < w * h * bytes; ++i) assert(dst[1 + i] == (uint8_t)i);
            }
        }
    }
}

/* More than 4 MiB, with a partial last tile in both directions. Compare
 * the parallel bands with a single call to the verified row routine. */
static void test_untile_parallel_bands(void) {
    enum { W = 2049, PITCH = 2064, H = 515, BYTES = 4 };
    uint8_t *src = malloc((size_t)PITCH * ((H + 7) & ~7) * BYTES);
    uint8_t *dst = malloc((size_t)W * H * BYTES);
    uint8_t *ref = malloc((size_t)W * H * BYTES);
    assert(src && dst && ref);
    for (size_t i = 0; i < (size_t)PITCH * ((H + 7) & ~7) * BYTES; ++i)
        src[i] = (uint8_t)(i ^ (i >> 8) ^ (i >> 16));
    untile(src, dst, W, H, PITCH, BYTES);
    untile_rows(src, ref, W, PITCH, BYTES, 0, H);
    assert(!memcmp(dst, ref, (size_t)W * H * BYTES));
    free(src);
    free(dst);
    free(ref);
}

static void test_active_atlas_change(void) {
    reset_state();
    enum { SPAN = 256 << 10 };
    static uint8_t pixels[2][SPAN], staging[4 * SPAN];
    frame->upload = (Ring){.mapped = staging, .size = sizeof(staging)};
    texture_count = texture_slots = 2;
    for (unsigned i = 0; i < 2; ++i) {
        const uintptr_t addr = (uintptr_t)pixels[i];
        Texture *x = &textures[i];
        *x = (Texture){.address = addr, .span = SPAN, .image = test_image(i + 1, SPAN),
            .source = {.address = addr, .width = 256, .height = 256, .pitch = 256, .tiling = 8,
                       .format = GNM_FMT_8_8_8_8, .number = GNM_NUM_UNORM}};
        map_set(&texture_map, addr, i + 1);
        texture_fill(x);
        pixels[i][4096] ^= 0x40;
        assert(memory_sample_hash(pixels[i], SPAN) == x->hash);
    }
    const uint64_t before = texture_reloads;
    for (unsigned i = 0; i < 4; ++i) {
        ++frame_number;
        textures_check();
        for (int j = 0; j < 2; ++j) textures[j].used = frame_number;
    }
    assert(texture_reloads == before + 2);
    assert(staging[2 * SPAN + 4096] == 0x40 && staging[3 * SPAN + 4096] == 0x40);
}

static void test_reload_batch(void) {
    /* Any single bit in a sampled block can be the only changed channel. */
    uint8_t block[64] = {0};
    const uint64_t original = memory_sample_hash(block, sizeof(block));
    for (size_t i = 0; i < sizeof(block) * 8; ++i) {
        block[i / 8] = 1u << (i % 8);
        assert(memory_sample_hash(block, sizeof(block)) != original);
        block[i / 8] = 0;
    }
    reset_state();
    uint8_t pixels[2][64] = {{1}, {2}}, staging[1024];
    frame->upload = (Ring){.mapped = staging, .size = sizeof(staging)};
    texture_count = texture_slots = 2;
    for (unsigned i = 0; i < 2; ++i) {
        const uintptr_t addr = (uintptr_t)pixels[i];
        textures[i] = (Texture){.address = addr, .span = 64, .image = test_image(i + 1, 64),
            .source = {.address = addr, .width = 4, .height = 4, .pitch = 4, .tiling = 8,
                       .format = GNM_FMT_8_8_8_8, .number = GNM_NUM_UNORM}};
        map_set(&texture_map, addr, i + 1);
    }
    trace_reload = 1;
    reload_barriers = reload_copies = 0;
    textures_check();
    assert(reload_barriers == 2 && reload_copies == 2 && texture_reloads == 2);
    textures_check();
    assert(reload_barriers == 2 && reload_copies == 2);
    trace_reload = 0;
}

static void test_superseded_texture_and_pitch_identity(void) {
    reset_state();
    enum { SPAN = 256 << 10 };
    static uint8_t upload_mem[2 * SPAN + 4096];
#ifdef _WIN32
    uint8_t *page = VirtualAlloc((void *)0x10000000ull, SPAN, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    assert(page != NULL);
    uint8_t *pixels = page;
#else
    uint8_t *page = mmap((void *)0x10000000ull, SPAN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    uint8_t *pixels = page;
#endif
    memset(pixels, 0x11, 512);
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    frame_number = 5;
    completed_frame = 3;
    frame = &frames[frame_number % FRAMES];
    frame->upload = (Ring){.mapped = upload_mem, .size = sizeof(upload_mem), .used = 0};
    available = 1024;

    /* Encode two GNM T# descriptors at the same 256-byte aligned address that differ ONLY in pitch (4 vs 8). */
    uint64_t q1[4] = {0}, q2[4] = {0};
    const uint64_t addr = (uint64_t)(uintptr_t)pixels;
    assert((((addr >> 8) & ((1ull << 38) - 1)) << 8) == addr);
    q1[0] = ((addr >> 8) & ((1ull << 38) - 1)) | ((uint64_t)GNM_FMT_8_8_8_8 << 52) | ((uint64_t)GNM_NUM_UNORM << 58);
    q1[1] = (4ull - 1) | ((4ull - 1) << 14) | (4ull << 32) | (5ull << 35) | (6ull << 38) | (7ull << 41) | (8ull << 52);
    q1[2] = (4ull - 1) << 13;
    memcpy(q2, q1, sizeof(q1));
    q2[2] = (8ull - 1) << 13;

    const uint32_t idx1 = texture_index((const uint8_t *)q1);
    assert(texture_count == 1 && textures[0].source.pitch == 4);
    /* Superseded at the same address by a pitch-only change: must create a new texture. */
    const uint32_t idx2 = texture_index((const uint8_t *)q2);
    assert(idx2 != idx1 && texture_count == 2 && textures[1].source.pitch == 8);
    assert(map_get(&texture_map, addr) == 2);

    /* Also add an older active texture to confirm superseded textures are evicted first. */
    const uint64_t addr2 = (uint64_t)(uintptr_t)(pixels + 256);
    textures[2] = (Texture){.address = addr2, .span = 64, .hash = memory_sample_hash(pixels + 256, 64),
                            .used = 1, .image = test_image(9, 64)};
    map_set(&texture_map, addr2, 3);
    texture_slots = texture_count = 3;
    texture_bytes += 64;

    /* Advance past frame 5 and mutate backing memory: textures_check must NOT refresh superseded [0]. */
    textures[0].used = 5;
    textures[1].used = 7;
    frame_number = 8;
    completed_frame = 6;
    frame = &frames[frame_number % FRAMES];
    frame->upload = (Ring){.mapped = upload_mem, .size = sizeof(upload_mem), .used = 0};
    memset(pixels, 0x22, 256);
    textures_check();
    assert(textures[0].used == 5);  /* dead layout was NOT re-uploaded or pinned */
    assert(textures[1].used == 8);  /* live layout WAS refreshed */

    /* Inactive images must not upload or become pinned until requested again. */
    frame_number = 12;
    pixels[0] ^= 1;
    const uint64_t reloads = texture_reloads;
    textures_check();
    assert(texture_reloads == reloads && textures[1].used == 8);
    assert(texture_index((const uint8_t *)q2) == idx2);
    assert(texture_reloads == reloads + 1 && textures[1].used == 12);
    assert(texture_index((const uint8_t *)q2) == idx2 && texture_reloads == reloads + 1);

    /* Under memory pressure, superseded textures[0] is evicted ahead of older active textures[2]. */
    available = 0;
    VkMemoryAllocateInfo info = {.allocationSize = 64};
    VkDeviceMemory mem;
    allocate_device_memory(&info, &mem, "buffer");
    assert(!textures[0].image.image && textures[2].image.image);
    assert(map_get(&texture_map, addr) == 2);

    /* The periodic sample misses byte 4096. Rebinding must still see the new texel. */
    available = 1024;
    memset(pixels, 0, SPAN);
    q1[1] = (q1[1] & ~0xfffffffull) | 255ull | (255ull << 14);
    q1[2] = 255ull << 13;
    const uint32_t atlas = texture_index((const uint8_t *)q1);
    const uint64_t before = memory_sample_hash(pixels, SPAN);
    pixels[4096] = 0x7a;
    assert(before == memory_sample_hash(pixels, SPAN));
    frame_number += 2;
    const uint64_t uploaded = texture_reloads;
    assert(texture_index((const uint8_t *)q1) == atlas);
    assert(texture_reloads == uploaded + 1);
    assert(upload_mem[frame->upload.used - SPAN + 4096] == 0x7a);
    frame_number += 2;
    assert(texture_index((const uint8_t *)q1) == atlas && texture_reloads == uploaded + 1);
#ifdef _WIN32
    VirtualFree(page, 0, MEM_RELEASE);
#else
    munmap(page, SPAN);
#endif
}

static void test_early_frame_and_fragmentation_and_too_many_objects(void) {
    reset_state();
    /* Frame 2 with FRAMES == 2: completed_frame is still 0, so evicting frame-1 texture must wait. */
    frame_number = 2;
    completed_frame = 0;
    frame = &frames[frame_number % FRAMES];
    textures[0] = (Texture){.address = 0x2000, .used = 1, .image = test_image(1, 10)};
    textures[1] = (Texture){.address = 0x3000, .used = 1, .image = test_image(2, 10)};
    map_set(&texture_map, 0x2000, 1);
    map_set(&texture_map, 0x3000, 2);
    texture_slots = texture_count = 2;
    texture_bytes = 20;

    /* First two allocations fail with VK_ERROR_TOO_MANY_OBJECTS even after freeing 10 bytes (fragmentation/count). */
    forced_fail_code = VK_ERROR_TOO_MANY_OBJECTS;
    forced_oom_retries = 2;
    available = 0;
    VkMemoryAllocateInfo info = {.allocationSize = 10};
    VkDeviceMemory mem;
    allocate_device_memory(&info, &mem, "buffer");
    assert(waits == 1 && completed_frame == 1);
    assert(texture_count == 0 && destroyed_images == 2);
}

static void test_vertex_overflow(void) {
    reset_state();
    enum { BASE_SIZE = 64 << 20 };
    static uint8_t base[4];
    frame = &frames[0];
    frame->vertex = (Ring){.mapped = base, .size = BASE_SIZE, .used = BASE_SIZE - 64, .address = 0x200000000ull};
    frame->vertex_chunk = &frame->vertex;
    available = 128 << 20;
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const uint8_t bytes[] = {1, 2, 3, 4};
    const VkDeviceAddress first = vertex_put(bytes, sizeof(bytes));
    uint8_t *first_mapped = mapped_buffer;
    assert(first == chunk_address);
    assert(!memcmp(first_mapped, bytes, sizeof(bytes)) && buffers_created == 1);
    assert(vertex_put(bytes, sizeof(bytes)) == chunk_address + 4);
    assert(frame->vertex.used == BASE_SIZE - 64);

    /* Force a second chunk (>16 MiB) and confirm first chunk's bytes and address stay intact. */
    const size_t huge_size = (17u << 20);
    uint8_t *huge = malloc(huge_size);
    assert(huge);
    memset(huge, 0x5a, huge_size);
    const VkDeviceAddress second = vertex_put(huge, huge_size);
    uint8_t *second_mapped = mapped_buffer;
    assert(second != first && buffers_created == 2);
    assert(!memcmp(first_mapped, bytes, sizeof(bytes)));
    assert(second_mapped[0] == 0x5a && second_mapped[huge_size - 1] == 0x5a);

    /* Reusing the frame slot reuses existing chunks without re-allocating. */
    frame->vertex_chunk = &frame->vertex;
    assert(vertex_put(bytes, sizeof(bytes)) == first);
    assert(buffers_created == 2);
    free(huge);
    free(first_mapped);
    free(second_mapped);
    free(frame->vertex.next->next);
    free(frame->vertex.next);
}

static void test_constants_and_index_overflow(void) {
    reset_state();
    static uint8_t base_c[CONSTANT_RANGE + 256];
    static uint8_t base_i[16];
    frame = &frames[0];
    frame->constants = (Ring){.mapped = base_c, .size = sizeof(base_c), .used = sizeof(base_c) - CONSTANT_RANGE,
                              .address = 0x300000000ull};
    frame->constants_chunk = &frame->constants;
    frame->index = (Ring){.buffer = (VkBuffer)(uintptr_t)0x77, .mapped = base_i, .size = sizeof(base_i), .used = 12};
    frame->index_chunk = &frame->index;
    available = 128 << 20;
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    /* Spill constants into a new chunk and confirm bytes and address. */
    const uint8_t cdata[16] = {9, 8, 7, 6, 5, 4, 3, 2};
    const VkDeviceAddress caddr = constants_put(cdata, sizeof(cdata));
    uint8_t *cmapped = mapped_buffer;
    assert(caddr != frame->constants.address && !memcmp(cmapped, cdata, sizeof(cdata)));

    /* Spill index buffer into a new chunk (16 bytes > 4 bytes remaining). */
    VkBuffer ibuf = VK_NULL_HANDLE;
    uint8_t *imapped = NULL;
    const VkDeviceSize ioff = index_reserve(16, &ibuf, &imapped);
    assert(ioff == 0 && ibuf != frame->index.buffer && imapped == mapped_buffer);
    free(cmapped);
    free(imapped);
    free(frame->constants.next);
    free(frame->index.next);
}

static void test_map_full_does_not_hang(void) {
    reset_state();
    static Map m;
    memset(&m, 0, sizeof(m));
    for (uint32_t i = 0; i < MAP_SIZE; ++i)
        assert(map_set(&m, i + 1, i + 10));
    /* Table is 100% full: lookups and inserts must terminate cleanly without hanging. */
    assert(map_get(&m, 999999) == 0);
    assert(map_set(&m, 999999, 1) == 0);
    assert(map_get(&m, 42) == 51);
    map_remove(&m, 42);
    assert(map_get(&m, 42) == 0);
    assert(map_set(&m, 999999, 7) == 1);
    assert(map_get(&m, 999999) == 7);

    /* known_pipeline_map caps gracefully at MAP_SIZE / 2 without ever saturating. */
    for (uint32_t i = 0; i < MAP_SIZE; ++i)
        (void)pipeline_key_add((PipelineKey){i, 3, 4, 15, 3});
    assert(known_pipeline_count == MAP_SIZE / 2);
}

static void test_present_snapshot_and_shown_eviction(void) {
    reset_state();
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    available = 1024 * 1024;

    /* Publish initial 10x20 image for display address 0x100 on slot 0. */
    Target d1 = {.address = 0x100, .width = 10, .height = 20, .image = test_image(1, 64)};
    present_copy(&d1);
    present_publish();
    void *img = NULL;
    uint32_t w = 0, h = 0;
    assert(native_present_image(0x100, &img, &w, &h) && img && w == 10 && h == 20);
    void *first_img = img;

    /* Cycle presents to wrap back to slot 0, then resize slot 0 WITHOUT publishing yet. */
    for (int i = 0; i < PRESENTS - 1; ++i) {
        Target other = {.address = 0x200 + (uint64_t)i * 0x100, .width = 10, .height = 20, .image = test_image(2, 64)};
        present_copy(&other);
        present_publish();
    }
    Target resized = {.address = 0x100, .width = 14, .height = 24, .image = test_image(1, 64)};
    present_copy(&resized);
    /* Before present_publish(), flip thread must STILL see the old committed snapshot! */
    assert(native_present_image(0x100, &img, &w, &h) && img == first_img && w == 10 && h == 20);
    present_publish();
    assert(native_present_image(0x100, &img, &w, &h) && img != first_img && w == 14 && h == 24);

    /* Publishing more than SHOWN_MAX unique addresses evicts oldest instead of dropping new ones. */
    for (uint32_t i = 0; i < SHOWN_MAX + 4; ++i) {
        Target t = {.address = 0x10000 + (uint64_t)i * 0x100, .width = 10, .height = 20, .image = test_image(3, 64)};
        present_copy(&t);
        present_publish();
    }
    assert(native_present_image(0x10000 + (uint64_t)(SHOWN_MAX + 3) * 0x100, &img, &w, &h));
}

static void test_draw_early_scissor_and_viewport_culling(void) {
    reset_state();
    Target tgt = {.address = 0x5000, .width = 1280, .height = 720, .image = test_image(1, 64)};
    state.target = &tgt;
    state.mask = 0xf;
    state.vs_program = 0;
    state.ps_program = 0;
    state.prim = GNM_PRIM_LIST;
    state.viewport[0] = 0; state.viewport[1] = 0; state.viewport[2] = 1280; state.viewport[3] = 720;
    state.scissor[0] = 500; state.scissor[1] = 500; state.scissor[2] = 500; state.scissor[3] = 600; /* empty scissor */

    NativeDraw d = {.index_count = 3, .index_bytes = 2, .vertex_count = 3, .stream_count = 0, .range_count = 0};
    draw((const uint8_t *)&d);
    assert(frame->record_count == 0 && skips[SKIP_SCISSOR] == 1);

    /* Zero-sized viewport must also skip cleanly before touching records. */
    state.scissor[0] = 0; state.scissor[1] = 0; state.scissor[2] = 1280; state.scissor[3] = 720;
    state.viewport[2] = 0;
    draw((const uint8_t *)&d);
    assert(frame->record_count == 0 && skips[SKIP_SCISSOR] == 2);

    /* Out-of-bounds range_count must skip instead of overflowing stack array. */
    state.viewport[2] = 1280;
    d.range_count = 33;
    draw((const uint8_t *)&d);
    assert(frame->record_count == 0 && skips[SKIP_FORMAT] == 1);
}

static VkPipeline destroyed_pipeline;
VKAPI_ATTR void VKAPI_CALL test_destroy_pipeline(VkDevice dev, VkPipeline handle, const VkAllocationCallbacks *allocator) {
    (void)dev; (void)allocator;
    destroyed_pipeline = handle;
}

static void test_warmed_pipeline_selection(void) {
    reset_state();
    const VkPipeline handle = (VkPipeline)(uintptr_t)0x1234;
    const PipelineKey key = {11, 22, 33, 15, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    assert(!warmed_pipeline(key));
    publish_pipeline(key, handle);
    assert(warmed_pipeline(key) == handle);
    assert(!warmed_pipeline((PipelineKey){12, 22, 33, 15, key.topology}));
    assert(!warmed_pipeline((PipelineKey){11, 23, 33, 15, key.topology}));
    assert(!warmed_pipeline((PipelineKey){11, 22, 34, 15, key.topology}));
    assert(!warmed_pipeline((PipelineKey){11, 22, 33, 7, key.topology}));
    assert(!warmed_pipeline((PipelineKey){11, 22, 33, 15, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP}));
    programs[0].hash = key.vs;
    programs[1].hash = key.ps;
    state.blend = key.blend;
    state.mask = key.mask;
    assert(pipeline_create(0, 1, key.topology) == handle);
    assert(pipeline_count == 1 && !pipeline_cache_dirty);
    for (uint32_t i = 1; i < WARM_HANDLES; ++i)
        publish_pipeline((PipelineKey){i, 0, 0, 0, 0}, (VkPipeline)(uintptr_t)i);
    assert(!destroyed_pipeline);
    publish_pipeline((PipelineKey){0}, (VkPipeline)(uintptr_t)0xabcd);
    assert(destroyed_pipeline == (VkPipeline)(uintptr_t)0xabcd);
    assert(warmed_count == WARM_HANDLES && warmed_pipeline(key) == handle);
}

static void test_pipeline_storage(void) {
    VkPhysicalDeviceProperties gpu = {.vendorID=0x1002, .deviceID=0x1234, .driverVersion=17};
    VkPipelineCacheHeaderVersionOne h = {.headerSize=sizeof(h),
        .headerVersion=VK_PIPELINE_CACHE_HEADER_VERSION_ONE, .vendorID=gpu.vendorID, .deviceID=gpu.deviceID};
    pipeline_cache_path(&gpu, 0);
    char original[sizeof(pipeline_path)];
    strcpy(original, pipeline_path);
    pipeline_cache_path(&gpu, 1);
    assert(strcmp(original, pipeline_path));
    ++gpu.driverVersion;
    pipeline_cache_path(&gpu, 0);
    assert(strcmp(original, pipeline_path));
    assert(cache_matches(&h, sizeof(h), &gpu));
    assert(!cache_matches(&h, sizeof(h)-1, &gpu));
    assert(!cache_matches(&h, MAX_CACHE_BYTES+1, &gpu));
    ++gpu.deviceID;
    assert(!cache_matches(&h, sizeof(h), &gpu));
    --gpu.deviceID;
    ++gpu.pipelineCacheUUID[0];
    assert(!cache_matches(&h, sizeof(h), &gpu));
    --gpu.pipelineCacheUUID[0];
    FILE *file=tmpfile();
    assert(file);
    size_t bytes=1;
    assert(fwrite(&h,sizeof(h),1,file)==1);
    assert(!pipeline_cache_read(file,&gpu,&bytes) && !bytes);
    assert(!fseek(file,0,SEEK_END));
    uint64_t checksum=memory_hash((const uint8_t *)&h,sizeof(h));
    assert(fwrite(&checksum,sizeof(checksum),1,file)==1);
    void *loaded=pipeline_cache_read(file,&gpu,&bytes);
    assert(loaded && bytes==sizeof(h) && !memcmp(loaded,&h,sizeof(h)));
    free(loaded);
    assert(!fseek(file,sizeof(h),SEEK_SET));
    ++checksum;
    assert(fwrite(&checksum,sizeof(checksum),1,file)==1);
    assert(!pipeline_cache_read(file,&gpu,&bytes) && !bytes);
    fclose(file);
}

static void test_fast_blur_selection(void) {
    reset_state();
    fast_blur = 1;
    assert(module_load(0x8eb82c2au) == (VkShaderModule)(uintptr_t)0x51a0);
    fast_blur = 0;
    VkPhysicalDeviceProperties gpu = {.vendorID = 0x1002, .deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU};
    assert(use_fast_blur(&gpu, NULL, NULL));
    assert(!use_fast_blur(&gpu, "0", NULL));
    assert(!use_fast_blur(&gpu, "1", "custom"));
    gpu.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    assert(!use_fast_blur(&gpu, NULL, NULL));
    assert(use_fast_blur(&gpu, "1", NULL));
    gpu.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    gpu.vendorID = 0x8086;
    assert(!use_fast_blur(&gpu, NULL, NULL));
}

static void test_corrupt_shader_module_fails_gracefully(void) {
    reset_state();
#ifdef _WIN32
    const char *tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = getenv("TMP");
    if (!tmp || !*tmp) tmp = ".";
#else
    const char *tmp = "/tmp";
#endif
    snprintf(shader_dir, sizeof(shader_dir), "%s", tmp);
    char path[sizeof(shader_dir) + 32];
    /* 3-byte truncated .spv: must return VK_NULL_HANDLE without aborting. */
    snprintf(path, sizeof(path), "%s/deadbeef.spv", shader_dir);
    FILE *f = fopen(path, "wb");
    assert(f);
    fwrite("abc", 1, 3, f);
    fclose(f);
    assert(module_load(0xdeadbeefu) == VK_NULL_HANDLE);
    remove(path);

    /* Valid size but vkCreateShaderModule fails: must return VK_NULL_HANDLE without aborting. */
    snprintf(path, sizeof(path), "%s/deadc0de.spv", shader_dir);
    f = fopen(path, "wb");
    assert(f);
    const uint32_t bad[4] = {1, 2, 3, 4};
    fwrite(bad, 4, 4, f);
    fclose(f);
    shader_module_result = VK_ERROR_INVALID_SHADER_NV;
    assert(module_load(0xdeadc0deu) == VK_NULL_HANDLE);
    remove(path);
}

static void test_sustained_vram_pressure_churn(void) {
    reset_state();
    available = 512;
    for (uint64_t f = 2; f <= 200; ++f) {
        frame_number = f;
        completed_frame = f - 2;
        frame = &frames[f % FRAMES];
        /* Retire a target on the previous frame to mimic battle/map transitions. */
        Frame *prev = &frames[(f - 1) % FRAMES];
        if (!prev->retired_targets) {
            Target *rt = free_targets ? free_targets : &targets[target_slots++];
            if (rt == free_targets) free_targets = rt->next;
            VkDeviceMemory tmem = VK_NULL_HANDLE;
            const VkMemoryAllocateInfo tinfo = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 64};
            allocate_device_memory(&tinfo, &tmem, "image");
            *rt = (Target){.address = 0x9000 + f, .width = 64, .height = 64,
                           .image = {.image = (VkImage)(uintptr_t)1, .memory = tmem, .view = (VkImageView)(uintptr_t)1,
                                     .index = 1, .bytes = 64}};
            target_count++;
            target_bytes += 64;
            rt->next = prev->retired_targets;
            prev->retired_targets = rt;
        }
        /* Allocate and supersede textures across frames under a tight VRAM budget. */
        Texture *slot = texture_slot();
        if (slot) {
            const uint64_t addr = 0x100000 + (f % 16) * 0x1000;
            VkDeviceMemory mem = VK_NULL_HANDLE;
            const VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 128};
            allocate_device_memory(&info, &mem, "image");
            assert(mem != VK_NULL_HANDLE);
            slot->address = addr;
            slot->used = f;
            slot->image = (Image){.image = (VkImage)(uintptr_t)1, .memory = mem, .view = (VkImageView)(uintptr_t)1,
                                  .index = (uint32_t)(slot - textures) + 1, .bytes = 128};
            assert(map_set(&texture_map, addr, (uint32_t)(slot - textures) + 1));
            texture_count++;
            texture_bytes += 128;
        }
        assert(available <= 512);
    }
    assert(texture_evictions > 0);
}

static void test_host_memory_avoids_bar_and_readback_prefers_cached(void) {
    reset_state();
    /* Typical discrete AMD (non-ReBAR 256 MiB BAR) / NVIDIA Turing+ layout:
     *   0: DEVICE_LOCAL
     *   1: DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT (256 MiB BAR!)
     *   2: HOST_VISIBLE | HOST_COHERENT (system RAM)
     *   3: HOST_VISIBLE | HOST_COHERENT | HOST_CACHED (system RAM) */
    memory_properties.memoryTypeCount = 4;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    memory_properties.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    memory_properties.memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    memory_properties.memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    assert(memory_type_host(0xf) == 2);
    assert(memory_type_readback(0xf) == 3);

    /* UMA (Intel/AMD iGPU) where only DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT exists. */
    memory_properties.memoryTypeCount = 2;
    assert(memory_type_host(0x3) == 1);
    assert(memory_type_readback(0x3) == 1);
}

static void test_small_texture_hash_and_constants_unbind_and_topology(void) {
    reset_state();
    const uint8_t a[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
    const uint8_t b[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 99};
    assert(memory_sample_hash(a, sizeof(a)) != memory_sample_hash(b, sizeof(b)));

    /* Empty slots and explicit unbinds point at this frame's zero block. */
    uint8_t storage[CONSTANT_RANGE * 3] = {0};
    constants_ring = (Ring){.address = 0x123400000ull, .mapped = storage,
                            .size = sizeof(storage), .used = CONSTANT_RANGE};
    frame->constants_chunk = &constants_ring;
    struct {
        NativeCommand bind;
        uint32_t data[8];
        NativeCommand unbind;
        uint32_t clear[6];
    } commands = {
        .bind = {.op = NC_CONSTANTS, .bytes = 32},
        .data = {GNM_STAGE_PS, 3, 8, 0, 0, 0, 1, 2},
        .unbind = {.op = NC_CONSTANTS, .bytes = 24},
        .clear = {GNM_STAGE_PS, 3, 0, 0, 0, 0}
    };
    NativeList list = {.data = (uint8_t *)&commands, .used = sizeof(commands.bind) + sizeof(commands.data)};
    replay(&list);
    assert(state.constants[1][3] == constants_ring.address + CONSTANT_RANGE);
    assert(!memcmp(storage + CONSTANT_RANGE, commands.data + 6, 8));
    list.used = sizeof(commands);
    replay(&list);
    for (unsigned stage = 0; stage < 2; ++stage)
        for (unsigned slot = 0; slot < GAME_SLOTS; ++slot)
            assert(state.constants[stage][slot] == constants_ring.address);

    /* Both stages may share a snapshot. A changed byte at the same guest
     * address must produce a separate upload and leave the first one intact. */
    struct { NativeCommand bind; uint32_t data[8]; } pair[2] = {
        {{NC_CONSTANTS, 32}, {GNM_STAGE_PS, 3, 8, 0, 100, 0, 1, 2}},
        {{NC_CONSTANTS, 32}, {GNM_STAGE_VS, 3, 8, 0, 200, 0, 1, 2}},
    };
    list = (NativeList){.data = (uint8_t *)pair, .used = sizeof(pair)};
    constants_ring.used = CONSTANT_RANGE;
    replay(&list);
    assert(state.constants[0][3] == state.constants[1][3]);
    assert(constants_ring.used == CONSTANT_RANGE + 8);
    pair[1].data[4] = 100;
    pair[1].data[7] = 3;
    constants_ring.used = CONSTANT_RANGE;
    replay(&list);
    assert(state.constants[0][3] != state.constants[1][3]);
    for (int i = 0; i < 2; ++i) {
        const VkDeviceSize at = state.constants[1 - i][3] - constants_ring.address;
        assert(!memcmp(storage + at, pair[i].data + 6, 8));
    }

    assert(topology_valid(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST));
    assert(!topology_valid(999u));
}

static void test_present_resize_retires_old_image_without_leaking(void) {
    reset_state();
    dropped_present_images = 0;
    available = 1024;
    frame_number = 2;
    Target t1 = {.address = 0x7000, .width = 100, .height = 100, .image = test_image(1, 64)};
    present_copy(&t1);
    /* Force slot 0 to be reused at a different resolution -> old present image retires on frame. */
    present_next = 0;
    Target t2 = {.address = 0x7000, .width = 200, .height = 200, .image = test_image(1, 64)};
    present_copy(&t2);
    assert(frame->retired_present_count == 1);
    const VkDeviceSize reclaimed = staging_collect(frame);
    assert(reclaimed > 0 && dropped_present_images == 1 && frame->retired_present_count == 0);
}

static void make_tsharp(uint8_t out[32], uint64_t addr, uint32_t w, uint32_t h, uint32_t pitch,
                        uint32_t fmt, uint32_t tiling) {
    uint64_t q[4] = {0};
    q[0] = ((addr >> 8) & ((1ull << 38) - 1)) | ((uint64_t)fmt << 52) | ((uint64_t)GNM_NUM_UNORM << 58);
    q[1] = (uint64_t)(w - 1) | ((uint64_t)(h - 1) << 14) | (4ull << 32) | (5ull << 35) | (6ull << 38) |
           (7ull << 41) | ((uint64_t)tiling << 52);
    q[2] = (uint64_t)(pitch - 1) << 13;
    memcpy(out, q, 32);
}

static void test_nvidia_allocation_headroom_and_stale_rt_guard(void) {
    reset_state();
    /* Proactive eviction when approaching NVIDIA's 4096 maxMemoryAllocationCount cap. */
    max_memory_allocations = 4096;
    completed_frame = 5;
    target_count = 3809;
    texture_count = 1;
    texture_slots = 1;
    textures[0] = (Texture){.address = 0x5555, .used = 2, .image = test_image(1, 64)};
    assert(map_set(&texture_map, 0x5555, 1));
    texture_bytes = 64;
    Texture *s = texture_slot();
    assert(s == &textures[0] && texture_evictions == 1);

    /* Invalid texture descriptors (null address, pitch < width, > max_image_dim) must safely
     * return dummy_texture.index instead of dereferencing NULL or aborting vkCreateImage. */
    reset_state();
    dummy_texture.index = 99;
    max_image_dim = 4096;
    uint8_t raw_null[32] = {0};
    assert(texture_index(raw_null) == 99);
    uint8_t raw_bad_pitch[32] = {0};
    make_tsharp(raw_bad_pitch, 0x10000, 128, 64, 64, GNM_FMT_8_8_8_8, 8); /* pitch 64 < width 128 */
    assert(texture_index(raw_bad_pitch) == 99);
    uint8_t raw_huge[32] = {0};
    make_tsharp(raw_huge, 0x10000, 8192, 64, 8192, GNM_FMT_8_8_8_8, 8); /* width 8192 > max_image_dim 4096 */
    assert(texture_index(raw_huge) == 99);

    /* Stale RT at same address with mismatched format must NOT hijack texture_index(). */
    targets[0] = (Target){.address = 0x80000, .width = 1280, .height = 720, .image = test_image(7, 64)};
    assert(map_set(&target_map, 0x80000, 1));
    uint8_t raw_bc1_bad_pitch[32] = {0};
    make_tsharp(raw_bc1_bad_pitch, 0x80000, 256, 256, 256, GNM_FMT_BC1, 8);
    /* Put an existing BC1 texture at 0x80000 in texture_map; texture_index must return IT (42), not RT (7). */
    textures[0] = (Texture){.address = 0x80000, .width = 256, .height = 256, .format = GNM_FMT_BC1,
                            .number = 0, .tiling = 8, .swizzle = {4, 5, 6, 7},
                            .source = {.pitch = 256}, .image = test_image(42, 64)};
    assert(map_set(&texture_map, 0x80000, 1));
    assert(texture_index(raw_bc1_bad_pitch) == 42);

    /* dualSrcBlend == 0 must fall back SRC1_* factors to SRC_* instead of violating VUID. */
    has_dual_src_blend = 0;
    assert(blend_factor(15) == VK_BLEND_FACTOR_SRC_COLOR);
    assert(blend_factor(17) == VK_BLEND_FACTOR_SRC_ALPHA);
    has_dual_src_blend = 1;
    assert(blend_factor(15) == VK_BLEND_FACTOR_SRC1_COLOR);
}

static void test_upload_overflow_chunks_and_cooldown_reclaim(void) {
    reset_state();
    memory_properties = (VkPhysicalDeviceMemoryProperties){
        .memoryTypeCount = 1,
        .memoryTypes = {{.propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT}},
    };
    static uint8_t base_mem[1024];
    static uint8_t overflow_mem[8 << 20];
    mapped_buffer = overflow_mem;
    available = 64u << 20;
    frame_number = 10;
    frame = &frames[0];
    frame->upload = (Ring){.buffer = (VkBuffer)(uintptr_t)1, .mapped = base_mem, .size = sizeof(base_mem), .used = 0};
    frame->upload_chunk = &frame->upload;

    /* Spill well past the old MAX_STAGING=256 limit (320 uploads of 4 KiB each = 1.25 MiB). */
    for (uint32_t i = 0; i < 320; ++i) {
        VkBuffer buf = VK_NULL_HANDLE;
        uint8_t *dst = NULL;
        const VkDeviceSize off = upload_reserve(4096, &buf, &dst);
        assert(buf != VK_NULL_HANDLE && dst != NULL);
        dst[0] = (uint8_t)(i & 0xff);
        dst[4095] = (uint8_t)((i ^ 0x5a) & 0xff);
        (void)off;
    }
    assert(overflow_chunk_count == 1);
    assert(frame->upload.next != NULL);
    assert(ring_bytes == (8u << 20));
    assert(ring_peak_bytes == (8u << 20));
    assert(frame->upload.next->last_used_frame == 10);

    /* Before OVERFLOW_COOLDOWN_FRAMES elapses, idle overflow chunks must NOT be freed (no thrashing). */
    frame_number = 10 + OVERFLOW_COOLDOWN_FRAMES - 1;
    assert(frame_reclaim_idle_chunks(frame, OVERFLOW_COOLDOWN_FRAMES) == 0);
    assert(overflow_chunk_count == 1 && frame->upload.next != NULL);

    /* Once cooldown elapses, idle overflow chunks are cleanly reclaimed after fence wait. */
    frame_number = 10 + OVERFLOW_COOLDOWN_FRAMES;
    const VkDeviceSize reclaimed = frame_reclaim_idle_chunks(frame, OVERFLOW_COOLDOWN_FRAMES);
    assert(reclaimed == (8u << 20));
    assert(overflow_chunk_count == 0 && frame->upload.next == NULL && ring_bytes == 0);
}

static void test_texture_soft_budget_and_thrash_guard(void) {
    reset_state();
    frame_number = 50;
    completed_frame = 48;
    texture_soft_budget = 100;
    texture_slots = texture_count = 8;
    texture_bytes = 200;
    /* Textures 0..5 are idle (used <= 48), textures 6..7 are active/in-flight (used >= 49). */
    for (uint32_t i = 0; i < 8; ++i) {
        textures[i] = (Texture){.address = 0x2000 + i * 0x100, .used = i < 6 ? 40 + i : 49 + (i - 6),
                                .image = test_image(i + 1, 25)};
        map_set(&texture_map, textures[i].address, i + 1);
    }
    /* One texture_slot() call evicts at most 4 idle textures (200 -> 100), leaving active textures untouched. */
    Texture *slot = texture_slot();
    assert(slot != NULL);
    assert(texture_count == 4 && texture_bytes == 100);
    assert(textures[6].image.image && textures[7].image.image);

    /* Push bytes over budget again and simulate a recreation surge: thrash guard must back off trimming. */
    texture_bytes = 150;
    textures_created = 40;
    texture_trim_created_mark = 0;
    const uint64_t evictions_before = texture_evictions;
    (void)texture_slot();
    assert(texture_evictions == evictions_before);
    assert(texture_trim_backoff_until == frame_number + 300);
}

static void test_fence_retry(void) {
    frame_number = 1;
    fence_timeouts = 2;
    assert(vw_wait_fence(device, &frames[0].fence, __FILE__, __LINE__) == VK_SUCCESS);
    assert(waits == 3);
    fence_timeouts = 1;
    fence_result = VK_ERROR_DEVICE_LOST;
    assert(vw_wait_fence(device, &frames[0].fence, __FILE__, __LINE__) == VK_ERROR_DEVICE_LOST);
    assert(waits == 5);
    fence_result = VK_SUCCESS;
    waits = frame_number = 0;
}

static void test_target_resize_pressure(void) {
    reset_state();
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    available = MAX_TARGETS * 64;
    frame_number = 1;
    frame = &frames[1];
    GnmTarget t = {.address = 0x1000, .height = 8};
    for (uint32_t i = 0; i < MAX_TARGETS; ++i) {
        t.width = 8 + (i & 1);
        assert(target_get(&t));
    }
    Target *last = target_of(t.address);
    Target *retired = frame->retired_targets;
    t.width = 16;
    assert(!target_get(&t));
    assert(target_of(t.address) == last && frame->retired_targets == retired);
    assert(!waits && !destroyed_images);
    frame_number = 2;
    frame = &frames[0];
    Target *replacement = target_get(&t);
    assert(replacement && replacement != last && target_of(t.address) == replacement);
    assert(waits == 1 && destroyed_images == MAX_TARGETS - 1);
    assert(frame->retired_targets == last && target_count == 2 && target_bytes == 128);
}

static void test_target_idle_eviction_and_oom(void) {
    reset_state();
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    frame_number = 20;
    completed_frame = 18;
    target_slots = target_count = 4;
    target_bytes = 400;
    /* Targets 0..1 are idle (used <= 18); target 2 is active (used == 19); target 3 is bound as state.display. */
    for (uint32_t i = 0; i < 4; ++i) {
        targets[i] = (Target){.address = 0x8000 + i * 0x100, .width = 8, .height = 8,
                              .used = i == 0 ? 10 : i == 1 ? 15 : i == 2 ? 19 : 5,
                              .image = test_image(i + 1, 100)};
        map_set(&target_map, targets[i].address, i + 1);
    }
    state.display = &targets[3];
    /* Evict LRU idle target first (target 0, used=10), never evict bound display (target 3, used=5). */
    assert(target_evict(completed_frame) == 100);
    assert(target_of(0x8000) == NULL && target_of(0x8100) != NULL && target_of(0x8300) == &targets[3]);
    assert(target_count == 3 && target_bytes == 300);
    /* Second eviction reclaims target 1 (used=15); third finds none (target 2 active, target 3 display). */
    assert(target_evict(completed_frame) == 100);
    assert(target_evict(completed_frame) == 0);
    assert(target_count == 2 && target_bytes == 200);

    /* OOM recovery must also reclaim idle render targets when no idle textures remain. */
    reset_state();
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    frame_number = 10;
    completed_frame = 8;
    target_slots = target_count = 1;
    target_bytes = 256;
    targets[0] = (Target){.address = 0x9000, .width = 8, .height = 8, .used = 5, .image = test_image(1, 256)};
    map_set(&target_map, 0x9000, 1);
    available = 0;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    const VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 128};
    allocate_device_memory(&alloc, &mem, "oom-target");
    assert(mem != VK_NULL_HANDLE && target_count == 0 && target_bytes == 0 && destroyed_images == 1);
}

static void test_draw_out_of_range_vertex(void) {
    reset_state();
    Target target = {.width = 64, .height = 64};
    state.target = &target;
    state.mask = 15;
    state.prim = GNM_PRIM_LIST;
    state.viewport[2] = state.viewport[3] = state.scissor[2] = state.scissor[3] = 64;
    struct Packet {
        NativeDraw draw;
        NativeStream stream;
        NativeRange range;
        uint32_t indices[4];
        uint8_t vertices[48];
    } packet = {
        .draw = {.index_count = 3, .index_bytes = 4, .vertex_count = 0x10000001,
                 .stream_count = 1, .range_count = 1},
        .stream = {.stride = 16, .format = GNM_FMT_32_32_32_32, .number = GNM_NUM_FLOAT},
        .range = {.bytes = 48, .data = offsetof(struct Packet, vertices)},
        .indices = {0, 1, 0x10000000}
    };
    draw((const uint8_t *)&packet);
    assert(skips[SKIP_FORMAT] == 1 && !frame->record_count && !vertex_ring.used);

    uint8_t storage[128];
    vertex_ring = (Ring){.size = sizeof(storage), .mapped = storage, .address = chunk_address};
    frame->vertex_chunk = &vertex_ring;
    RecordStream inputs[RECORD_STREAMS];
    packet.indices[2] = 2;
    packet.draw.vertex_count = 3;
    packet.range.bytes = 47;
    assert(!vertex_inputs(&packet.draw, inputs) && !vertex_ring.used);
    packet.range.bytes = 48;
    assert(vertex_inputs(&packet.draw, inputs) && vertex_ring.used == 48);
    assert(inputs[0].format == 4 && inputs[0].address_high == 1);

    vertex_ring.used = 0;
    packet.stream.format = GNM_FMT_8_8_8_8;
    packet.stream.number = GNM_NUM_UNORM;
    packet.stream.offset = 13;
    assert(!vertex_inputs(&packet.draw, inputs) && !vertex_ring.used);
}

static int flight_timeout_fired;
static void test_flight_timeout_cb(void *user) {
    flight_timeout_fired += *(int *)user;
}

static void test_flight_recorder_and_warm_dedup(void) {
    reset_state();
    assert(WARM_HANDLES == 2048);
    /* Flight recorder ring + first-timeout callback fires exactly once. */
    flight_count = 0;
    for (uint64_t f = 1; f <= 10; ++f) {
        FlightEntry e = {.frame_id = f, .draws = (uint32_t)f * 10, .passes = 3, .batch_breaks = 2,
                         .target_addr = 0x1000 + f, .target_w = 1920, .target_h = 1080,
                         .last_vs = 0xaa, .last_ps = 0xbb};
        flight_record(&e);
    }
    assert(flight_count == 10);
    assert(flight_ring[9 % FLIGHT_FRAMES].frame_id == 10);
    flight_timeout_fired = 0;
    int inc = 1;
    frame_number = 1;
    fence_timeouts = 4;
    const VwFenceContext ctx = {10, 8, 0, test_flight_timeout_cb, &inc};
    assert(vw_wait_fence_context(device, &frames[0].fence, __FILE__, __LINE__, &ctx) == VK_SUCCESS);
    assert(flight_timeout_fired == 1);
    flight_dump_on_timeout(NULL);
    frame_number = 0;

    /* Render thread steals WARM_QUEUED ownership so warm-up worker skips it. */
    const PipelineKey qk = {77, 88, 99, 15, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    warmed[warmed_count].key = qk;
    warmed[warmed_count].handle = VK_NULL_HANDLE;
    warmed[warmed_count].state = WARM_QUEUED;
    ++warmed_count;
    assert(warmed_pipeline(qk) == VK_NULL_HANDLE);
    assert(warmed[warmed_count - 1].state == WARM_FAILED);
    /* Idempotent shutdown when no worker threads are running. */
    native_render_shutdown();
    native_render_shutdown();
}

int main(void) {
    test_fence_retry();
    test_target_resize_pressure();
    test_target_idle_eviction_and_oom();
    test_draw_out_of_range_vertex();
    test_clear_pass();
    test_pressure();
    test_instanced_index_runs();
    test_untile_padded_rows();
    assert(!reserve_upload(1,"1") && !reserve_upload(0,NULL));
    assert(!reserve_upload(0,"0") && reserve_upload(0,"1"));
    whole_tiles=1;
    test_untile_padded_rows();
    {
        enum { W=512,H=512,PITCH=520 };
        uint8_t *src=malloc(PITCH*H*16), *actual=malloc(W*H*16), *expected=malloc(W*H*16);
        assert(src && actual && expected);
        for (unsigned i=0;i<PITCH*H*16;i++) src[i]=(uint8_t)(i^(i>>8)^(i>>16));
        untile(src,actual,W,H,PITCH,16);
        whole_tiles=0;
        untile(src,expected,W,H,PITCH,16);
        assert(!memcmp(actual,expected,W*H*16));
        free(src); free(actual); free(expected);
    }
    test_untile_parallel_bands();
    test_reload_batch();
    test_active_atlas_change();
    test_superseded_texture_and_pitch_identity();
    test_early_frame_and_fragmentation_and_too_many_objects();
    test_vertex_overflow();
    test_constants_and_index_overflow();
    test_map_full_does_not_hang();
    test_present_snapshot_and_shown_eviction();
    test_draw_early_scissor_and_viewport_culling();
    test_warmed_pipeline_selection();
    test_pipeline_storage();
    test_fast_blur_selection();
    test_corrupt_shader_module_fails_gracefully();
    test_sustained_vram_pressure_churn();
    test_host_memory_avoids_bar_and_readback_prefers_cached();
    test_small_texture_hash_and_constants_unbind_and_topology();
    test_present_resize_retires_old_image_without_leaking();
    test_nvidia_allocation_headroom_and_stale_rt_guard();
    test_upload_overflow_chunks_and_cooldown_reclaim();
    test_texture_soft_budget_and_thrash_guard();
    test_flight_recorder_and_warm_dedup();
    puts("Native renderer memory tests passed");
    return 0;
}
