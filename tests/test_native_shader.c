/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The shader container scan (src/native_shader.h ns_find_shaders) on hand-built containers:
 * header "Shdr", code starting with s_mov_b32 vcc_hi, n, then the "OrbShdr" footer; and the
 * translation of a hand-assembled shader, checked with spirv-val. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_shader.h"

enum { CONTAINER = 0xc0, HEADER = 0x10, CODE = 0x80, FOOTER = 0xa0 };

/* A pixel shader container at `at` with no slots or inputs and 8 code words; `length` is the
 * footer's code length in bytes (32 for these 8 words). */
static void container(uint8_t *image, size_t at, uint64_t hash, uint32_t length) {
    uint8_t *c = image + at;
    memset(c, 0, CONTAINER);
    memcpy(c + HEADER, "Shdr", 4);
    const uint32_t code[2] = {0xbeeb03ffu, (FOOTER - CODE) / 8 - 1};
    memcpy(c + CODE, code, sizeof(code));
    memcpy(c + FOOTER, "OrbShdr", 7);
    const uint32_t bits = 0u << 2 | length << 8;   /* type 0: pixel shader */
    memcpy(c + FOOTER + 8, &bits, 4);
    memcpy(c + FOOTER + 16, &hash, 8);
}

typedef struct { int calls; uint32_t last_hash, last_words; } Seen;
static void found(const NsShader *shader, void *user) {
    Seen *seen = user;
    ++seen->calls;
    seen->last_hash = shader->hash;
    seen->last_words = shader->code_words;
}

static Seen scan(const uint8_t *image, size_t size, int *failed) {
    Seen seen = {0};
    const int count = ns_find_shaders((const uint32_t *)image, size, found, &seen, failed);
    assert(count == seen.calls);
    return seen;
}

static void a_good_container_is_found(void) {
    static uint8_t image[CONTAINER] __attribute__((aligned(4)));
    container(image, 0, 0x1234abcd, 32);
    int failed = -1;
    const Seen seen = scan(image, sizeof(image), &failed);
    assert(seen.calls == 1 && failed == 0);
    assert(seen.last_hash == 0x1234abcd && seen.last_words == 8);
}

static void large_pixel_shader_is_found(void) {
    enum { DISTANCE = 67576, LENGTH = 67512 };
    static uint8_t image[CONTAINER + DISTANCE] __attribute__((aligned(4)));
    container(image, 0, 0x1234abcd, LENGTH);
    memmove(image + CODE + DISTANCE, image + FOOTER, CONTAINER - FOOTER);
    memset(image + FOOTER, 0, CONTAINER - FOOTER);
    const uint32_t offset = DISTANCE / 8 - 1;
    memcpy(image + CODE + 4, &offset, 4);
    int failed;
    const Seen seen = scan(image, sizeof(image), &failed);
    assert(seen.calls == 1 && !failed && seen.last_words == LENGTH / 4);
}

static void a_length_past_the_footer_is_a_failure(void) {
    static uint8_t image[CONTAINER] __attribute__((aligned(4)));
    container(image, 0, 0x1234abcd, 0x1000);   /* 4 KiB of code claimed, 32 bytes there */
    int failed = -1;
    const Seen seen = scan(image, sizeof(image), &failed);
    assert(seen.calls == 0 && failed == 1);
}

/* Each hash once, also after thousands of shaders (the game has 1731). */
static void a_repeated_hash_is_found_once(void) {
    enum { DISTINCT = 5000 };
    const size_t size = (size_t)(DISTINCT + 1) * CONTAINER;
    uint8_t *image = aligned_alloc(4, size);
    for (uint32_t i = 0; i < DISTINCT; ++i) container(image, (size_t)i * CONTAINER, 0x10000 + i, 32);
    container(image, (size_t)DISTINCT * CONTAINER, 0x10000 + DISTINCT - 1, 32);   /* the last again */
    int failed = -1;
    const Seen seen = scan(image, size, &failed);
    assert(seen.calls == DISTINCT && failed == 0);
    free(image);
}

