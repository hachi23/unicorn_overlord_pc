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
    assert(!unlink(path) && !rmdir(dir));
    puts("trophies test: ok");
    return 0;
}
