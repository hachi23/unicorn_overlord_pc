/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the renderer's resource lifetime code with a deterministic Vulkan memory budget. */
#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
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
#define vkCmdClearColorImage test_clear_image
#define vkCmdBeginRendering test_begin_rendering
#define vkCmdDrawIndexedIndirect test_map_submit
#define vkCmdPushConstants test_map_push
#define vkCmdEndRendering test_end_rendering
#define vkCmdPipelineBarrier test_pipeline_barrier
#define vkCmdCopyBufferToImage test_copy_buffer_to_image
#define vkCmdCopyImage test_copy_image
#define vkCreateSampler test_create_sampler
#define vkCreateShaderModule test_create_shader_module
#define vkGetBufferDeviceAddress test_buffer_address
#define vkDestroyBuffer test_destroy_buffer
#define vkDestroyImageView test_destroy_image_view
#define vkDestroyImage test_destroy_image
#define vkFreeMemory test_free_memory
#define vkWaitForFences test_wait_for_fences
#include "../src/native_vk.c"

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
    known_pipeline_count = 0;
    present_next = shown_count = 0;
    shown_seq = 0;
    present_pending = -1;
    targets_created = textures_created = 0;
    texture_bytes = target_bytes = 0;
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
    (void)cb; (void)s; (void)d; (void)f; (void)mc; (void)mb; (void)bc; (void)bb; (void)ic; (void)ib;
}

