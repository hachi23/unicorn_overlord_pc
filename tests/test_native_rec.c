/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Regression tests for native command recording (src/native_rec.c): context concurrency,
 * transitive vertex range merging, and null/empty descriptor safety. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "native_gfx.h"

static NativeList *captured_lists;
static uint32_t captured_frames;

int native_render_init(void) { return 1; }
void native_render_frame(NativeList *lists) {
    captured_lists = lists;
    ++captured_frames;
}
int native_target_read(uint64_t address, void *out, uint32_t left, uint32_t top, uint32_t right,
                       uint32_t bottom, uint32_t pitch) {
    (void)address; (void)out; (void)left; (void)top; (void)right; (void)bottom; (void)pitch;
    return 0;
}

#include "../src/native_rec.c"

static void make_vbuf(uint8_t raw[16], const void *ptr, uint32_t stride, uint32_t count) {
    const uint64_t addr = (uint64_t)(uintptr_t)ptr;
    const uint64_t q = (addr & ((1ull << 44) - 1)) | ((uint64_t)(stride & 0x3fff) << 48);
    uint32_t w[2] = {count, (GNM_FMT_32_32_32_32 << 15) | (GNM_NUM_FLOAT << 12)};
    memcpy(raw, &q, 8);
    memcpy(raw + 8, w, 8);
}

static void *context_racer(void *arg) {
    uint64_t ctx = (uint64_t)(uintptr_t)arg;
    for (int i = 0; i < 200; ++i) (void)list_of(ctx);
    return NULL;
}

static void test_concurrent_context_registration_no_duplicates(void) {
    pthread_t threads[8];
    void *ctx = (void *)(uintptr_t)0x12340000ull;
    for (int i = 0; i < 8; ++i) assert(pthread_create(&threads[i], NULL, context_racer, ctx) == 0);
    for (int i = 0; i < 8; ++i) assert(pthread_join(threads[i], NULL) == 0);
    int matches = 0;
    for (int i = 0; i < CONTEXTS; ++i)
        if (contexts[i].context == (uint64_t)(uintptr_t)ctx) ++matches;
    assert(matches == 1);
}

static void test_null_constants_and_empty_draw_are_safe(void) {
    uint8_t dummy_ctx[512] = {0};
    void *lcue = dummy_ctx + LCUE_OFFSET;
    uint8_t null_buf[16];
    make_vbuf(null_buf, NULL, 16, 4);
    hook_constants(lcue, GNM_STAGE_VS, 0, null_buf);
    hook_draw_index(dummy_ctx, 0, NULL, 0);
    hook_draw_index(dummy_ctx, 3, NULL, 0);
    submit_list(dummy_ctx, 1);
    assert(captured_frames == 1 && captured_lists != NULL);
    while (captured_lists) {
        NativeList *next = captured_lists->next;
        native_list_free(captured_lists);
        captured_lists = next;
    }
}

