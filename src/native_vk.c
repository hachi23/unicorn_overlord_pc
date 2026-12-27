/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The renderer's Vulkan side (see native_gfx.h): replays each frame the hooks recorded
 * (native_rec.c) on the platform's device and queue (gpu/platform), with the game's shaders
 * translated to SPIR-V (native_shader_spirv.c). It knows nothing of the console's command
 * buffers. At each flip the display image is copied into an image the presenter samples
 * (native_present_image).
 * Design and debugging: docs/dev/NATIVE_RENDERER.md. Debugging switches:
 *   VW_NATIVE_SHOT_TRIGGER  when this file appears, the frame's display image is written as a
 *                           PNG into VW_NATIVE_DUMP_DIR
 *   VW_NATIVE_SHOT_TARGET   (hex address) write that render target instead
 *   VW_NATIVE_SHOT_ALPHA, VW_NATIVE_WATCH, VW_NATIVE_WHITE, VW_NATIVE_LOG_TARGETS: see below */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>
#include <pthread.h>
#include <sys/stat.h>
#include "../gpu/vwgpu.h"
#include "native_abi.h"
#include "native_blur.h"
#include "native_map_tone.h"
#include "native_gfx.h"
#include "native_gnm.h"
#include "native_shader.h"
#include "bc_decode.h"
#include "runtime.h"

/* A game shader converted for this renderer: <shader dir>/<hash>.spv, written from the player's
 * own executable by the translator (src/native_shader_spirv.c). Loaded on first use. */
typedef struct { uint32_t hash; int vertex; VkShaderModule module; } NativeProgram;
enum { MAX_PROGRAMS = 4096 };
/* Reserve slots for Android map variants, outside the guest program map. */
static NativeProgram programs[MAX_PROGRAMS + MAP_VARIANT_COUNT];
static uint32_t program_count;
static char shader_dir[1024];
/* Bumped when the converter's output changes: old conversions are then redone. */
#define CONVERTER_VERSION 6   /* 6: reuse sampled images within each block and omit unused SCC votes */

/* VW_NATIVE_SHADERS=<dir> uses converted shaders from there as they are; otherwise they live in
 * <user>/native_shaders, converted from the dump's eboot.bin when the stamp there does not
 * match it (first start, another game version or a new converter: about 2 seconds). */
static uint64_t clock_ns(void);
/* 0 when there are no converted shaders to draw with. */
static int shaders_prepare(void) {
    const char *given = getenv("VW_NATIVE_SHADERS");
    if (given) { snprintf(shader_dir, sizeof(shader_dir), "%s", given); return 1; }
    snprintf(shader_dir, sizeof(shader_dir), "%s/native_shaders", runtime_file_user_dir());
    char eboot[1024], stamp_path[1100], stamp[128] = "", want[128];
    snprintf(eboot, sizeof(eboot), "%s/eboot.bin", runtime_file_app_dir());
    struct stat st;
    if (stat(eboot, &st)) { printf("Native: no %s to convert shaders from\n", eboot); return 0; }
    snprintf(want, sizeof(want), "%d %lld %lld", CONVERTER_VERSION, (long long)st.st_size, (long long)st.st_mtime);
    snprintf(stamp_path, sizeof(stamp_path), "%s/stamp", shader_dir);
    FILE *f = fopen(stamp_path, "r");
    if (f) { if (!fgets(stamp, sizeof(stamp), f)) stamp[0] = 0; fclose(f); }
    if (!strcmp(stamp, want)) return 1;
    const uint64_t start = clock_ns();
    const int converted = ns_convert_all(eboot, shader_dir);
    printf("Native: converted %d shaders from %s in %.1f s\n", converted, eboot, (double)(clock_ns() - start) / 1e9);
    if (converted <= 0) return 0;
    if ((f = fopen(stamp_path, "w"))) { fputs(want, f); fclose(f); }
    return 1;
}

static uint32_t max_memory_allocations;

enum { MAX_TARGETS = 1024, MAX_TEXTURES = 2048, MAX_PIPELINES = 4096, MAX_SAMPLERS = 64, MAX_STAGING = 256,
       LOCATIONS = 16, CONSTANT_RANGE = 4096, GAME_SLOTS = NATIVE_GAME_SLOTS, TEXTURE_SLOTS = NATIVE_TEXTURE_SLOTS,
       FRAMES = 2, MAX_IMAGES = MAX_TARGETS + MAX_TEXTURES + 16 };
static int has_mirror_clamp_to_edge = 1;
static int has_dual_src_blend = 1;
static int has_bc_compression = 1;
static int is_uma_gpu = 0;
static uint32_t max_image_dim = 16384;
static uint32_t max_draw_indirect = 0;
static uint32_t bindless_image_limit = MAX_IMAGES;
static uint32_t bindless_sampler_limit = MAX_SAMPLERS;
static uint32_t active_max_textures = MAX_TEXTURES;

#ifdef __ANDROID__
static char render_error[512] = "Could not initialize the renderer. Check free storage and the game version.";
const char *native_render_error(void) { return render_error; }
#endif

/* The features the converted shaders and the bindless tables use; the presenter's device
 * enables each one its GPU has (gpu/platform/vulkan.cpp). 0, naming the first one missing, otherwise. */
static int features_present(VkPhysicalDevice gpu) {
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vkGetPhysicalDeviceFeatures2(gpu, &f);
    VkPhysicalDeviceVulkan12Properties p12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceSubgroupProperties subgroup = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, .pNext = &p12};
    VkPhysicalDeviceProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
    vkGetPhysicalDeviceProperties2(gpu, &p);
    max_memory_allocations = p.properties.limits.maxMemoryAllocationCount;
    max_image_dim = p.properties.limits.maxImageDimension2D;
    max_draw_indirect = p.properties.limits.maxDrawIndirectCount ? p.properties.limits.maxDrawIndirectCount : 1;
    has_mirror_clamp_to_edge = f12.samplerMirrorClampToEdge != 0;
    has_dual_src_blend = f.features.dualSrcBlend != 0;
    has_bc_compression = f.features.textureCompressionBC != 0;
    /* VW_VK_NO_BC=1 forces the software BC1-BC7 -> RGBA8 decode path for testing. */
    if (getenv("VW_VK_NO_BC") && getenv("VW_VK_NO_BC")[0] == '1') has_bc_compression = 0;
    is_uma_gpu = (p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    printf("Native: GPU limits: maxAlloc=%u, maxImgDim=%u, maxIndirect=%u, uabImages=%u, uabSamplers=%u, subgroup=%u (stages=0x%x ops=0x%x), bc=%d, dualSrc=%d\n",
           max_memory_allocations, max_image_dim, max_draw_indirect,
           p12.maxPerStageDescriptorUpdateAfterBindSampledImages,
           p12.maxPerStageDescriptorUpdateAfterBindSamplers,
           subgroup.subgroupSize, (unsigned)subgroup.supportedStages, (unsigned)subgroup.supportedOperations,
           has_bc_compression, has_dual_src_blend);
    if (!has_bc_compression)
        printf("Native: %s has no textureCompressionBC; using software BC1-BC7 -> RGBA8 fallback\n", p.properties.deviceName);
    bindless_image_limit = p12.maxPerStageDescriptorUpdateAfterBindSampledImages < MAX_IMAGES
                               ? p12.maxPerStageDescriptorUpdateAfterBindSampledImages
                               : MAX_IMAGES;
    bindless_sampler_limit = p12.maxPerStageDescriptorUpdateAfterBindSamplers < MAX_SAMPLERS
                                 ? p12.maxPerStageDescriptorUpdateAfterBindSamplers
                                 : MAX_SAMPLERS;
    active_max_textures = (bindless_image_limit > 256 && bindless_image_limit - 256 < MAX_TEXTURES)
                              ? (bindless_image_limit - 256)
                              : MAX_TEXTURES;
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const struct { int present; const char *name; } needed[] = {
        {p.properties.apiVersion >= VK_API_VERSION_1_3, "Vulkan 1.3"},
        {f.features.shaderInt64, "shaderInt64"},
        {f.features.multiDrawIndirect, "multiDrawIndirect"},
        {f.features.drawIndirectFirstInstance, "drawIndirectFirstInstance"},
        {f.features.shaderSampledImageArrayDynamicIndexing, "shaderSampledImageArrayDynamicIndexing"},
        {f12.bufferDeviceAddress, "bufferDeviceAddress"},
        {f12.runtimeDescriptorArray, "runtimeDescriptorArray"},
        {f12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing"},
        {f12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound"},
        {f12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind"},
        {f12.descriptorBindingUpdateUnusedWhilePending, "descriptorBindingUpdateUnusedWhilePending"},
        {p12.maxPerStageDescriptorUpdateAfterBindSampledImages >= 512, "update-after-bind sampled image limit (>=512)"},
        {p12.maxPerStageDescriptorUpdateAfterBindSamplers >= 16, "update-after-bind sampler limit (>=16)"},
        {f13.dynamicRendering, "dynamicRendering"},
        {f13.shaderDemoteToHelperInvocation, "shaderDemoteToHelperInvocation"},
        {(subgroup.supportedStages & stages) == stages &&
             (subgroup.supportedOperations & (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT)) ==
                 (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT),
         "subgroup ballot and vote in vertex and pixel shaders"},
    };
    for (size_t i = 0; i < sizeof(needed) / sizeof(*needed); ++i)
        if (!needed[i].present) {
            printf("Native: %s has no %s\n", p.properties.deviceName, needed[i].name);
#ifdef __ANDROID__
            snprintf(render_error, sizeof render_error,
                     "%s lacks %s. Reopen the launcher and select GPU driver to try another driver.",
                     p.properties.deviceName, needed[i].name);
#endif
            return 0;
        }
    return 1;
}

/* A lost device (driver reset, GPU hang) ends the run with the message and exit code 23 that
 * TROUBLESHOOTING.md and the start program know; any other failure is a bug: abort. */
static void vk_failed(VkResult result, const char *call, const char *file, int line) {
    if (result == VK_ERROR_DEVICE_LOST) {
        fprintf(stderr, "GPU crash: the graphics device was lost (%s). Attach this run's log to your bug report.\n", call);
        fflush(NULL);
        _Exit(23);   /* no waiting on, or teardown of, a failed device */
    }
    fprintf(stderr, "Native: %s failed (%d) at %s:%d\n", call, (int)result, file, line);
    abort();
}
#define CHECK(call) do { VkResult check_ = (call); if (check_ != VK_SUCCESS) vk_failed(check_, #call, __FILE__, __LINE__); } while (0)
static void wait_fence(VkDevice dev, const VkFence *fence, const char *file, int line) {
    for (int timeouts = 0;;) {
        const VkResult r = vkWaitForFences(dev, 1, fence, VK_TRUE, UINT64_C(5000000000));
        if (r == VK_SUCCESS) return;
        if (r == VK_TIMEOUT) {
            if (++timeouts <= 3 || (timeouts % 6) == 0)
                printf("Native: vkWaitForFences timed out (%ds) at %s:%d; retrying\n", timeouts * 5, file, line);
            continue;
        }
        vk_failed(r, "vkWaitForFences", file, line);
    }
}
#define WAIT_FENCE(fence) wait_fence(device, &(fence), __FILE__, __LINE__)

/* index: the image's place in the bindless texture array (set 1, binding 0). */
typedef struct { VkImage image; VkDeviceMemory memory; VkImageView view; uint32_t index; VkDeviceSize bytes; } Image;
typedef struct Ring {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
    VkDeviceSize size, used;
    VkDeviceAddress address;
    uint64_t last_used;
    struct Ring *next;
} Ring;
/* Draw record and push constants: shared binary contract with src/native_shader_spirv.c (native_abi.h). */
enum { RECORD_STREAMS = NATIVE_RECORD_STREAMS, MAX_RECORDS = 16384 };
typedef NativeRecordStream RecordStream;
typedef NativeRecord Record;
typedef NativePush Push;
typedef struct Target {
    uint64_t address;
    uint32_t width, height, swap, tiling;
    Image image;
    VkExtent2D raster;
    uint64_t used;
    /* Per image, including queued fills. Sampling and presentation only read it. */
    uint32_t clear_rgba;
    int known_clear;
    struct Target *next;
} Target;
/* source: the descriptor it was made from; span: the bytes of game memory it reads; hash: of
 * that memory when last uploaded (the game reuses memory for new content, see textures_check);
 * used: the last frame that drew with it or uploaded into it (see texture_evict). */
typedef struct {
    uint64_t address; uint32_t width, height, format, number, tiling; uint8_t swizzle[4]; Image image;
    GnmTexture source; size_t span; uint64_t hash, used;
} Texture;
typedef struct { uint32_t vs, ps, blend, mask, topology; VkPipeline pipeline; } Pipeline;

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkFence once_fence;
/* Submits to the queue; the presenter submits to it from other threads under the same lock. */
static void queue_submit(const VkSubmitInfo *submit, VkFence fence) {
    vwgpu_queue_lock();
    const VkResult result = vkQueueSubmit(queue, 1, submit, fence);
    vwgpu_queue_unlock();
    CHECK(result);
}
static VkCommandPool pool;
static VkPhysicalDeviceMemoryProperties memory_properties;
/* One descriptor set: every texture and sampler (bindless), written once when each is created.
 * Constants are read through GPU addresses into the frame's ring (push constants). */
static VkDescriptorSetLayout bindless_layout;
static VkPipelineLayout pipeline_layout;
/* The driver's compiled pipelines are kept in the shader directory. A shader's first use then
 * stutters only once per machine, not once per start. Saved every few seconds after new ones. */
static VkPipelineCache pipeline_cache;
static int pipeline_cache_dirty;
static char pipeline_path[1100];

static int cache_matches(const VkPipelineCacheHeaderVersionOne *header, const VkPhysicalDeviceProperties *gpu) {
    return header->headerSize == sizeof *header && header->headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header->vendorID == gpu->vendorID && header->deviceID == gpu->deviceID &&
           !memcmp(header->pipelineCacheUUID, gpu->pipelineCacheUUID, VK_UUID_SIZE);
}

static void pipeline_cache_open(const VkPhysicalDeviceProperties *gpu) {
#ifdef __ANDROID__
    /* Keep warm caches across Turnip switches. Older installs have a single shared file. */
    char uuid[VK_UUID_SIZE * 2 + 1];
    for (unsigned i = 0; i < VK_UUID_SIZE; ++i)
        snprintf(uuid + i*2, 3, "%02x", gpu->pipelineCacheUUID[i]);
    snprintf(pipeline_path, sizeof pipeline_path, "%s/pipelines-%s.bin", shader_dir, uuid);
#else
    snprintf(pipeline_path, sizeof pipeline_path, "%s/pipelines.bin", shader_dir);
#endif
    FILE *f = fopen(pipeline_path, "rb");
#ifdef __ANDROID__
    if (!f) {
        char legacy[1100];
        snprintf(legacy, sizeof legacy, "%s/pipelines.bin", shader_dir);
        f = fopen(legacy, "rb");
    }
#endif
    void *data = NULL;
    long bytes = 0;
    if (f) {
        VkPipelineCacheHeaderVersionOne header;
        if (fread(&header, sizeof header, 1, f) == 1 && cache_matches(&header, gpu) &&
            !fseek(f, 0, SEEK_END) && (bytes = ftell(f)) >= (long)sizeof header && !fseek(f, 0, SEEK_SET)) {
            data = malloc((size_t)bytes);
            if (!data || fread(data, 1, (size_t)bytes, f) != (size_t)bytes) bytes = 0;
        } else {
            bytes = 0;
        }
        fclose(f);
    }
    const VkPipelineCacheCreateInfo info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = (size_t)bytes, .pInitialData = bytes ? data : NULL};
    if (vkCreatePipelineCache(device, &info, NULL, &pipeline_cache) != VK_SUCCESS) {
        const VkPipelineCacheCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        CHECK(vkCreatePipelineCache(device, &empty, NULL, &pipeline_cache));
    }
    free(data);
}
static void pipeline_cache_save(void) {
    /* Clear dirty before querying so a concurrent warm-up thread finishing mid-save is not lost. */
    __atomic_store_n(&pipeline_cache_dirty, 0, __ATOMIC_RELAXED);
    int saved = 0;
    for (int attempt = 0; attempt < 2 && !saved; ++attempt) {
        size_t bytes = 0;
        if (vkGetPipelineCacheData(device, pipeline_cache, &bytes, NULL) != VK_SUCCESS || !bytes) break;
        void *data = malloc(bytes);
        if (!data) break;
        const VkResult r = vkGetPipelineCacheData(device, pipeline_cache, &bytes, data);
        if (r == VK_SUCCESS) {
            const char *path = pipeline_path;
            char temp[1110];
            snprintf(temp, sizeof(temp), "%s.tmp", path);
            FILE *f = fopen(temp, "wb");
            if (f) {
                const int ok = fwrite(data, 1, bytes, f) == bytes;
                if (fclose(f) == 0 && ok) {
#ifdef _WIN32
                    remove(path);   /* rename does not replace an existing file there */
#endif
                    if (rename(temp, path) == 0) saved = 1;
                }
            }
            free(data);
            break;
        }
        free(data);
        if (r != VK_INCOMPLETE) break;
    }
    if (!saved) __atomic_store_n(&pipeline_cache_dirty, 1, __ATOMIC_RELAXED);
}
/* A pipeline by what it is made of (shader hashes, the game's blend word and write mask, the
 * Vulkan topology). Every one the renderer makes is appended to <shader dir>/pipelines.txt; at
 * start, those and the port's list (native_pipelines.h, from playthroughs) are compiled into the
 * driver cache on a thread while the logos run, so a scene's first draws do not stutter. */
typedef struct { uint32_t vs, ps, blend, mask, topology; } PipelineKey;
static void pipeline_key_seen(PipelineKey key);
static VkDescriptorPool bindless_pool;
static VkDescriptorSet bindless_set;
static uint32_t image_count;
/* Bindless indices of destroyed images, given to the next images made. */
static uint32_t free_indices[MAX_IMAGES], free_index_count;
/* A frame being recorded or in flight: the GPU may still read its rings and staging buffers
 * until its fence signals. */
typedef struct {
    VkCommandBuffer cmd;
    VkFence fence;
    Ring constants, vertex, index, records, indirect;
    Ring *constants_chunk, *vertex_chunk, *index_chunk;
    Target *retired_targets;
    /* Texture uploads: kept between frames, so its pages fault in only once (a new allocation
     * per texture spent as long in page faults as in detiling). Grown at the slot's
     * next use when a frame needed more; what does not fit goes to one-off staging buffers. */
    Ring upload;
    VkDeviceSize upload_wanted;
    uint32_t staging_count, record_count, retired_present_count;
    struct { VkBuffer buffer; VkDeviceMemory memory; VkDeviceSize bytes; } staging[MAX_STAGING];
    struct { VkImage image; VkDeviceMemory memory; VkDeviceSize bytes; } retired_presents[16];
} Frame;
static Frame frames[FRAMES];
static Frame *frame;
static VkCommandBuffer cmd, once_cmd;
#define constants_ring (frame->constants)
#define vertex_ring (frame->vertex)
#define index_ring (frame->index)
static Target targets[MAX_TARGETS], *free_targets;
static Texture textures[MAX_TEXTURES];
static Pipeline pipelines[MAX_PIPELINES];
static struct { uint32_t key[2]; VkSampler sampler; } samplers[MAX_SAMPLERS];
static uint32_t target_slots, texture_slots, target_count, texture_count, pipeline_count, sampler_count;
static uint64_t targets_created, textures_created;
static VkDeviceSize texture_bytes, target_bytes;
static Image dummy_texture;
static VkSampler dummy_sampler;     /* sampler index 0 */
static uint64_t frame_number, completed_frame, skipped_draws, drawn_draws, replay_ns, wait_ns, texture_reloads, texture_evictions;
/* Set when this frame logged something new: the frame is then dumped as text (up to 32 times). */
static int report, reports;
static uint64_t clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
/* Why draws were skipped, for the statistics line. */
enum { SKIP_NO_TARGET, SKIP_MASK, SKIP_EMPTY, SKIP_SHADER, SKIP_FORMAT, SKIP_PRIM, SKIP_SCISSOR, SKIP_TRANSPARENT, SKIP_COUNT };
static const char *const skip_names[SKIP_COUNT] = {"no target", "mask 0", "empty", "shader", "input format", "primitive", "scissor", "transparent"};
static uint64_t skips[SKIP_COUNT];
static uint32_t skipped_prims[8];
/* VW_NATIVE_WATCH=<hex address>: log the first draws into that target and why any was skipped
 * (debugging aid). */
static uint64_t watch_address;
static int watch_logged;
#define WATCHED() (watch_address && state.target && state.target->address == watch_address && watch_logged < 200)
#define SKIP(why) do { ++skipped_draws; ++skips[why]; \
    if (WATCHED()) { ++watch_logged; printf("Native: watch frame %" PRIu64 " vs %08x ps %08x skipped (%s)\n", frame_number, state.vs, state.ps, skip_names[why]); } \
    return; } while (0)

/* ---- Memory, images, buffers ---- */
static uint32_t memory_type_find(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags forbidden) {
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags p = memory_properties.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (p & required) == required && !(p & forbidden)) return i;
    }
    return UINT32_MAX;
}
static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) {
    const uint32_t found = memory_type_find(bits, flags, 0);
    if (found != UINT32_MAX) return found;
    fprintf(stderr, "Native: no memory type for %x\n", (unsigned)flags);
    abort();
}
/* Host-written streaming/staging rings: on discrete GPUs avoid DEVICE_LOCAL|HOST_VISIBLE
 * (256 MiB BAR on non-ReBAR AMD/NVIDIA) so host rings stay in system RAM. On UMA/Adreno GPUs
 * prefer cached coherent UMA memory directly. */
