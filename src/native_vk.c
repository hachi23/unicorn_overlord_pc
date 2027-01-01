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
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif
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
#include "../gpu/fence_wait.h"
#include "native_abi.h"
#include "native_gfx.h"
#include "native_gnm.h"
#include "native_shader.h"
#include "runtime.h"

/* A game shader converted for this renderer: <shader dir>/<hash>.spv, written from the player's
 * own executable by the translator (src/native_shader_spirv.c). Loaded on first use. */
typedef struct { uint32_t hash; int vertex; VkShaderModule module; } NativeProgram;
enum { MAX_PROGRAMS = 4096 };
static NativeProgram programs[MAX_PROGRAMS];
static uint32_t program_count;
static char shader_dir[1024];
/* Bumped when the converter's output changes: old conversions are then redone. */
#define CONVERTER_VERSION 6   /* Reuse sampled images within each block and omit unused SCC votes. */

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

enum { MAX_TARGETS = 1024, MAX_TEXTURES = 2048, MAX_PIPELINES = 4096, MAX_SAMPLERS = 64,
       LOCATIONS = 16, CONSTANT_RANGE = 4096, GAME_SLOTS = NATIVE_GAME_SLOTS, TEXTURE_SLOTS = NATIVE_TEXTURE_SLOTS,
       FRAMES = 2, MAX_IMAGES = MAX_TARGETS + MAX_TEXTURES + 16, OVERFLOW_COOLDOWN_FRAMES = 120 };
