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
#define vkCmdPipelineBarrier test_pipeline_barrier
#define vkCmdCopyBufferToImage test_copy_buffer_to_image
#define vkCmdCopyImage test_copy_image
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

    /* Unbinding a constant buffer (bytes == 0) must clear the slot to 0. */
    state.constants[1][3] = 0x12345678ull;
    struct { NativeCommand hdr; uint32_t w[6]; } unbind = {
        .hdr = {.op = NC_CONSTANTS, .bytes = 24},
        .w = {GNM_STAGE_PS, 3, 0, 0, 0, 0}
    };
    NativeList list = {.data = (uint8_t *)&unbind, .used = sizeof(unbind)};
    replay(&list);
    assert(state.constants[1][3] == 0);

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

int main(void) {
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
    test_upload_overflow_chunks_and_cooldown_reclaim();
    test_texture_soft_budget_and_thrash_guard();
    puts("Native renderer memory tests passed");
    return 0;
}
