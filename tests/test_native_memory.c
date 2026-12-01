/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the renderer's resource lifetime code with a deterministic Vulkan memory budget. */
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
static uint8_t *mapped_buffer;
static const VkDeviceAddress chunk_address = 0x100000000ull;

static void reset_state(void) {
    memset(frames, 0, sizeof(frames));
    memset(targets, 0, sizeof(targets));
    memset(textures, 0, sizeof(textures));
    memset(&target_map, 0, sizeof(target_map));
    memset(&texture_map, 0, sizeof(texture_map));
    free_targets = NULL;
    free_index_count = 0;
    image_count = 1;
    target_slots = texture_slots = target_count = texture_count = 0;
    targets_created = textures_created = 0;
    texture_bytes = target_bytes = 0;
    frame_number = completed_frame = texture_reloads = texture_evictions = 0;
    available = freed = 0;
    waits = destroyed_images = destroyed_buffers = buffers_created = images_created = 0;
    forced_oom_retries = 0;
    forced_fail_code = VK_ERROR_OUT_OF_DEVICE_MEMORY;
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
    allocate_image_memory(&info, &memory);
    assert(freed == 10 && destroyed_images == 1 && waits == 0);
    assert(texture_count == 2 && texture_slot() == &textures[0]);
    assert(map_get(&texture_map, textures[0].address) == 0);
    assert(map_get(&texture_map, textures[2].address) == 3);

    /* Needs 35 bytes: waits on frame 9, reclaims retired target (20) + staging (5) + texture[1] (10). */
    info.allocationSize = 35;
    allocate_image_memory(&info, &memory);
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
    allocate_image_memory(&info, &mem);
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
    allocate_image_memory(&info, &mem);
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

int main(void) {
    test_pressure();
    test_superseded_texture_and_pitch_identity();
    test_early_frame_and_fragmentation_and_too_many_objects();
    test_vertex_overflow();
    puts("Native renderer memory tests passed");
    return 0;
}