static uint32_t memory_type_host(uint32_t bits) {
    const VkMemoryPropertyFlags hc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (is_uma_gpu) {
        const uint32_t cached = memory_type_find(bits, hc | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
        if (cached != UINT32_MAX) return cached;
        return memory_type(bits, hc);
    }
    const uint32_t sys = memory_type_find(bits, hc, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    return sys != UINT32_MAX ? sys : memory_type(bits, hc);
}
/* CPU readback buffers (screenshots, target readback): prefer cached system RAM over WC/BAR. */
static uint32_t memory_type_readback(uint32_t bits) {
    const VkMemoryPropertyFlags hcc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    uint32_t found = memory_type_find(bits, hcc, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (found != UINT32_MAX) return found;
    found = memory_type_find(bits, hcc, 0);
    if (found != UINT32_MAX) return found;
    return memory_type_host(bits);
}
static void allocate_device_memory(const VkMemoryAllocateInfo *allocate, VkDeviceMemory *memory, const char *what);

static Image image_create(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, const uint8_t *swizzle) {
    Image image;
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    CHECK(vkCreateImage(device, &info, NULL, &image.image));
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(device, image.image, &need);
    const VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
        .memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    allocate_device_memory(&allocate, &image.memory, "image");
    image.bytes = need.size;
    CHECK(vkBindImageMemory(device, image.image, image.memory, 0));
    VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (swizzle) {
        /* The game's channel selects: 0 zero, 1 one, 4..7 x, y, z, w. */
        VkComponentSwizzle *out[4] = {&view.components.r, &view.components.g, &view.components.b, &view.components.a};
        for (int i = 0; i < 4; ++i)
            *out[i] = swizzle[i] == 0 ? VK_COMPONENT_SWIZZLE_ZERO : swizzle[i] == 1 ? VK_COMPONENT_SWIZZLE_ONE :
                      swizzle[i] == 4 ? VK_COMPONENT_SWIZZLE_R : swizzle[i] == 5 ? VK_COMPONENT_SWIZZLE_G :
                      swizzle[i] == 6 ? VK_COMPONENT_SWIZZLE_B : VK_COMPONENT_SWIZZLE_A;
    }
    CHECK(vkCreateImageView(device, &view, NULL, &image.view));
    image.index = 0;
    if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) {
        if (free_index_count) image.index = free_indices[--free_index_count];
        else if (image_count >= bindless_image_limit) { fprintf(stderr, "Native: more than %u images\n", bindless_image_limit); abort(); }
        else image.index = image_count++;
        const VkDescriptorImageInfo info = {.imageView = image.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        const VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = bindless_set,
            .dstBinding = 0, .dstArrayElement = image.index, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &info};
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
    return image;
}
/* The caller makes sure no submitted or recorded commands use the image any more. */
static void image_destroy(Image *image) {
    vkDestroyImageView(device, image->view, NULL);
    vkDestroyImage(device, image->image, NULL);
    vkFreeMemory(device, image->memory, NULL);
    free_indices[free_index_count++] = image->index;
    *image = (Image){0};
}
static void sampler_register(VkSampler sampler, uint32_t index) {
    const VkDescriptorImageInfo info = {.sampler = sampler};
    const VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = bindless_set,
        .dstBinding = 1, .dstArrayElement = index, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
        .pImageInfo = &info};
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
}
static void buffer_create(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer, VkDeviceMemory *memory, uint8_t **mapped) {
    const VkMemoryAllocateFlagsInfo flags = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                             .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    CHECK(vkCreateBuffer(device, &info, NULL, buffer));
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(device, *buffer, &need);
    const VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &flags : NULL, .allocationSize = need.size,
        .memoryTypeIndex = usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT ? memory_type_readback(need.memoryTypeBits)
                                                                     : memory_type_host(need.memoryTypeBits)};
    allocate_device_memory(&allocate, memory, "buffer");
    CHECK(vkBindBufferMemory(device, *buffer, *memory, 0));
    void *p;
    CHECK(vkMapMemory(device, *memory, 0, size, 0, &p));
    *mapped = p;
}
static void ring_create(Ring *ring, VkDeviceSize size, VkBufferUsageFlags usage);
/* Android shares physical RAM with the GPU. Keep the common case small and
 * let oversized draws spill into chunks without moving live device addresses. */
#if defined(__ANDROID__) || defined(VW_TEST_MOBILE_MEMORY)
enum { MOBILE_MEMORY = 1 };
#else
enum { MOBILE_MEMORY = 0 };
#endif
enum {
    CONSTANT_START = (MOBILE_MEMORY ? 4 : 32) << 20,
    VERTEX_START = (MOBILE_MEMORY ? 8 : 64) << 20,
    INDEX_START = (MOBILE_MEMORY ? 2 : 16) << 20,
    UPLOAD_START = (MOBILE_MEMORY ? 8 : 32) << 20,
    UPLOAD_MAX = (MOBILE_MEMORY ? 64 : 256) << 20,
    IDLE_FRAMES = 240
};

/* Called only after this frame slot's fence signals. Chunks are consumed in
 * order, so everything following the first cold chunk is also cold. */
static void trim_chunks(Ring *head) {
    while (head->next && frame_number - head->next->last_used < IDLE_FRAMES)
        head = head->next;
    while (head->next) {
        Ring *cold = head->next;
        head->next = cold->next;
        vkDestroyBuffer(device, cold->buffer, NULL);
        vkFreeMemory(device, cold->memory, NULL);
        free(cold);
    }
}
/* The frame slot's texture upload ring, empty, and grown first if its last frame wanted more. */
static void upload_ring_reset(Frame *f) {
    VkDeviceSize size = f->upload.size ? f->upload.size : UPLOAD_START;
    if (f->upload.used > UPLOAD_START || f->upload_wanted > UPLOAD_START)
        f->upload.last_used = frame_number;
    if (MOBILE_MEMORY && frame_number - f->upload.last_used >= IDLE_FRAMES)
        size = UPLOAD_START;
    while (size < f->upload_wanted && size < UPLOAD_MAX) size *= 2;
    f->upload.used = 0;
    f->upload_wanted = 0;
    if (size == f->upload.size) return;
    if (f->upload.buffer) {
        vkDestroyBuffer(device, f->upload.buffer, NULL);
        vkFreeMemory(device, f->upload.memory, NULL);
    }
    ring_create(&f->upload, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);   /* pages fault in once, on first use */
}
static void ring_create(Ring *ring, VkDeviceSize size, VkBufferUsageFlags usage) {
    ring->size = size;
    ring->used = 0;
    buffer_create(size, usage, &ring->buffer, &ring->memory, &ring->mapped);
    ring->address = 0;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        const VkBufferDeviceAddressInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = ring->buffer};
        ring->address = vkGetBufferDeviceAddress(device, &info);
    }
}
/* Copies bytes into the ring, leaving `slack` readable bytes after them; the offset. */
static VkDeviceSize ring_put(Ring *ring, const void *data, size_t bytes, size_t align, size_t slack) {
    VkDeviceSize at = (ring->used + align - 1) & ~(VkDeviceSize)(align - 1);
    if (at + bytes + slack > ring->size) {
        fprintf(stderr, "Native: a frame needs more than %llu MiB of %s data\n", (unsigned long long)(ring->size >> 20),
                ring == &frame->vertex ? "vertex" : ring == &frame->index ? "index" : "constant");
        abort();
    }
    if (bytes) memcpy(ring->mapped + at, data, bytes);
    ring->used = at + bytes;
    return at;
}
/* Already recorded draws hold device addresses or buffer bindings, so busy chunks cannot move. */
static Ring *chunk_advance(Ring **cursor, size_t bytes, size_t align, size_t slack, VkDeviceSize chunk_size,
                           VkBufferUsageFlags usage, const char *name) {
    Ring *chunk = *cursor;
    const VkDeviceSize at = (chunk->used + align - 1) & ~(VkDeviceSize)(align - 1);
    if (at + bytes + slack > chunk->size) {
        if (!chunk->next) {
            chunk->next = calloc(1, sizeof(*chunk));
            if (!chunk->next) { fprintf(stderr, "Native: cannot allocate a %s chunk\n", name); abort(); }
        }
        chunk = *cursor = chunk->next;
        if (chunk->size < bytes + slack) {
            if (chunk->buffer) {
                vkDestroyBuffer(device, chunk->buffer, NULL);
                vkFreeMemory(device, chunk->memory, NULL);
            }
            const VkDeviceSize size = (bytes + slack + chunk_size - 1) & ~(VkDeviceSize)(chunk_size - 1);
            ring_create(chunk, size, usage);
        }
        chunk->used = 0;
        if (MOBILE_MEMORY) chunk->last_used = frame_number;
    }
    return chunk;
}
static VkDeviceAddress vertex_put(const void *data, size_t bytes) {
    enum { CHUNK_SIZE = (MOBILE_MEMORY ? 4 : 16) << 20, SLACK = 64 };
    Ring *chunk = chunk_advance(&frame->vertex_chunk, bytes, 4, SLACK, CHUNK_SIZE,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, "vertex");
    return chunk->address + ring_put(chunk, data, bytes, 4, SLACK);
}
static VkDeviceAddress constants_put(const void *data, size_t bytes) {
    enum { CHUNK_SIZE = (MOBILE_MEMORY ? 4 : 16) << 20 };
    Ring *chunk = chunk_advance(&frame->constants_chunk, bytes, 256, CONSTANT_RANGE, CHUNK_SIZE,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, "constant");
    return chunk->address + ring_put(chunk, data, bytes, 256, CONSTANT_RANGE);
}
static VkDeviceSize index_reserve(size_t bytes, VkBuffer *buffer, uint8_t **mapped) {
    enum { CHUNK_SIZE = (MOBILE_MEMORY ? 2 : 8) << 20 };
    Ring *chunk = chunk_advance(&frame->index_chunk, bytes, 4, 0, CHUNK_SIZE, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, "index");
    const VkDeviceSize at = ring_put(chunk, NULL, 0, 4, bytes);
    chunk->used = at + bytes;
    *buffer = chunk->buffer;
    *mapped = chunk->mapped + at;
    return at;
}
static void to_general_cmd(VkCommandBuffer c, VkImage image, VkImageLayout from) {
    const VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = from,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                         VK_ACCESS_TRANSFER_WRITE_BIT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(c, from == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
}
static void to_general(VkImage image, VkImageLayout from) { to_general_cmd(cmd, image, from); }

/* ---- Address maps: game address -> index + 1 (0: empty), open addressing ---- */
enum { MAP_SIZE = 8192 };
_Static_assert((uint32_t)MAX_TARGETS < (uint32_t)MAP_SIZE && (uint32_t)MAX_TEXTURES < (uint32_t)MAP_SIZE,
               "address maps must outsize live entries");
typedef struct { uint64_t key[MAP_SIZE]; uint32_t value[MAP_SIZE]; } Map;
static uint32_t map_home(uint64_t key) { return (uint32_t)((key * 0x9e3779b97f4a7c15ull) >> 51) & (MAP_SIZE - 1); }
static uint32_t map_slot(const Map *m, uint64_t key) {
    uint32_t h = map_home(key);
    for (uint32_t step = 0; step < MAP_SIZE; ++step) {
        if (!m->value[h] || m->key[h] == key) return h;
        h = (h + 1) & (MAP_SIZE - 1);
    }
    return MAP_SIZE;
}
static uint32_t map_get(const Map *m, uint64_t key) {
    const uint32_t h = map_slot(m, key);
    return h < MAP_SIZE ? m->value[h] : 0;
}
static int map_set(Map *m, uint64_t key, uint32_t value) {
    const uint32_t h = map_slot(m, key);
    if (h == MAP_SIZE) return 0;
    m->key[h] = key;
    m->value[h] = value;
    return 1;
}
/* Removes the key; later keys of its probe run move back so lookups still find them. */
static void map_remove(Map *m, uint64_t key) {
    uint32_t hole = map_slot(m, key);
    if (hole == MAP_SIZE || !m->value[hole]) return;
    m->value[hole] = 0;
    for (uint32_t step = 1; step < MAP_SIZE; ++step) {
        const uint32_t j = (hole + step) & (MAP_SIZE - 1);
        if (!m->value[j]) break;
        const uint32_t home = map_home(m->key[j]);
        /* The entry stays when its home lies cyclically in (hole, j]. */
        if (hole <= j ? (hole < home && home <= j) : (hole < home || home <= j)) continue;
        m->key[hole] = m->key[j];
        m->value[hole] = m->value[j];
        m->value[j] = 0;
        hole = j;
        step = 0;
    }
}
static Map target_map, texture_map, pipeline_map, program_map;

/* ---- Rendering state while a frame is replayed ---- */
static struct {
    Target *target;          /* the bound colour target, NULL when none */
    Target *rendering;       /* the target a render pass is open on */
    Target *display;         /* the last display image bound this frame */
    uint32_t mask, blend, prim, vs, ps;
    int vs_program, ps_program;   /* indices into programs, -1 when there is none */
    int32_t viewport[4], scissor[4];
    uint8_t texture[TEXTURE_SLOTS][32], sampler[TEXTURE_SLOTS][16];
    int texture_present[TEXTURE_SLOTS];
    /* Bindless indices, resolved at the first draw after a bind (dirty bit per slot). */
    uint32_t texture_index[TEXTURE_SLOTS], sampler_index[TEXTURE_SLOTS], dirty;
#ifdef __ANDROID__
    MapTone map_sprite, map_wave;
    int has_ps8_tone;
    uint64_t sprite_tone;
    const uint8_t *ps0_data;
    uint32_t ps0_bytes;
#endif
    VkDeviceAddress constants[2][GAME_SLOTS]; /* vertex, pixel stage: GPU address into a constant chunk; unbound slots point to the zero buffer */
} state;

/* Images stay in GENERAL; one global barrier orders a pass's writes (or a clear's) before any
 * later read or write. */
static void barrier_cmd(VkCommandBuffer c) {
    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &b, 0, NULL, 0, NULL);
}
static void barrier(void) { barrier_cmd(cmd); }
/* What was last recorded into the command buffer, to skip repeating it. Reset per frame. */
static struct {
    VkPipeline pipeline;
    VkBuffer index_buffer;
    VkViewport viewport;
    VkRect2D scissor;
    int valid;
    int map_valid;
    MapPush map_push;
} emitted;