static int has_mirror_clamp_to_edge = 1;
static int has_dual_src_blend = 1;
static uint32_t max_image_dim = 16384;
static uint32_t max_draw_indirect = 0;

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
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const struct { int present; const char *name; } needed[] = {
        {p.properties.apiVersion >= VK_API_VERSION_1_3, "Vulkan 1.3"},
        {f.features.shaderInt64, "shaderInt64"},
        {f.features.multiDrawIndirect, "multiDrawIndirect"},
        {f.features.drawIndirectFirstInstance, "drawIndirectFirstInstance"},
        {f.features.shaderSampledImageArrayDynamicIndexing, "shaderSampledImageArrayDynamicIndexing"},
        {f.features.textureCompressionBC, "textureCompressionBC"},
        {f12.bufferDeviceAddress, "bufferDeviceAddress"},
        {f12.runtimeDescriptorArray, "runtimeDescriptorArray"},
        {f12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing"},
        {f12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound"},
        {f12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind"},
        {f12.descriptorBindingUpdateUnusedWhilePending, "descriptorBindingUpdateUnusedWhilePending"},
        {p12.maxPerStageDescriptorUpdateAfterBindSampledImages >= MAX_IMAGES, "update-after-bind sampled image limit"},
        {p12.maxPerStageDescriptorUpdateAfterBindSamplers >= MAX_SAMPLERS, "update-after-bind sampler limit"},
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
static uint64_t submitted_frame, completed_frame;
enum { FLIGHT_FRAMES = 8 };
typedef struct {
    uint64_t frame_id;
    uint32_t draws, passes, batch_breaks;
    uint64_t target_addr;
    uint32_t target_w, target_h;
    uint32_t last_vs, last_ps;
} FlightEntry;
static pthread_mutex_t flight_mutex = PTHREAD_MUTEX_INITIALIZER;
static FlightEntry flight_ring[FLIGHT_FRAMES];
static uint32_t flight_count;
static FlightEntry current_flight;

static void flight_record(const FlightEntry *entry) {
    pthread_mutex_lock(&flight_mutex);
    flight_ring[flight_count % FLIGHT_FRAMES] = *entry;
    ++flight_count;
    pthread_mutex_unlock(&flight_mutex);
}

static void flight_dump_on_timeout(void *unused) {
    (void)unused;
    FlightEntry copy[FLIGHT_FRAMES];
    uint32_t count;
    pthread_mutex_lock(&flight_mutex);
    count = flight_count;
    memcpy(copy, flight_ring, sizeof(copy));
    pthread_mutex_unlock(&flight_mutex);
    const uint32_t n = count < FLIGHT_FRAMES ? count : FLIGHT_FRAMES;
    if (!n) return;
    fprintf(stderr, "GPU flight recorder: last %u submitted frame(s):\n", n);
    const uint32_t first = count - n;
    for (uint32_t i = 0; i < n; ++i) {
        const FlightEntry *e = &copy[(first + i) % FLIGHT_FRAMES];
        fprintf(stderr, "  frame=%llu draws=%u passes=%u breaks=%u target=0x%llx (%ux%u) last_shaders=%08x/%08x\n",
                (unsigned long long)e->frame_id, e->draws, e->passes, e->batch_breaks,
                (unsigned long long)e->target_addr, e->target_w, e->target_h, e->last_vs, e->last_ps);
    }
    fflush(stderr);
}

static void wait_fence(VkDevice dev, const VkFence *fence, int slot, const char *file, int line) {
    const VwFenceContext context = {submitted_frame, completed_frame, slot, flight_dump_on_timeout, NULL};
    const VkResult result = vw_wait_fence_context(dev, fence, file, line, &context);
    if (result != VK_SUCCESS) vk_failed(result, "vkWaitForFences", file, line);
}
#define WAIT_FENCE(fence, slot) wait_fence(device, &(fence), slot, __FILE__, __LINE__)
#define CHECK(call) do { VkResult check_ = (call); if (check_ != VK_SUCCESS) vk_failed(check_, #call, __FILE__, __LINE__); } while (0)

/* index: the image's place in the bindless texture array (set 1, binding 0). */
typedef struct { VkImage image; VkDeviceMemory memory; VkImageView view; uint32_t index; VkDeviceSize bytes; } Image;
typedef struct Ring {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
    VkDeviceSize size, used;
    VkDeviceAddress address;
    uint64_t last_used_frame;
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
    uint64_t used;
    uint32_t clear_color;
    int clear_only;
    struct Target *next;
} Target;
/* source: the descriptor it was made from; span: the bytes of game memory it reads; hash: of
 * that memory when last uploaded (the game reuses memory for new content, see textures_check);
 * used: the last frame that drew with it or uploaded into it (see texture_evict). */
typedef struct {
    uint64_t address; uint32_t width, height, format, number, tiling; uint8_t swizzle[4]; Image image;
    GnmTexture source; size_t span; uint64_t hash, resume_hash, used;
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
/* Vulkan cache data is local to a device/driver. The v1 file is a driver blob
 * followed by a checksum for detecting interrupted or damaged writes. */
static VkPipelineCache pipeline_cache;
static int pipeline_cache_dirty, pipeline_safe_mode;
static char pipeline_path[1200];
static uint64_t memory_hash(const uint8_t *p, size_t n);
enum { MAX_CACHE_BYTES = 256 * 1024 * 1024 };

static void pipeline_cache_path(const VkPhysicalDeviceProperties *gpu, int blur) {
    char uuid[2*VK_UUID_SIZE + 1];
    for (unsigned i = 0; i < VK_UUID_SIZE; ++i)
        snprintf(uuid + 2*i, 3, "%02x", (unsigned)gpu->pipelineCacheUUID[i]);
    snprintf(pipeline_path, sizeof(pipeline_path), "%s/pipelines-v1-%08x-%08x-%08x-%s-c%d-b%d.bin",
             shader_dir, gpu->vendorID, gpu->deviceID, gpu->driverVersion, uuid, CONVERTER_VERSION, !!blur);
}

static int cache_matches(const void *data, size_t bytes, const VkPhysicalDeviceProperties *gpu) {
    VkPipelineCacheHeaderVersionOne header;
    if (bytes < sizeof(header) || bytes > MAX_CACHE_BYTES) return 0;
    memcpy(&header, data, sizeof(header));
    return header.headerSize == sizeof(header) && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header.vendorID == gpu->vendorID && header.deviceID == gpu->deviceID &&
           !memcmp(header.pipelineCacheUUID, gpu->pipelineCacheUUID, VK_UUID_SIZE);
}

static void *pipeline_cache_read(FILE *f, const VkPhysicalDeviceProperties *gpu, size_t *bytes) {
    *bytes = 0;
    if (fseek(f, 0, SEEK_END)) return NULL;
    const long length = ftell(f);
    if (length < (long)(sizeof(VkPipelineCacheHeaderVersionOne) + sizeof(uint64_t)) ||
        length > (long)(MAX_CACHE_BYTES + sizeof(uint64_t)) || fseek(f, 0, SEEK_SET)) return NULL;
    const size_t size = (size_t)length - sizeof(uint64_t);
    uint64_t checksum;
    void *data = malloc(size);
    if (!data || fread(data, 1, size, f) != size || fread(&checksum, sizeof(checksum), 1, f) != 1 ||
        !cache_matches(data, size, gpu) || memory_hash(data, size) != checksum) {
        free(data);
        return NULL;
    }
    *bytes = size;
    return data;
}

static void pipeline_cache_open(const VkPhysicalDeviceProperties *gpu, int blur) {
    pipeline_cache_path(gpu, blur);
    const char *safe = getenv("VW_SAFE_MODE");
    const char *safe_rt = getenv("VW_SAFE_RUNTIME");
    pipeline_safe_mode = (safe && !strcmp(safe, "1")) || (safe_rt && !strcmp(safe_rt, "1"));
    void *data = NULL;
    size_t bytes = 0;
    FILE *f = pipeline_safe_mode ? NULL : fopen(pipeline_path, "rb");
    if (f) {
        data = pipeline_cache_read(f, gpu, &bytes);
        fclose(f);
        if (!data) printf("Native: invalid pipeline cache ignored, rebuilding\n");
    }
    printf("Native: pipeline cache %s (%zu bytes)\n", pipeline_safe_mode ? "bypassed" :
           data ? "loaded" : "cold", bytes);
    const VkPipelineCacheCreateInfo info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = (size_t)bytes, .pInitialData = bytes ? data : NULL};
    if (vkCreatePipelineCache(device, &info, NULL, &pipeline_cache) != VK_SUCCESS) {
        printf("Native: pipeline cache rejected by driver, retrying empty\n");
        const VkPipelineCacheCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        CHECK(vkCreatePipelineCache(device, &empty, NULL, &pipeline_cache));
    }
    free(data);
}
static void pipeline_cache_save(void) {
    /* Clear dirty before querying so a concurrent warm-up thread finishing mid-save is not lost. */
    __atomic_store_n(&pipeline_cache_dirty, 0, __ATOMIC_RELAXED);
    if (pipeline_safe_mode) return;
    int saved = 0;
    for (int attempt = 0; attempt < 2 && !saved; ++attempt) {
        size_t bytes = 0;
        if (vkGetPipelineCacheData(device, pipeline_cache, &bytes, NULL) != VK_SUCCESS || !bytes || bytes > MAX_CACHE_BYTES) break;
        void *data = malloc(bytes);
        if (!data) break;
        const VkResult r = vkGetPipelineCacheData(device, pipeline_cache, &bytes, data);
        if (r == VK_SUCCESS) {
            char temp[1240];
#ifdef _WIN32
            const unsigned long pid = GetCurrentProcessId();
#else
            const unsigned long pid = (unsigned long)getpid();
#endif
            snprintf(temp, sizeof(temp), "%s.%lu.tmp", pipeline_path, pid);
            FILE *f = fopen(temp, "wb");
            if (f) {
                const uint64_t checksum = memory_hash(data, bytes);
                const int ok = fwrite(data, 1, bytes, f) == bytes && fwrite(&checksum, sizeof(checksum), 1, f) == 1;
                if (fclose(f) == 0 && ok) {
#ifdef _WIN32
                    saved = MoveFileExA(temp, pipeline_path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
                    saved = rename(temp, pipeline_path) == 0;
#endif
                }
                if (!saved) remove(temp);
            }
            free(data);
            break;
        }
        free(data);
        if (r != VK_INCOMPLETE) break;
    }
    if (!saved) __atomic_store_n(&pipeline_cache_dirty, 1, __ATOMIC_RELAXED);
}
static pthread_mutex_t cache_save_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cache_save_cond = PTHREAD_COND_INITIALIZER;
static pthread_t cache_save_thread;
static int cache_save_running, cache_save_stop_flag;
static uint64_t cache_save_requested, cache_save_completed;

static void *cache_save_worker(void *unused) {
    (void)unused;
    for (;;) {
        uint64_t target;
        pthread_mutex_lock(&cache_save_mutex);
        while (!cache_save_stop_flag && cache_save_completed >= cache_save_requested)
            pthread_cond_wait(&cache_save_cond, &cache_save_mutex);
        if (cache_save_stop_flag && cache_save_completed >= cache_save_requested) {
            pthread_mutex_unlock(&cache_save_mutex);
            break;
        }
        target = cache_save_requested;
        pthread_mutex_unlock(&cache_save_mutex);
        pipeline_cache_save();
        pthread_mutex_lock(&cache_save_mutex);
        cache_save_completed = target;
        pthread_mutex_unlock(&cache_save_mutex);
    }
    return NULL;
}

static void cache_save_start(void) {
    pthread_mutex_lock(&cache_save_mutex);
    if (!cache_save_running && !pipeline_safe_mode) {
        cache_save_stop_flag = 0;
        cache_save_requested = cache_save_completed = 0;
        if (pthread_create(&cache_save_thread, NULL, cache_save_worker, NULL) == 0)
            cache_save_running = 1;
    }
    pthread_mutex_unlock(&cache_save_mutex);
}

static void cache_save_request(void) {
    if (pipeline_safe_mode) return;
    pthread_mutex_lock(&cache_save_mutex);
    if (cache_save_stop_flag) {
        pthread_mutex_unlock(&cache_save_mutex);
        return;
    }
    if (cache_save_running) {
        ++cache_save_requested;
        pthread_cond_signal(&cache_save_cond);
        pthread_mutex_unlock(&cache_save_mutex);
        return;
    }
    pthread_mutex_unlock(&cache_save_mutex);
    pipeline_cache_save();
}

static void cache_save_stop(void) {
    pthread_t to_join;
    int join = 0;
    pthread_mutex_lock(&cache_save_mutex);
    if (cache_save_running) {
        if (__atomic_load_n(&pipeline_cache_dirty, __ATOMIC_RELAXED) && !pipeline_safe_mode)
            ++cache_save_requested;
        cache_save_stop_flag = 1;
        pthread_cond_signal(&cache_save_cond);
        to_join = cache_save_thread;
        cache_save_running = 0;
        join = 1;
    }
    pthread_mutex_unlock(&cache_save_mutex);
    if (join) pthread_join(to_join, NULL);
}
/* A pipeline by what it is made of (shader hashes, the game's blend word and write mask, the
 * Vulkan topology). Every one the renderer makes is appended to <shader dir>/pipelines.txt; at
 * start, those and the port's list (native_pipelines.h, from playthroughs) are compiled into the
 * driver cache on a thread while the logos run, so a scene's first draws do not stutter. */
typedef struct { uint32_t vs, ps, blend, mask, topology; } PipelineKey;
static int pipeline_key_eq(PipelineKey a, PipelineKey b) {
    return a.vs == b.vs && a.ps == b.ps && a.blend == b.blend && a.mask == b.mask && a.topology == b.topology;
}
static void pipeline_key_seen(PipelineKey key);
/* Mutex/condvar-protected recipe registry shared by warm-up and render threads.
 * Single compilation owner per recipe prevents duplicate compiles on first-use misses. */
enum { WARM_HANDLES = 2048 };
enum { WARM_EMPTY = 0, WARM_QUEUED = 1, WARM_COMPILING = 2, WARM_READY = 3, WARM_FAILED = 4 };
static pthread_mutex_t warm_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t warm_cond = PTHREAD_COND_INITIALIZER;
static pthread_t warm_thread;
static int warm_thread_running, warm_stop_flag;
static struct { PipelineKey key; VkPipeline handle; int state; uint32_t waiters; } warmed[WARM_HANDLES];
static uint32_t warmed_count;

static int warm_find_locked(PipelineKey key) {
    for (uint32_t i = 0; i < warmed_count; ++i)
        if (pipeline_key_eq(warmed[i].key, key)) return (int)i;
    return -1;
}

static void publish_pipeline(PipelineKey key, VkPipeline handle) {
    pthread_mutex_lock(&warm_mutex);
    int idx = warm_find_locked(key);
    if (idx >= 0) {
        if (warmed[idx].state == WARM_READY && warmed[idx].handle && warmed[idx].handle != handle) {
            pthread_mutex_unlock(&warm_mutex);
            vkDestroyPipeline(device, handle, NULL);
            return;
        }
        warmed[idx].handle = handle;
        warmed[idx].state = handle ? WARM_READY : WARM_FAILED;
        pthread_cond_broadcast(&warm_cond);
        pthread_mutex_unlock(&warm_mutex);
        return;
    }
    if (warmed_count == WARM_HANDLES) {
        pthread_mutex_unlock(&warm_mutex);
        if (handle) vkDestroyPipeline(device, handle, NULL);
        return;
    }
    warmed[warmed_count].key = key;
    warmed[warmed_count].handle = handle;
    warmed[warmed_count].state = handle ? WARM_READY : WARM_FAILED;
    ++warmed_count;
    pthread_cond_broadcast(&warm_cond);
    pthread_mutex_unlock(&warm_mutex);
}

static VkPipeline warmed_pipeline(PipelineKey key) {
    pthread_mutex_lock(&warm_mutex);
    int idx = warm_find_locked(key);
    if (idx < 0) {
        pthread_mutex_unlock(&warm_mutex);
        return VK_NULL_HANDLE;
    }
    if (warmed[idx].state == WARM_QUEUED) {
        /* Render thread steals ownership so warm-up worker skips it. */
        warmed[idx].state = WARM_FAILED;
        pthread_mutex_unlock(&warm_mutex);
        return VK_NULL_HANDLE;
    }
    if (warmed[idx].state == WARM_COMPILING) {
        ++warmed[idx].waiters;
        while (warmed[idx].state == WARM_COMPILING)
            pthread_cond_wait(&warm_cond, &warm_mutex);
        --warmed[idx].waiters;
    }
    VkPipeline result = warmed[idx].state == WARM_READY ? warmed[idx].handle : VK_NULL_HANDLE;
    pthread_mutex_unlock(&warm_mutex);
    return result;
}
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
    /* Texture uploads: fixed base ring kept between frames so pages fault in once;
     * bursts spill into fence-owned overflow chunks reclaimed after cooldown. */
    Ring upload;
    Ring *upload_chunk;
    uint32_t record_count, retired_present_count;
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
static VkDeviceSize texture_bytes, target_bytes, ring_bytes, ring_peak_bytes;
static uint32_t overflow_chunk_count;
static VkDeviceSize peak_texture_bytes, peak_target_bytes;
static int low_memory_mode;
static VkDeviceSize texture_soft_budget;
static uint64_t texture_trim_backoff_until, texture_trim_created_mark;
static Image dummy_texture;
static VkSampler dummy_sampler;     /* sampler index 0 */
static uint64_t frame_number, skipped_draws, drawn_draws, replay_ns, wait_ns, texture_reloads, texture_evictions;
/* Set when this frame logged something new: the frame is then dumped as text (up to 32 times). */
static int report, reports;
static uint64_t clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
/* Why draws were skipped, for the statistics line. */
enum { SKIP_NO_TARGET, SKIP_MASK, SKIP_EMPTY, SKIP_SHADER, SKIP_FORMAT, SKIP_PRIM, SKIP_SCISSOR, SKIP_COUNT };
static const char *const skip_names[SKIP_COUNT] = {"no target", "mask 0", "empty", "shader", "input format", "primitive", "scissor"};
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
/* Host-written streaming/staging rings: avoid DEVICE_LOCAL|HOST_VISIBLE (256 MiB BAR on non-ReBAR
 * AMD/NVIDIA GPUs) so 300+ MiB of host rings land in system RAM instead of exhausting the BAR. */
static uint32_t memory_type_host(uint32_t bits) {
    const VkMemoryPropertyFlags hc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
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
        else if (image_count == MAX_IMAGES) { fprintf(stderr, "Native: more than %d images\n", MAX_IMAGES); abort(); }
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
static int detect_low_memory_mode(void) {
    const char *env = getenv("VW_LOW_MEMORY");
    return env && *env && atoi(env) != 0;
}
static void ring_create(Ring *ring, VkDeviceSize size, VkBufferUsageFlags usage) {
    ring->size = size;
    ring->used = 0;
    ring->last_used_frame = frame_number;
    buffer_create(size, usage, &ring->buffer, &ring->memory, &ring->mapped);
    ring_bytes += size;
    if (ring_bytes > ring_peak_bytes) ring_peak_bytes = ring_bytes;
    ring->address = 0;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        const VkBufferDeviceAddressInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = ring->buffer};
        ring->address = vkGetBufferDeviceAddress(device, &info);
    }
}
static VkDeviceSize ring_reclaim_overflow(Ring *head, uint64_t cooldown) {
    VkDeviceSize freed_bytes = 0;
    Ring **pp = &head->next;
    while (*pp) {
        Ring *c = *pp;
        const int idle = !cooldown || (frame_number > c->last_used_frame && frame_number - c->last_used_frame >= cooldown);
        if (idle) {
            *pp = c->next;
            if (c->buffer) {
                vkDestroyBuffer(device, c->buffer, NULL);
                vkFreeMemory(device, c->memory, NULL);
                freed_bytes += c->size;
                if (ring_bytes >= c->size) ring_bytes -= c->size;
                if (overflow_chunk_count) --overflow_chunk_count;
            }
            free(c);
        } else {
            pp = &c->next;
        }
    }
    return freed_bytes;
}
static VkDeviceSize frame_reclaim_idle_chunks(Frame *f, uint64_t cooldown) {
    VkDeviceSize freed_bytes = 0;
    freed_bytes += ring_reclaim_overflow(&f->constants, cooldown);
    freed_bytes += ring_reclaim_overflow(&f->vertex, cooldown);
    freed_bytes += ring_reclaim_overflow(&f->index, cooldown);
    freed_bytes += ring_reclaim_overflow(&f->upload, cooldown);
    return freed_bytes;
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
        if (!chunk->buffer || chunk->size < bytes + slack) {
            if (chunk->buffer) {
                vkDestroyBuffer(device, chunk->buffer, NULL);
                vkFreeMemory(device, chunk->memory, NULL);
                if (ring_bytes >= chunk->size) ring_bytes -= chunk->size;
                if (overflow_chunk_count) --overflow_chunk_count;
                chunk->buffer = VK_NULL_HANDLE;
                chunk->memory = VK_NULL_HANDLE;
                chunk->size = 0;
            }
            const VkDeviceSize size = (bytes + slack + chunk_size - 1) & ~(VkDeviceSize)(chunk_size - 1);
            ring_create(chunk, size, usage);
            ++overflow_chunk_count;
        }
        chunk->used = 0;
    }
    chunk->last_used_frame = frame_number;
    return chunk;
}
static VkDeviceAddress vertex_put(const void *data, size_t bytes) {
    enum { CHUNK_SIZE = 8 << 20, SLACK = 64 };
    Ring *chunk = chunk_advance(&frame->vertex_chunk, bytes, 4, SLACK, CHUNK_SIZE,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, "vertex");
    return chunk->address + ring_put(chunk, data, bytes, 4, SLACK);
}
static VkDeviceAddress constants_put(const void *data, size_t bytes) {
    enum { CHUNK_SIZE = 4 << 20 };
    Ring *chunk = chunk_advance(&frame->constants_chunk, bytes, 256, CONSTANT_RANGE, CHUNK_SIZE,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, "constant");
    return chunk->address + ring_put(chunk, data, bytes, 256, CONSTANT_RANGE);
}
static VkDeviceSize index_reserve(size_t bytes, VkBuffer *buffer, uint8_t **mapped) {
    enum { CHUNK_SIZE = 2 << 20 };
    Ring *chunk = chunk_advance(&frame->index_chunk, bytes, 4, 0, CHUNK_SIZE, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, "index");
    const VkDeviceSize at = ring_put(chunk, NULL, 0, 4, bytes);
    chunk->used = at + bytes;
    *buffer = chunk->buffer;
    *mapped = chunk->mapped + at;
    return at;
}
static VkDeviceSize upload_reserve(size_t bytes, VkBuffer *buffer, uint8_t **mapped) {
    enum { CHUNK_SIZE = 8 << 20 };
    if (!frame->upload_chunk) frame->upload_chunk = &frame->upload;
    Ring *chunk = chunk_advance(&frame->upload_chunk, bytes, 16, 0, CHUNK_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, "upload");
    const VkDeviceSize at = (chunk->used + 15) & ~(VkDeviceSize)15;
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
    VkDeviceAddress constants[2][GAME_SLOTS]; /* vertex, pixel stage: GPU address into a constant chunk or the zero block */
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
} emitted;

/* Draws are recorded as indirect commands; consecutive ones with the same pipeline, viewport,
 * scissor and target go to the GPU as one vkCmdDrawIndexedIndirect. Anything else recorded into
 * the command buffer flushes the batch first. */
static uint32_t batch_first, batch_count;
static uint64_t indirect_draws;
/* The vertex shader looks up a separate record by gl_InstanceIndex. Adjacent
 * draws with identical indices can therefore use one instanced command.
 * Compare CPU snapshots only within an open batch. Never read back the
 * write-combined index or indirect buffers. */
static VkDrawIndexedIndirectCommand pending_draw;
static const uint8_t *pending_indices;
static uint32_t pending_prim, pending_size, pending_count;
static void finish_draw(void) {
    VkDrawIndexedIndirectCommand *commands = (VkDrawIndexedIndirectCommand *)frame->indirect.mapped;
    commands[batch_first + batch_count - 1] = pending_draw;
}
enum { BB_INDEX = 0, BB_INDIRECT, BB_PASS_END, BB_PIPELINE, BB_VIEWPORT, BB_SCISSOR, BB_COUNT };
static const char *const batch_break_names[BB_COUNT] = {
    "index_buf", "indirect_limit", "pass_end", "pipeline", "viewport", "scissor"};
static uint64_t batch_breaks[BB_COUNT], render_passes_total;
static int render_stats_log = -1;

static void flush_draws_reason(int reason) {
    if (!batch_count) return;
    finish_draw();
    indirect_draws += batch_count;
    if (reason >= 0 && reason < BB_COUNT) ++batch_breaks[reason];
    ++current_flight.batch_breaks;
    vkCmdDrawIndexedIndirect(cmd, frame->indirect.buffer, (VkDeviceSize)batch_first * sizeof(VkDrawIndexedIndirectCommand),
                             batch_count, sizeof(VkDrawIndexedIndirectCommand));
    batch_count = 0;
}
__attribute__((unused)) static void flush_draws(void) {
    flush_draws_reason(-1);
}
static void enqueue_draw(uint32_t record, uint32_t index_count, const uint8_t *index_data,
                         uint32_t ib, uint32_t n, uint32_t prim) {
    if (batch_count && pending_draw.firstInstance + pending_draw.instanceCount == record &&
        pending_prim == prim && pending_size == ib && pending_count == n &&
        !memcmp(pending_indices, index_data, (size_t)n * ib)) {
        ++pending_draw.instanceCount;
        return;
    }
    /* Indices, always 32-bit in the frame's index chunk(s): fans and quads become triangle lists. */
    VkBuffer draw_index_buffer;
    uint8_t *index_mapped;
    const VkDeviceSize index_at = index_reserve((size_t)index_count * 4, &draw_index_buffer, &index_mapped);
    uint32_t *out = (uint32_t *)index_mapped;
    const int strip = prim == GNM_PRIM_STRIP;
    const int fan = prim == GNM_PRIM_FAN, quads = prim == GNM_PRIM_QUADS;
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
    if (emitted.index_buffer != draw_index_buffer) {
        flush_draws_reason(BB_INDEX);
        vkCmdBindIndexBuffer(cmd, draw_index_buffer, 0, VK_INDEX_TYPE_UINT32);
        emitted.index_buffer = draw_index_buffer;
    }
    if (max_draw_indirect && batch_count >= max_draw_indirect) flush_draws_reason(BB_INDIRECT);
    if (batch_count) finish_draw();
    else batch_first = record;
    pending_draw = (VkDrawIndexedIndirectCommand){index_count, 1, (uint32_t)(index_at / 4), 0, record};
    pending_indices = index_data;
    pending_prim = prim;
    pending_size = ib;
    pending_count = n;
    ++batch_count;
}
static void end_rendering(void) {
    flush_draws_reason(BB_PASS_END);
    if (state.rendering) { vkCmdEndRendering(cmd); barrier(); }
    state.rendering = NULL;
}
static void begin_rendering(Target *target, const VkClearColorValue *clear) {
    target->used = frame_number;
    if (!clear) {
        target->clear_only = 0;
        if (state.rendering == target) return;
    }
    end_rendering();
    VkRenderingAttachmentInfo color = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target->image.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    if (clear) {
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.clearValue.color = *clear;
    }
    const VkRenderingInfo info = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, {target->width, target->height}}, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color};
    vkCmdBeginRendering(cmd, &info);
    state.rendering = target;
    ++render_passes_total;
    ++current_flight.passes;
    current_flight.target_addr = target->address;
    current_flight.target_w = target->width;
    current_flight.target_h = target->height;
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

/* Under pressure only the other slot can be drained. The recording slot's
 * fence has been reset and its resources must survive the upcoming submit. */
_Static_assert(FRAMES == 2, "pressure recovery drains the single previous frame");
static VkDeviceSize collect_previous_frame(void) {
    if (frame_number <= 1 || completed_frame >= frame_number - 1) return 0;
    Frame *previous = &frames[(frame_number - 1) % FRAMES];
    WAIT_FENCE(previous->fence, (int)(previous - frames));
    completed_frame = frame_number - 1;
    VkDeviceSize bytes = targets_collect(previous);
    bytes += staging_collect(previous);
    return bytes + frame_reclaim_idle_chunks(previous, 0);
}

/* Reclaim the least-recently-used render target that is no longer referenced by any in-flight
 * frame or currently bound state, preventing unbounded VRAM/allocation growth across scenes. */
static VkDeviceSize target_evict(uint64_t completed) {
    Target *victim = NULL;
    for (uint32_t i = 0; i < target_slots; ++i) {
        Target *t = &targets[i];
        if (!t->image.image || t->used > completed) continue;
        if (t == state.target || t == state.rendering || t == state.display) continue;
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
    Target *target = target_of(t->address);
    if (target && target->width == t->width && target->height == t->height) {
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
    target->clear_only = 0;
    target->image = (Image){0};
    if (getenv("VW_NATIVE_LOG_TARGETS"))
        printf("Native: target %ux%u tiling %u at %" PRIx64 " (frame %" PRIu64 ")\n", t->width, t->height, t->tiling,
               t->address, frame_number);
    target->image = image_create(t->width, t->height, VK_FORMAT_R8G8B8A8_UNORM,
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
    if (target_bytes > peak_target_bytes) peak_target_bytes = target_bytes;
    ++targets_created;
    ++target_count;
    to_general(target->image.image, VK_IMAGE_LAYOUT_UNDEFINED);
    const VkClearColorValue zero = {{0, 0, 0, 0}};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, target->image.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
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
    case GNM_FMT_BC1: *block = 1; *out = srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK; return 8;
    case GNM_FMT_BC2: *block = 1; *out = srgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK; return 16;
    case GNM_FMT_BC3: *block = 1; *out = srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK; return 16;
    case GNM_FMT_BC4: *block = 1; *out = VK_FORMAT_BC4_UNORM_BLOCK; return 8;
    case GNM_FMT_BC5: *block = 1; *out = VK_FORMAT_BC5_UNORM_BLOCK; return 16;
    case GNM_FMT_BC7: *block = 1; *out = srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK; return 16;
    default: return 0;
    }
}
/* Tile mode 13 (Thin_1dThin): 8x8-element micro tiles in rows of `pitch` elements; inside a
 * tile the elements are in Morton order (x0 y0 x1 y1 x2 y2), whatever the element size. An
 * element is a pixel, or a 4x4 block for BC formats. UNTILE_ROWS lays rows [y0, y1) out as
 * plain rows: each output row takes 8 elements from each tile it crosses, in copies of a fixed
 * size so they compile to plain loads and stores. */
#define UNTILE_ROWS(BYTES)                                                                          \
    const size_t stride = (size_t)width * BYTES;                                                   \
    uint32_t y = y0;                                                                               \
    if (BYTES <= 8 && !(y & 1)) {                                                                  \
        for (; y + 1 < y1; y += 2) {                                                               \
            uint8_t *out = dst + y * stride;                                                       \
            const uint8_t *row = src + (size_t)(y / 8) * tiles_x * 64 * BYTES;                     \
            const uint8_t *m = morton + (y & 7) * 8;                                               \
            size_t base = (size_t)m[0] * BYTES;                                                    \
            uint32_t x = 0;                                                                        \
            for (; x + 8 <= width; x += 8, out += 8 * BYTES, base += 64 * BYTES) {                 \
                /* Each 2x2 Morton group contains two adjacent horizontal pairs. */                \
                for (int k = 0; k < 4; ++k) {                                                      \
                    const uint8_t *p = row + base + (k / 2 * 16 + k % 2 * 4) * BYTES;              \
                    memcpy(out + 2 * k * BYTES, p, 2 * BYTES);                                     \
                    memcpy(out + stride + 2 * k * BYTES, p + 2 * BYTES, 2 * BYTES);                \
                }                                                                                  \
            }                                                                                      \
            for (; x < width; ++x, out += BYTES) {                                                 \
                const uint8_t *p = row + base + (m[x & 7] - m[0]) * BYTES;                         \
                memcpy(out, p, BYTES);                                                             \
                memcpy(out + stride, p + 2 * BYTES, BYTES);                                        \
            }                                                                                      \
        }                                                                                          \
    }                                                                                              \
    /* Odd final row and 16-byte elements. */                                                      \
    for (; y < y1; ++y) {                                                                          \
        uint8_t *out = dst + y * stride;                                                           \
        const uint8_t *row = src + (size_t)(y / 8) * tiles_x * 64 * BYTES;                         \
        const uint8_t *m = morton + (y & 7) * 8;                                                   \
        uint32_t x = 0;                                                                            \
        for (; x + 8 <= width; x += 8, out += 8 * BYTES) {                                         \
            const uint8_t *tile = row + (size_t)(x / 8) * 64 * BYTES;                              \
            for (int k = 0; k < 8; ++k) memcpy(out + k * BYTES, tile + m[k] * BYTES, BYTES);       \
        }                                                                                          \
        for (; x < width; ++x, out += BYTES)                                                       \
            memcpy(out, row + ((size_t)(x / 8) * 64 + m[x & 7]) * BYTES, BYTES);                   \
    }
static uint8_t morton[64];
/* Consume a whole 1 KiB tile before moving to the next one. Each
 * horizontal pair of 16-byte elements is contiguous in Morton order. */
static int reserve_upload(int low_memory, const char *option) {
    return !low_memory && option && !strcmp(option,"1");
}
static int whole_tiles;
static void untile16(const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t pitch,
                     uint32_t y0, uint32_t y1) {
    const size_t stride=(size_t)width*16;
    for (uint32_t y=y0;y<y1;y+=8) {
        const uint8_t *tile=src+(size_t)y*pitch*16;
        for (uint32_t x=0;x<width;x+=8,tile+=1024) {
            for (unsigned i=0;i<8;i++) {
                uint8_t *out=dst+(y+i)*stride+(size_t)x*16;
                const uint8_t *row=tile+((i&1)*2+(i&2)*4+(i&4)*8)*16;
                memcpy(out,row,32);
                memcpy(out+32,row+64,32);
                memcpy(out+64,row+256,32);
                memcpy(out+96,row+320,32);
            }
        }
    }
}
static void untile_rows(const uint8_t *src, uint8_t *dst, uint32_t width, uint32_t pitch, uint32_t bytes,
                        uint32_t y0, uint32_t y1) {
    if (whole_tiles && bytes==16 && !((width|pitch|y0|y1)&7)) {
        untile16(src,dst,width,pitch,y0,y1);
        return;
    }
    const uint32_t tiles_x = (pitch + 7) / 8;
    switch (bytes) {
    case 1: { UNTILE_ROWS(1) break; }
    case 2: { UNTILE_ROWS(2) break; }
    case 4: { UNTILE_ROWS(4) break; }
    case 8: { UNTILE_ROWS(8) break; }
    case 16: { UNTILE_ROWS(16) break; }
    default: { UNTILE_ROWS(bytes) break; }
    }
}
#undef UNTILE_ROWS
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
    if (!morton[63])
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t x = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4), y = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4);
            morton[y * 8 + x] = (uint8_t)i;
        }
    /* Large textures (scene backgrounds, 4-48 MiB) in bands of whole tile rows on a persistent
     * 4-thread pool (3 workers + caller): avoids per-texture OS thread creation/DLL attach stalls. */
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
        /* Rotate each lane so high channel bits survive the mix. */
        const uint64_t lanes = a + ((b << 13) | (b >> 51)) + ((c << 29) | (c >> 35)) + ((d << 47) | (d >> 17));
        h = (h ^ lanes) * 0xbf58476d1ce4e5b9ull;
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
    if (n <= 64) return memory_hash(p, n);
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    for (size_t i = 0; i + 64 < n; i += 16384) h = memory_hash(p + i, 64) ^ (h * 0xbf58476d1ce4e5b9ull);
    h = memory_hash(p + n - 64, 64) ^ (h * 0xbf58476d1ce4e5b9ull);
    return h;
}
enum { FULL_CHECK_LIMIT = 256u << 10 };
/* Also used for bounded validation of continuously bound UI textures. */
static uint64_t resume_hash(const uint8_t *source, size_t span, uint64_t sampled) {
    return span <= FULL_CHECK_LIMIT ? memory_hash(source, span) : sampled;
}
static int texture_idle(const Texture *x) {
    return frame_number > x->used + 1;
}
static void before_texture_reload(void) {
    const VkMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
                               .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
static int phase_log; /* VW_NATIVE_PHASES=1 breaks down slow replay frames. */
static uint64_t image_ns;
static uint64_t slow_upload_bytes, slow_alloc_ns, slow_copy_ns;   /* texture bytes uploaded this frame (VW_NATIVE_SLOW_LOG) */
/* Copies a texture's game memory into its image (detiled). The caller ends any open pass and issues the post-copy barrier. */
static void texture_fill(Texture *x) {
    const GnmTexture *t = &x->source;
    VkFormat format;
    int block;
    const uint32_t bytes = texture_format(t->format, t->number, &format, &block);
    const uint32_t width = block ? (t->width + 3) / 4 : t->width, height = block ? (t->height + 3) / 4 : t->height;
    const uint32_t pitch = block ? (t->pitch + 3) / 4 : t->pitch;
    const VkDeviceSize size = (VkDeviceSize)width * height * bytes;
    slow_upload_bytes += size;
    const uint8_t *source = (const uint8_t *)(uintptr_t)t->address;
    x->hash = memory_sample_hash(source, x->span);
    x->resume_hash = resume_hash(source, x->span, x->hash);
    x->used = frame_number;
    uint8_t *mapped;
    VkBuffer from;
    const uint64_t t0 = clock_ns();
    const VkDeviceSize offset = upload_reserve(size, &from, &mapped);
    const uint64_t t1 = clock_ns();
    if (t->tiling == 13) {
        untile(source, mapped, width, height, pitch, bytes);
    } else if (pitch == width) {
        memcpy(mapped, source, (size_t)size);
    } else {
        for (uint32_t y = 0; y < height; ++y)
            memcpy(mapped + (size_t)y * width * bytes, source + (size_t)y * pitch * bytes, (size_t)width * bytes);
    }
    slow_alloc_ns += t1 - t0, slow_copy_ns += clock_ns() - t1;
    /* Presence of VW_UPLOAD_TRACE logs individual copies of 1 MiB or more. */
    if (size >= (1u<<20) && getenv("VW_UPLOAD_TRACE"))
        printf("Texture copy: %ux%u pitch %u bytes %u tiling %u ms %.3f\n", width,height,pitch,bytes,t->tiling,(clock_ns()-t1)*1e-6);
    const VkBufferImageCopy copy = {.bufferOffset = offset, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {t->width, t->height, 1}};
    vkCmdCopyBufferToImage(cmd, from, x->image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}
/* The game loads new content into memory a texture was made from (the location emblem goes
 * into a UI atlas after the atlas is first drawn). Each frame, before replay, a few textures
 * are hashed again, round robin, up to a byte budget; a changed one is uploaded again into the
 * same image, so its bindless index stays. */
static int texture_checkable(const Texture *x) {
    /* Ignore idle guest memory and layouts superseded at the same address (#122). */
    return x->image.image && !texture_idle(x) &&
           map_get(&texture_map, x->address) == (uint32_t)(x - textures) + 1;
}

static void textures_check(void) {
    enum { BUDGET = 64 << 20 };
    static uint32_t cursor, full_cursor;
    size_t hashed = 0;
    int barrier_done = 0;
    /* A continuously used atlas never takes the resume path. Check one such
     * image in full per frame, independently of the sampled byte budget. */
    Texture *full = NULL;
    for (uint32_t n = 0; n < texture_slots; ++n) {
        if (full_cursor >= texture_slots) full_cursor = 0;
        Texture *x = &textures[full_cursor++];
        if (x->span > 128 && x->span <= FULL_CHECK_LIMIT && texture_checkable(x)) {
            full = x;
            break;
        }
    }
    for (uint32_t n = 0; n <= texture_slots && hashed < BUDGET; ++n) {
        Texture *x;
        if (!n) {
            if (!full) continue;
            x = full;
            if (memory_hash((const uint8_t *)(uintptr_t)x->address, x->span) == x->resume_hash) continue;
        } else {
            if (cursor >= texture_slots) cursor = 0;
            x = &textures[cursor++];
            if (x == full || !texture_checkable(x)) continue;
            hashed += x->span;
            if (memory_sample_hash((const uint8_t *)(uintptr_t)x->address, x->span) == x->hash) continue;
        }
        if (!barrier_done) {
            /* Earlier frames' reads of the image come before the copy. */
            before_texture_reload();
            barrier_done = 1;
        }
        texture_fill(x);
        ++texture_reloads;
    }
    /* Each live image occurs once. No draws read the copies until replay starts. */
    if (barrier_done) barrier();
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
static Texture *texture_slot(void) {
    /* On GPUs with a tight maxMemoryAllocationCount (e.g. NVIDIA's 4096 cap), proactively evict
     * idle textures well before the cap so presenter.cpp (resize, Anime4K, FSR, overlay) retains
     * allocation headroom instead of aborting on VK_ERROR_TOO_MANY_OBJECTS. */
    if (max_memory_allocations > 512 && completed_frame) {
        for (int tries = 0; tries < 4; ++tries) {
            const uint32_t frame_allocs = overflow_chunk_count +
                                          frames[0].retired_present_count + frames[1].retired_present_count;
            const uint32_t approx_allocs = texture_count + target_count + frame_allocs + 32;
            if (approx_allocs + 256 < max_memory_allocations) break;
            if (!texture_evict(completed_frame) && !target_evict(completed_frame)) break;
        }
    }
    /* When VW_NATIVE_TEX_BUDGET_MB is set, softly trim idle textures above texture_soft_budget
     * with a per-call cap and a thrashing guard if recreations surge. Active/in-flight textures are never evicted. */
    if (texture_soft_budget && texture_bytes > texture_soft_budget && completed_frame &&
        frame_number >= texture_trim_backoff_until) {
        if (textures_created >= texture_trim_created_mark + 32) {
            texture_trim_backoff_until = frame_number + 300;
            texture_trim_created_mark = textures_created;
        } else {
            for (int tries = 0; tries < 4 && texture_bytes > texture_soft_budget; ++tries)
                if (!texture_evict(completed_frame)) break;
        }
    }
    if (texture_count == MAX_TEXTURES && (!completed_frame || !texture_evict(completed_frame))) return NULL;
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
            if (texture_idle(x)) {
                const uint8_t *src = (const uint8_t *)(uintptr_t)x->address;
                const uint64_t sampled = memory_sample_hash(src, x->span);
                if (sampled != x->hash || resume_hash(src, x->span, sampled) != x->resume_hash) {
                    end_rendering();
                    before_texture_reload();
                    texture_fill(x);
                    barrier();
                    ++texture_reloads;
                }
            }
            x->used = frame_number;
            return x->image.index;
        }
    }
    VkFormat format;
    int block;
    const uint32_t bytes = texture_format(t.format, t.number, &format, &block);
    static int warned;
    Texture *x = NULL;
    if (!bytes || (t.tiling != 13 && t.tiling != 8) || !(x = texture_slot())) {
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
    const uint64_t image_start = phase_log ? clock_ns() : 0;
    x->image = image_create(t.width, t.height, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, t.swizzle);
    if (phase_log) image_ns += clock_ns() - image_start;
    if (!map_set(&texture_map, t.address, (uint32_t)(x - textures) + 1)) {
        image_destroy(&x->image);
        return dummy_texture.index;
    }
    texture_bytes += x->image.bytes;
    if (texture_bytes > peak_texture_bytes) peak_texture_bytes = texture_bytes;
    ++textures_created;
    ++texture_count;
    end_rendering();
    to_general(x->image.image, VK_IMAGE_LAYOUT_UNDEFINED);
    texture_fill(x);
    barrier();
    return x->image.index;
}
static uint32_t sampler_index(const uint8_t raw[16]) {
    uint32_t w[4];
    memcpy(w, raw, 16);
    const uint32_t key[2] = {w[0] & 0x3f, w[2] & 0x0ff00000};
    for (uint32_t i = 0; i < sampler_count; ++i)
        if (samplers[i].key[0] == key[0] && samplers[i].key[1] == key[1]) return i;
    if (sampler_count == MAX_SAMPLERS) return 0;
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
static int fast_blur;
static int use_fast_blur(const VkPhysicalDeviceProperties *properties, const char *override, const char *shader_path) {
    if (shader_path && *shader_path) return 0;
    if (override && *override) return atoi(override) != 0;
    return properties->vendorID == 0x1002 && properties->deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
}

static VkShaderModule module_load(uint32_t hash) {
    /* Match only the 127-tap separable filter. Both warm-up and replay use this path. */
    if (fast_blur && hash == 0x8eb82c2au) {
        uint32_t bytes;
        const uint32_t *code = vwgpu_blur_shader(&bytes);
        const VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = bytes, .pCode = code};
        VkShaderModule replacement;
        const VkResult r = vkCreateShaderModule(device, &info, NULL, &replacement);
        if (r == VK_SUCCESS) return replacement;
        if (r == VK_ERROR_DEVICE_LOST) vk_failed(r, "vkCreateShaderModule", __FILE__, __LINE__);
        fprintf(stderr, "Native: fast blur unavailable (%d), using converted shader\n", (int)r);
    }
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
    const PipelineKey recipe = {programs[vs].hash, programs[ps].hash, state.blend, state.mask, (uint32_t)topology};
    p->pipeline = warmed_pipeline(recipe);
    if (p->pipeline) return p->pipeline;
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
    pipeline_key_seen(recipe);
    __atomic_store_n(&pipeline_cache_dirty, 1, __ATOMIC_RELAXED);
    return p->pipeline;
}
/* A pipeline for the converted shaders with the game's blend state and write mask. Any thread. */
static VkResult pipeline_build_try(VkShaderModule vs, VkShaderModule ps, uint32_t b, uint32_t mask,
                                   VkPrimitiveTopology topology, VkPipeline *out) {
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
    *out = VK_NULL_HANDLE;
    return vkCreateGraphicsPipelines(device, pipeline_cache, 1, &info, NULL, out);
}
static VkPipeline pipeline_build(VkShaderModule vs, VkShaderModule ps, uint32_t b, uint32_t mask,
                                 VkPrimitiveTopology topology) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    CHECK(pipeline_build_try(vs, ps, b, mask, topology, &pipeline));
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
    if (pipeline_safe_mode || !pipeline_key_add(k)) return;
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
        if (__atomic_load_n(&warm_stop_flag, __ATOMIC_ACQUIRE)) break;
        const PipelineKey k = warm_keys[i];
        int reg_idx = -1;
        pthread_mutex_lock(&warm_mutex);
        reg_idx = warm_find_locked(k);
        if (reg_idx >= 0) {
            if (warmed[reg_idx].state != WARM_QUEUED) {
                pthread_mutex_unlock(&warm_mutex);
                continue;
            }
            warmed[reg_idx].state = WARM_COMPILING;
        }
        pthread_mutex_unlock(&warm_mutex);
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
        if (!m[0] || !m[1]) {
            if (reg_idx >= 0) publish_pipeline(k, VK_NULL_HANDLE);
            continue;
        }
        VkPipeline handle = VK_NULL_HANDLE;
        const VkResult r = pipeline_build_try(m[0], m[1], k.blend, k.mask, (VkPrimitiveTopology)k.topology, &handle);
        if (r == VK_ERROR_DEVICE_LOST) vk_failed(r, "vkCreateGraphicsPipelines", __FILE__, __LINE__);
        if (r != VK_SUCCESS || !handle) {
            if (reg_idx >= 0) publish_pipeline(k, VK_NULL_HANDLE);
            continue;
        }
        if (low_memory_mode) {
            int handoff = 0;
            pthread_mutex_lock(&warm_mutex);
            if (reg_idx >= 0 && warmed[reg_idx].waiters > 0) {
                warmed[reg_idx].handle = handle;
                warmed[reg_idx].state = WARM_READY;
                pthread_cond_broadcast(&warm_cond);
                handoff = 1;
            }
            pthread_mutex_unlock(&warm_mutex);
            if (!handoff) {
                vkDestroyPipeline(device, handle, NULL);
                if (reg_idx >= 0) publish_pipeline(k, VK_NULL_HANDLE);
            }
        } else {
            publish_pipeline(k, handle);
        }
        ++built;
    }
    for (uint32_t j = 0; j < loaded; ++j) vkDestroyShaderModule(device, modules[j], NULL);
    free(warm_keys);
    warm_keys = NULL;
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
    warm_count = 0;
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
    if (!warm_count) { free(warm_keys); warm_keys = NULL; return; }
    pthread_mutex_lock(&warm_mutex);
    for (uint32_t i = 0; i < warm_count && warmed_count < WARM_HANDLES; ++i) {
        if (warm_find_locked(warm_keys[i]) < 0) {
            warmed[warmed_count].key = warm_keys[i];
            warmed[warmed_count].handle = VK_NULL_HANDLE;
            warmed[warmed_count].state = WARM_QUEUED;
            ++warmed_count;
        }
    }
    __atomic_store_n(&warm_stop_flag, 0, __ATOMIC_RELEASE);
    if (pthread_create(&warm_thread, NULL, pipeline_warm_thread, NULL) == 0) {
        warm_thread_running = 1;
    } else {
        free(warm_keys);
        warm_keys = NULL;
    }
    pthread_mutex_unlock(&warm_mutex);
}