VKAPI_ATTR void VKAPI_CALL test_copy_buffer_to_image(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout l,
        uint32_t count, const VkBufferImageCopy *regions) {
    (void)cb; (void)src; (void)dst; (void)l; (void)count; (void)regions;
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

VKAPI_ATTR VkResult VKAPI_CALL test_wait_for_fences(VkDevice dev, uint32_t count, const VkFence *fences,
        VkBool32 all, uint64_t timeout) {
    (void)dev; (void)all; (void)timeout;
    assert(count == 1 && fences == &frames[(frame_number - 1) % FRAMES].fence);
    ++waits;
    return VK_SUCCESS;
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
    frames[9 % FRAMES].staging_count = 1;
    frames[9 % FRAMES].staging[0].buffer = (VkBuffer)(uintptr_t)5;
    frames[9 % FRAMES].staging[0].memory = (VkDeviceMemory)(uintptr_t)5;
    frames[9 % FRAMES].staging[0].bytes = 5;
    target_count = 1;
    target_bytes = 20;

    VkMemoryAllocateInfo info = {.allocationSize = 10};
    VkDeviceMemory memory;
    allocate_device_memory(&info, &memory, "image");
    assert(freed == 10 && destroyed_images == 1 && waits == 0);
    assert(texture_count == 2 && texture_slot() == &textures[0]);
    assert(map_get(&texture_map, textures[0].address) == 0);
    assert(map_get(&texture_map, textures[2].address) == 3);

    /* Needs 35 bytes: waits on frame 9, reclaims retired target (20) + staging (5) + texture[1] (10). */
    info.allocationSize = 35;
    allocate_device_memory(&info, &memory, "image");
    assert(freed == 45 && destroyed_images == 3 && destroyed_buffers == 1 && waits == 1);
    assert(completed_frame == 9);
    assert(target_count == 0 && !target_bytes && free_targets == old);
    assert(frames[9 % FRAMES].staging_count == 0);
    assert(texture_count == 1 && texture_bytes == 10 && textures[2].image.image);
    assert(map_get(&texture_map, textures[2].address) == 3);
}

static void test_superseded_texture_and_pitch_identity(void) {
    reset_state();
    static uint8_t upload_mem[4096];
#ifdef _WIN32
    uint8_t *page = VirtualAlloc((void *)0x10000000ull, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    assert(page != NULL);
    uint8_t *pixels = page;
#else
    uint8_t *page = mmap((void *)0x10000000ull, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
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
    textures[1].used = 5;
    frame_number = 8;
    completed_frame = 6;
    frame = &frames[frame_number % FRAMES];
    frame->upload = (Ring){.mapped = upload_mem, .size = sizeof(upload_mem), .used = 0};
    memset(pixels, 0x22, 256);
    textures_check();
    assert(textures[0].used == 5);  /* dead layout was NOT re-uploaded or pinned */
    assert(textures[1].used == 8);  /* live layout WAS refreshed */

    /* Under memory pressure, superseded textures[0] is evicted ahead of older active textures[2]. */
    available = 0;
    VkMemoryAllocateInfo info = {.allocationSize = 64};
    VkDeviceMemory mem;
    allocate_device_memory(&info, &mem, "buffer");
    assert(!textures[0].image.image && textures[2].image.image);
    assert(map_get(&texture_map, addr) == 2);
#ifdef _WIN32
    VirtualFree(page, 0, MEM_RELEASE);
#else
    munmap(page, 4096);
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
    Target d1 = {.address = 0x100, .width = 10, .height = 20, .raster = {10, 20}, .image = test_image(1, 64)};
    present_copy(&d1);
    present_publish();
    void *img = NULL;
    uint32_t w = 0, h = 0;
    assert(native_present_image(0x100, &img, &w, &h) && img && w == 10 && h == 20);
    void *first_img = img;

    /* Cycle presents to wrap back to slot 0, then resize slot 0 WITHOUT publishing yet. */
    for (int i = 0; i < PRESENTS - 1; ++i) {
        Target other = {.address = 0x200 + (uint64_t)i * 0x100, .width = 10, .height = 20, .raster = {10, 20}, .image = test_image(2, 64)};
        present_copy(&other);
        present_publish();
    }
    Target resized = {.address = 0x100, .width = 14, .height = 24, .raster = {14, 24}, .image = test_image(1, 64)};
    present_copy(&resized);
    /* Before present_publish(), flip thread must STILL see the old committed snapshot! */
    assert(native_present_image(0x100, &img, &w, &h) && img == first_img && w == 10 && h == 20);
    present_publish();
    assert(native_present_image(0x100, &img, &w, &h) && img != first_img && w == 14 && h == 24);

    /* Publishing more than SHOWN_MAX unique addresses evicts oldest instead of dropping new ones. */
    for (uint32_t i = 0; i < SHOWN_MAX + 4; ++i) {
        Target t = {.address = 0x10000 + (uint64_t)i * 0x100, .width = 10, .height = 20, .raster = {10, 20}, .image = test_image(3, 64)};
        present_copy(&t);
        present_publish();
    }
    assert(native_present_image(0x10000 + (uint64_t)(SHOWN_MAX + 3) * 0x100, &img, &w, &h));
}

static void test_draw_early_scissor_and_viewport_culling(void) {
    reset_state();
    Target tgt = {.address = 0x5000, .width = 1280, .height = 720, .raster = {1280, 720}, .image = test_image(1, 64)};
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
            *rt = (Target){.address = 0x9000 + f, .width = 64, .height = 64, .raster = {64, 64},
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

    /* An explicit unbind and a fresh list both restore the current
     * frame's zero buffer. Exercise a real bind first in the same list. */
    static uint8_t storage[2 * CONSTANT_RANGE + 1024];
    frame->constants = (Ring){.mapped = storage, .size = sizeof(storage), .used = 256, .address = 0x300000000ull};
    frame->constants_chunk = &frame->constants;
    struct {
        NativeCommand bind;
        uint32_t words[8];
        NativeCommand unbind;
        uint32_t clear[6];
    } commands = {
        {NC_CONSTANTS, 32}, {GNM_STAGE_PS, 3, 8, 0, 0, 0, 45, 46},
        {NC_CONSTANTS, 24}, {GNM_STAGE_PS, 3, 0, 0, 0, 0}
    };
    NativeList list = {.data = (uint8_t *)&commands, .used = sizeof(NativeCommand) + sizeof(commands.words)};
    replay(&list);
    assert(state.constants[1][3] == frame->constants.address + 256);
    list.used = sizeof(commands);
    replay(&list);
    assert(state.constants[1][3] == frame->constants.address);
    frame->constants.address += 0x100000;
    list.used = 0;
    replay(&list);
    for (int stage = 0; stage < 2; ++stage)
        for (int i = 0; i < GAME_SLOTS; ++i)
            assert(state.constants[stage][i] == frame->constants.address);

    assert(topology_valid(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST));
    assert(!topology_valid(999u));
}

static void test_present_resize_retires_old_image_without_leaking(void) {
    reset_state();
    dropped_present_images = 0;
    available = 1024;
    frame_number = 2;
    Target t1 = {.address = 0x7000, .width = 100, .height = 100, .raster = {100, 100}, .image = test_image(1, 64)};
    present_copy(&t1);
    /* Force slot 0 to be reused at a different resolution -> old present image retires on frame. */
    present_next = 0;
    Target t2 = {.address = 0x7000, .width = 200, .height = 200, .raster = {200, 200}, .image = test_image(1, 64)};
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
    targets[0] = (Target){.address = 0x80000, .width = 1280, .height = 720, .raster = {1280, 720}, .image = test_image(7, 64)};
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

static void test_mobile_memory(void) {
    reset_state();
    assert(FRAMES * (CONSTANT_START + VERTEX_START + INDEX_START + UPLOAD_START) == (44u << 20));
    memory_properties.memoryTypeCount = 1;
    memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    available = 128u << 20;
    frame_number = 8;
    frame->upload_wanted = 100u << 20;
    upload_ring_reset(frame);
    assert(frame->upload.size == (64u << 20) && !frame->upload_wanted);
    uint8_t *large = frame->upload.mapped;
    frame_number += IDLE_FRAMES - FRAMES;
    upload_ring_reset(frame);
    assert(frame->upload.mapped == large && buffers_created == 1);
    frame_number += FRAMES;
    upload_ring_reset(frame);
    assert(frame->upload.size == UPLOAD_START && destroyed_buffers == 1);
    free(large);
    free(frame->upload.mapped);

    Ring *warm = calloc(1, sizeof(*warm)), *cold = calloc(1, sizeof(*cold));
    assert(warm && cold);
    frame->vertex.next = warm;
    warm->last_used = frame_number - FRAMES;
    warm->next = cold;
    cold->last_used = frame_number - IDLE_FRAMES;
    completed_frame = frame_number - FRAMES;
    texture_slots = texture_count = 3;
    texture_bytes = 3 * (256u << 20);
    for (uint32_t i = 0; i < texture_count; ++i) {
        textures[i] = (Texture){.address = 0x1000 + i * 256, .image = test_image(i, 256u << 20),
                                .used = completed_frame - IDLE_FRAMES + i};
        assert(map_set(&texture_map, textures[i].address, i + 1));
    }
    trim_mobile_cache(frame);
    assert(frame->vertex.next == warm && !warm->next && destroyed_buffers == 2);
    assert(texture_count == 2 && texture_bytes == (512u << 20));
    assert(!textures[0].image.image && textures[1].image.image && textures[2].image.image);
    free(warm);
}

static void append_sprite(uint32_t record, uint32_t primitive, const uint16_t *indices) {
    const uint8_t *data = (const uint8_t *)indices;
    const int reused = same_indices(primitive, data, 6, 2);
    const uint32_t first = reused ? last_indices.first_index : record * 6;
    append_draw(record, 6, first, primitive, data, 6, 2, reused);
}

VKAPI_ATTR VkResult VKAPI_CALL test_create_sampler(VkDevice dev, const VkSamplerCreateInfo *info,
        const VkAllocationCallbacks *callbacks, VkSampler *sampler) {
    (void)dev; (void)callbacks;
    assert(info->minFilter != info->magFilter);
    assert(info->minLod == 0 && info->maxLod == 0 && !info->anisotropyEnable);
    *sampler = (VkSampler)(uintptr_t)0x51a1;
    return VK_SUCCESS;
}

static void test_sprite_record(void) {
    const uint32_t shaders[] = {TONE_PS, LIGHT_PS};
    const uint64_t tone = UINT64_C(0x3d60e5603ecccccd);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t raw[4] = {0, 0, 1u << (20 + 2 * i), 0};
        assert(sampler_index((const uint8_t *)raw) == i);
        Record record = {0};
        write_sprite_record(&record, shaders[i], 0x61010504u, tone);
        assert(record.block[1][14] == tone && record.block[1][15] == 1);
        write_sprite_record(&record, shaders[i], 0, tone);
        assert(record.block[1][15] == 0);
        write_sprite_record(&record, MASK_PS, 0x61010504u, 0);
        assert(record.block[1][14] == tone && record.block[1][15] == 0);
    }
    sampler_count = 0;
}

static void test_transparent_sprite(void) {
    struct {
        NativeDraw draw;
        NativeStream streams[3];
        NativeRange range;
        uint8_t data[32];
    } quad = {0};
    quad.draw = (NativeDraw){.index_count = 6, .vertex_count = 4, .stream_count = 3, .range_count = 1};
    quad.streams[1] = (NativeStream){.location = 1, .format = GNM_FMT_8_8_8_8,
                                     .number = GNM_NUM_UNORM, .offset = 4, .stride = 8};
    quad.streams[2].location = 2;
    quad.range.bytes = sizeof(quad.data);
    quad.range.data = (uint32_t)((uint8_t *)quad.data - (uint8_t *)&quad);
    memset(quad.data, 255, sizeof(quad.data));
    for (int i = 7; i < 32; i += 8) quad.data[i] = 0;
#define INVISIBLE(v, p, b) transparent_sprite(&quad.draw, quad.streams, &quad.range, v, p, b)
    const uint32_t blend = 0x61010504u;
    assert(INVISIBLE(0xf3b560fd, MASK_PS, blend));
    assert(INVISIBLE(0x344e5eb7, TONE_PS, blend));
    assert(INVISIBLE(0x29d6d6a6, LIGHT_PS, blend));
    assert(!INVISIBLE(0x344e5eb7, MASK_PS, blend));
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, 0x60010001));
    for (int i = 7; i < 32; i += 8) {
        quad.data[i] = 1;
        assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
        quad.data[i] = 0;
    }
    quad.draw.vertex_count = 6;
    quad.streams[1].offset = 0;
    quad.streams[1].stride = 4;
    memset(quad.data, 0, 24);
    assert(INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.data[23] = 1;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.data[23] = 0;
    quad.draw.vertex_count = 4;
    quad.streams[1].offset = 4;
    quad.streams[1].stride = 8;
    quad.range.bytes--;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.range.bytes++;
    quad.streams[1].stride = UINT32_MAX;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.streams[1].stride = 8;
    quad.streams[1].number = GNM_NUM_FLOAT;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.streams[1].number = GNM_NUM_UNORM;
    quad.streams[1].range = 1;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.streams[1].range = 0;
    quad.draw.vertex_count = 5;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.draw.vertex_count = 4;
    assert(INVISIBLE(0xf3b560fd, MASK_PS, blend));
    quad.streams[1].location = NATIVE_NO_LOCATION;
    assert(!INVISIBLE(0xf3b560fd, MASK_PS, blend));
#undef INVISIBLE
}

static void test_sprite_instances(void) {
    reset_state();
    VkDrawIndexedIndirectCommand commands[8] = {0};
    frame->indirect.mapped = (uint8_t *)commands;
    const uint16_t a[] = {0, 1, 2, 0, 2, 3}, b[] = {0, 1, 2, 0, 3, 2};
    batch_count = 0;
    append_sprite(0, GNM_PRIM_LIST, a);
    assert(same_indices(GNM_PRIM_LIST, (const uint8_t *)a, 6, 2) == MOBILE_MEMORY);
    assert(!same_indices(GNM_PRIM_LIST, (const uint8_t *)a, 6, 4));
    assert(!same_indices(GNM_PRIM_LIST, (const uint8_t *)a, 5, 2));
    append_sprite(1, GNM_PRIM_LIST, a);
    append_sprite(2, GNM_PRIM_LIST, b);
    append_sprite(3, GNM_PRIM_LIST, b);
    assert(batch_count == (MOBILE_MEMORY ? 2u : 4u));
    assert(commands[0].instanceCount == (MOBILE_MEMORY ? 2u : 1u));
    const unsigned last = batch_count - 1;
    /* Starting a new command commits the preceding instance group. */
    append_sprite(4, GNM_PRIM_STRIP, b);
    assert(commands[last].firstInstance == (MOBILE_MEMORY ? 2u : 3u));
    assert(commands[last].firstIndex == (MOBILE_MEMORY ? 12u : 18u));
    assert(commands[last].instanceCount == commands[0].instanceCount);
    assert(batch_count == last + 2 && pending_draw.firstInstance == 4);
    /* A state change closes the batch even when the indices stay identical. */
    batch_count = 0;
    assert(!same_indices(GNM_PRIM_STRIP, (const uint8_t *)b, 6, 2));
    append_sprite(5, GNM_PRIM_STRIP, b);
    assert(batch_first == 5 && batch_count == 1 && pending_draw.instanceCount == 1);
    batch_count = 0;
    frame->indirect.mapped = NULL;
}

static void test_compact_blur(void) {
    float table[129][4] = {0}, packed[25][4];
    const uint8_t *data = (const uint8_t *)table;
    for (unsigned axis = 0; axis < 2; ++axis) {
        memset(table, 0, sizeof(table));
        const unsigned w = axis ? 960 : 1920, h = axis ? 540 : 1080;
        for (int i = 39; i <= 87; ++i) {
            table[i][axis] = (i - 63) * (axis ? 0.000661f : 0.000372f);
            table[i][3] = 1.0f / 64;
        }
        unsigned n = native_blur_pack(data, sizeof(table), w, h, packed);
        /* Six groups of four on each side of the center. The compact shader
         * sums weighted colors directly, so the packer must preserve brightness. */
        assert(n == 13);
        float weight = 0;
        for (unsigned i = 0; i < n; ++i) {
            weight += packed[i][3];
            assert(fabsf(packed[i][3] - (i == 6 ? 1.0f : 4.0f) / 49.0f) < 1e-6f);
            assert(packed[i][1-axis] == 0);
            assert(fabsf(packed[i][axis] + packed[n-1-i][axis]) < 1e-6f);
        }
        assert(fabsf(weight - 1.0f) < 1e-6f);
        assert(native_blur_pack(data, 2048, w, h, packed) == 0);
        assert(native_blur_pack(data, sizeof(table), 640, 360, packed) == 0);
        table[87][1-axis] = 0.1f;
        assert(native_blur_pack(data, sizeof(table), w, h, packed) == 0);
    }
}

static void test_blur_trim(void) {
    float table[129][4] = {0};
    const uint8_t *data = (const uint8_t *)table;
    assert(native_blur_trim(data, sizeof(table)) == 0);
    table[63][3] = 0.5f;
    table[39][3] = table[87][3] = 0.125f;
    table[38][3] = table[88][3] = 0.0000255f;
    assert(native_blur_trim(data, sizeof(table)) == 39);
    assert(native_blur_trim(data, 2048) == 0);
    assert(native_blur_trim(NULL, sizeof(table)) == 0);
    table[126][3] = 0.001f;
    assert(native_blur_trim(data, sizeof(table)) == 0);
    table[126][3] = -0.001f;
    assert(native_blur_trim(data, sizeof(table)) == 0);
}

static void test_raster_extent(void) {
    assert(raster_extent(1920, 1080).height == 1080);
#ifdef VW_TEST_MOBILE_MEMORY
    GnmTarget layer = {.width = 1280, .height = 720};
    native_set_reduced_effects(1);
    assert(target_extent(&layer).width == 640 && target_extent(&layer).height == 360);
    layer.tiling = 10;
    assert(target_extent(&layer).width == 1280);
    layer = (GnmTarget){.width = 1920, .height = 1080};
    assert(target_extent(&layer).width == 1920 && target_extent(&layer).height == 1080);
    native_set_reduced_effects(0);
    layer = (GnmTarget){.width = 1280, .height = 720};
    assert(target_extent(&layer).height == 720);
    native_set_raster_height(720);
    VkExtent2D screen = raster_extent(1920, 1080);
    assert(screen.width == 1280 && screen.height == 720);
    assert(raster_extent(1280, 720).width == 854);
    assert(raster_extent(960, 540).height == 360);
    assert(raster_extent(1024, 1024).width == 1024);
    native_set_raster_height(540);
    assert(raster_extent(1920, 1080).width == 960);
    native_set_raster_height(900);
    assert(raster_extent(960, 540).height == 450);
    native_set_raster_height(0);
    assert(raster_extent(1920, 1080).width == 1920);
#endif
}

static VkImage cleared_image;
static VkClearColorValue cleared_color;
static unsigned clear_count;
static VkRenderingAttachmentInfo attachment;

VKAPI_ATTR void VKAPI_CALL test_clear_image(VkCommandBuffer cb, VkImage image, VkImageLayout layout,
        const VkClearColorValue *color, uint32_t n, const VkImageSubresourceRange *ranges) {
    (void)cb;
    assert(layout == VK_IMAGE_LAYOUT_GENERAL && n == 1 && ranges->aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    cleared_color = *color;
    ++clear_count;
    cleared_image = image;
}

VKAPI_ATTR void VKAPI_CALL test_begin_rendering(VkCommandBuffer cb, const VkRenderingInfo *info) {
    (void)cb;
    attachment = info->pColorAttachments[0];
}

VKAPI_ATTR void VKAPI_CALL test_end_rendering(VkCommandBuffer cb) { (void)cb; }

static unsigned map_submits, map_pushes;
static MapPush current_push;

VKAPI_ATTR void VKAPI_CALL test_map_submit(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize offset,
                                           uint32_t count, uint32_t stride) {
    (void)cb; (void)buf; (void)offset;
    assert(count == 1 && stride == sizeof(VkDrawIndexedIndirectCommand));
    assert(map_submits + 1 == map_pushes);
    ++map_submits;
}

VKAPI_ATTR void VKAPI_CALL test_map_push(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages,
                                         uint32_t offset, uint32_t bytes, const void *data) {
    (void)cb; (void)layout;
    assert(stages == (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT));
    assert(offset == 8 && bytes == sizeof(MapPush) && map_submits == map_pushes);
    memcpy(&current_push, data, bytes);
    ++map_pushes;
}

static void test_map_batch(void) {
    reset_state();
    VkDrawIndexedIndirectCommand commands[6] = {0};
    frame->indirect.mapped = (uint8_t *)commands;
    const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    MapPush push = {.texture = 3, .contrast = 1.25f};
    map_submits = map_pushes = batch_count = 0;
    emit_map_push(push);
    append_sprite(0, GNM_PRIM_LIST, indices);
    emit_map_push(push);
    assert(!map_submits && map_pushes == 1);
    push.texture++;
    emit_map_push(push);
    assert(map_submits == 1 && current_push.texture == 4);
    append_sprite(1, GNM_PRIM_LIST, indices);
    push.brightness = 0.01f;
    emit_map_push(push);
    assert(map_submits == 2 && current_push.brightness == push.brightness);
    append_sprite(2, GNM_PRIM_LIST, indices);
    push.fog[3] = 0.5f;
    emit_map_push(push);
    assert(map_submits == 3 && current_push.fog[3] == 0.5f && !batch_count);
    append_sprite(3, GNM_PRIM_LIST, indices);
    push.scale[1] = 0.4f;
    emit_map_push(push);
    assert(map_submits == 4 && current_push.scale[1] == 0.4f && !batch_count);
    append_sprite(4, GNM_PRIM_LIST, indices);
    push.lookup[1] = 0.35f;
    emit_map_push(push);
    assert(map_submits == 5 && current_push.lookup[1] == 0.35f);
    append_sprite(5, GNM_PRIM_LIST, indices);
    push.lut = 6;
    emit_map_push(push);
    assert(map_submits == 6 && current_push.lut == 6);
    for (unsigned i = 0; i < 6; ++i) {
        assert(commands[i].firstInstance == i && commands[i].instanceCount == 1);
    }
}

static void test_map_lighting(void) {
    const float data[] = {1.2f, 0.06f, 0, 0, 1, 1, 1, 1};
    const float block[] = {0, 0, 0, 0, 0.7f, 0.3f, 1.3f, 0.09f, 0.45f, 0.6f, 1, 0.95f};
    const MapTone wave = map_tone((const uint8_t *)data, sizeof(data), 10);
    const MapTone sprite = map_tone((const uint8_t *)block, sizeof(block), 13);
    assert(wave.valid && wave.contrast == data[0] && wave.brightness == data[1]);
    assert(sprite.valid && sprite.contrast == block[6] && sprite.brightness == block[7]);
    assert(!memcmp(sprite.lookup, block + 4, sizeof(sprite.lookup)));
    assert(map_variant(MAP_WAVE_VS, MAP_NIGHT_WAVE_PS, sprite, wave, 0) == MAP_NIGHT_WAVE);
    assert(map_variant(MAP_SPRITE_VS, MAP_NIGHT_SPRITE_PS, sprite, wave, 0) == MAP_NIGHT_SPRITE);
    assert(map_variant(MAP_SPRITE_VS, MAP_NIGHT_FOG_PS, sprite, wave, 96) == MAP_NIGHT_FOG);
    assert(map_variant(MAP_SPRITE_VS, MAP_NIGHT_FOG_PS, sprite, wave, 95) == MAP_DEFAULT);
    assert(map_variant(MAP_WAVE_VS, MAP_NIGHT_SPRITE_PS, sprite, wave, 96) == MAP_DEFAULT);
    assert(map_variant(MAP_WAVE_VS, MAP_NIGHT_WAVE_PS, sprite, (MapTone){0}, 0) == MAP_DEFAULT);
    assert(!memcmp(sprite.scale, block + 8, sizeof(sprite.scale)));
    assert(!memcmp(wave.scale, data + 4, sizeof(wave.scale)));
    assert(!map_tone((const uint8_t *)data, 31, 10).valid);
    assert(!map_tone(NULL, 48, 13).valid);
    assert(!map_tone((const uint8_t *)block, 47, 13).valid);
    assert(!map_tone((const uint8_t *)block, 48, 11).valid);
    assert(map_variant(MAP_WAVE_VS, MAP_WAVE_PS, sprite, wave, 0) == MAP_WAVE);
    assert(map_variant(MAP_SPRITE_VS, MAP_SPRITE_PS, sprite, wave, 0) == MAP_SPRITE);
    assert(map_variant(MAP_SPRITE_VS, MAP_FOG_PS, sprite, wave, 96) == MAP_FOG);
    assert(map_variant(MAP_SPRITE_VS, MAP_FOG_PS, sprite, wave, 95) == MAP_DEFAULT);
    assert(map_variant(MAP_WAVE_VS, MAP_SPRITE_PS, sprite, wave, 96) == MAP_DEFAULT);
    assert(map_variant(MAP_SPRITE_VS, MAP_SPRITE_PS, (MapTone){0}, wave, 96) == MAP_DEFAULT);
}

static void test_black_distortion_map(void) {
    reset_state();
    Target effect = {.image.index = 19, .known_clear = 1, .clear_rgba = 0xff000000u};
    assert(!black_distortion_map(NULL, 19));
    assert(!black_distortion_map(&effect, 20));
    assert(black_distortion_map(&effect, 19));
    for (unsigned bit = 0; bit < 24; ++bit) {
        effect.clear_rgba = 1u << bit;
        assert(!black_distortion_map(&effect, 19));
    }
    effect.clear_rgba = 0;
    assert(black_distortion_map(&effect, 19));
    targets[0] = effect;
    assert(map_set(&target_map, 0x80000, 1));
    make_tsharp(state.texture[2], 0x80000, 128, 64, 128, GNM_FMT_8_8_8_8, 8);
    state.target = &targets[1];
    const uint32_t code = 0;
    assert(composite_program(7, 19, &code, sizeof(code)) == 7);
    state.texture_present[2] = 1;
    state.target->image.index = 19;
    assert(composite_program(7, 19, &code, sizeof(code)) == 7);
    state.target->image.index = 20;
    shader_module_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    assert(composite_program(7, 19, &code, sizeof(code)) == 7);
    shader_module_result = VK_SUCCESS;
    assert(composite_program(7, 19, &code, sizeof(code)) == MAX_PROGRAMS);
    targets[0].known_clear = 0;
    assert(composite_program(7, 19, &code, sizeof(code)) == 7);
    programs[MAX_PROGRAMS] = (NativeProgram){0};

    begin_rendering(&effect);
    end_rendering();
    assert(!black_distortion_map(&effect, 19));
}

static void test_pending_fill(void) {
    reset_state();
    Target a = {0}, b = {0};
    a.image.image = (VkImage)(uintptr_t)1;
    b.image.image = (VkImage)(uintptr_t)2;
    pending_fill.image = a.image.image;
    pending_fill.color.float32[2] = 0.5f;
    begin_rendering(&a);
    assert(!pending_fill.image && !cleared_image);
    assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && attachment.clearValue.color.float32[2] == 0.5f);
    end_rendering();
    begin_rendering(&a);
    assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    end_rendering();
    pending_fill.image = a.image.image;
    begin_rendering(&b);
    assert(cleared_image == a.image.image && !pending_fill.image);
    assert(cleared_color.float32[2] == 0.5f);
    assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    end_rendering();
    pending_fill.image = b.image.image;
    flush_fill();
    assert(cleared_image == b.image.image && !pending_fill.image);
    assert(cleared_color.float32[2] == 0.5f);
}

static void test_repeated_fill(void) {
    reset_state();
    Target *target = &targets[0];
    target->image.image = (VkImage)(uintptr_t)1;
    assert(map_set(&target_map, 0x1000, 1));
    struct { NativeCommand cmd; uint32_t words[6]; } fill = {
        {NC_FILL, 24}, {0x1000, 0, 16, 1, 0x00ff0000, 0}
    };
    NativeList list = {.data = (uint8_t *)&fill, .used = sizeof(fill)};
    clear_count = 0;
    replay(&list);
    flush_fill();
    assert(clear_count == 1);
    assert(cleared_color.float32[0] == 0.0f && cleared_color.float32[2] == 1.0f);
    replay(&list);
    flush_fill();
    assert(clear_count == (MOBILE_MEMORY ? 1u : 2u));

    /* Changing even one channel must issue the clear. */
    unsigned before = clear_count;
    fill.words[4] |= 1;
    replay(&list);
    flush_fill();
    assert(clear_count == before + 1);
    assert(cleared_color.float32[0] == 1.0f / 255.0f && cleared_color.float32[2] == 1.0f);

    /* A draw dirties the image, even when the clear value stays the same. */
    begin_rendering(target);
    end_rendering();
    replay(&list);
    flush_fill();
    assert(clear_count == before + 2);

    if (MOBILE_MEMORY) {
        /* Repeating A must not lose a pending clear of B. */
        assert(map_set(&target_map, 0x2000, 2));
        targets[1].image.image = (VkImage)(uintptr_t)2;
        fill.words[0] = 0x2000;
        replay(&list);
        fill.words[0] = 0x1000;
        replay(&list);
        flush_fill();
        assert(clear_count == before + 3 && cleared_image == targets[1].image.image);
        before = clear_count;
    }

    /* Two identical queued fills still initialize a new pass exactly once. */
    if (MOBILE_MEMORY) {
        fill.words[4] = 0xffff0000;
        replay(&list);
        replay(&list);
        begin_rendering(target);
        assert(attachment.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR);
        assert(attachment.clearValue.color.float32[3] == 1.0f);
        end_rendering();
        assert(clear_count == before);

        /* Reusing the guest address must not reuse the old image's clear. */
        replay(&list);
        flush_fill();
        target_slots = 2;
        available = 1024;
        memory_properties.memoryTypeCount = 1;
        memory_properties.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        GnmTarget next = {.address = 0x1000, .width = 4, .height = 4};
        Target *replacement = target_get(&next);
        assert(replacement && replacement != target);
        assert(cleared_color.float32[3] == 0.0f);
        before = clear_count;
        replay(&list);
        flush_fill();
        assert(clear_count == before + 1 && cleared_image == replacement->image.image);
        assert(cleared_color.float32[3] == 1.0f);
    }
}

int main(void) {
    const VkPhysicalDeviceProperties gpu = {.vendorID = 0x5143, .deviceID = 660, .pipelineCacheUUID = {1}};
    VkPipelineCacheHeaderVersionOne header = {sizeof header, VK_PIPELINE_CACHE_HEADER_VERSION_ONE,
                                              gpu.vendorID, gpu.deviceID, {1}};
    assert(cache_matches(&header, &gpu));
    header.pipelineCacheUUID[15] = 1;
    assert(!cache_matches(&header, &gpu));
    header.pipelineCacheUUID[15] = 0;
    header.headerSize = 0;
    assert(!cache_matches(&header, &gpu));
    test_map_lighting();
    test_map_batch();
    test_black_distortion_map();
    test_pending_fill();
    test_repeated_fill();
    test_raster_extent();
    test_blur_trim();
    test_compact_blur();
    test_sprite_record();
    test_transparent_sprite();
    test_sprite_instances();
    if (MOBILE_MEMORY) test_mobile_memory();
    test_pressure();
    test_superseded_texture_and_pitch_identity();
    test_early_frame_and_fragmentation_and_too_many_objects();
    test_vertex_overflow();
    test_constants_and_index_overflow();
    test_map_full_does_not_hang();
    test_present_snapshot_and_shown_eviction();
    test_draw_early_scissor_and_viewport_culling();
    test_corrupt_shader_module_fails_gracefully();
    test_sustained_vram_pressure_churn();
    test_host_memory_avoids_bar_and_readback_prefers_cached();
    test_small_texture_hash_and_constants_unbind_and_topology();
    test_present_resize_retires_old_image_without_leaking();
    test_nvidia_allocation_headroom_and_stale_rt_guard();
    puts("Native renderer memory tests passed");
    return 0;
}
