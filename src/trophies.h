/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Local offline PS4-style trophy store for Unicorn Overlord (Linux, Windows & Android).
 * Included inside src/runtime_online.c. Persists 51 SceRtcTick unlock timestamps in
 * <VW_TROPHY_DIR or user_dir>/trophies.bin using atomic temp-file replacement, and feeds
 * a lock-free unlock queue to the Vulkan ImGui overlay for PS4-style notifications. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <sys/time.h>
#include <unistd.h>
#endif

extern const char *runtime_file_user_dir(void);
#include "unicorn_trophy_sync.h"

static const char *const trophy_names[] = {
    "Almighty Unicorn", "The Unicorn Ring", "The Priestess, Abducted", "Another Prince",
    "Heir to the Dragonlands", "O'er Wood and Water", "The Witch's Word", "Legacy of the Lion Kings",
    "A Fleeting Dream", "Bound by Sacred Oath", "The Holy March", "Unicorn Overlord",
    "Dying Breath of an Empire Fallen", "Rite of Covenant", "The Six Sages", "Peace in Our Time",
    "The Sovereign's Path", "It's a Start", "A Hero's Journey", "Liberator of Nations",
    "Legendary Champion", "Savior of Fevrith", "The Three-Headed Beast", "Four's a Crowd",
    "Five-Star Performance", "Overkill", "Seasoned Fighter", "Master of Arms",
    "Bonds of Friendship", "Master Architect", "Foodie", "Well-Oiled Machine",
    "Master Tactician", "Scholar", "Sage", "Encyclopedist", "Class Action", "Explorer",
    "Veteran Traveler", "World Traveler", "Treasure Hunter", "Treasure Collector", "Treasure Master",
    "Nascent Days", "Whispers in the Streets", "Growing Cries of Revolution", "Beloved by All",
    "History Shall Speak their Names", "Finder of Fowl", "Beware their Rage", "Champion of the Coliseum"
};
static const char *const trophy_descs[] = {
    "Obtained all other trophies.",
    "Cleared the main quest \"The Unicorn Ring\".",
    "Cleared the main quest \"The Priestess, Abducted\".",
    "Cleared the main quest \"Another Prince\".",
    "Cleared the main quest \"Heir to the Dragonlands\".",
    "Cleared the main quest \"O'er Wood and Water\".",
    "Cleared the main quest \"The Witch's Word\".",
    "Cleared the main quest \"Legacy of the Lion Kings\".",
    "Cleared the main quest \"A Fleeting Dream\".",
    "Cleared the main quest \"Bound by Sacred Oath\".",
    "Cleared the main quest \"The Holy March\".",
    "Cleared the main quest \"Unicorn Overlord\".",
    "Cleared the main quest \"Dying Breath of an Empire Fallen\".",
    "Performed the Rite of Covenant at the Altar of the Palevian Orthodoxy.",
    "Visited all six sanctuaries across Fevrith.",
    "Defeated Galerius and brought peace back to Fevrith.",
    "Witnessed the true ending of Unicorn Overlord.",
    "Cleared 15 quests.",
    "Cleared 45 quests.",
    "Cleared 80 quests.",
    "Cleared 120 quests.",
    "Cleared 150 quests.",
    "Defeated an enemy unit with 3 or more combatants in one battle.",
    "Defeated an enemy unit with 4 or more combatants in one battle.",
    "Defeated an enemy unit with 5 combatants in one battle.",
    "Dealt 100 or more damage in a single attack.",
    "Raised a character's level to 20.",
    "Raised a character's level to 40.",
    "Reached maximum Rapport between two allies.",
    "Restored 50 towns across Fevrith.",
    "Dined at taverns 20 times.",
    "Expanded a unit to 5 slots.",
    "Unlocked all 10 unit formations.",
    "Filled 25% of the Archive.",
    "Filled 50% of the Archive.",
    "Filled 80% of the Archive.",
    "Registered 50 classes in the Class Registry.",
    "Explored 30% of the Fevrith world map.",
    "Explored 60% of the Fevrith world map.",
    "Explored 100% of the Fevrith world map.",
    "Found 10 buried treasures using treasure maps.",
    "Found 20 buried treasures using treasure maps.",
    "Found 30 buried treasures using treasure maps.",
    "Reached Renown Rank D.",
    "Reached Renown Rank C.",
    "Reached Renown Rank B.",
    "Reached Renown Rank A.",
    "Reached Renown Rank S.",
    "Returned all runaway chickens to their coop.",
    "Uncovered the secret of the stone carvings.",
    "Became champion of the Coliseum."
};
enum { TROPHY_COUNT = sizeof trophy_names / sizeof *trophy_names };