static pthread_mutex_t shutdown_mutex = PTHREAD_MUTEX_INITIALIZER;

void native_render_shutdown(void) {
    pthread_mutex_lock(&shutdown_mutex);
    pthread_t to_join;
    int join_warm = 0;
    pthread_mutex_lock(&warm_mutex);
    if (warm_thread_running) {
        __atomic_store_n(&warm_stop_flag, 1, __ATOMIC_RELEASE);
        to_join = warm_thread;
        warm_thread_running = 0;
        join_warm = 1;
    }
    pthread_mutex_unlock(&warm_mutex);
    if (join_warm) pthread_join(to_join, NULL);
    cache_save_stop();
    pthread_mutex_unlock(&shutdown_mutex);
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
        /* The recorder caps each copy at the guest buffer end. A large index
         * can still reach past that copy. Check the full shader fetch in 64 bits
         * before computing device addresses or consuming any ring space. */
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
    if (!state.target) SKIP(SKIP_NO_TARGET);
    if (!(state.mask & 0xf)) SKIP(SKIP_MASK);
    if (!d->index_count || !d->vertex_count) SKIP(SKIP_EMPTY);
    const int vs = state.vs_program, ps = state.ps_program;
    if (vs < 0 || ps < 0) SKIP(SKIP_SHADER);
    if (frame->record_count == MAX_RECORDS || d->range_count > 32 || d->stream_count > 32 ||
        (d->index_bytes != 2 && d->index_bytes != 4)) SKIP(SKIP_FORMAT);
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
    const VkViewport viewport = {vx, vy + vh, vw, -vh, 0.0f, 1.0f};
    const VkRect2D scissor = {{sl, st}, {(uint32_t)(sr - sl), (uint32_t)(sb - st)}};
    /* Validate primitive topology and index count before touching rings. */
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const uint8_t *index_data = payload + sizeof(*d) + d->stream_count * sizeof(NativeStream) + d->range_count * sizeof(NativeRange);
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
        record->slot[i] = (state.texture_index[i] == state.target->image.index ? dummy_texture.index : state.texture_index[i]) |
                          state.sampler_index[i] << 20;
    memcpy(record->block, state.constants, sizeof(record->block));
    memcpy(record->stream, inputs, sizeof(inputs));
    const VkPipeline pipeline = pipeline_get(vs, ps, topology);
    begin_rendering(state.target, NULL);
    if (!emitted.valid || emitted.pipeline != pipeline) {
        flush_draws_reason(BB_PIPELINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        emitted.pipeline = pipeline;
    }
    if (!emitted.valid || memcmp(&emitted.viewport, &viewport, sizeof(viewport))) {
        flush_draws_reason(BB_VIEWPORT);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        emitted.viewport = viewport;
    }
    if (!emitted.valid || memcmp(&emitted.scissor, &scissor, sizeof(scissor))) {
        flush_draws_reason(BB_SCISSOR);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        emitted.scissor = scissor;
    }
    emitted.valid = 1;
    enqueue_draw(record_index, index_count, index_data, ib, n, state.prim);
    ++drawn_draws;
    ++current_flight.draws;
    current_flight.last_vs = programs[vs].hash;
    current_flight.last_ps = programs[ps].hash;
    if (WATCHED()) { ++watch_logged; printf("Native: watch frame %" PRIu64 " vs %08x ps %08x drawn, %u indices\n", frame_number, state.vs, state.ps, index_count); }
}

static void replay(const NativeList *list) {
    /* Every list starts from the library's default state. */
    Target *const display = state.display;
    memset(&state, 0, sizeof(state));
    state.display = display;
    /* The game often supplies the same block to both shader stages. Compare
     * immutable command snapshots, never guest addresses or mapped GPU memory.
     * The upload remains live until this frame's fence retires. */
    struct {
        const uint8_t *data;
        uint32_t bytes;
        VkDeviceAddress address;
    } recent[GAME_SLOTS] = {0};
    /* Resolve unbound slots once per list instead of testing 32 addresses per draw. */
    for (int stage = 0; stage < 2; ++stage)
        for (int i = 0; i < GAME_SLOTS; ++i)
            state.constants[stage][i] = constants_ring.address;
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
        case NC_CONSTANTS: {
            const uint32_t slot = w[1], bytes = w[2];
            if (slot >= GAME_SLOTS || (w[0] != GNM_STAGE_VS && w[0] != GNM_STAGE_PS)) break;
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
            break;
        }
        case NC_FILL: {
            uint64_t address;
            memcpy(&address, w, 8);
            Target *target = target_of(address);
            if (target) {
                target->used = frame_number;
                const uint32_t v = w[4];
                /* The unused 4K canvas alone costs 32 MiB of writes per frame.
                 * A full clear remains valid across reads until a draw or resize. */
                if (target->clear_only && target->clear_color == v) break;
                target->clear_only = 1;
                target->clear_color = v;
                const VkClearColorValue color = {{(v & 0xff) / 255.0f, ((v >> 8) & 0xff) / 255.0f,
                                                  ((v >> 16) & 0xff) / 255.0f, (v >> 24) / 255.0f}};
                begin_rendering(target, &color);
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
    if (!presents[k].image || presents[k].width != display->width || presents[k].height != display->height) {
        const VkFormat formats[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
        const VkImageFormatListCreateInfo list = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                                  .viewFormatCount = 2, .pViewFormats = formats};
        const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &list,
            .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = {display->width, display->height, 1}, .mipLevels = 1, .arrayLayers = 1,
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
        presents[k].width = display->width;
        presents[k].height = display->height;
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
                              .extent = {display->width, display->height, 1}};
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
    WAIT_FENCE(once_fence, -1);
    CHECK(vkResetFences(device, 1, &once_fence));
}
static void shot(const Target *target) {
    const char *dir = getenv("VW_NATIVE_DUMP_DIR");
    char path[4096];
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t *mapped;
    const VkDeviceSize size = (VkDeviceSize)target->width * target->height * 4;
    buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buffer, &memory, &mapped);
    once_begin();
    const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {target->width, target->height, 1}};
    vkCmdCopyImageToBuffer(once_cmd, target->image.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    once_end();
    snprintf(path, sizeof(path), "%s/native_shot_%06" PRIu64 "_%" PRIx64 ".png", dir && *dir ? dir : ".", frame_number,
             target->address);
    if (getenv("VW_NATIVE_SHOT_ALPHA"))   /* debugging aid: the image's alpha as grey */
        for (size_t i = 0; i < (size_t)target->width * target->height; ++i)
            mapped[i * 4] = mapped[i * 4 + 1] = mapped[i * 4 + 2] = mapped[i * 4 + 3];
    png_write(path, mapped, target->width, target->height, 0);
    printf("Native: %ux%u image written to %s\n", target->width, target->height, path);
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
        const VkDeviceSize size = (VkDeviceSize)t->width * t->height * 4;
        if (size > capacity) {
            if (buffer) { vkDestroyBuffer(device, buffer, NULL); vkFreeMemory(device, memory, NULL); }
            buffer_create(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buffer, &memory, &mapped);
            capacity = size;
        }
        once_begin();
        barrier_cmd(once_cmd);   /* after the frames already submitted on this queue */
        const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                        .imageExtent = {t->width, t->height, 1}};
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
        const uint8_t *src = mapped + ((size_t)y * t->width + left) * 4;
        uint8_t *dst = (uint8_t *)out + (size_t)(y - top) * pitch * 4;
        for (uint32_t x = 0; x < right - left; ++x, src += 4, dst += 4) {
            dst[0] = src[o[0]]; dst[1] = src[o[1]]; dst[2] = src[o[2]]; dst[3] = src[o[3]];
        }
    }
    pthread_mutex_unlock(&render_mutex);
    return 1;
}