/* A pixel shader that writes 1.0 to colour target 0, assembled by hand:
 *   s_mov_b32 vcc_hi, 3 (the length marker every game shader starts with)
 *   v_mov_b32 v0, 1.0
 *   exp mrt0 v0, v0, v0, v0 done vm
 *   s_endpgm */
static const uint32_t white_ps[] = {0xbeeb03ffu, 3, 0x7e0002f2u, 0xf800180fu, 0x00000000u, 0xbf810000u};

/* 1 when spirv-val accepts the module (Vulkan 1.3 rules, as the renderer loads it). */
static int valid_spirv(const uint32_t *module, uint32_t words) {
    char path[] = "/tmp/native-shader-test-XXXXXX";
    const int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "wb");
    fwrite(module, 4, words, f);
    fclose(f);
    char command[256];
    snprintf(command, sizeof(command), "spirv-val --target-env vulkan1.3 %s", path);
    const int status = system(command);
    remove(path);
    if (status == 127 << 8) {
        fputs("spirv-val not found (SPIRV-Tools): needed to check the translator\n", stderr);
        exit(1);
    }
    return status == 0;
}

static void a_pixel_shader_translates_to_valid_spirv(void) {
    NsShader shader;
    memset(&shader, 0, sizeof(shader));
    shader.hash = 0xfeedf00d;
    shader.code = white_ps;
    shader.code_words = sizeof(white_ps) / 4;
    uint32_t original_words;
    char original_error[256];
    uint32_t *original = ns_translate(&shader, &original_words, original_error, sizeof(original_error));
    assert(original && valid_spirv(original, original_words));
    free(original);
    /* Also exercise reciprocal square root and median with an absolute source. */
    static const uint32_t ops[] = {0xbeeb03ffu, 4, 0x7e0002f2u, 0x7e005d00u,
                                   0xd2ae0200u, 0x04020100u, 0xf800180fu, 0, 0xbf810000u};
    shader.code = ops;
    shader.code_words = sizeof(ops) / 4;
    uint32_t words = 0;
    char error[256];
    uint32_t *module = ns_translate(&shader, &words, error, sizeof(error));
    if (!module) fprintf(stderr, "translation failed: %s\n", error);
    assert(module && words > 5 && module[0] == 0x07230203u);
    assert(valid_spirv(module, words));
    free(module);
}

/* An instruction the translator does not know is reported at its own word offset. */
static void an_unknown_instruction_is_reported_where_it_is(void) {
    static const uint32_t code[] = {0xbeeb03ffu, 3, 0x7e0002f2u, 0xc400180fu, 0, 0xbf810000u};   /* word 3: not GCN */
    NsShader shader;
    memset(&shader, 0, sizeof(shader));
    shader.code = code;
    shader.code_words = sizeof(code) / 4;
    uint32_t words = 0;
    char error[256];
    uint32_t *module = ns_translate(&shader, &words, error, sizeof(error));
    assert(!module && words == 0);
    assert(strstr(error, "instruction at 3 "));
}

/* Disassembly: a scalar compare has no destination, so its sources come first. */
static void a_compare_disassembles_without_a_leading_comma(void) {
    static const uint32_t code[] = {0xbf040100u};   /* s_cmp_lt_i32 s0, s1 */
    NsInst inst;
    assert(ns_decode(code, 1, 0, &inst));
    char text[128];
    ns_print(&inst, text, sizeof(text));
    assert(strstr(text, "S_CMP_LT_I32") == text);
    const char *operands = text + strlen("S_CMP_LT_I32");
    while (*operands == ' ') ++operands;
    assert(strcmp(operands, "s0, s1") == 0);
}