/* Grade values match the PS4 guest ABI (1=Platinum, 2=Gold, 3=Silver, 4=Bronze). */
int vw_trophy_grade(int id) {
    switch (id) {
    case 0: return 1;
    case 16: case 50: return 2;
    case 11: case 12: case 13: case 15: case 21: case 29:
    case 35: case 39: case 42: case 47: return 3;
    default: return id > 0 && id < TROPHY_COUNT ? 4 : 0;
    }
}

static int trophy_hidden(int id) {
    return (id >= 1 && id <= 16) || (id >= 48 && id <= 50);
}

#define BAD_TROPHY ((int32_t)0x8055160e)
#define TROPHY_IO  ((int32_t)0x80551601)

static pthread_mutex_t trophy_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t trophy_ticks[TROPHY_COUNT];
static int trophy_loaded;
static int trophy_queue[TROPHY_COUNT];
static int trophy_head, trophy_tail;

static uint64_t trophy_now_ticks(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t100ns = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    /* 1601-01-01 to 0001-01-01 is 50,491,123,200 seconds. */
    return (t100ns / 10ULL) + 50491123200000000ULL;
#else
    struct timeval now;
    gettimeofday(&now, NULL);
    /* 1970-01-01 to 0001-01-01 is 62,135,596,800 seconds. */
    return ((uint64_t)now.tv_sec + 62135596800ULL) * 1000000ULL + (uint64_t)now.tv_usec;
#endif
}

static int trophy_path(char *out, size_t size) {
    const char *dir = getenv("VW_TROPHY_DIR");
    if (!dir || !*dir) dir = runtime_file_user_dir();
    if (!dir || !*dir) return 0;
    int n = snprintf(out, size, "%s/trophies.bin", dir);
    return n > 0 && (size_t)n < size;
}

static int trophy_load_locked(void) {
    if (trophy_loaded) return 1;
    char path[1024];
    if (!trophy_path(path, sizeof path)) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        memset(trophy_ticks, 0, sizeof trophy_ticks);
        return trophy_loaded = 1;
    }
    int ok = fread(trophy_ticks, sizeof trophy_ticks, 1, f) == 1 && fgetc(f) == EOF;
    fclose(f);
    if (!ok) memset(trophy_ticks, 0, sizeof trophy_ticks);
    return trophy_loaded = ok;
}

static int trophy_save_locked(void) {
    char path[1024], temp[1030];
    if (!trophy_path(path, sizeof path)) return 0;
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *f = fopen(temp, "wb");
    if (!f) return 0;
#ifdef _WIN32
    int ok = fwrite(trophy_ticks, sizeof trophy_ticks, 1, f) == 1 && !fflush(f) && !_commit(_fileno(f));
    if (fclose(f) || !ok || !MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(temp);
        return 0;
    }
#else
    int ok = fwrite(trophy_ticks, sizeof trophy_ticks, 1, f) == 1 && !fflush(f) && !fsync(fileno(f));
    if (fclose(f) || !ok || rename(temp, path)) {
        unlink(temp);
        return 0;
    }
#endif
    return 1;
}

int vw_trophy_pending(void) {
    return __atomic_load_n(&trophy_head, __ATOMIC_ACQUIRE) !=
           __atomic_load_n(&trophy_tail, __ATOMIC_ACQUIRE);
}

const char *vw_trophy_pop(int *id) {
    int head = __atomic_load_n(&trophy_head, __ATOMIC_RELAXED);
    if (head == __atomic_load_n(&trophy_tail, __ATOMIC_ACQUIRE)) return NULL;
    *id = trophy_queue[head];
    __atomic_store_n(&trophy_head, head + 1, __ATOMIC_RELEASE);
    return trophy_names[*id];
}

static int trophy_all_regular_earned_locked(void) {
    if (trophy_ticks[0]) return 0;
    for (int i = 1; i < TROPHY_COUNT; ++i)
        if (!trophy_ticks[i]) return 0;
    return 1;
}