/* Draws are recorded as indirect commands; consecutive ones with the same pipeline, viewport,
 * scissor and target go to the GPU as one vkCmdDrawIndexedIndirect. Anything else recorded into
 * the command buffer flushes the batch first. */
static uint32_t batch_first, batch_count;
/* Buffer the active indirect command on CPU instead of repeatedly writing
 * instanceCount into uncached write-combined GPU memory. */
static VkDrawIndexedIndirectCommand pending_draw;
static void flush_draws(void) {
    if (!batch_count) return;
    VkDrawIndexedIndirectCommand *commands = (VkDrawIndexedIndirectCommand *)frame->indirect.mapped;
    commands[batch_first + batch_count - 1] = pending_draw;
    vkCmdDrawIndexedIndirect(cmd, frame->indirect.buffer, (VkDeviceSize)batch_first * sizeof(VkDrawIndexedIndirectCommand),
                             batch_count, sizeof(VkDrawIndexedIndirectCommand));
    batch_count = 0;
}
static inline void emit_map_push(MapPush push) {
    if (emitted.map_valid && !memcmp(&push, &emitted.map_push, sizeof(push))) return;
    /* Earlier instances must see their original texture and lighting. */
    flush_draws();
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       sizeof(Push), sizeof(push), &push);
    emitted.map_push = push;
    emitted.map_valid = 1;
}

/* InstanceIndex selects a complete draw record, including vertex stream addresses.
 * With identical index order, consecutive sprites in one state batch can therefore
 * share a draw command. Keep the comparison on the CPU list (valid until flush)
 * and never read back the write-combined GPU command buffer. */
static struct {
    const uint8_t *indices;
    uint32_t n, width, primitive, first_index;
} last_indices;

static int same_indices(uint32_t primitive, const uint8_t *indices, uint32_t n, uint32_t width) {
    return MOBILE_MEMORY && batch_count && n <= 64 && n == last_indices.n &&
           width == last_indices.width && primitive == last_indices.primitive &&
           !memcmp(last_indices.indices, indices, (size_t)n * width);
}

static void append_draw(uint32_t record, uint32_t count, uint32_t first_index,
                        uint32_t primitive, const uint8_t *indices, uint32_t n, uint32_t width,
                        int reused) {
    static uint32_t instances, next_record;
    VkDrawIndexedIndirectCommand *commands = (VkDrawIndexedIndirectCommand *)frame->indirect.mapped;
    if (batch_count && record != next_record) flush_draws();
    next_record = record + 1;
    if (reused && batch_count) {
        pending_draw.instanceCount = ++instances;
        return;
    }
    if (max_draw_indirect && batch_count >= max_draw_indirect) flush_draws();
    if (batch_count) {
        commands[batch_first + batch_count - 1] = pending_draw;
    } else {
        batch_first = record;
    }
    pending_draw = (VkDrawIndexedIndirectCommand){count, 1, first_index, 0, record};
    ++batch_count;
    if (MOBILE_MEMORY) {
        last_indices.indices = indices;
        last_indices.n = n;
        last_indices.width = width;
        last_indices.primitive = primitive;
        last_indices.first_index = first_index;
        instances = 1;
    }
}
static void end_rendering(void) {
    flush_draws();
    if (state.rendering) { vkCmdEndRendering(cmd); barrier(); }
    state.rendering = NULL;
}
/* Hold a full image clear until the next pass. A different pass may
 * sample the image, so commit the clear before starting that pass.
 * Retired images stay alive through frame completion. */
static struct {
    VkImage image;
    VkClearColorValue color;
} pending_fill;

static void flush_fill(void) {
    if (!pending_fill.image) return;
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, pending_fill.image, VK_IMAGE_LAYOUT_GENERAL, &pending_fill.color, 1, &range);
    barrier();
    pending_fill.image = VK_NULL_HANDLE;
}

static void begin_rendering(Target *target) {
    target->used = frame_number;
    if (state.rendering == target) return;
    end_rendering();
    if (pending_fill.image != target->image.image) flush_fill();
    const VkRenderingAttachmentInfo color = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target->image.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = pending_fill.image ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color = pending_fill.color};
    pending_fill.image = VK_NULL_HANDLE;
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, target->raster}, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color};
    target->known_clear = 0;
    vkCmdBeginRendering(cmd, &info);
    state.rendering = target;
}

static Target *target_of(uint64_t address) {
    const uint32_t i = map_get(&target_map, address);
    return i ? &targets[i - 1] : NULL;
}
static VkDeviceSize targets_collect(Frame *completed) {
    VkDeviceSize bytes = 0;
    while (completed->retired_targets) {
        Target *target = completed->retired_targets;
        completed->retired_targets = target->next;
        bytes += target->image.bytes;
        --target_count;
        image_destroy(&target->image);
        target->next = free_targets;
        free_targets = target;
    }
    target_bytes -= bytes;
    return bytes;
}

static void present_scrub(VkImage image);
static VkDeviceSize staging_collect(Frame *completed) {
    VkDeviceSize bytes = 0;
    for (uint32_t i = 0; i < completed->staging_count; ++i) {
        vkDestroyBuffer(device, completed->staging[i].buffer, NULL);
        vkFreeMemory(device, completed->staging[i].memory, NULL);
        bytes += completed->staging[i].bytes;
    }
    completed->staging_count = 0;
    for (uint32_t i = 0; i < completed->retired_present_count; ++i) {
        const VkImage old_img = completed->retired_presents[i].image;
        present_scrub(old_img);
        vwgpu_presenter_drop_image((uint64_t)(uintptr_t)old_img);
        vkDestroyImage(device, old_img, NULL);
        vkFreeMemory(device, completed->retired_presents[i].memory, NULL);
        bytes += completed->retired_presents[i].bytes;
    }
    completed->retired_present_count = 0;
    return bytes;
}

/* Keep guest dimensions for lookup, texture bindings and readback coordinates.
 * Only resize screen-space images, never game assets or the world map canvas. */
static uint32_t raster_height = 1080;
static int reduced_effects;

#if defined(__ANDROID__) || defined(VW_TEST_MOBILE_MEMORY)
void native_set_reduced_effects(int enabled) {
    reduced_effects = enabled;
}

void native_set_raster_height(uint32_t height) {
    raster_height = height == 720 || height == 900 || height == 540 ? height : 1080;
}
#endif

static VkExtent2D raster_extent(uint32_t width, uint32_t height) {
    if (MOBILE_MEMORY && raster_height != 1080 &&
        ((width == 1920 && height == 1080) || (width == 1280 && height == 720) ||
         (width == 960 && height == 540))) {
        return (VkExtent2D){2 * ((width * raster_height + 1080) / 2160),
                            2 * ((height * raster_height + 1080) / 2160)};
    }
    return (VkExtent2D){width, height};
}

/* These guest layers contain blended masks and lighting. Leave display
 * buffers and the 1080p color pass at their selected resolution. */
static VkExtent2D target_extent(const GnmTarget *t) {
    if (MOBILE_MEMORY && reduced_effects && t->tiling != 10 &&
        t->width == 1280 && t->height == 720)
        return (VkExtent2D){640, 360};
    return raster_extent(t->width, t->height);
}

/* Under pressure only the other slot can be drained. The recording slot's
 * fence has been reset and its resources must survive the upcoming submit. */
_Static_assert(FRAMES == 2, "pressure recovery drains the single previous frame");
static VkDeviceSize collect_previous_frame(void) {
    if (frame_number <= 1 || completed_frame >= frame_number - 1) return 0;
    Frame *previous = &frames[(frame_number - 1) % FRAMES];
    WAIT_FENCE(previous->fence);
    completed_frame = frame_number - 1;
    VkDeviceSize bytes = targets_collect(previous);
    return bytes + staging_collect(previous);
}

/* Reclaim the least-recently-used render target that is no longer referenced by any in-flight
 * frame or currently bound state, preventing unbounded VRAM/allocation growth across scenes. */
static VkDeviceSize target_evict(uint64_t completed) {
    Target *victim = NULL;
    for (uint32_t i = 0; i < target_slots; ++i) {
        Target *t = &targets[i];
        if (!t->image.image || t->used > completed) continue;
        if (t == state.target || t == state.rendering || t == state.display) continue;
        if (pending_fill.image && t->image.image == pending_fill.image) continue;
        if (map_get(&target_map, t->address) != i + 1) continue;
        if (!victim || t->used < victim->used) victim = t;
    }
    if (!victim) return 0;
    map_remove(&target_map, victim->address);
    const VkDeviceSize bytes = victim->image.bytes;
    image_destroy(&victim->image);
    target_bytes -= bytes;
    --target_count;
    victim->next = free_targets;
    free_targets = victim;
    return bytes;
}

static Target *target_reserve(void) {
    if (!free_targets && target_slots == MAX_TARGETS && frame_number > 1 &&
        frames[(frame_number - 1) % FRAMES].retired_targets)
        collect_previous_frame();
    if (!free_targets && target_slots == MAX_TARGETS && completed_frame)
        target_evict(completed_frame);
    if (free_targets) {
        Target *slot = free_targets;
        free_targets = slot->next;
        return slot;
    }
    if (target_slots < MAX_TARGETS) return &targets[target_slots++];
    static int warned;
    if (!warned) fprintf(stderr, "Native: all %d render targets busy, skipping target bind\n", MAX_TARGETS);
    warned = 1;
    return NULL;
}

static Target *target_get(const GnmTarget *t) {
    const VkExtent2D raster = target_extent(t);
    Target *target = target_of(t->address);
    if (target && target->width == t->width && target->height == t->height &&
        target->raster.width == raster.width && target->raster.height == raster.height) {
        target->swap = t->swap;
        target->tiling = t->tiling;
        target->used = frame_number;
        return target;
    }
    if (!t->width || !t->height || (max_image_dim && (t->width > max_image_dim || t->height > max_image_dim))) return NULL;
    /* Keep the old mapping alive until a replacement is ready. */
    Target *old = target;
    target = target_reserve();
    if (!target) return NULL;
    end_rendering();
    target->address = t->address; target->width = t->width; target->height = t->height;
    target->swap = t->swap; target->tiling = t->tiling;
    target->used = frame_number;
    target->image = (Image){0};
    target->raster = raster;
    if (getenv("VW_NATIVE_LOG_TARGETS"))
        printf("Native: target %ux%u tiling %u at %" PRIx64 " (frame %" PRIu64 ")\n", t->width, t->height, t->tiling,
               t->address, frame_number);
    target->image = image_create(target->raster.width, target->raster.height, VK_FORMAT_R8G8B8A8_UNORM,
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, NULL);
    if (!map_set(&target_map, t->address, (uint32_t)(target - targets) + 1)) {
        image_destroy(&target->image);
        fprintf(stderr, "Native: render target address map full\n");
        target->next = free_targets;
        free_targets = target;
        return NULL;
    }
    if (old) {
        /* Earlier commands in this frame may still reference the old image and its descriptor. */
        old->next = frame->retired_targets;
        frame->retired_targets = old;
    }
    target_bytes += target->image.bytes;
    ++targets_created;
    ++target_count;
    to_general(target->image.image, VK_IMAGE_LAYOUT_UNDEFINED);
    const VkClearColorValue zero = {{0, 0, 0, 0}};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, target->image.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    target->clear_rgba = 0;
    target->known_clear = 1;
    barrier();
    return target;
}

/* ---- Textures ---- */
/* Bytes of a texture element (a pixel, or a 4x4 block) and the Vulkan format; 0 when unknown. */
static uint32_t texture_format(uint32_t format, uint32_t number, VkFormat *out, int *block) {
    const int srgb = number == GNM_NUM_SRGB;
    *block = 0;
    switch (format) {
    case GNM_FMT_8_8_8_8: *out = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; return 4;
    case GNM_FMT_8: *out = VK_FORMAT_R8_UNORM; return 1;
    case GNM_FMT_BC1: *block = 1; *out = has_bc_compression ? (srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK) : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM); return 8;
    case GNM_FMT_BC2: *block = 1; *out = has_bc_compression ? (srgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK) : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM); return 16;
    case GNM_FMT_BC3: *block = 1; *out = has_bc_compression ? (srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK) : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM); return 16;
    case GNM_FMT_BC4: *block = 1; *out = has_bc_compression ? VK_FORMAT_BC4_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM; return 8;
    case GNM_FMT_BC5: *block = 1; *out = has_bc_compression ? VK_FORMAT_BC5_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM; return 16;
    case GNM_FMT_BC7: *block = 1; *out = has_bc_compression ? (srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK) : (srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM); return 16;
    default: return 0;
    }
}
/* Tile mode 13 (Thin_1dThin): 8x8-element micro tiles in rows of `pitch` elements; inside a
 * tile the elements are in Morton order (x0 y0 x1 y1 x2 y2), whatever the element size. An
 * element is a pixel, or a 4x4 block for BC formats. UNTILE_ROWS lays rows [y0, y1) out as
 * plain rows: each output row takes 8 elements from each tile it crosses, in copies of a fixed
 * size so they compile to plain loads and stores. */
