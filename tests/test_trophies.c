/* SPDX-License-Identifier: GPL-2.0-or-later */
#undef NDEBUG
#include "../src/runtime_online.c"
#include <assert.h>
#include <sys/stat.h>

const char *runtime_file_user_dir(void) { return ""; }

int main(void) {
    const char *tmp = getenv("TMPDIR");
    char dir[1024], path[1024], staging[1030];
    int length = snprintf(dir, sizeof dir, "%s/uo-pc-trophy-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    assert(length > 0 && (size_t)length < sizeof dir);
    assert(mkdtemp(dir) && !setenv("VW_TROPHY_DIR", dir, 1));
    assert(trophy_path(path, sizeof path));
    assert(runtime_online_resolve("28xmRUFao68#libSceNpTrophy") == (uintptr_t)trophy_unlock);
    assert(runtime_online_resolve("LHuSmO3SLd8#libSceNpTrophy") == (uintptr_t)trophy_unlock_state);

    int ctx, handle;
    assert(!trophy_context(&ctx, 1, 0, 0) && !trophy_handle(&handle));
    assert(!trophy_register(ctx, handle, 0));

    int id, platinum;
    const char *names[51];
    uint64_t ticks[51];
    assert(vw_trophy_list(names, ticks, 51, 0) == 51);
    assert(!strcmp(names[1], "Hidden trophy") && !strcmp(names[17], "It's a Start"));
    assert(!strcmp(vw_trophy_desc(1, 0), "Details hidden until unlocked."));
    assert(strstr(vw_trophy_desc(1, 1), "The Unicorn Ring") != NULL);
    assert(strstr(vw_trophy_desc(17, 0), "15 quests") != NULL);
    assert(strstr(vw_trophy_desc(0, 0), "Obtained all other trophies") != NULL);
    assert(vw_trophy_list(names, ticks, 51, 1) == 51 && !strcmp(names[1], "The Unicorn Ring"));
    assert(!vw_trophy_pending());

    /* Fail safely when atomic temp path cannot be created (preserve storage). */
    snprintf(staging, sizeof staging, "%s.tmp", path);
    assert(!mkdir(staging, 0700));
    assert(trophy_unlock(ctx, handle, 1, &platinum) == TROPHY_IO && platinum == -1);
    assert(!vw_trophy_pending() && !vw_trophy_pop(&id) && !rmdir(staging));

    /* Platinum cannot be unlocked directly; out-of-range id is rejected. */
    assert(trophy_unlock(ctx, handle, 0, &platinum) && platinum == -1);
    assert(trophy_unlock(ctx, handle, 51, NULL) == BAD_TROPHY);

    /* Unlock all 50 regular trophies and confirm automatic Platinum award + queue order. */
    struct { uint64_t size; uint32_t total, platinum, gold, silver, bronze, percent; } game = { .size = sizeof game };
    struct { uint64_t size; int32_t id, grade; uint64_t guard; } info = { .size = 16, .guard = 123 };
    for (int i = 1; i <= 50; ++i) {
        assert(!trophy_unlock(ctx, handle, i, &platinum) && platinum == (i == 50 ? 0 : -1));
        assert(vw_trophy_pending());
        assert(trophy_unlock(ctx, handle, i, NULL) != 0);
        assert(!trophy_info(ctx, handle, i, &info, NULL));
        assert(info.id == i && info.grade == vw_trophy_grade(i) && info.guard == 123);
        if (i == 16) {
            assert(!trophy_game_info(ctx, handle, NULL, &game));
            assert(game.total == 16 && game.gold == 1 && game.silver == 4 && game.bronze == 11);
        }
    }
    for (int i = 1; i <= 51; ++i) {
        assert(vw_trophy_pending());
        assert(vw_trophy_pop(&id) && id == i % 51);
    }
    assert(!vw_trophy_pending() && !vw_trophy_pop(&id));

    /* Reload from disk and verify persistence of all 51 trophies + hidden name reveal. */
    trophy_loaded = 0;
    memset(trophy_ticks, 0, sizeof trophy_ticks);
    assert(!trophy_game_info(ctx, handle, NULL, &game));
    assert(vw_trophy_list(names, ticks, 51, 0) == 51 && !strcmp(names[1], "The Unicorn Ring"));
    assert(strstr(vw_trophy_desc(1, 0), "The Unicorn Ring") != NULL);
    assert(game.total == 51 && game.platinum == 1 && game.gold == 2 &&
           game.silver == 10 && game.bronze == 38 && game.percent == 100);
    assert(trophy_unlock(ctx, handle, 49, NULL) && !vw_trophy_pop(&id));

    /* Reject truncated/corrupt file safely without overwriting. */
    assert(!truncate(path, 2));
    trophy_loaded = 0;
    assert(trophy_unlock(ctx, handle, 1, NULL) == TROPHY_IO);
    assert(!unlink(path));

    /* Retroactive save-sync evaluator + sequential Steam-style batch unlock. */
    trophy_loaded = 0;
    trophy_head = trophy_tail = 0;
    memset(trophy_ticks, 0, sizeof trophy_ticks);

    /* Corrupt/wrong-size/wrong-magic/wrong-version files return 0 without creating trophies.bin. */
    uint8_t tiny[16] = {0};
    assert(uo_trophy_mask_from_buffers(tiny, sizeof tiny, tiny, sizeof tiny) == 0);
    char bad_save[1040], good_save[1040], good_global[1040];
    snprintf(bad_save, sizeof bad_save, "%s/bad.data", dir);
    snprintf(good_save, sizeof good_save, "%s/good.data", dir);
    snprintf(good_global, sizeof good_global, "%s/good.global", dir);
    {
        FILE *f = fopen(bad_save, "wb");
        assert(f && fwrite(tiny, 1, sizeof tiny, f) == sizeof tiny && !fclose(f));
        assert(vw_trophy_sync_save(bad_save, bad_save) == 0);
        struct stat st;
        assert(stat(path, &st) != 0); /* trophies.bin untouched */
    }

    /* Build a synthetic PS4 save + global data with known milestones. */
    uint8_t *save = (uint8_t *)calloc(1, UO_SAVE_SIZE);
    assert(save != NULL);
    memcpy(save + 4, "UCSD", 4);
    uint32_t ver = UO_SAVE_VERSION, q3 = UO_QUEST_CLEARED;
    int32_t renown = 5000, dining = 10;
    memcpy(save + 8, &ver, 4);
    memcpy(save + UO_SAVE_RENOWN_OFF, &renown, 4);
    memcpy(save + UO_SAVE_DINING_OFF, &dining, 4);
    /* Mark 150 quests cleared (including main quests 5, 16, 44 and 20 treasures 149..168). */
    for (uint32_t q = 0; q < 130; ++q)
        memcpy(save + UO_SAVE_QUESTS_OFF + (size_t)q * 4u, &q3, 4);
    for (uint32_t t = 0; t < 20; ++t)
        memcpy(save + UO_SAVE_QUESTS_OFF + (size_t)(UO_SAVE_TREASURES_START + t) * 4u, &q3, 4);

    uint8_t global[UO_GLOBAL_MIN_SIZE] = {0};
    memcpy(global + 4, "UCSG", 4);
    memcpy(global + 8, &ver, 4);
    global[UO_GLOBAL_CLEARED_ONCE_OFF] = 1;

    /* Wrong magic / wrong version on full-size buffer returns 0. */
    save[4] = 'X';
    assert(uo_trophy_mask_from_buffers(save, UO_SAVE_SIZE, NULL, 0) == 0);
    save[4] = 'U';
    uint32_t bad_ver = 1;
    memcpy(save + 8, &bad_ver, 4);
    assert(uo_trophy_mask_from_buffers(save, UO_SAVE_SIZE, NULL, 0) == 0);
    memcpy(save + 8, &ver, 4);

    /* File-based vw_trophy_sync_save unlocks all 27 milestones atomically. */
    {
        FILE *fs = fopen(good_save, "wb"), *fg = fopen(good_global, "wb");
        assert(fs && fwrite(save, 1, UO_SAVE_SIZE, fs) == UO_SAVE_SIZE && !fclose(fs));
        assert(fg && fwrite(global, 1, sizeof global, fg) == sizeof global && !fclose(fg));
    }
    int expected_ids[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 15, 17, 18, 19, 20, 21,
                          30, 40, 41, 42, 43, 44, 45, 46, 47};
    int expected_n = (int)(sizeof expected_ids / sizeof *expected_ids);
    assert(vw_trophy_sync_save(good_save, good_global) == expected_n);
    uint64_t saved_tick_1 = trophy_ticks[1];
    assert(saved_tick_1 != 0);
    /* Idempotent: re-syncing unlocks 0 and preserves original timestamps. */
    assert(vw_trophy_sync_save(good_save, good_global) == 0);
    assert(trophy_ticks[1] == saved_tick_1);
    /* Sequential Steam-style queue order matches expected_ids in ascending order. */
    for (int i = 0; i < expected_n; ++i) {
        assert(vw_trophy_pending());
        assert(vw_trophy_pop(&id) && id == expected_ids[i]);
    }
    assert(!vw_trophy_pending());

    /* Unlocking all remaining 1..50 via sync auto-awards Platinum (0) LAST in queue. */
    uint64_t all50 = ((1ULL << TROPHY_COUNT) - 1ULL) & ~1ULL;
    int rem = vw_trophy_sync_mask(all50);
    assert(rem == (50 - expected_n) + 1);
    int popped = 0, last_id = -1;
    while (vw_trophy_pop(&id)) {
        last_id = id;
        ++popped;
    }
    assert(popped == rem && last_id == 0);

    free(save);
    assert(!unlink(bad_save) && !unlink(good_save) && !unlink(good_global));
    assert(!unlink(path) && !rmdir(dir));
    puts("trophies test: ok");
    return 0;
}