static void test_transitive_vertex_range_merge(void) {
    uint8_t dummy_ctx[512] = {0};
    void *lcue = dummy_ctx + LCUE_OFFSET;
#ifdef _WIN32
    uint8_t *verts = VirtualAlloc((void *)0x12000000ull, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    assert(verts != NULL);
#else
    uint8_t *verts = mmap((void *)0x12000000ull, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(verts != MAP_FAILED);
#endif
    assert((((uint64_t)(uintptr_t)verts) & ~((1ull << 44) - 1)) == 0);
    for (int i = 0; i < 256; ++i) verts[i] = (uint8_t)i;

    /* Three streams:
     *   slot 0: [0..16)
     *   slot 1: [48..64)
     *   slot 2: [12..52) -> bridges slot 0 and slot 1 into ONE contiguous range [0..64)! */
    uint8_t vb[3][16];
    make_vbuf(vb[0], verts + 0, 16, 1);
    make_vbuf(vb[1], verts + 48, 16, 1);
    make_vbuf(vb[2], verts + 12, 24, 2); /* reach=2: [12, 12 + 24 + 16 = 52] */
    hook_vertex_buffers(lcue, GNM_STAGE_VS, 0, 3, vb);

    const uint16_t indices[4] = {0, 1, 0xffff, 0xffff};
    hook_draw_index(dummy_ctx, 2, indices, 0);
    submit_list(dummy_ctx, 1);
    assert(captured_lists != NULL);

    /* Find the NC_DRAW command and check merged range_count == 1 and exact offsets. */
    int found_draw = 0;
    for (size_t at = 0; at < captured_lists->used;) {
        const NativeCommand *cmd = (const NativeCommand *)(captured_lists->data + at);
        if (cmd->op == NC_DRAW) {
            const NativeDraw *d = (const NativeDraw *)(cmd + 1);
            assert(d->index_bytes == 2 && d->vertex_count == 2);
            const NativeStream *s = (const NativeStream *)(d + 1);
            const NativeRange *r = (const NativeRange *)(s + d->stream_count);
            assert(d->stream_count == 3);
            assert(d->range_count == 1);
            assert(r[0].address == (uint64_t)(uintptr_t)verts);
            assert(r[0].bytes == 64);
            assert(s[0].range == 0 && s[0].offset == 0);
            assert(s[1].range == 0 && s[1].offset == 48);
            assert(s[2].range == 0 && s[2].offset == 12);
            found_draw = 1;
        }
        at += sizeof(*cmd) + cmd->bytes;
    }
    assert(found_draw == 1);
    while (captured_lists) {
        NativeList *next = captured_lists->next;
        native_list_free(captured_lists);
        captured_lists = next;
    }
#ifdef _WIN32
    VirtualFree(verts, 0, MEM_RELEASE);
#else
    munmap(verts, 4096);
#endif
}

/* Vertex buffer ending right at a page boundary before PROT_NONE must not over-read, and
 * 32-bit primitive-restart index 0xFFFFFFFF must not overflow vertex_count to 0. */
static void test_vertex_page_boundary_and_u32_restart_index(void) {
    captured_lists = NULL;
    uint8_t dummy_ctx[512] = {0};
    void *lcue = dummy_ctx + LCUE_OFFSET;

#ifdef _WIN32
    uint8_t *pages = VirtualAlloc((void *)0x14000000ull, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!pages) pages = VirtualAlloc(NULL, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(pages != NULL);
    DWORD old_prot = 0;
    assert(VirtualProtect(pages + 4096, 4096, PAGE_NOACCESS, &old_prot));
    uint8_t *verts = pages + 4096 - 16; /* 4 vertices * stride 4 = 16 bytes right up to guard page */
    memset(verts, 0x5a, 16);
#else
    /* 2 pages: page 1 RW, page 2 PROT_NONE. Place 4 x 4-byte vertices at exact end of page 1. */
    uint8_t *pages = mmap((void *)0x14000000ull, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(pages != MAP_FAILED);
    assert((((uint64_t)(uintptr_t)pages) & ~((1ull << 44) - 1)) == 0);
    assert(mprotect(pages + 4096, 4096, PROT_NONE) == 0);
    uint8_t *verts = pages + 4096 - 16; /* 4 vertices * stride 4 = 16 bytes right up to guard page */
    memset(verts, 0x5a, 16);
#endif

    uint8_t vb[16];
    make_vbuf(vb, verts, 4, 4); /* stride=4, count=4 -> 16 bytes total */
    hook_vertex_buffers(lcue, GNM_STAGE_VS, 0, 1, vb);

    /* 32-bit indices including 0xFFFFFFFF (primitive restart) must yield vertex_count == 4, not 0. */
    hook_index_size(dummy_ctx, 1, 0); /* 32-bit indices */
    const uint32_t indices[4] = {0, 1, 3, 0xFFFFFFFFu};
    hook_draw_index(dummy_ctx, 4, indices, 0);
    submit_list(dummy_ctx, 1);
    assert(captured_lists != NULL);

    int found_draw = 0;
    for (size_t at = 0; at < captured_lists->used;) {
        const NativeCommand *cmd = (const NativeCommand *)(captured_lists->data + at);
        if (cmd->op == NC_DRAW) {
            const NativeDraw *d = (const NativeDraw *)(cmd + 1);
            const NativeStream *s = (const NativeStream *)(d + 1);
            const NativeRange *r = (const NativeRange *)(s + d->stream_count);
            assert(d->vertex_count == 4);
            assert(d->range_count == 1);
            assert(r[0].bytes == 16);
            found_draw = 1;
        }
        at += sizeof(*cmd) + cmd->bytes;
    }
    assert(found_draw == 1);
    while (captured_lists) {
        NativeList *next = captured_lists->next;
        native_list_free(captured_lists);
        captured_lists = next;
    }
#ifdef _WIN32
    VirtualFree(pages, 0, MEM_RELEASE);
#else
    munmap(pages, 8192);
#endif
}

static void test_reuse_after_replay(void) {
    void *ctx = (void *)(uintptr_t)0x55660000;
    NativeList *first = of_context(ctx);
    first->index_bytes = 4;
    first->stream_mask = 1;
    first->fetch_known = 1;
    hook_draw_index(ctx, 0, NULL, 0);
    assert(first->commands == 1 && first->copied_bytes);
    uint8_t *data = first->data;
    submit_list(ctx, 1);
    assert(captured_lists == first);
    NativeList *second = of_context(ctx);
    hook_draw_index(ctx, 0, NULL, 0);
    assert(second->data != data);
    native_list_free(first);
    submit_list(ctx, 1);
    NativeList *third = of_context(ctx);
    assert(third->data == data && !third->used && !third->commands);
    assert(!third->draws && !third->copied_bytes && !third->draw_ns);
    assert(third->index_bytes == 2 && !third->stream_mask && !third->fetch_known);
    native_list_free(second);
    submit_list(ctx, 1);
    native_list_free(third);
    captured_lists = NULL;
}

static void test_repeated_fetch_rechecks_code_and_context(void) {
    uint8_t a[512], b[512];
    /* Load slot 2, fetch one component, return. */
    uint32_t code[] = {0xc0800108u, 0xe0000004u, 0, 0xbe802000u};
    const uintptr_t fetch = (uintptr_t)code;
    hook_vs(a + LCUE_OFFSET, NULL, 0, fetch, NULL);
    NativeList *first = of_context(a);
    assert(first->fetch_known && first->fetch_count == 1 && first->fetch_slot[0] == 2);
    assert(first->fetch_offset[0] == 4);
    code[1] += 4;
    hook_vs(b + LCUE_OFFSET, NULL, 0, fetch, NULL);
    NativeList *second = of_context(b);
    assert(second != first && second->fetch_offset[0] == 8);
    assert(of_context(a) == first && first->fetch_offset[0] == 4);
    hook_vs(a + LCUE_OFFSET, NULL, 0, fetch, NULL);
    assert(first->fetch_offset[0] == 8 && first->commands == 2 && second->commands == 1);
    submit_list(a, 0);
    submit_list(b, 1);
    assert(captured_lists == first && first->next == second);
    native_list_free(first);
    native_list_free(second);
    captured_lists = NULL;
}

static void test_diagnostic_commands_preserve_index_state(void) {
    uint8_t context[512];
    for (int full = 0; full <= 1; ++full) {
        dump_commands = full;
        profile_frames = 1;
        hook_depth_control(context, 1);
        hook_prim_setup(context, 1);
        hook_index_size(context, 1, 0);
        hook_draw_index(context, 0, NULL, 0);
        submit_list(context, 1);
        NativeList *list = captured_lists;
        assert(list->record_start_ns && list->commands == (full ? 4u : 1u));
        const NativeCommand *cmd = (const NativeCommand *)list->data;
        if (full) {
            assert(cmd->op == NC_DEPTH_CONTROL);
            cmd = (const NativeCommand *)(list->data + 3 * (sizeof(*cmd) + 8));
        }
        assert(cmd->op == NC_DRAW && ((const NativeDraw *)(cmd + 1))->index_bytes == 4);
        native_list_free(list);
        captured_lists = NULL;
    }
    dump_commands = profile_frames = 0;
}

int main(void) {
    test_concurrent_context_registration_no_duplicates();
    test_null_constants_and_empty_draw_are_safe();
    test_transitive_vertex_range_merge();
    test_vertex_page_boundary_and_u32_restart_index();
    test_reuse_after_replay();
    test_repeated_fetch_rechecks_code_and_context();
    test_diagnostic_commands_preserve_index_state();
    puts("Native renderer recorder tests passed");
    return 0;
}