#define UNTILE_ROWS(BYTES)                                                                          \
    for (uint32_t y = y0; y < y1; ++y) {                                                            \
        uint8_t *out = dst + (size_t)y * width * BYTES;                                             \
        const uint8_t *row = src + (size_t)(y / 8) * tiles_x * 64 * BYTES;                          \
        const uint8_t *m = morton + (y & 7) * 8;                                                    \
        uint32_t x = 0;                                                                             \
        for (; x + 8 <= width; x += 8, out += 8 * BYTES) {                                          \
            const uint8_t *tile = row + (size_t)(x / 8) * 64 * BYTES;                               \
            for (int k = 0; k < 8; ++k) memcpy(out + k * BYTES, tile + m[k] * BYTES, BYTES);        \
        }                                                                                           \
        for (; x < width; ++x, out += BYTES)                                                        \
            memcpy(out, row + ((size_t)(x / 8) * 64 + m[x & 7]) * BYTES, BYTES);                    \
    }
static uint8_t morton[64];
static void init_morton(void) {
    if (!morton[63])
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t x = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4), y = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4);
            morton[y * 8 + x] = (uint8_t)i;
        }
}
static void untile_rows(const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t pitch, uint32_t bytes,
                        uint32_t y0, uint32_t y1) {
    const uint32_t tiles_x = (pitch + 7) / 8;
    switch (bytes) {
    case 1: UNTILE_ROWS(1) break;
    case 2: UNTILE_ROWS(2) break;
    case 4: UNTILE_ROWS(4) break;
    case 8: UNTILE_ROWS(8) break;
    case 16: UNTILE_ROWS(16) break;
    default: UNTILE_ROWS(bytes) break;
    }
}
typedef struct { const uint8_t *src; uint8_t *dst; uint32_t width, pitch, bytes, y0, y1; } UntileJob;
enum { UNTILE_THREADS = 4, UNTILE_WORKERS = UNTILE_THREADS - 1 };
static pthread_mutex_t untile_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t untile_start_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t untile_done_cv = PTHREAD_COND_INITIALIZER;
static UntileJob untile_jobs[UNTILE_THREADS];
static uint64_t untile_gen;
static int untile_pending, untile_pool_ready;
static int untile_worker_alive[UNTILE_WORKERS];

static void *untile_worker(void *arg) {
    const int slot = (int)(intptr_t)arg;
    uint64_t seen = 0;
    pthread_mutex_lock(&untile_mutex);
    for (;;) {
        while (untile_gen == seen) pthread_cond_wait(&untile_start_cv, &untile_mutex);
        seen = untile_gen;
        const UntileJob job = untile_jobs[slot];
        pthread_mutex_unlock(&untile_mutex);
        untile_rows(job.src, job.dst, job.width, job.pitch, job.bytes, job.y0, job.y1);
        pthread_mutex_lock(&untile_mutex);
        if (--untile_pending == 0) pthread_cond_signal(&untile_done_cv);
    }
    return NULL;
}

static void untile_pool_init(void) {
    if (untile_pool_ready) return;
    untile_pool_ready = 1;
    for (int i = 0; i < UNTILE_WORKERS; ++i) {
        pthread_t th;
        if (pthread_create(&th, NULL, untile_worker, (void *)(intptr_t)(i + 1)) == 0) {
            pthread_detach(th);
            untile_worker_alive[i] = 1;
        }
    }
}

static void untile(const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t height, uint32_t pitch, uint32_t bytes) {
    /* Large textures (scene backgrounds, 4-48 MiB) in bands of whole tile rows on a persistent
     * 4-thread pool (3 workers + caller): avoids per-texture OS thread creation stalls. */
    enum { PARALLEL_BYTES = 4 << 20 };
    if ((size_t)width * height * bytes < PARALLEL_BYTES || height < 8 * UNTILE_THREADS) {
        untile_rows(src, dst, width, pitch, bytes, 0, height);
        return;
    }
    untile_pool_init();
    const uint32_t band = ((height + UNTILE_THREADS - 1) / UNTILE_THREADS + 7) & ~7u;
    int active = 0;
    pthread_mutex_lock(&untile_mutex);
    for (int i = 0; i < UNTILE_THREADS; ++i) {
        const uint32_t y0 = (uint32_t)i * band < height ? (uint32_t)i * band : height;
        const uint32_t y1 = y0 + band < height ? y0 + band : height;
        untile_jobs[i] = (UntileJob){src, dst, width, pitch, bytes, y0, y1};
        if (i > 0 && untile_worker_alive[i - 1]) ++active;
    }
    if (active) {
        untile_pending = active;
        ++untile_gen;
        pthread_cond_broadcast(&untile_start_cv);
    }
    pthread_mutex_unlock(&untile_mutex);
    untile_rows(untile_jobs[0].src, untile_jobs[0].dst, untile_jobs[0].width, untile_jobs[0].pitch,
                untile_jobs[0].bytes, untile_jobs[0].y0, untile_jobs[0].y1);
    for (int i = 1; i < UNTILE_THREADS; ++i)
        if (!untile_worker_alive[i - 1])
            untile_rows(untile_jobs[i].src, untile_jobs[i].dst, untile_jobs[i].width, untile_jobs[i].pitch,
                        untile_jobs[i].bytes, untile_jobs[i].y0, untile_jobs[i].y1);
    if (active) {
        pthread_mutex_lock(&untile_mutex);
        while (untile_pending > 0) pthread_cond_wait(&untile_done_cv, &untile_mutex);
        pthread_mutex_unlock(&untile_mutex);
    }
}
/* A fast hash of game memory (8 bytes at a time, plus any trailing bytes). */
static uint64_t memory_hash(const uint8_t *p, size_t n) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n, w;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t a, b, c, d;
        memcpy(&a, p + i, 8); memcpy(&b, p + i + 8, 8); memcpy(&c, p + i + 16, 8); memcpy(&d, p + i + 24, 8);
        h = (h ^ (a + (b << 1) + (c << 2) + (d << 3)) ^ (a >> 29)) * 0xbf58476d1ce4e5b9ull;
    }
    for (; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h = (h ^ w) * 0xbf58476d1ce4e5b9ull; }
    if (i < n) {
        w = 0;
        memcpy(&w, p + i, n - i);
        h = (h ^ w) * 0xbf58476d1ce4e5b9ull;
    }
    return h;
}
/* A sample of game memory: 64 bytes of every 16 KiB (and the last 64), or the full buffer when
 * smaller than 64 bytes. */
static uint64_t memory_sample_hash(const uint8_t *p, size_t n) {
    if (n < 64) return memory_hash(p, n);
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    for (size_t i = 0; i + 64 <= n; i += 16384) h = memory_hash(p + i, 64) ^ (h * 0xbf58476d1ce4e5b9ull);
    h = memory_hash(p + n - 64, 64) ^ (h * 0xbf58476d1ce4e5b9ull);
    return h;
}
static uint64_t slow_upload_bytes, slow_alloc_ns, slow_copy_ns;   /* texture bytes uploaded this frame (VW_NATIVE_SLOW_LOG) */
/* Copies a texture's game memory into its image (detiled). The caller ends any open pass. */
static void texture_fill(Texture *x) {
    const GnmTexture *t = &x->source;
    VkFormat format;
    int block;
    const uint32_t bytes = texture_format(t->format, t->number, &format, &block);
    const uint32_t width = block ? (t->width + 3) / 4 : t->width, height = block ? (t->height + 3) / 4 : t->height;
    const uint32_t pitch = block ? (t->pitch + 3) / 4 : t->pitch;
    const int sw_bc = block && !has_bc_compression;
    const VkDeviceSize bc_size = (VkDeviceSize)width * height * bytes;
    const VkDeviceSize size = sw_bc ? (VkDeviceSize)t->width * t->height * 4u : bc_size;
    slow_upload_bytes += size;
    const uint8_t *source = (const uint8_t *)(uintptr_t)t->address;
    x->hash = memory_sample_hash(source, x->span);
    x->used = frame_number;
    uint8_t *mapped;
    VkBuffer from;
    VkDeviceSize offset = 0;
    const uint64_t t0 = clock_ns();
    Ring *up = &frame->upload;
    const VkDeviceSize at = (up->used + 15) & ~(VkDeviceSize)15;   /* a multiple of every texel size */
    if (at + size <= up->size) {
        from = up->buffer, offset = at, mapped = up->mapped + at;
        up->used = at + size;
    } else {
        if (at + size > frame->upload_wanted) frame->upload_wanted = at + size;
        buffer_create(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &frame->staging[frame->staging_count].buffer,
                      &frame->staging[frame->staging_count].memory, &mapped);
        frame->staging[frame->staging_count].bytes = size;
        from = frame->staging[frame->staging_count++].buffer;
    }
    const uint64_t t1 = clock_ns();
    if (t->tiling == 13) init_morton();
    if (sw_bc) {
        vw_bc_decode_surface(t->format, source, mapped, t->width, t->height, pitch,
                             t->tiling == 13 ? morton : NULL);
    } else if (t->tiling == 13) {
        untile(source, mapped, width, height, pitch, bytes);
    } else if (pitch == width) {
        memcpy(mapped, source, (size_t)size);
    } else {
        for (uint32_t y = 0; y < height; ++y)
            memcpy(mapped + (size_t)y * width * bytes, source + (size_t)y * pitch * bytes, (size_t)width * bytes);
    }
    slow_alloc_ns += t1 - t0, slow_copy_ns += clock_ns() - t1;
    const VkBufferImageCopy copy = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {t->width, t->height, 1}};
    vkCmdCopyBufferToImage(cmd, from, x->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier();
}
/* The game loads new content into memory a texture was made from (the location emblem goes
 * into a UI atlas after the atlas is first drawn). Each frame, before replay, a few textures
 * are hashed again, round robin, up to a byte budget; a changed one is uploaded again into the
 * same image, so its bindless index stays. */
static void textures_check(void) {
    enum { BUDGET = 64 << 20 };   /* bytes of texture covered per frame (4096 samples) */
    static uint32_t cursor;
    size_t hashed = 0;
    int barrier_done = 0;
    for (uint32_t n = 0; n < texture_slots && hashed < BUDGET && frame->staging_count < MAX_STAGING; ++n) {
        if (cursor >= texture_slots) cursor = 0;
        Texture *x = &textures[cursor++];
        if (!x->image.image) continue;
        /* A texture superseded by another layout at the same address stays alive only for
         * in-flight draws; never re-hash, re-upload, or extend its lifetime (#122). */
        if (map_get(&texture_map, x->address) != (uint32_t)(x - textures) + 1) continue;
        hashed += x->span;
        if (memory_sample_hash((const uint8_t *)(uintptr_t)x->address, x->span) == x->hash) continue;
        if (!barrier_done) {
            /* Earlier frames' reads of the image come before the copy. */
            const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
                                       .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
            barrier_done = 1;
        }
        texture_fill(x);
        ++texture_reloads;
    }
}
/* Uploads and draws keep their descriptor indices until the last referencing fence signals.
 * Prefer superseded textures first so dead layouts are freed before active ones. */
static VkDeviceSize texture_evict(uint64_t completed) {
    Texture *victim = NULL;
    int victim_superseded = 0;
    for (uint32_t i = 0; i < texture_slots; ++i) {
        Texture *x = &textures[i];
        if (!x->image.image || x->used > completed) continue;
        const int superseded = map_get(&texture_map, x->address) != i + 1;
        if (!victim || (superseded && !victim_superseded) ||
            (superseded == victim_superseded && x->used < victim->used)) {
            victim = x;
            victim_superseded = superseded;
        }
    }
    if (!victim) return 0;
    if (!victim_superseded) map_remove(&texture_map, victim->address);
    const VkDeviceSize bytes = victim->image.bytes;
    image_destroy(&victim->image);
    texture_bytes -= bytes;
    --texture_count;
    ++texture_evictions;
    return bytes;
}
static void trim_mobile_cache(Frame *completed) {
    trim_chunks(&completed->constants);
    trim_chunks(&completed->vertex);
    trim_chunks(&completed->index);
    /* Keep the working set even if it exceeds the soft budget. Limit eviction
     * scans per frame and only consider textures idle for several seconds. */
    if (completed_frame <= IDLE_FRAMES || frame_number % 8 != 0) return;
    for (int i = 0; i < 4 && texture_bytes > (512u << 20); ++i)
        if (!texture_evict(completed_frame - IDLE_FRAMES)) break;
}

static Texture *texture_slot(void) {
    /* On GPUs with a tight maxMemoryAllocationCount (e.g. NVIDIA's 4096 cap), proactively evict
     * idle textures well before the cap so presenter.cpp (resize, Anime4K, FSR, overlay) retains
     * allocation headroom instead of aborting on VK_ERROR_TOO_MANY_OBJECTS. */
    if (max_memory_allocations > 512 && completed_frame) {
        for (int tries = 0; tries < 4; ++tries) {
            const uint32_t frame_allocs = frames[0].staging_count + frames[1].staging_count +
                                          frames[0].retired_present_count + frames[1].retired_present_count;
            const uint32_t approx_allocs = texture_count + target_count + frame_allocs + 32;
            if (approx_allocs + 256 < max_memory_allocations) break;
            if (!texture_evict(completed_frame)) break;
        }
    }
    if (texture_count >= active_max_textures && (!completed_frame || !texture_evict(completed_frame))) return NULL;
    if (texture_count < texture_slots) {
        for (uint32_t i = 0; i < texture_slots; ++i)
            if (!textures[i].image.image) return &textures[i];
    }
    return &textures[texture_slots++];
}

/* A count limit cannot bound VRAM: two textures can differ in size by orders of magnitude.
 * Reclaim unused images (and completed frame retirements/staging) on allocation failure, even
 * when the cache still has free slots. */
static void allocate_device_memory(const VkMemoryAllocateInfo *allocate, VkDeviceMemory *memory, const char *what) {
    const char *label = what ? what : "device";
    VkResult result = vkAllocateMemory(device, allocate, NULL, memory);
    if ((result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_TOO_MANY_OBJECTS) && frame_number > 0) {
        const int heap = allocate->memoryTypeIndex < memory_properties.memoryTypeCount
            ? (int)memory_properties.memoryTypes[allocate->memoryTypeIndex].heapIndex : -1;
        VkDeviceSize reclaimed = 0;
        fprintf(stderr, "Native: %s allocation of %" PRIu64 " bytes failed (%d, type %u heap %d; "
                        "%u textures / %" PRIu64 " bytes, %u targets / %" PRIu64 " bytes, max allocs %u)\n",
                label, (uint64_t)allocate->allocationSize, (int)result, allocate->memoryTypeIndex, heap,
                texture_count, (uint64_t)texture_bytes, target_count, (uint64_t)target_bytes,
                max_memory_allocations);
        do {
            VkDeviceSize batch = 0;
            while (batch < allocate->allocationSize) {
                VkDeviceSize bytes = texture_evict(completed_frame);
                if (!bytes) bytes = target_evict(completed_frame);
                if (!bytes) break;
                batch += bytes;
            }
            if (!batch && completed_frame + 1 < frame_number) {
                batch += collect_previous_frame();
                if (!batch) continue;
            }
            if (!batch) break;
            reclaimed += batch;
            result = vkAllocateMemory(device, allocate, NULL, memory);
        } while (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_TOO_MANY_OBJECTS);
        if (result == VK_SUCCESS)
            fprintf(stderr, "Native: %s allocation recovered after freeing %" PRIu64 " bytes\n", label, (uint64_t)reclaimed);
    }
    if (result != VK_SUCCESS) vk_failed(result, "vkAllocateMemory (native)", __FILE__, __LINE__);
}