/* Truncated Shdr header right before code must fail cleanly without reading past the buffer. */
static void a_truncated_header_fails_safely(void) {
    uint8_t buf[64] __attribute__((aligned(4)));
    memset(buf, 0, sizeof(buf));
    memcpy(buf + 4, "Shdr", 4);
    const uint32_t code[2] = {0xbeeb03ffu, 0};
    memcpy(buf + 8, code, sizeof(code));
    memcpy(buf + 16, "OrbShdr", 7);
    const uint32_t bits = 0u << 2 | 8u << 8;
    const uint64_t hash = 0x7777;
    memcpy(buf + 24, &bits, 4);
    memcpy(buf + 32, &hash, 8);
    int failed = -1;
    const Seen seen = scan(buf, 16 + 32, &failed);
    assert(seen.calls == 0 && failed == 1);
}

/* Export semantic 30 maps to location 15 == INDEX_LOCATION: must fail instead of invalid SPIR-V. */
static void conflicting_index_location_and_duplicate_inputs_are_rejected(void) {
    static const uint32_t vs_code[] = {0x7e0002f2u, 0xf80000cfu, 0, 0xf8001a0fu, 0, 0xbf810000u};
    NsShader vs;
    memset(&vs, 0, sizeof(vs));
    vs.vertex = 1;
    vs.code = vs_code;
    vs.code_words = sizeof(vs_code) / 4;
    vs.exports[0] = 30;
    vs.export_count = 1;
    uint32_t words = 0;
    char error[256];
    assert(ns_translate(&vs, &words, error, sizeof(error)) == NULL);

    /* PS with two attributes sharing semantic 16 (location 1) both read via v_interp_p2_f32. */
    static const uint32_t ps_code[] = {
        0xc8000000u, /* v_interp_p1_f32 v0, v0, attr0.x */
        0xc8010000u, /* v_interp_p2_f32 v0, v0, attr0.x */
        0xc8000400u, /* v_interp_p1_f32 v0, v0, attr1.x */
        0xc8010400u, /* v_interp_p2_f32 v0, v0, attr1.x */
        0xf800180fu, 0, 0xbf810000u
    };
    NsShader ps;
    memset(&ps, 0, sizeof(ps));
    ps.code = ps_code;
    ps.code_words = sizeof(ps_code) / 4;
    ps.inputs[0] = 16;
    ps.inputs[1] = 16;
    ps.input_count = 2;
    assert(ns_translate(&ps, &words, error, sizeof(error)) == NULL);
}

/* VS fetch targeting v255 with 2 components must fail cleanly without out-of-bounds write. */
static void vgpr_out_of_range_is_rejected(void) {
    static const uint32_t code[] = {0xbe802100u, 0xbf810000u};
    NsShader vs;
    memset(&vs, 0, sizeof(vs));
    vs.vertex = 1;
    vs.code = code;
    vs.code_words = sizeof(code) / 4;
    vs.slots[0] = (NsSlot){NS_SUB_PTR_FETCH_SHADER, 0, 0, 0};
    vs.slot_count = 1;
    vs.inputs[0] = (255u << 8) | (2u << 16);
    vs.input_count = 1;
    uint32_t words = 0;
    char error[256];
    assert(ns_translate(&vs, &words, error, sizeof(error)) == NULL);
}

/* Batching draws with different firstInstance into vkCmdDrawIndexedIndirect shares a subgroup
 * across draws; broadcasting gl_InstanceIndex corrupts every draw after lane 0. Dynamic bindless
 * texture/sampler indexing also requires SampledImageArrayDynamicIndexing + NonUniform. */