static ABI int32_t trophy_unlock(int32_t ctx, int32_t handle, int32_t id, int32_t *platinum) {
    if (platinum) *platinum = -1;
    if (ctx <= 0 || handle <= 0) return TROPHY_INVALID;
    if (id < 0 || id >= TROPHY_COUNT) return BAD_TROPHY;
    if (!id) return (int32_t)0x8055160d;
    pthread_mutex_lock(&trophy_lock);
    int32_t result = 0;
    if (!trophy_load_locked()) result = TROPHY_IO;
    else if (trophy_ticks[id]) result = (int32_t)0x8055160c;
    else {
        trophy_ticks[id] = trophy_now_ticks();
        int complete = trophy_all_regular_earned_locked();
        if (complete) trophy_ticks[0] = trophy_ticks[id];
        if (!trophy_save_locked()) {
            trophy_ticks[id] = 0;
            if (complete) trophy_ticks[0] = 0;
            result = TROPHY_IO;
        } else {
            int tail = __atomic_load_n(&trophy_tail, __ATOMIC_RELAXED);
            trophy_queue[tail++] = id;
            if (complete) {
                trophy_queue[tail++] = 0;
                if (platinum) *platinum = 0;
            }
            __atomic_store_n(&trophy_tail, tail, __ATOMIC_RELEASE);
            printf("Runtime: trophy %d unlocked (%s)\n", id, trophy_names[id]);
        }
    }
    pthread_mutex_unlock(&trophy_lock);
    return result;
}

static ABI int32_t trophy_unlock_state(int32_t ctx, int32_t handle, uint32_t *flags, uint32_t *count) {
    if (!flags || !count || ctx <= 0 || handle <= 0) return TROPHY_INVALID;
    memset(flags, 0, 16);
    *count = 0;
    pthread_mutex_lock(&trophy_lock);
    if (trophy_load_locked()) {
        *count = TROPHY_COUNT;
        for (int i = 0; i < TROPHY_COUNT; ++i)
            if (trophy_ticks[i]) flags[i / 32] |= 1u << (i % 32);
    }
    pthread_mutex_unlock(&trophy_lock);
    return *count ? 0 : TROPHY_IO;
}

/* Respect the caller's versioned structure size, including older short buffers. */
static void trophy_copy(void *out, const void *src, size_t length) {
    if (!out) return;
    uint64_t size;
    memcpy(&size, out, 8);
    if (size <= 8 || size > 4096) return;
    memset((char *)out + 8, 0, size - 8);
    memcpy((char *)out + 8, src, size - 8 < length ? size - 8 : length);
}

static ABI int32_t trophy_info(int32_t ctx, int32_t handle, int32_t id, void *details, void *data) {
    if (ctx <= 0 || handle <= 0) return TROPHY_INVALID;
    if (id < 0 || id >= TROPHY_COUNT) return BAD_TROPHY;
    struct { int32_t id, grade, group, hidden; char name[128]; } d = {
        id, vw_trophy_grade(id), -1, trophy_hidden(id), ""
    };
    snprintf(d.name, sizeof d.name, "%s", trophy_names[id]);
    pthread_mutex_lock(&trophy_lock);
    int ok = trophy_load_locked();
    uint64_t tick = trophy_ticks[id];
    pthread_mutex_unlock(&trophy_lock);
    if (!ok) return TROPHY_IO;
    struct { int32_t id, unlocked; uint64_t tick; } progress = {id, !!tick, tick};
    trophy_copy(details, &d, sizeof d);
    trophy_copy(data, &progress, sizeof progress);
    return 0;
}

static ABI int32_t trophy_game_info(int32_t ctx, int32_t handle, void *details, void *data) {
    uint32_t flags[4], count;
    int32_t err = trophy_unlock_state(ctx, handle, flags, &count);
    if (err) return err;
    struct { uint32_t groups, total, platinum, gold, silver, bronze; char title[32]; } d = {
        1, TROPHY_COUNT, 1, 2, 10, 38, "Unicorn Overlord"
    };
    uint32_t earned = (uint32_t)(__builtin_popcount(flags[0]) + __builtin_popcount(flags[1]));
    uint32_t progress[] = {earned, 0, 0, 0, 0, earned * 100 / count};
    for (int i = 0; i < TROPHY_COUNT; ++i)
        if (flags[i / 32] & (1u << (i % 32))) ++progress[vw_trophy_grade(i)];
    trophy_copy(details, &d, sizeof d);
    trophy_copy(data, progress, sizeof progress);
    return 0;
}