static uint32_t texture_index(const uint8_t raw[32]) {
    GnmTexture t;
    gnm_texture(raw, &t);
    if (!t.address || !t.width || !t.height || t.pitch < t.width ||
        (max_image_dim && (t.width > max_image_dim || t.height > max_image_dim)))
        return dummy_texture.index;
    Target *target = target_of(t.address);
    if (target && t.format == GNM_FMT_8_8_8_8 && t.width == target->width && t.height == target->height) {
        target->used = frame_number;
        return target->image.index;
    }
    const uint32_t found = map_get(&texture_map, t.address);
    if (found) {
        Texture *x = &textures[found - 1];
        if (x->width == t.width && x->height == t.height && x->source.pitch == t.pitch &&
            x->format == t.format && x->number == t.number &&
            x->tiling == t.tiling && !memcmp(x->swizzle, t.swizzle, 4)) {
            x->used = frame_number;
            return x->image.index;
        }
    }
    VkFormat format;
    int block;
    const uint32_t bytes = texture_format(t.format, t.number, &format, &block);
    static int warned;
    Texture *x = NULL;
    if (!bytes || (t.tiling != 13 && t.tiling != 8) || frame->staging_count == MAX_STAGING || !(x = texture_slot())) {
        if (warned++ < 8)
            printf("Native: texture %" PRIx64 " %ux%u format %u/%u tiling %u not handled yet%s\n", t.address, t.width,
                   t.height, t.format, t.number, t.tiling, bytes && !x ? " (all textures in use)" : "");
        return dummy_texture.index;
    }
    x->address = t.address; x->width = t.width; x->height = t.height; x->format = t.format; x->number = t.number;
    x->tiling = t.tiling;
    memcpy(x->swizzle, t.swizzle, 4);
    x->source = t;
    const uint32_t height = block ? (t.height + 3) / 4 : t.height, pitch = block ? (t.pitch + 3) / 4 : t.pitch;
    const uint32_t span_pitch = t.tiling == 13 ? (pitch + 7) & ~7u : pitch;
    x->span = (size_t)span_pitch * (t.tiling == 13 ? (height + 7) & ~7u : height) * bytes;
    x->image = image_create(t.width, t.height, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, t.swizzle);
    if (!map_set(&texture_map, t.address, (uint32_t)(x - textures) + 1)) {
        image_destroy(&x->image);
        return dummy_texture.index;
    }
    texture_bytes += x->image.bytes;
    ++textures_created;
    ++texture_count;
    end_rendering();
    to_general(x->image.image, VK_IMAGE_LAYOUT_UNDEFINED);
    texture_fill(x);
    return x->image.index;
}
static uint32_t sampler_index(const uint8_t raw[16]) {
    uint32_t w[4];
    memcpy(w, raw, 16);
    const uint32_t key[2] = {w[0] & 0x3f, w[2] & 0x0ff00000};
    for (uint32_t i = 0; i < sampler_count; ++i)
        if (samplers[i].key[0] == key[0] && samplers[i].key[1] == key[1]) return i;
    if (sampler_count >= bindless_sampler_limit) return 0;
    const VkSamplerAddressMode mirror_clamp = has_mirror_clamp_to_edge ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE
                                                                       : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const VkSamplerAddressMode modes[8] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, mirror_clamp,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, mirror_clamp,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    const VkSamplerCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = ((w[2] >> 20) & 3) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = ((w[2] >> 22) & 3) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = modes[w[0] & 7], .addressModeV = modes[(w[0] >> 3) & 7],
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    CHECK(vkCreateSampler(device, &info, NULL, &samplers[sampler_count].sampler));
    samplers[sampler_count].key[0] = key[0];
    samplers[sampler_count].key[1] = key[1];
    sampler_register(samplers[sampler_count].sampler, sampler_count);
    return sampler_count++;
}

/* ---- Pipelines ---- */
/* The converted shader <shader dir>/<hash>.spv as a module; VK_NULL_HANDLE when there is none.
 * Any thread (the pipeline warm-up loads its own). */
#define LIGHT_PS 0x98d27fc0u
#define TONE_PS 0x7d034093u
#define MAP_COMPOSITE_PS 0x32cbf056u
#define MAP_COMPOSITE_VS 0x3e1f2fdeu
#define MASK_PS 0x0d2194b7u
#ifdef __ANDROID__
#include "shaders/weighted_blur_frag.h"
#include "shaders/map_composite_frag.h"
#include "shaders/map_sprite_frag.h"
#include "shaders/map_fog_frag.h"
#include "shaders/map_night_frag.h"
#include "shaders/map_night_fog_frag.h"
#include "shaders/sprite_tone_frag.h"
#include "shaders/sprite_light_frag.h"
_Static_assert(offsetof(Record, block[1][14]) == 272, "sprite_tone.frag tone offset");
_Static_assert(offsetof(Record, block[1][15]) == 280, "sprite_tone.frag flags offset");
_Static_assert(sizeof(Record) == 544 && offsetof(Record, block[1]) == 160 && NATIVE_INDEX_LOCATION == 15,
               "Android fragment shaders must match the draw record");
#endif
static VkShaderModule module_load(uint32_t hash) {
#ifdef __ANDROID__
    if (hash == TONE_PS || hash == LIGHT_PS) {
        VkShaderModule module;
        const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = hash == LIGHT_PS ? sizeof(SPRITE_LIGHT_FRAG) : sizeof(SPRITE_TONE_FRAG),
            .pCode = hash == LIGHT_PS ? SPRITE_LIGHT_FRAG : SPRITE_TONE_FRAG};
        if (vkCreateShaderModule(device, &info, NULL, &module) == VK_SUCCESS) return module;
    }
    /* The translated 127-tap blur expands to thousands of instructions. Keep
     * the same tap table and bounds in a loop, including during prewarm. */
    if (hash == NATIVE_BLUR_PS && !getenv("VW_NATIVE_ORIGINAL_BLUR")) {
        VkShaderModule blur;
        const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = sizeof(WEIGHTED_BLUR_FRAG), .pCode = WEIGHTED_BLUR_FRAG};
        if (vkCreateShaderModule(device, &info, NULL, &blur) == VK_SUCCESS) return blur;
    }
#endif
    char path[1100];
    snprintf(path, sizeof(path), "%s/%08x.spv", shader_dir, hash);
    FILE *f = fopen(path, "rb");
    if (!f) return VK_NULL_HANDLE;
    VkShaderModule module = VK_NULL_HANDLE;
    long bytes = -1;
    if (fseek(f, 0, SEEK_END) == 0) bytes = ftell(f);
    uint32_t *code = bytes > 0 && (bytes & 3) == 0 && fseek(f, 0, SEEK_SET) == 0 ? malloc((size_t)bytes) : NULL;
    if (code && fread(code, 1, (size_t)bytes, f) == (size_t)bytes) {
        const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = (size_t)bytes, .pCode = code};
        const VkResult r = vkCreateShaderModule(device, &info, NULL, &module);
        if (r == VK_ERROR_DEVICE_LOST) vk_failed(r, "vkCreateShaderModule", __FILE__, __LINE__);
        if (r != VK_SUCCESS) {
            fprintf(stderr, "Native: failed to load shader module %s (%d)\n", path, (int)r);
            module = VK_NULL_HANDLE;
        }
    } else if (bytes <= 0 || (bytes & 3) != 0) {
        fprintf(stderr, "Native: ignoring invalid shader module %s (%ld bytes)\n", path, bytes);
    }
    free(code);
    fclose(f);
    return module;
}
/* The distortion offset is multiplied by the luminance of texture 2.
 * Only a matching, untouched black attachment proves that factor is zero.
 * The default Vulkan border color is transparent black as well. */
static inline int black_distortion_map(const Target *effect, uint32_t index) {
    return effect && effect->known_clear && !(effect->clear_rgba & 0x00ffffffu) &&
           effect->image.index == index;
}

static inline int map_program(int original, int index, const uint32_t *code, size_t bytes) {
    /* The extra program index keeps the fast pipeline distinct while the
     * persistent warm-up key still names the original guest program. */
    NativeProgram *variant = &programs[index];
    if (!variant->module) {
        const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = bytes, .pCode = code};
        VkShaderModule module;
        if (vkCreateShaderModule(device, &info, NULL, &module) != VK_SUCCESS) return original;
        *variant = (NativeProgram){.hash = programs[original].hash, .module = module};
    }
    return index;
}

static inline int composite_program(int original, uint32_t index, const uint32_t *code, size_t bytes) {
    if (!state.texture_present[2] || state.target->image.index == index) return original;
    GnmTexture texture;
    gnm_texture(state.texture[2], &texture);
    if (!black_distortion_map(target_of(texture.address), index)) return original;

    return map_program(original, MAX_PROGRAMS, code, bytes);
}

static int program_of(uint32_t hash, int vertex) {
    const uint64_t key = (uint64_t)hash << 1 | (uint64_t)vertex;
    uint32_t found = map_get(&program_map, key);
    if (!found) {
        if (program_count == MAX_PROGRAMS) return -1;
        NativeProgram *p = &programs[program_count];
        p->hash = hash, p->vertex = vertex, p->module = module_load(hash);
        if (!p->module)
            report = 1, printf("Native: no converted %s shader %08x\n", vertex ? "vertex" : "pixel", hash);
        map_set(&program_map, key, found = ++program_count);
    }
    return programs[found - 1].module ? (int)found - 1 : -1;
}
static VkBlendFactor blend_factor(uint32_t f) {
    static const VkBlendFactor table[21] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_FACTOR_SRC1_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
    if (!has_dual_src_blend && f >= 15 && f <= 18) f -= 13; /* SRC1_* -> SRC_* when dualSrcBlend is unavailable */
    return f < 21 ? table[f] : VK_BLEND_FACTOR_ONE;
}
static VkBlendOp blend_op(uint32_t f) {
    static const VkBlendOp table[5] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX,
                                       VK_BLEND_OP_REVERSE_SUBTRACT};
    return f < 5 ? table[f] : VK_BLEND_OP_ADD;
}
static VkPipeline pipeline_create(int vs, int ps, VkPrimitiveTopology topology);
static VkPipeline pipeline_build(VkShaderModule vs, VkShaderModule ps, uint32_t blend, uint32_t mask,
                                 VkPrimitiveTopology topology);
/* The pipeline for the draw's shaders and state; the last one is kept, as runs of draws share it. */
static VkPipeline pipeline_get(int vs, int ps, VkPrimitiveTopology topology) {
    static uint32_t last[5];
    static VkPipeline last_pipeline;
    const uint32_t key[5] = {(uint32_t)vs, (uint32_t)ps, state.blend, state.mask, (uint32_t)topology};
    if (last_pipeline && !memcmp(key, last, sizeof(key))) return last_pipeline;
    memcpy(last, key, sizeof(key));
    return last_pipeline = pipeline_create(vs, ps, topology);
}
static VkPipeline pipeline_create(int vs, int ps, VkPrimitiveTopology topology) {
    /* FNV-1a over the key; collisions are resolved by comparing the stored key. */
    uint64_t key = 0xcbf29ce484222325ull;
    const uint32_t words[5] = {(uint32_t)vs, (uint32_t)ps, state.blend, state.mask, (uint32_t)topology};
    for (int i = 0; i < 5; ++i) key = (key ^ words[i]) * 0x100000001b3ull;
    for (uint32_t probe = 0;; ++probe) {
        const uint32_t i = map_get(&pipeline_map, key + probe);
        if (!i) { key += probe; break; }
        const Pipeline *p = &pipelines[i - 1];
        if (p->vs == (uint32_t)vs && p->ps == (uint32_t)ps && p->blend == state.blend && p->mask == state.mask &&
            p->topology == (uint32_t)topology)
            return p->pipeline;
    }
    if (pipeline_count == MAX_PIPELINES) { fprintf(stderr, "Native: more than %d pipelines\n", MAX_PIPELINES); abort(); }
    Pipeline *p = &pipelines[pipeline_count++];
    memset(p, 0, sizeof(*p));
    p->vs = (uint32_t)vs; p->ps = (uint32_t)ps; p->blend = state.blend; p->mask = state.mask;
    p->topology = (uint32_t)topology;
    map_set(&pipeline_map, key, pipeline_count);
    const uint64_t compile_start = clock_ns();
    p->pipeline = pipeline_build(programs[vs].module, programs[ps].module, state.blend, state.mask, topology);
    const double compile_ms = (double)(clock_ns() - compile_start) / 1e6;
    /* VW_NATIVE_PIPELINE_LOG=1: each pipeline made during play and its compile time (what the
     * list compiled at start, src/native_pipelines.h, still misses). */
    static int log_pipelines = -1;
    if (log_pipelines < 0) log_pipelines = getenv("VW_NATIVE_PIPELINE_LOG") != NULL;
    if (log_pipelines)
        printf("Native: pipeline %08x/%08x blend %08x mask %x topology %u: %.2f ms\n", programs[vs].hash,
               programs[ps].hash, state.blend, state.mask, (unsigned)topology, compile_ms);
    pipeline_key_seen((PipelineKey){programs[vs].hash, programs[ps].hash, state.blend, state.mask, (uint32_t)topology});
    __atomic_store_n(&pipeline_cache_dirty, 1, __ATOMIC_RELAXED);
    return p->pipeline;
}
/* A pipeline for the converted shaders with the game's blend state and write mask. Any thread. */
static VkPipeline pipeline_build(VkShaderModule vs, VkShaderModule ps, uint32_t b, uint32_t mask,
                                 VkPrimitiveTopology topology) {
    const VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = ps, .pName = "main"}};
    /* The shaders fetch their own vertices from the record's streams. */
    const VkPipelineVertexInputStateCreateInfo input = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkBool32 restart = (topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
                              topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                              topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) ? VK_TRUE : VK_FALSE;
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = topology,
        .primitiveRestartEnable = restart};
    const VkPipelineViewportStateCreateInfo viewport = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
    const VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const int separate = (b >> 29) & 1;
    const VkPipelineColorBlendAttachmentState attachment = {.blendEnable = (b >> 30) & 1,
        .srcColorBlendFactor = blend_factor(b & 0x1f), .colorBlendOp = blend_op((b >> 5) & 7),
        .dstColorBlendFactor = blend_factor((b >> 8) & 0x1f),
        .srcAlphaBlendFactor = blend_factor(separate ? (b >> 16) & 0x1f : b & 0x1f),
        .alphaBlendOp = blend_op(separate ? (b >> 21) & 7 : (b >> 5) & 7),
        .dstAlphaBlendFactor = blend_factor(separate ? (b >> 24) & 0x1f : (b >> 8) & 0x1f),
        .colorWriteMask = mask & 0xf};
    const VkPipelineColorBlendStateCreateInfo blend = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment};
    const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dynamics};
    const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
    const VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color_format};
    const VkPipelineDepthStencilStateCreateInfo depth = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    const VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &input, .pInputAssemblyState = &assembly,
        .pViewportState = &viewport, .pRasterizationState = &raster, .pMultisampleState = &multisample,
        .pDepthStencilState = &depth, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = pipeline_layout};
    VkPipeline pipeline;
    CHECK(vkCreateGraphicsPipelines(device, pipeline_cache, 1, &info, NULL, &pipeline));
    return pipeline;
}