static void indirect_batch_index_is_not_broadcast_and_bindless_is_nonuniform(void) {
    /* Minimal PS sampling texture slot 0 + sampler slot 0:
     *   s_mov_b32 vcc_hi, 5
     *   v_mov_b32 v0, 0.5 (0x3f000000 -> literal)
     *   v_mov_b32 v1, 0.5
     *   image_sample v[0:3], v[0:1], s[0:7], s[8:11] dmask:0xf
     *   exp mrt0 v0, v1, v2, v3 done vm
     *   s_endpgm */
    static const uint32_t ps_code[] = {
        0xbeeb03ffu, 6,
        0x7e0002ffu, 0x3f000000u,
        0x7e0202ffu, 0x3f000000u,
        0xf0800f00u, 0x00400000u, /* Same slot, different UVs on the next sample. */
        0xf0800f00u, 0x00400000u, /* image_sample (op=0x20), dmask=0xf, vaddr=v0, vdata=v0, srsrc=s0, ssamp=s8 */
        0xf800180fu, 0x03020100u,
        0xbf810000u
    };
    NsShader ps;
    memset(&ps, 0, sizeof(ps));
    ps.hash = 0x12345678u;
    ps.code = ps_code;
    ps.code_words = sizeof(ps_code) / 4;
    ps.slots[0] = (NsSlot){NS_IMM_RESOURCE, 0, 0, 0};
    ps.slots[1] = (NsSlot){NS_IMM_SAMPLER, 0, 8, 0};
    ps.slot_count = 2;
    uint32_t words = 0;
    char error[256];
    uint32_t *module = ns_translate(&ps, &words, error, sizeof(error));
    if (!module) fprintf(stderr, "translation failed: %s\n", error);
    assert(module && words > 5);
    assert(valid_spirv(module, words));

    unsigned sampled_images = 0, samples = 0;
    int has_broadcast_first = 0, has_dyn_idx = 0, has_nonuniform_cap = 0, has_nonuniform_dec = 0;
    for (uint32_t i = 5; i < words;) {
        const uint32_t wc = module[i] >> 16, op = module[i] & 0xffffu;
        assert(wc >= 1 && i + wc <= words);
        if (op == 86) ++sampled_images;
        if (op == 87) ++samples;
        if (op == 338 /* OpGroupNonUniformBroadcastFirst */) has_broadcast_first = 1;
        if (op == 17 /* OpCapability */ && wc >= 2) {
            if (module[i + 1] == 22 /* SampledImageArrayDynamicIndexing */) has_dyn_idx = 1;
            if (module[i + 1] == 5304 /* SampledImageArrayNonUniformIndexing */) has_nonuniform_cap = 1;
        }
        if (op == 71 /* OpDecorate */ && wc >= 3 && module[i + 2] == 5300 /* NonUniform */) has_nonuniform_dec = 1;
        i += wc;
    }
    assert(sampled_images == 1 && samples == 2);
    assert(!has_broadcast_first);
    assert(has_dyn_idx);
    assert(has_nonuniform_cap);
    assert(has_nonuniform_dec);
    free(module);
}

/* Backward s_cbranch_execz must be rejected instead of silently dropped as BR_SKIP. */
static void backward_execz_branch_is_rejected(void) {
    static const uint32_t code[] = {
        0xbeeb03ffu, 2,
        0x7e0002f2u,        /* v_mov_b32 v0, 1.0 */
        0xbf88fffeu,        /* s_cbranch_execz -2 (backward) */
        0xbf810000u         /* s_endpgm */
    };
    NsShader ps;
    memset(&ps, 0, sizeof(ps));
    ps.code = code;
    ps.code_words = sizeof(code) / 4;
    uint32_t words = 0;
    char error[256];
    assert(ns_translate(&ps, &words, error, sizeof(error)) == NULL);
}

int main(void) {
    a_good_container_is_found();
    large_pixel_shader_is_found();
    a_length_past_the_footer_is_a_failure();
    a_repeated_hash_is_found_once();
    a_pixel_shader_translates_to_valid_spirv();
    an_unknown_instruction_is_reported_where_it_is();
    a_compare_disassembles_without_a_leading_comma();
    a_truncated_header_fails_safely();
    conflicting_index_location_and_duplicate_inputs_are_rejected();
    vgpr_out_of_range_is_rejected();
    indirect_batch_index_is_not_broadcast_and_bindless_is_nonuniform();
    backward_execz_branch_is_rejected();
    puts("native shader containers: ok");
    return 0;
}