int vw_trophy_list(const char **names, uint64_t *ticks, int capacity, int reveal) {
    if (capacity < TROPHY_COUNT) return 0;
    pthread_mutex_lock(&trophy_lock);
    int ok = trophy_load_locked();
    if (ok) {
        for (int i = 0; i < TROPHY_COUNT; ++i)
            names[i] = !reveal && !trophy_ticks[i] && trophy_hidden(i) ? "Hidden trophy" : trophy_names[i];
        memcpy(ticks, trophy_ticks, sizeof trophy_ticks);
    }
    pthread_mutex_unlock(&trophy_lock);
    return ok ? TROPHY_COUNT : 0;
}

const char *vw_trophy_desc(int id, int reveal) {
    if (id < 0 || id >= TROPHY_COUNT) return "";
    pthread_mutex_lock(&trophy_lock);
    int ok = trophy_load_locked();
    int earned = ok && trophy_ticks[id] != 0;
    pthread_mutex_unlock(&trophy_lock);
    if (!reveal && !earned && trophy_hidden(id)) return "Details hidden until unlocked.";
    return trophy_descs[id];
}

/* Batch-unlock all trophies set in `mask` (bits 1..TROPHY_COUNT-1), persisting once
 * and enqueueing newly unlocked trophies sequentially (Steam-style, Platinum last). */
int vw_trophy_sync_mask(uint64_t mask) {
    int added_ids[TROPHY_COUNT];
    int added = 0, total_earned = 0;
    pthread_mutex_lock(&trophy_lock);
    if (!trophy_load_locked()) {
        pthread_mutex_unlock(&trophy_lock);
        return 0;
    }
    uint64_t now = trophy_now_ticks();
    for (int i = 1; i < TROPHY_COUNT; ++i) {
        if ((mask & (1ULL << i)) && !trophy_ticks[i]) {
            trophy_ticks[i] = now;
            added_ids[added++] = i;
        }
    }
    if (!added) {
        pthread_mutex_unlock(&trophy_lock);
        return 0;
    }
    int complete = trophy_all_regular_earned_locked();
    if (complete) {
        trophy_ticks[0] = now;
        added_ids[added++] = 0;
    }
    if (!trophy_save_locked()) {
        for (int i = 0; i < added; ++i) trophy_ticks[added_ids[i]] = 0;
        pthread_mutex_unlock(&trophy_lock);
        return 0;
    }
    int tail = __atomic_load_n(&trophy_tail, __ATOMIC_RELAXED);
    for (int i = 0; i < added; ++i) {
        if (tail < TROPHY_COUNT) trophy_queue[tail++] = added_ids[i];
    }
    __atomic_store_n(&trophy_tail, tail, __ATOMIC_RELEASE);
    for (int i = 0; i < TROPHY_COUNT; ++i)
        if (trophy_ticks[i]) ++total_earned;
    pthread_mutex_unlock(&trophy_lock);
    printf("Runtime: synced %d trophies from save (%d/%d earned)\n", added, total_earned, TROPHY_COUNT);
    return added;
}

int vw_trophy_sync_save(const char *save_path, const char *global_path) {
    uint64_t mask = uo_trophy_mask_from_files(save_path, global_path);
    return mask ? vw_trophy_sync_mask(mask) : 0;
}

int vw_trophy_scan_all_saves(void) {
    const char *user_dir = runtime_file_user_dir();
    if (!user_dir || !*user_dir) return 0;
    char global_path[1024];
    int n = snprintf(global_path, sizeof global_path, "%s/savedata/1/CUSA36381/GLOBALDATA/UCGLOBALDATA.DAT", user_dir);
    if (n <= 0 || (size_t)n >= sizeof global_path) return 0;
    uint64_t mask = uo_trophy_mask_from_files(NULL, global_path);
    for (int slot = 0; slot < 100; ++slot) {
        char save_path[1024];
        n = snprintf(save_path, sizeof save_path, "%s/savedata/1/CUSA36381/SAVEDATA%d/UCSAVEFILE.DATA", user_dir, slot);
        if (n > 0 && (size_t)n < sizeof save_path)
            mask |= uo_trophy_mask_from_files(save_path, NULL);
    }
    return mask ? vw_trophy_sync_mask(mask) : 0;
}