/* ---- Pipeline warm-up ---- */
#include "native_pipelines.h"
static uint64_t pipeline_key_hash(PipelineKey k) {
    const uint32_t words[5] = {k.vs, k.ps, k.blend, k.mask, k.topology};
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 5; ++i) h = (h ^ words[i]) * 0x100000001b3ull;
    return h;
}
static Map known_pipeline_map;          /* keys already in the list or the file (game thread after start) */
static uint32_t known_pipeline_count;
static PipelineKey *warm_keys;
static uint32_t warm_count;
static int pipeline_key_add(PipelineKey k) {
    const uint64_t h = pipeline_key_hash(k);
    if (map_get(&known_pipeline_map, h)) return 0;
    if (known_pipeline_count >= MAP_SIZE / 2 || !map_set(&known_pipeline_map, h, 1)) return 0;
    ++known_pipeline_count;
    return 1;
}
static void pipeline_key_seen(PipelineKey k) {
    if (!pipeline_key_add(k)) return;
    char path[1100];
    snprintf(path, sizeof(path), "%s/pipelines.txt", shader_dir);
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "%08x %08x %08x %x %u\n", k.vs, k.ps, k.blend, k.mask, k.topology);
    fclose(f);
}
static void *pipeline_warm_thread(void *unused) {
    (void)unused;
    const uint64_t start = clock_ns();
    /* Modules by hash, loaded once each and destroyed at the end. */
    static uint32_t hashes[MAX_PROGRAMS];
    static VkShaderModule modules[MAX_PROGRAMS];
    uint32_t loaded = 0, built = 0;
    for (uint32_t i = 0; i < warm_count; ++i) {
        const PipelineKey k = warm_keys[i];
        VkShaderModule m[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
        const uint32_t want[2] = {k.vs, k.ps};
        for (int s = 0; s < 2; ++s) {
            for (uint32_t j = 0; j < loaded && !m[s]; ++j)
                if (hashes[j] == want[s]) m[s] = modules[j];
            if (!m[s] && loaded < MAX_PROGRAMS && (m[s] = module_load(want[s]))) {
                hashes[loaded] = want[s];
                modules[loaded++] = m[s];
            }
        }
        if (!m[0] || !m[1]) continue;
        vkDestroyPipeline(device, pipeline_build(m[0], m[1], k.blend, k.mask, (VkPrimitiveTopology)k.topology), NULL);
        ++built;
    }
    for (uint32_t j = 0; j < loaded; ++j) vkDestroyShaderModule(device, modules[j], NULL);
    free(warm_keys);
    __atomic_store_n(&pipeline_cache_dirty, 1, __ATOMIC_RELAXED);
    printf("Native: %u pipelines compiled ahead in %.1f s\n", built, (double)(clock_ns() - start) / 1e9);
    return NULL;
}
static int topology_valid(uint32_t t) {
    return t == VK_PRIMITIVE_TOPOLOGY_POINT_LIST || t == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
           t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
           t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
}
/* Collects the port's list and this machine's pipelines.txt, then starts the warm-up thread. */
static void pipeline_warm_start(void) {
    const uint32_t shipped = sizeof(native_known_pipelines) / sizeof(*native_known_pipelines);
    uint32_t capacity = shipped + 256;
    warm_keys = malloc(capacity * sizeof(*warm_keys));
    if (!warm_keys) return;
    for (uint32_t i = 0; i < shipped; ++i) {
        const PipelineKey k = {native_known_pipelines[i][0], native_known_pipelines[i][1], native_known_pipelines[i][2],
                               native_known_pipelines[i][3], native_known_pipelines[i][4]};
        if (topology_valid(k.topology) && pipeline_key_add(k)) warm_keys[warm_count++] = k;
    }
    char path[1100];
    snprintf(path, sizeof(path), "%s/pipelines.txt", shader_dir);
    FILE *f = fopen(path, "r");
    PipelineKey k;
    while (f && fscanf(f, "%x %x %x %x %u", &k.vs, &k.ps, &k.blend, &k.mask, &k.topology) == 5) {
        if (!topology_valid(k.topology) || !pipeline_key_add(k)) continue;
        if (warm_count == capacity) {
            PipelineKey *grown = realloc(warm_keys, (capacity *= 2) * sizeof(*warm_keys));
            if (!grown) break;
            warm_keys = grown;
        }
        warm_keys[warm_count++] = k;
    }
    if (f) fclose(f);
    pthread_t thread;
    if (!warm_count || pthread_create(&thread, NULL, pipeline_warm_thread, NULL) != 0) { free(warm_keys); return; }
    pthread_detach(thread);
}
/* A vertex stream's format as native_input decodes it: 1..4 that many 32-bit floats, 5 four
 * 8-bit unorm; 0 when not handled. */
static uint32_t stream_code(uint32_t format, uint32_t number) {
    if (number == GNM_NUM_FLOAT) {
        if (format == GNM_FMT_32) return 1;
        if (format == GNM_FMT_32_32) return 2;
        if (format == GNM_FMT_32_32_32) return 3;
        if (format == GNM_FMT_32_32_32_32) return 4;
    }
    if (format == GNM_FMT_8_8_8_8 && number == GNM_NUM_UNORM) return 5;
    return 0;
}

#define SPRITE_ALPHA_BLEND 0x61010504u

static inline void write_sprite_record(Record *record, uint32_t ps, uint32_t blend, uint64_t tone) {
    /* With source-alpha blending an alpha-zero pixel contributes nothing.
     * The fast path uses explicit level zero for the light and tone lookups,
     * matching the zero LOD clamp in sampler_index even with different min/mag filters. */
    if (ps == TONE_PS || ps == LIGHT_PS) {
        record->block[1][14] = tone;
        record->block[1][15] = blend == SPRITE_ALPHA_BLEND;
    }
}

/* These three vertex shaders multiply input 1.w into the exported alpha.
 * Their paired fragment shaders preserve zero alpha. With this blend state
 * both RGB and alpha then leave the destination unchanged. No depth writes. */
static int transparent_sprite(const NativeDraw *d, const NativeStream *streams, const NativeRange *ranges,
                              uint32_t vs, uint32_t ps, uint32_t blend) {
    if (blend != SPRITE_ALPHA_BLEND || d->stream_count != 3 || d->index_count != 6 ||
        (d->vertex_count != 4 && d->vertex_count != 6))
        return 0;
    if (!((vs == 0xf3b560fdu && ps == MASK_PS) ||
          (vs == 0x344e5eb7u && ps == TONE_PS) ||
          (vs == 0x29d6d6a6u && ps == LIGHT_PS))) return 0;
    const NativeStream *color = &streams[1];
    if (streams[0].location != 0 || color->location != 1 || streams[2].location != 2 ||
        stream_code(color->format, color->number) != 5 || color->range >= d->range_count) return 0;
    const NativeRange *range = &ranges[color->range];
    const uint32_t stride = color->stride;
    if ((uint64_t)color->offset + (uint64_t)(d->vertex_count - 1) * stride + 4 > range->bytes) return 0;
    const uint8_t *a = (const uint8_t *)d + range->data + color->offset + 3;
    for (uint32_t i = 0; i < d->vertex_count; ++i)
        if (a[i * stride]) return 0;
    return 1;
}

/* Compute descriptor words from CPU state. Reading them back from the
 * write-combined draw buffer can stall the CPU on mobile. */
static inline uint32_t draw_texture_word(int slot) {
    const uint32_t index = state.texture_index[slot];
    return (index == state.target->image.index ? dummy_texture.index : index) | state.sampler_index[slot] << 20;
}

/* Turn the recorder's interleaved ranges into shader inputs as one operation. */
static int vertex_inputs(const NativeDraw *d, RecordStream inputs[RECORD_STREAMS]) {
    const uint8_t *payload = (const uint8_t *)d;
    const NativeStream *streams = (const NativeStream *)(d + 1);
    const NativeRange *ranges = (const NativeRange *)(streams + d->stream_count);
    uint32_t codes[32];
    for (uint32_t k = 0; k < d->stream_count; ++k) {
        const NativeStream *s = &streams[k];
        const uint32_t location = s->location == NATIVE_NO_LOCATION ? s->slot : s->location;
        if (location >= RECORD_STREAMS) continue;
        const uint32_t code = stream_code(s->format, s->number);
        if (!code || s->range >= d->range_count) {
            static uint32_t seen[32][3], seen_count;
            const uint32_t key[3] = {state.vs, location, s->format << 8 | s->number};
            uint32_t q = 0;
            while (q < seen_count && memcmp(seen[q], key, sizeof(key))) ++q;
            if (q == seen_count && seen_count < 32) {
                memcpy(seen[seen_count++], key, sizeof(key));
                report = 1, printf("Native: vs %08x input %u has format %u/%u, not handled\n", state.vs, location, s->format, s->number);
            }
            return 0;
        }
        const uint32_t width = code == 5 ? 4 : code * 4;
        const uint64_t end = (uint64_t)s->offset + (uint64_t)(d->vertex_count - 1) * s->stride + width;
        if (end > ranges[s->range].bytes) return 0;
        codes[k] = code;
    }
    VkDeviceAddress range_address[32];
    for (uint32_t r = 0; r < d->range_count; ++r)
        range_address[r] = vertex_put(payload + ranges[r].data, ranges[r].bytes);
    memset(inputs, 0, RECORD_STREAMS * sizeof(*inputs));
    for (uint32_t k = 0; k < d->stream_count; ++k) {
        const NativeStream *s = &streams[k];
        const uint32_t location = s->location == NATIVE_NO_LOCATION ? s->slot : s->location;
        if (location >= RECORD_STREAMS) continue;
        const VkDeviceAddress at = range_address[s->range] + s->offset;
        inputs[location] = (RecordStream){(uint32_t)at, (uint32_t)(at >> 32), s->stride, codes[k]};
    }
    return 1;
}

/* ---- Replaying a frame ---- */
static void draw(const uint8_t *payload) {
    const NativeDraw *d = (const NativeDraw *)payload;
    const NativeStream *streams = (const NativeStream *)(d + 1);
    const NativeRange *ranges = (const NativeRange *)(streams + d->stream_count);
    if (!state.target) SKIP(SKIP_NO_TARGET);
    if (!(state.mask & 0xf)) SKIP(SKIP_MASK);
    if (!d->index_count || !d->vertex_count) SKIP(SKIP_EMPTY);
    const int vs = state.vs_program, ps = state.ps_program;
    if (vs < 0 || ps < 0) SKIP(SKIP_SHADER);
    if (frame->record_count == MAX_RECORDS || d->range_count > 32 || d->stream_count > 32 ||
        (d->index_bytes != 2 && d->index_bytes != 4)) SKIP(SKIP_FORMAT);
    if (MOBILE_MEMORY && transparent_sprite(d, streams, ranges, state.vs, state.ps, state.blend))
        SKIP(SKIP_TRANSPARENT);
#ifdef __ANDROID__
    if (state.blend == SPRITE_ALPHA_BLEND) {
        const MapVariant mv = map_variant(state.vs, state.ps, state.map_sprite, state.map_wave, state.ps0_bytes);
        if (mv != MAP_DEFAULT) {
            const MapTone *mt = (mv == MAP_WAVE || mv == MAP_NIGHT_WAVE) ? &state.map_wave : &state.map_sprite;
            if (mt->scale[3] == 0.0f) SKIP(SKIP_TRANSPARENT);
        }
    }
#endif
    /* Validate viewport and scissor before allocating ring/record slots or starting a render pass. */
    const float vx = (float)state.viewport[0], vy = (float)state.viewport[1];
    const float vw = (float)(state.viewport[2] - state.viewport[0]), vh = (float)(state.viewport[3] - state.viewport[1]);
    if (vw <= 0.0f || vh <= 0.0f) SKIP(SKIP_SCISSOR);
    int32_t sl = state.scissor[0], st = state.scissor[1], sr = state.scissor[2], sb = state.scissor[3];
    if (sl < 0) sl = 0;
    if (st < 0) st = 0;
    if (sr > (int32_t)state.target->width) sr = (int32_t)state.target->width;
    if (sb > (int32_t)state.target->height) sb = (int32_t)state.target->height;
    if (sr <= sl || sb <= st) SKIP(SKIP_SCISSOR);
    VkViewport viewport = {vx, vy + vh, vw, -vh, 0.0f, 1.0f};
    const Target *rt = state.target;
    if (MOBILE_MEMORY && rt->raster.width != rt->width) {
        const float sx = (float)rt->raster.width / rt->width, sy = (float)rt->raster.height / rt->height;
        viewport.x *= sx; viewport.width *= sx;
        viewport.y *= sy; viewport.height *= sy;
        sl = sl * rt->raster.width / rt->width;
        st = st * rt->raster.height / rt->height;
        sr = (sr * rt->raster.width + rt->width - 1) / rt->width;
        sb = (sb * rt->raster.height + rt->height - 1) / rt->height;
    }
    const VkRect2D scissor = {{sl, st}, {(uint32_t)(sr - sl), (uint32_t)(sb - st)}};
    /* Validate primitive topology and index count before touching rings. */
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const uint8_t *index_data = payload + sizeof(*d) + d->stream_count * sizeof(*streams) + d->range_count * sizeof(*ranges);
    const uint32_t ib = d->index_bytes, n = d->index_count;
    const int fan = state.prim == GNM_PRIM_FAN, quads = state.prim == GNM_PRIM_QUADS;
    if (state.prim == GNM_PRIM_STRIP) topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    if (!fan && !quads && state.prim != GNM_PRIM_LIST && state.prim != GNM_PRIM_STRIP) {
        for (int i = 0; i < 8; ++i)
            if (skipped_prims[i] == state.prim) break;
            else if (!skipped_prims[i]) { skipped_prims[i] = state.prim; report = 1, printf("Native: primitive type %#x not drawn yet\n", state.prim); break; }
        SKIP(SKIP_PRIM);
    }
    if ((fan || quads) && n > 0x10000000u) SKIP(SKIP_FORMAT);
    const uint32_t index_count = fan ? (n >= 3 ? (n - 2) * 3 : 0) : quads ? n / 4 * 6 : n;
    if (!index_count) SKIP(SKIP_EMPTY);
    RecordStream inputs[RECORD_STREAMS];
    if (!vertex_inputs(d, inputs)) SKIP(SKIP_FORMAT);
    /* Indices, always 32-bit in the frame's index chunk(s): fans and quads become triangle lists. */
    /* Compare while the previous batch is live. A subsequent pipeline or
     * scissor change can split the batch but the uploaded range stays valid. */
    const int reused = same_indices(state.prim, index_data, n, ib);
    VkBuffer draw_index_buffer;
    VkDeviceSize index_at;
    if (reused) {
        draw_index_buffer = emitted.index_buffer;
        index_at = (VkDeviceSize)last_indices.first_index * 4;
    } else {
        uint8_t *index_mapped;
        index_at = index_reserve((size_t)index_count * 4, &draw_index_buffer, &index_mapped);
        uint32_t *out = (uint32_t *)index_mapped;
        const int strip = topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        if (ib == 4 && !fan && !quads && strip) {
            memcpy(out, index_data, (size_t)n * 4);
        } else {
            uint32_t k = 0;
#define RAW_IDX(i) (ib == 2 ? (uint32_t)((const uint16_t *)index_data)[i] : ((const uint32_t *)index_data)[i])
            /* On non-strip topologies primitiveRestartEnable is FALSE: clamp 0xFFFFFFFF / OOB indices
             * so the vertex shader never reads gigabytes past the vertex ring via BDA. */
#define INDEX(i) ((!strip && RAW_IDX(i) == 0xffffffffu) ? 0u : RAW_IDX(i))
            if (fan)
                for (uint32_t i = 0; i + 2 < n; ++i) { out[k++] = INDEX(0); out[k++] = INDEX(i + 1); out[k++] = INDEX(i + 2); }
            else if (quads)
                for (uint32_t q = 0; q + 3 < n; q += 4) {
                    out[k++] = INDEX(q); out[k++] = INDEX(q + 1); out[k++] = INDEX(q + 2);
                    out[k++] = INDEX(q); out[k++] = INDEX(q + 2); out[k++] = INDEX(q + 3);
                }
            else
                for (uint32_t i = 0; i < n; ++i) out[k++] = INDEX(i);
#undef INDEX
#undef RAW_IDX
        }
    }
    /* Resources. Texture uploads end the open pass, so they come before it begins. A target
     * never samples itself (the game unbinds it; a stale binding reads the dummy instead). */
    for (uint32_t dirty = state.dirty; dirty; dirty &= dirty - 1) {
        const int i = __builtin_ctz(dirty);
        state.texture_index[i] = state.texture_present[i] ? texture_index(state.texture[i]) : dummy_texture.index;
        /* VW_NATIVE_WHITE=<hex address>: that texture reads as white (debugging aid). */
        static uint64_t white = ~0ull;
        if (white == ~0ull) { const char *e = getenv("VW_NATIVE_WHITE"); white = e ? strtoull(e, NULL, 16) : 0; }
        if (white && state.texture_present[i]) {
            GnmTexture t;
            gnm_texture(state.texture[i], &t);
            if (t.address == white) state.texture_index[i] = dummy_texture.index;
        }
        state.sampler_index[i] = state.texture_present[i] ? sampler_index(state.sampler[i]) : 0;
    }
    state.dirty = 0;
    const uint32_t record_index = frame->record_count++;
    Record *record = (Record *)frame->records.mapped + record_index;
    for (int i = 0; i < TEXTURE_SLOTS; ++i)
        record->slot[i] = draw_texture_word(i);
    memcpy(record->block, state.constants, sizeof(record->block));
#ifdef __ANDROID__
    write_sprite_record(record, state.ps, state.blend, state.sprite_tone);
    /* PS14 holds the compact interior kernel. PS15 carries both counts.
     * Keep PS0 intact for the edge path and unrelated draws. */
    if (state.ps == NATIVE_BLUR_PS) {
        const uint32_t trim = native_blur_trim(state.ps0_data, state.ps0_bytes);
        unsigned count = 0;
        if (trim && state.texture_present[0] &&
            (samplers[state.sampler_index[0]].key[1] & 0x00300000u)) {
            GnmTexture source;
            gnm_texture(state.texture[0], &source);
            float packed[25][4];
            count = native_blur_pack(state.ps0_data, state.ps0_bytes, source.width, source.height, packed);
            if (count) record->block[1][14] = constants_put(packed, count * sizeof(packed[0]));
            static uint32_t blur_logged;
            if (blur_logged < 4) {
                ++blur_logged;
                printf("Native: blur %ux%u trim=%u compact=%u\n", source.width, source.height, trim, count);
            }
        }
        record->block[1][15] = ((uint64_t)count << 32) | trim;
    }
#endif
    memcpy(record->stream, inputs, sizeof(inputs));
    int fragment = ps;
#ifdef __ANDROID__
    const MapVariant variant = map_variant(state.vs, state.ps, state.map_sprite, state.map_wave, state.ps0_bytes);
    if (variant != MAP_DEFAULT && (variant != MAP_NIGHT_WAVE || state.has_ps8_tone)) {
        const int fog = variant == MAP_FOG || variant == MAP_NIGHT_FOG;
        const int night = variant == MAP_NIGHT_SPRITE || variant == MAP_NIGHT_WAVE || variant == MAP_NIGHT_FOG;
        const MapTone *tone = variant == MAP_WAVE || variant == MAP_NIGHT_WAVE ? &state.map_wave : &state.map_sprite;
        if (night)
            fragment = map_program(ps, MAX_PROGRAMS + variant, fog ? MAP_NIGHT_FOG_FRAG : MAP_NIGHT_FRAG,
                                   fog ? sizeof(MAP_NIGHT_FOG_FRAG) : sizeof(MAP_NIGHT_FRAG));
        else
            fragment = map_program(ps, MAX_PROGRAMS + variant, fog ? MAP_FOG_FRAG : MAP_SPRITE_FRAG,
                                   fog ? sizeof(MAP_FOG_FRAG) : sizeof(MAP_SPRITE_FRAG));
        if (fragment != ps) {
            uint32_t tex_word = draw_texture_word(0);
            if (state.blend == SPRITE_ALPHA_BLEND) tex_word |= 0x80000000u;
            MapPush push = {.texture = tex_word, .contrast = tone->contrast, .brightness = tone->brightness};
            memcpy(push.scale, tone->scale, sizeof(push.scale));
            if (night) {
                push.lut = draw_texture_word(4);
                if (variant == MAP_NIGHT_WAVE) memcpy(push.lookup, &state.sprite_tone, sizeof(push.lookup));
                else memcpy(push.lookup, tone->lookup, sizeof(push.lookup));
            }
            if (fog) memcpy(push.fog, state.ps0_data + 80, sizeof(push.fog));
            emit_map_push(push);
        }
    } else if (state.ps == MAP_COMPOSITE_PS && state.vs == MAP_COMPOSITE_VS)
        fragment = composite_program(ps, state.texture_index[2], MAP_COMPOSITE_FRAG, sizeof(MAP_COMPOSITE_FRAG));
#endif
    const VkPipeline pipeline = pipeline_get(vs, fragment, topology);
    begin_rendering(state.target);
    if (emitted.index_buffer != draw_index_buffer) {
        flush_draws();
        vkCmdBindIndexBuffer(cmd, draw_index_buffer, 0, VK_INDEX_TYPE_UINT32);
        emitted.index_buffer = draw_index_buffer;
    }
    if (!emitted.valid || emitted.pipeline != pipeline) {
        flush_draws();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        emitted.pipeline = pipeline;
    }
    if (!emitted.valid || memcmp(&emitted.viewport, &viewport, sizeof(viewport))) {
        flush_draws();
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        emitted.viewport = viewport;
    }
    if (!emitted.valid || memcmp(&emitted.scissor, &scissor, sizeof(scissor))) {
        flush_draws();
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        emitted.scissor = scissor;
    }
    emitted.valid = 1;
    append_draw(record_index, index_count, (uint32_t)(index_at / 4), state.prim, index_data, n, ib, reused);
    ++drawn_draws;
    if (WATCHED()) { ++watch_logged; printf("Native: watch frame %" PRIu64 " vs %08x ps %08x drawn, %u indices\n", frame_number, state.vs, state.ps, index_count); }
}

static void replay(const NativeList *list) {
    /* Every list starts from the library's default state. */
    Target *const display = state.display;
    memset(&state, 0, sizeof(state));
    /* Resolve unbound VS/PS slots once per list, before the per-draw copy. */
    for (int stage = 0; stage < 2; ++stage)
        for (int i = 0; i < GAME_SLOTS; ++i)
            state.constants[stage][i] = constants_ring.address;
    state.display = display;
    /* Deduplicate identical constant blocks across stages and consecutive draws
     * within this command list (matches desktop 1.9.0; avoids WC ring copies). */
    struct {
        const uint8_t *data;
        uint32_t bytes;
        VkDeviceAddress address;
    } recent[GAME_SLOTS] = {0};
    state.mask = 0xf;
    state.prim = 4;
    state.vs_program = state.ps_program = -1;
    state.dirty = (1u << TEXTURE_SLOTS) - 1;
    for (size_t at = 0; at < list->used;) {
        const NativeCommand *command = (const NativeCommand *)(list->data + at);
        const uint32_t *w = (const uint32_t *)(command + 1);
        const uint8_t *payload = (const uint8_t *)w;
        switch (command->op) {
        case NC_TARGET:
            if (w[0] != 0) break;
            if (w[1]) {
                GnmTarget t;
                gnm_target(w + 2, &t);
                state.target = target_get(&t);
                if (state.target && t.tiling == 10) state.display = state.target;
            } else {
                state.target = NULL;
            }
            break;
        case NC_TARGET_MASK: state.mask = w[0]; break;
        case NC_VIEWPORT:
            memcpy(state.viewport, w, 16);
            memcpy(state.scissor, w, 16);
            break;
        case NC_SCISSOR: memcpy(state.scissor, w, 16); break;
        case NC_BLEND: if (w[0] == 0) state.blend = w[1]; break;
        case NC_PRIM_TYPE: state.prim = w[0]; break;
        case NC_VS: state.vs = w[5]; state.vs_program = program_of(w[5], 1); break;
        case NC_PS: state.ps = w[5]; state.ps_program = program_of(w[5], 0); break;
        case NC_TEXTURE:
            if (w[0] == GNM_STAGE_PS && w[1] < TEXTURE_SLOTS) {
                state.texture_present[w[1]] = (int)w[2];
                memcpy(state.texture[w[1]], w + 4, 32);
                state.dirty |= 1u << w[1];
            }
            break;
        case NC_SAMPLER:
            if (w[0] == GNM_STAGE_PS && w[1] < TEXTURE_SLOTS) { memcpy(state.sampler[w[1]], w + 4, 16); state.dirty |= 1u << w[1]; }
            break;
        case NC_CONSTANTS:
#ifdef __ANDROID__
            if (w[0] == GNM_STAGE_PS && w[1] == 8) {
                state.has_ps8_tone = w[2] >= 8;
                state.sprite_tone = 0;
                memcpy(&state.sprite_tone, payload + 24, w[2] < 8 ? w[2] : 8);
            }
            if (w[0] == GNM_STAGE_PS && w[1] == 10)
                state.map_wave = map_tone(payload + 24, w[2], 10);
            if (w[0] == GNM_STAGE_PS && w[1] == 13)
                state.map_sprite = map_tone(payload + 24, w[2], 13);
            if (w[0] == GNM_STAGE_PS && w[1] == 0) {
                state.ps0_data = payload + 24;
                state.ps0_bytes = w[2];
            }
#endif
            if (w[1] < GAME_SLOTS && (w[0] == GNM_STAGE_VS || w[0] == GNM_STAGE_PS)) {
                const uint32_t slot = w[1], bytes = w[2];
                VkDeviceAddress address = constants_ring.address;
                if (bytes) {
                    const uint8_t *data = payload + 24;
                    if (recent[slot].bytes != bytes || memcmp(recent[slot].data, data, bytes)) {
                        recent[slot].data = data;
                        recent[slot].bytes = bytes;
                        recent[slot].address = constants_put(data, bytes);
                    }
                    address = recent[slot].address;
                }
                state.constants[w[0] == GNM_STAGE_PS][slot] = address;
            }
            break;
        case NC_FILL: {
            uint64_t address;
            memcpy(&address, w, 8);
            Target *target = target_of(address);
            if (target) {
                target->used = frame_number;
                end_rendering();
                const uint32_t v = w[4];
                if (MOBILE_MEMORY) {
                    /* The original clear still runs (or folds into the next pass).
                     * No draw has touched this image since that clear. */
                    if (target->known_clear && target->clear_rgba == v) break;
                    target->clear_rgba = v;
                    target->known_clear = 1;
                }
                const VkClearColorValue color = {{(v & 0xff) / 255.0f, ((v >> 8) & 0xff) / 255.0f,
                                                  ((v >> 16) & 0xff) / 255.0f, (v >> 24) / 255.0f}};
                if (pending_fill.image != target->image.image) flush_fill();
                pending_fill.image = target->image.image;
                pending_fill.color = color;
                if (!MOBILE_MEMORY) flush_fill();
            }
            break;
        }
        case NC_DRAW: draw(payload); break;
        default: break;
        }
        at += sizeof(*command) + command->bytes;
    }
    end_rendering();
}

/* ---- PNG (stored, no compression) ---- */
static uint32_t crc_table[256];
static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t bytes) {
    if (!crc_table[1])
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            crc_table[n] = c;
        }
    for (size_t i = 0; i < bytes; ++i) crc = crc_table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    return crc;
}
static void png_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t bytes) {
    const uint8_t length[4] = {(uint8_t)(bytes >> 24), (uint8_t)(bytes >> 16), (uint8_t)(bytes >> 8), (uint8_t)bytes};
    uint32_t crc = crc32_update(0xffffffffu, (const uint8_t *)type, 4);
    crc = ~crc32_update(crc, data, bytes);
    const uint8_t tail[4] = {(uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc};
    fwrite(length, 1, 4, f); fwrite(type, 1, 4, f); fwrite(data, 1, bytes, f); fwrite(tail, 1, 4, f);
}
static void png_write(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height, int swap_red_blue) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const size_t row = (size_t)width * 3 + 1, raw_bytes = row * height;
    uint8_t *raw = malloc(raw_bytes), *z = malloc(raw_bytes + raw_bytes / 65535 * 5 + 16);
    if (!raw || !z) abort();
    for (uint32_t y = 0; y < height; ++y) {
        raw[y * row] = 0;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = rgba + ((size_t)y * width + x) * 4;
            uint8_t *o = raw + y * row + 1 + (size_t)x * 3;
            o[0] = p[swap_red_blue ? 2 : 0]; o[1] = p[1]; o[2] = p[swap_red_blue ? 0 : 2];
        }
    }
    size_t n = 0;
    uint32_t a = 1, b = 0;
    z[n++] = 0x78; z[n++] = 0x01;
    for (size_t at = 0; at < raw_bytes;) {
        const size_t chunk = raw_bytes - at > 65535 ? 65535 : raw_bytes - at;
        z[n++] = at + chunk == raw_bytes;
        z[n++] = (uint8_t)chunk; z[n++] = (uint8_t)(chunk >> 8); z[n++] = (uint8_t)~chunk; z[n++] = (uint8_t)(~chunk >> 8);
        memcpy(z + n, raw + at, chunk);
        for (size_t i = 0; i < chunk; ++i) { a = (a + raw[at + i]) % 65521; b = (b + a) % 65521; }
        n += chunk; at += chunk;
    }
    z[n++] = (uint8_t)(b >> 8); z[n++] = (uint8_t)b; z[n++] = (uint8_t)(a >> 8); z[n++] = (uint8_t)a;
    const uint8_t header[13] = {(uint8_t)(width >> 24), (uint8_t)(width >> 16), (uint8_t)(width >> 8), (uint8_t)width,
                                (uint8_t)(height >> 24), (uint8_t)(height >> 16), (uint8_t)(height >> 8), (uint8_t)height,
                                8, 2, 0, 0, 0};
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    png_chunk(f, "IHDR", header, 13);
    png_chunk(f, "IDAT", z, (uint32_t)n);
    png_chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
}