/* Optional GPU measurements. Read a slot only after its existing reuse fence signals. */
static VkQueryPool frame_queries;
static int timing_enabled;
static uint64_t timestamp_mask;
static double timestamp_ms;

static void timing_init(uint32_t family, float period) {
    timing_enabled = getenv("VW_NATIVE_TIMINGS") != NULL;
    if (!timing_enabled || period <= 0) return;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    if (family >= count) return;
    VkQueueFamilyProperties *props = calloc(count, sizeof(*props));
    if (!props) return;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, props);
    const uint32_t bits = props[family].timestampValidBits;
    free(props);
    if (!bits || bits > 64) return;
    timestamp_mask = UINT64_MAX >> (64 - bits);
    timestamp_ms = period / 1e6;
    const VkQueryPoolCreateInfo info = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * FRAMES};
    if (vkCreateQueryPool(device, &info, NULL, &frame_queries) != VK_SUCCESS)
        frame_queries = VK_NULL_HANDLE;
}

static void render_frame(NativeList *lists) {
    ++frame_number;
    if (__atomic_load_n(&pipeline_cache_dirty, __ATOMIC_RELAXED) && frame_number % 300 == 0) cache_save_request();
    memset(&current_flight, 0, sizeof(current_flight));
    current_flight.frame_id = frame_number;
    /* Wait until the GPU is done with this frame slot's previous use, then reuse it. */
    frame = &frames[frame_number % FRAMES];
    const uint64_t wait_start = clock_ns();
    WAIT_FENCE(frame->fence, (int)(frame - frames));
    if (frame_number > FRAMES && frame_number - FRAMES > completed_frame)
        completed_frame = frame_number - FRAMES;
    const uint64_t replay_start = clock_ns();
    wait_ns += replay_start - wait_start;
    const uint32_t query = 2 * (frame_number % FRAMES);
    if (frame_queries && frame_number > FRAMES) {
        uint64_t ticks[2];
        if (vkGetQueryPoolResults(device, frame_queries, query, 2, sizeof(ticks), ticks,
                                  sizeof(*ticks), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            printf("Native timing: frame %" PRIu64 " gpu_ms %.3f\n", frame_number - FRAMES,
                   ((ticks[1] - ticks[0]) & timestamp_mask) * timestamp_ms);
    }
    CHECK(vkResetFences(device, 1, &frame->fence));
    targets_collect(frame);
    staging_collect(frame);
    frame_reclaim_idle_chunks(frame, OVERFLOW_COOLDOWN_FRAMES);
    frame->upload.used = 0;
    frame->upload_chunk = &frame->upload;
    /* Offset 0 of the constants (zeros) is what a shader reads when the game bound nothing. */
    vertex_ring.used = index_ring.used = 0;
    frame->constants_chunk = &constants_ring;
    frame->vertex_chunk = &vertex_ring;
    frame->index_chunk = &index_ring;
    constants_ring.used = CONSTANT_RANGE;
    cmd = frame->cmd;
    begin_commands(cmd);
    if (frame_queries) {
        vkCmdResetQueryPool(cmd, frame_queries, query, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, frame_queries, query);
    }
    /* Earlier frames' writes come before this frame's reads and writes. */
    barrier();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &bindless_set, 0, NULL);
    const Push push = {frame->records.address};
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdBindIndexBuffer(cmd, index_ring.buffer, 0, VK_INDEX_TYPE_UINT32);
    frame->record_count = 0;
    if (frame_number == 1) { const char *e = getenv("VW_NATIVE_WATCH"); watch_address = e ? strtoull(e, NULL, 16) : 0; }
    if (frame_number == 1) {
        const char *option = getenv("VW_NATIVE_PHASES");
        phase_log = option && !strcmp(option, "1");
    }
    image_ns = 0;
    const uint64_t check_start = phase_log ? clock_ns() : 0;
    textures_check();
    const uint64_t draw_start = phase_log ? clock_ns() : 0;
    memset(&state, 0, sizeof(state));
    emitted.valid = 0;
    emitted.index_buffer = index_ring.buffer;
    batch_count = 0;
    for (NativeList *list = lists; list; list = list->next) replay(list);
    end_rendering();
    const uint64_t copy_start = phase_log ? clock_ns() : 0;
    present_copy(state.display);
    if (frame_queries)
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frame_queries, query + 1);
    CHECK(vkEndCommandBuffer(cmd));
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    const uint64_t submit_start = phase_log ? clock_ns() : 0;
    queue_submit(&submit, frame->fence);
    submitted_frame = frame_number;
    flight_record(&current_flight);
    const uint64_t publish_start = phase_log ? clock_ns() : 0;
    present_publish();
    const uint64_t submitted = clock_ns();
    replay_ns += submitted - replay_start;
    if (phase_log && submitted - replay_start >= 4000000)
        printf("Replay phases: frame %" PRIu64 " setup %.3f check %.3f draw %.3f finish %.3f submit %.3f publish %.3f"
               " nested_image %.3f nested_upload %.3f\n", frame_number,
               (check_start - replay_start) / 1e6, (draw_start - check_start) / 1e6,
               (copy_start - draw_start) / 1e6, (submit_start - copy_start) / 1e6,
               (publish_start - submit_start) / 1e6, (submitted - publish_start) / 1e6,
               image_ns / 1e6, (slow_copy_ns + slow_alloc_ns) / 1e6);
    if (timing_enabled) {
        if (frame_number % 30 == 0)
            printf("Native resources: frame %" PRIu64 " targets %" PRIu64 " textures %" PRIu64
                   " peak_targets %" PRIu64 " peak_textures %" PRIu64 " overflow %u\n",
                   frame_number, (uint64_t)target_bytes, (uint64_t)texture_bytes,
                   (uint64_t)peak_target_bytes, (uint64_t)peak_texture_bytes, overflow_chunk_count);
        uint64_t start = wait_start;
        for (const NativeList *l = lists; l; l = l->next)
            if (l->record_start_ns && l->record_start_ns < start) start = l->record_start_ns;
        printf("Native host: frame %" PRIu64 " record_ms %.3f wait_ms %.3f replay_ms %.3f total_ms %.3f\n",
               frame_number, (wait_start - start) / 1e6, (replay_start - wait_start) / 1e6,
               (submitted - replay_start) / 1e6, (submitted - start) / 1e6);
    }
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
    }
    slow_upload_bytes = slow_alloc_ns = slow_copy_ns = 0;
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
            if (target) { WAIT_FENCE(frame->fence, (int)(frame - frames)); shot(target); }
            else printf("Native: no image to write (frame %" PRIu64 ")\n", frame_number);
            fflush(stdout);
        }
    }
    if (frame_number % 600 == 0) {
        printf("Native: renderer drew %.0f and skipped %.0f draws per frame (", drawn_draws / 600.0, skipped_draws / 600.0);
        for (int i = 0; i < SKIP_COUNT; ++i)
            if (skips[i]) printf("%s %.1f, ", skip_names[i], skips[i] / 600.0);
        printf("); %u targets (%.1f MiB), %u textures (%.1f MiB, %" PRIu64 " reloaded, %" PRIu64 " replaced), rings %.1f MiB (peak %.1f, %u overflow), %u pipelines; replay %.3f ms, GPU wait %.3f ms per frame\n",
               target_count, (double)target_bytes / (1 << 20), texture_count, (double)texture_bytes / (1 << 20),
               texture_reloads, texture_evictions, (double)ring_bytes / (1 << 20), (double)ring_peak_bytes / (1 << 20),
               overflow_chunk_count, pipeline_count, replay_ns / 600e6, wait_ns / 600e6);
        replay_ns = wait_ns = texture_reloads = texture_evictions = 0;
        texture_trim_created_mark = textures_created;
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
        if (frame_queries) printf("Native: %.0f indirect commands per frame after instancing\n", indirect_draws / 600.0);
        if (render_stats_log < 0) {
            const char *opt = getenv("VW_RENDER_STATS");
            render_stats_log = opt && !strcmp(opt, "1");
        }
        if (render_stats_log) {
            printf("Native stats: passes %.1f/f, indirect %.1f/f, breaks (", render_passes_total / 600.0, indirect_draws / 600.0);
            for (int i = 0; i < BB_COUNT; ++i)
                printf("%s%s %.1f", i ? ", " : "", batch_break_names[i], batch_breaks[i] / 600.0);
            printf(")\n");
            fflush(stdout);
        }
        render_passes_total = 0;
        memset(batch_breaks, 0, sizeof(batch_breaks));
        drawn_draws = skipped_draws = indirect_draws = 0;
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
    const VkDescriptorSetLayoutBinding bindless[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_IMAGES, both, NULL},
                                                      {1, VK_DESCRIPTOR_TYPE_SAMPLER, MAX_SAMPLERS, both, NULL}};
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
    const VkPushConstantRange push_range = {both, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo pipeline_layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &bindless_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push_range};
    CHECK(vkCreatePipelineLayout(device, &pipeline_layout_info, NULL, &pipeline_layout));
    const VkDescriptorPoolSize bindless_sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAX_IMAGES},
                                                    {VK_DESCRIPTOR_TYPE_SAMPLER, MAX_SAMPLERS}};
    const VkDescriptorPoolCreateInfo bindless_pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, .maxSets = 1, .poolSizeCount = 2,
        .pPoolSizes = bindless_sizes};
    CHECK(vkCreateDescriptorPool(device, &bindless_pool_info, NULL, &bindless_pool));
    const VkDescriptorSetAllocateInfo bindless_allocate = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = bindless_pool, .descriptorSetCount = 1, .pSetLayouts = &bindless_layout};
    CHECK(vkAllocateDescriptorSets(device, &bindless_allocate, &bindless_set));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    fast_blur = use_fast_blur(&properties, getenv("VW_NATIVE_FAST_BLUR"), getenv("VW_NATIVE_SHADERS"));
    if (fast_blur) printf("Native: 17-tap fast blur (VW_NATIVE_FAST_BLUR=0 for original)\n");
    timing_init(family, properties.limits.timestampPeriod);
    low_memory_mode = detect_low_memory_mode();
    const char *tex_budget_env = getenv("VW_NATIVE_TEX_BUDGET_MB");
    const unsigned long long tex_budget_mb = (tex_budget_env && *tex_budget_env) ? strtoull(tex_budget_env, NULL, 10) : 0;
    texture_soft_budget = tex_budget_mb ? (VkDeviceSize)tex_budget_mb << 20 : 0;
    const VkDeviceSize const_init = low_memory_mode ? (4u << 20) : (32u << 20);
    const VkDeviceSize vertex_init = low_memory_mode ? (8u << 20) : (64u << 20);
    const VkDeviceSize index_init = low_memory_mode ? (2u << 20) : (16u << 20);
    /* VW_WHOLE_TILES=1 converts complete 16-byte-element tiles in one pass. */
    const char *tile_mode=getenv("VW_WHOLE_TILES");
    whole_tiles=tile_mode && !strcmp(tile_mode,"1");
    if (whole_tiles) puts("Native: whole tile conversion enabled");
    /* VW_NATIVE_PREALLOC_UPLOAD=1 reserves and touches 128 MiB per slot
     * before play for the opening 125 MiB burst. Low-memory mode wins. */
    const int preallocate = reserve_upload(low_memory_mode, getenv("VW_NATIVE_PREALLOC_UPLOAD"));
    const VkDeviceSize upload_init = low_memory_mode ? (8u << 20) : preallocate ? (128u << 20) : (32u << 20);
    for (int i = 0; i < FRAMES; ++i) {
        Frame *f = &frames[i];
        f->cmd = buffers[i];
        const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        CHECK(vkCreateFence(device, &fence_info, NULL, &f->fence));
        ring_create(&f->constants, const_init, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->vertex, vertex_init, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->records, MAX_RECORDS * sizeof(Record), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        ring_create(&f->indirect, MAX_RECORDS * sizeof(VkDrawIndexedIndirectCommand), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        ring_create(&f->index, index_init, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        ring_create(&f->upload, upload_init, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        if (preallocate) memset(f->upload.mapped, 0, upload_init);
        f->upload_chunk = &f->upload;
        memset(f->constants.mapped, 0, CONSTANT_RANGE);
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
    pipeline_cache_open(&properties, fast_blur);
    vwgpu_register_shutdown(native_render_shutdown);
    if (!pipeline_safe_mode) {
        cache_save_start();
        pipeline_warm_start();
    }
    printf("Native: renderer on %s (low_memory=%d, rings=%.1f MiB, tex_budget=%llu MiB)\n",
           properties.deviceName, low_memory_mode, (double)ring_bytes / (1 << 20),
           (unsigned long long)(texture_soft_budget >> 20));
    return 1;
}