/* ---- Handing finished frames to the presenter ---- */
/* With the presenter's device shared, each frame's display image is copied into one of a few
 * images the presenter samples (gpu/platform/presenter.cpp, through native_present_image),
 * found by the display buffer's address. The copy leaves it in SHADER_READ_ONLY_OPTIMAL; the
 * presenter's later submission on the same queue is ordered after it by the barrier here.
 * On resize, replaced images are scrubbed from shown[] and retired onto the current frame so
 * staging_collect() drops cached presenter views (draining the queue) before destroying them. */
enum { PRESENTS = 4, SHOWN_MAX = 16 };
static struct { VkImage image; VkDeviceMemory memory; VkDeviceSize bytes; uint32_t width, height; int used; } presents[PRESENTS];
/* Each shown entry holds a self-contained snapshot published under present_mutex only after the
 * frame's copy has been submitted, so resizing a present slot never races with the flip thread. */
static struct { uint64_t address; VkImage image; uint32_t width, height; uint64_t seq; } shown[SHOWN_MAX];
static uint32_t present_next, shown_count;
static uint64_t shown_seq;
static int present_pending = -1;
static uint64_t present_pending_address;
static VkImage present_pending_image;
static uint32_t present_pending_width, present_pending_height;
static pthread_mutex_t present_mutex = PTHREAD_MUTEX_INITIALIZER;

static void present_scrub(VkImage image) {
    pthread_mutex_lock(&present_mutex);
    for (uint32_t s = 0; s < shown_count;) {
        if (shown[s].image == image) shown[s] = shown[--shown_count];
        else ++s;
    }
    pthread_mutex_unlock(&present_mutex);
}

static void present_copy(const Target *display) {
    if (!display) return;
    const uint32_t k = present_next++ % PRESENTS;
    if (!presents[k].image || presents[k].width != display->raster.width || presents[k].height != display->raster.height) {
        const VkFormat formats[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
        const VkImageFormatListCreateInfo list = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                                  .viewFormatCount = 2, .pViewFormats = formats};
        const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &list,
            .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = {display->raster.width, display->raster.height, 1}, .mipLevels = 1, .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VkImage next_image = VK_NULL_HANDLE;
        VkDeviceMemory next_memory = VK_NULL_HANDLE;
        CHECK(vkCreateImage(device, &info, NULL, &next_image));
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(device, next_image, &need);
        const VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
            .memoryTypeIndex = memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        allocate_device_memory(&allocate, &next_memory, "present image");
        CHECK(vkBindImageMemory(device, next_image, next_memory, 0));
        if (presents[k].image) {
            if (frame && frame->retired_present_count < 16) {
                const uint32_t r = frame->retired_present_count++;
                frame->retired_presents[r].image = presents[k].image;
                frame->retired_presents[r].memory = presents[k].memory;
                frame->retired_presents[r].bytes = presents[k].bytes;
            } else {
                present_scrub(presents[k].image);
                vwgpu_presenter_drop_image((uint64_t)(uintptr_t)presents[k].image);
                vkDestroyImage(device, presents[k].image, NULL);
                vkFreeMemory(device, presents[k].memory, NULL);
            }
        }
        presents[k].image = next_image;
        presents[k].memory = next_memory;
        presents[k].bytes = need.size;
        presents[k].width = display->raster.width;
        presents[k].height = display->raster.height;
        presents[k].used = 0;
    }
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageMemoryBarrier to_copy = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = presents[k].used ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = presents[k].image, .subresourceRange = range};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to_copy);
    const VkImageCopy copy = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .extent = {display->raster.width, display->raster.height, 1}};
    vkCmdCopyImage(cmd, display->image.image, VK_IMAGE_LAYOUT_GENERAL, presents[k].image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    const VkImageMemoryBarrier to_read = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = presents[k].image, .subresourceRange = range};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &to_read);
    presents[k].used = 1;
    present_pending = (int)k;
    present_pending_address = display->address;
    present_pending_image = presents[k].image;
    present_pending_width = presents[k].width;
    present_pending_height = presents[k].height;
}
/* After the frame's submit: the presenter may use the image from now on. */
static void present_publish(void) {
    if (present_pending < 0) return;
    pthread_mutex_lock(&present_mutex);
    uint32_t slot = shown_count;
    for (uint32_t i = 0; i < shown_count; ++i)
        if (shown[i].address == present_pending_address) { slot = i; break; }
    if (slot == shown_count) {
        if (shown_count < SHOWN_MAX) {
            ++shown_count;
        } else {
            /* Evict the least recently published display address instead of dropping new ones. */
            slot = 0;
            for (uint32_t i = 1; i < SHOWN_MAX; ++i)
                if (shown[i].seq < shown[slot].seq) slot = i;
        }
    }
    shown[slot].address = present_pending_address;
    shown[slot].image = present_pending_image;
    shown[slot].width = present_pending_width;
    shown[slot].height = present_pending_height;
    shown[slot].seq = ++shown_seq;
    pthread_mutex_unlock(&present_mutex);
    present_pending = -1;
}
int native_present_image(uint64_t address, void **image, uint32_t *width, uint32_t *height) {
    int found = 0;
    pthread_mutex_lock(&present_mutex);
    for (uint32_t i = 0; i < shown_count; ++i)
        if (shown[i].address == address) {
            *image = (void *)shown[i].image;
            *width = shown[i].width;
            *height = shown[i].height;
            found = 1;
            break;
        }
    pthread_mutex_unlock(&present_mutex);
    return found;
}

/* ---- Frames ---- */
static void begin_commands(VkCommandBuffer c) {
    CHECK(vkResetCommandBuffer(c, 0));
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(c, &begin));
}
/* Work outside the frames (start-up, image dumps): submitted and waited for. */
static void once_begin(void) { begin_commands(once_cmd); }
static void once_end(void) {
    CHECK(vkEndCommandBuffer(once_cmd));
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &once_cmd};
    queue_submit(&submit, once_fence);
    WAIT_FENCE(once_fence);
    CHECK(vkResetFences(device, 1, &once_fence));
}
static void shot(const Target *target) {
    const char *dir = getenv("VW_NATIVE_DUMP_DIR");
    char path[4096];
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
    const VkDeviceSize size = (VkDeviceSize)target->raster.width * target->raster.height * 4;
    buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buffer, &memory, &mapped);
    once_begin();
    const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {target->raster.width, target->raster.height, 1}};
    vkCmdCopyImageToBuffer(once_cmd, target->image.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    once_end();
    snprintf(path, sizeof(path), "%s/native_shot_%06" PRIu64 "_%" PRIx64 ".png", dir && *dir ? dir : ".", frame_number,
             target->address);
    if (getenv("VW_NATIVE_SHOT_ALPHA"))   /* debugging aid: the image's alpha as grey */
        for (size_t i = 0; i < (size_t)target->raster.width * target->raster.height; ++i)
            mapped[i * 4] = mapped[i * 4 + 1] = mapped[i * 4 + 2] = mapped[i * 4 + 3];
    png_write(path, mapped, target->raster.width, target->raster.height, 0);
    printf("Native: %ux%u image written to %s\n", target->raster.width, target->raster.height, path);
    fflush(stdout);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
}

/* Replay and target reads both use the device state (cmd, once_cmd): one at a time. */
static pthread_mutex_t render_mutex = PTHREAD_MUTEX_INITIALIZER;
static void render_frame(NativeList *lists);
void native_render_frame(NativeList *lists) {
    pthread_mutex_lock(&render_mutex);
    render_frame(lists);
    pthread_mutex_unlock(&render_mutex);
}

int native_target_read(uint64_t address, void *out, uint32_t left, uint32_t top, uint32_t right,
                       uint32_t bottom, uint32_t pitch) {
    /* The game reads in bands: one copy of the image per target and frame serves them all. */
    static VkBuffer buffer;
    static VkDeviceMemory memory;
    static uint8_t *mapped;
    static VkDeviceSize capacity;
    static uint64_t read_address = ~0ull, read_frame = ~0ull;
    pthread_mutex_lock(&render_mutex);
    const Target *t = target_of(address);
    if (!t || t->address != address || left >= right || top >= bottom || right > t->width || bottom > t->height ||
        pitch < right - left) {
        pthread_mutex_unlock(&render_mutex);
        return 0;
    }
    if (read_address != address || read_frame != frame_number) {
        const VkDeviceSize size = (VkDeviceSize)t->raster.width * t->raster.height * 4;
        if (size > capacity) {
            if (buffer) { vkDestroyBuffer(device, buffer, NULL); vkFreeMemory(device, memory, NULL); }
            buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buffer, &memory, &mapped);
            capacity = size;
        }
        once_begin();
        barrier_cmd(once_cmd);   /* after the frames already submitted on this queue */
        const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                        .imageExtent = {t->raster.width, t->raster.height, 1}};
        vkCmdCopyImageToBuffer(once_cmd, t->image.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
        once_end();
        read_address = address, read_frame = frame_number;
        static int told;
        if (!told++) printf("Native: the game reads render target %" PRIx64 " (%ux%u) back\n", address, t->width, t->height);
    }
    /* comp_swap: 0 RGBA, 1 BGRA, 2 ABGR, 3 ARGB (memory byte order of the shader's r, g, b, a). */
    static const uint8_t order[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {3, 0, 1, 2}};
    const uint8_t *o = order[t->swap & 3];
    for (uint32_t y = top; y < bottom; ++y) {
        const uint32_t row = y * t->raster.height / t->height;
        const uint8_t *pixels = mapped + (size_t)row * t->raster.width * 4;
        uint8_t *dst = (uint8_t *)out + (size_t)(y - top) * pitch * 4;
        for (uint32_t x = 0; x < right - left; ++x, dst += 4) {
            const uint8_t *src = pixels + 4 * ((x + left) * t->raster.width / t->width);
            dst[0] = src[o[0]]; dst[1] = src[o[1]]; dst[2] = src[o[2]]; dst[3] = src[o[3]];
        }
    }
    pthread_mutex_unlock(&render_mutex);
    return 1;
}

static void render_frame(NativeList *lists) {
    ++frame_number;
#ifdef __ANDROID__
    if (frame_number == 1) printf("Native: Vulkan screen raster %up\n", raster_height);
#endif
    if (__atomic_load_n(&pipeline_cache_dirty, __ATOMIC_RELAXED) && frame_number % 300 == 0) pipeline_cache_save();
    /* Wait until the GPU is done with this frame slot's previous use, then reuse it. */
    frame = &frames[frame_number % FRAMES];
    const uint64_t wait_start = clock_ns();
    WAIT_FENCE(frame->fence);
    if (frame_number > FRAMES && frame_number - FRAMES > completed_frame)
        completed_frame = frame_number - FRAMES;
    const uint64_t replay_start = clock_ns();
    wait_ns += replay_start - wait_start;
    CHECK(vkResetFences(device, 1, &frame->fence));
    targets_collect(frame);
    staging_collect(frame);
    if (MOBILE_MEMORY) trim_mobile_cache(frame);
    upload_ring_reset(frame);
    /* Offset 0 of the constants (zeros) is what a shader reads when the game bound nothing. */
    vertex_ring.used = index_ring.used = 0;
    frame->constants_chunk = &constants_ring;
    frame->vertex_chunk = &vertex_ring;
    frame->index_chunk = &index_ring;
    constants_ring.used = CONSTANT_RANGE;
    cmd = frame->cmd;
    begin_commands(cmd);
    /* Earlier frames' writes come before this frame's reads and writes. */
    barrier();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &bindless_set, 0, NULL);
    const Push push = {frame->records.address};
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdBindIndexBuffer(cmd, index_ring.buffer, 0, VK_INDEX_TYPE_UINT32);
    frame->record_count = 0;
    if (frame_number == 1) { const char *e = getenv("VW_NATIVE_WATCH"); watch_address = e ? strtoull(e, NULL, 16) : 0; }
    textures_check();
    memset(&state, 0, sizeof(state));
    emitted.valid = 0;
    emitted.map_valid = 0;
    emitted.index_buffer = index_ring.buffer;
    batch_count = 0;
    for (NativeList *list = lists; list; list = list->next) replay(list);
    end_rendering();
    flush_fill();
    present_copy(state.display);
    CHECK(vkEndCommandBuffer(cmd));
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    queue_submit(&submit, frame->fence);
    present_publish();
    replay_ns += clock_ns() - replay_start;
    /* VW_NATIVE_SLOW_LOG=<ms>: say what a frame that took longer than that spent its time on. */
    static double slow_ms = -1;
    if (slow_ms < 0) { const char *e = getenv("VW_NATIVE_SLOW_LOG"); slow_ms = e ? atof(e) : 0; }
    if (slow_ms > 0) {
        static uint64_t last_textures, last_targets;
        static uint32_t last_pipelines;
        const double ms = (double)(clock_ns() - wait_start) / 1e6;
        if (ms > slow_ms)
            printf("Native: slow frame %" PRIu64 ": %.1f ms (GPU wait %.1f, staging alloc %.1f, detile %.1f), new: %" PRIu64 " textures (%.1f MiB), %" PRIu64 " targets, %u pipelines\n",
                   frame_number, ms, (double)(replay_start - wait_start) / 1e6, slow_alloc_ns / 1e6, slow_copy_ns / 1e6, textures_created - last_textures,
                   (double)slow_upload_bytes / (1 << 20), targets_created - last_targets, pipeline_count - last_pipelines);
        last_textures = textures_created, last_targets = targets_created, last_pipelines = pipeline_count;
        slow_upload_bytes = slow_alloc_ns = slow_copy_ns = 0;
    }
    const char *dir = getenv("VW_NATIVE_DUMP_DIR");
    if (report && dir && *dir && reports < 32) {
        char path[4096];
        snprintf(path, sizeof(path), "%s/report_%06" PRIu64 ".txt", dir, frame_number);
        native_dump_frame(lists, path);
        printf("Native: the frame behind the lines above is %s\n", path);
        ++reports;
    }
    report = 0;
    const char *trigger = getenv("VW_NATIVE_SHOT_TRIGGER");
    if (trigger && *trigger) {
        FILE *f = fopen(trigger, "r");
        if (f) {
            fclose(f);
            remove(trigger);
            const char *which = getenv("VW_NATIVE_SHOT_TARGET");
            const Target *target = which && *which ? target_of(strtoull(which, NULL, 16)) : state.display;
            if (target) { WAIT_FENCE(frame->fence); shot(target); }
            else printf("Native: no image to write (frame %" PRIu64 ")\n", frame_number);
            fflush(stdout);
        }
    }
    if (frame_number % 600 == 0) {
        printf("Native: renderer drew %.0f and skipped %.0f draws per frame (", drawn_draws / 600.0, skipped_draws / 600.0);
        for (int i = 0; i < SKIP_COUNT; ++i)
            if (skips[i]) printf("%s %.1f, ", skip_names[i], skips[i] / 600.0);
        printf("); %u targets, %u textures (%" PRIu64 " reloaded, %" PRIu64 " replaced), %u pipelines; replay %.3f ms, GPU wait %.3f ms per frame\n",
               target_count, texture_count, texture_reloads, texture_evictions, pipeline_count, replay_ns / 600e6, wait_ns / 600e6);
        replay_ns = wait_ns = texture_reloads = texture_evictions = 0;
        /* VW_NATIVE_PEEK=<hex address>: how much of the 256 KiB there is non-zero (debugging aid). */
        const char *peek = getenv("VW_NATIVE_PEEK");
        if (peek) {
            const uint8_t *m = (const uint8_t *)(uintptr_t)strtoull(peek, NULL, 16);
            size_t nonzero = 0;
            for (size_t i = 0; i < 256 * 1024; ++i) nonzero += m[i] != 0;
            printf("Native: memory at %s: %zu of 262144 bytes non-zero, first words %08x %08x %08x %08x\n", peek, nonzero,
                   ((const uint32_t *)m)[0], ((const uint32_t *)m)[1], ((const uint32_t *)m)[4096], ((const uint32_t *)m)[30000]);
        }
        memset(skips, 0, sizeof(skips));
        fflush(stdout);
        drawn_draws = skipped_draws = 0;
    }
    while (lists) { NativeList *next = lists->next; native_list_free(lists); lists = next; }
}

static int render_init(uint32_t family);
int native_render_init(void) {
    if (!shaders_prepare()) return 0;
    uint32_t family;
    void *handles[4];
    if (!vwgpu_vulkan_handles(&handles[0], &handles[1], &handles[2], &handles[3], &family)) return 0;
    instance = (VkInstance)handles[0]; physical = (VkPhysicalDevice)handles[1];
    device = (VkDevice)handles[2]; queue = (VkQueue)handles[3];
    if (!features_present(physical)) return 0;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    return render_init(family);
}
static int render_init(uint32_t family) {
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(device, &fence_info, NULL, &once_fence));
    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    CHECK(vkCreateCommandPool(device, &pool_info, NULL, &pool));
    VkCommandBuffer buffers[FRAMES + 1];
    const VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = FRAMES + 1};
    CHECK(vkAllocateCommandBuffers(device, &cmd_info, buffers));
    once_cmd = buffers[FRAMES];
    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding bindless[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, bindless_image_limit, both, NULL},
                                                      {1, VK_DESCRIPTOR_TYPE_SAMPLER, bindless_sampler_limit, both, NULL}};
    const VkDescriptorBindingFlags bindless_flags[2] = {
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT};
    const VkDescriptorSetLayoutBindingFlagsCreateInfo flags_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = 2,
        .pBindingFlags = bindless_flags};
    const VkDescriptorSetLayoutCreateInfo bindless_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = &flags_info, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount = 2, .pBindings = bindless};
    CHECK(vkCreateDescriptorSetLayout(device, &bindless_info, NULL, &bindless_layout));
    _Static_assert(sizeof(Push) == 8 && offsetof(MapPush, lut) == 12 &&
                   offsetof(MapPush, lookup) == 16 && offsetof(MapPush, fog) == 24 &&
                   offsetof(MapPush, scale) == 40 && sizeof(MapPush) == 56,
                   "map_sprite.frag push constant layout");
    const VkPushConstantRange push_range = {both, 0, sizeof(Push) + (MOBILE_MEMORY ? sizeof(MapPush) : 0)};
    const VkPipelineLayoutCreateInfo pipeline_layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &bindless_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push_range};
    CHECK(vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout));
    const VkDescriptorPoolSize bindless_sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, bindless_image_limit},
                                                    {VK_DESCRIPTOR_TYPE_SAMPLER, bindless_sampler_limit}};
    const VkDescriptorPoolCreateInfo bindless_pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, .maxSets = 1, .poolSizeCount = 2,
        .pPoolSizes = bindless_sizes};
    CHECK(vkCreateDescriptorPool(device, &bindless_pool_info, NULL, &bindless_pool));
    const VkDescriptorSetAllocateInfo bindless_allocate = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = bindless_pool, .descriptorSetCount = 1, .pSetLayouts = &bindless_layout};
    CHECK(vkAllocateDescriptorSets(device, &bindless_allocate, &bindless_set));
    for (int i = 0; i < FRAMES; ++i) {
        Frame *f = &frames[i];
        f->cmd = buffers[i];
        const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        CHECK(vkCreateFence(device, &fence_info, NULL, &f->fence));
        ring_create(&f->constants, CONSTANT_START, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->vertex, VERTEX_START, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->records, MAX_RECORDS * sizeof(Record), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->indirect, MAX_RECORDS * sizeof(VkDrawIndexedIndirectCommand), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        ring_create(&f->index, INDEX_START, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        memset(f->constants.mapped, 0, CONSTANT_RANGE);
        upload_ring_reset(f);
    }
    frame = &frames[0];
    const VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    CHECK(vkCreateSampler(device, &sampler_info, NULL, &dummy_sampler));
    samplers[0].sampler = dummy_sampler;
    samplers[0].key[0] = samplers[0].key[1] = ~0u;
    sampler_register(dummy_sampler, 0);
    sampler_count = 1;
    dummy_texture = image_create(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, NULL);
    once_begin();
    to_general_cmd(once_cmd, dummy_texture.image, VK_IMAGE_LAYOUT_UNDEFINED);
    const VkClearColorValue white = {{1, 1, 1, 1}};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(once_cmd, dummy_texture.image, VK_IMAGE_LAYOUT_GENERAL, &white, 1, &range);
    once_end();
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    pipeline_cache_open(&properties);
    pipeline_warm_start();
    printf("Native: renderer on %s\n", properties.deviceName);
    return 1;
}
