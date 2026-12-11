/* SPDX-License-Identifier: GPL-2.0-or-later */
/* On-device AOT builder orchestrator (Android / Linux).
 * Spawns <nativeLibraryDir>/libuorecomp.so off the render thread, parses flushed
 * UOR-PROGRESS / UOR-ERROR / UOR-DONE lines over a pipe, supports SIGTERM cancellation
 * (preserving completed shards for --resume), and exposes thread-safe UI snapshots. */
#ifndef VW_ANDROID_BUILDER_H
#define VW_ANDROID_BUILDER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VW_BUILD_IDLE = 0,
    VW_BUILD_RUNNING = 1,
    VW_BUILD_SUCCEEDED = 2,
    VW_BUILD_FAILED = 3,
    VW_BUILD_CANCELLED = 4,
} VwBuildState;

typedef struct {
    VwBuildState state;
    char stage[32];
    uint64_t done;
    uint64_t total;
    float fraction;        /* Overall 0.0 .. 1.0 weighted progress */
    char message[256];
    int exit_code;
} VwBuildSnapshot;

/* Parses a single stdout line from libuorecomp.so (UOR-PROGRESS / UOR-ERROR / UOR-DONE)
 * into a snapshot (pure function, directly unit-testable on all platforms).
 * Returns 1 if the line updated the snapshot, 0 if ignored. */
int vw_builder_parse_line(const char *line, VwBuildSnapshot *snap);

/* Starts an asynchronous on-device build using worker_exe (e.g. <nativeLibraryDir>/libuorecomp.so).
 * Returns 1 if started, 0 if already running or invalid arguments. */
int vw_builder_start(const char *worker_exe, const char *boot_path, const char *game_dir,
                     const char *bundle_dir, const char *variants_dir,
                     const char *out_so_path, int jobs);

/* Sends SIGTERM to the active worker (preserving completed shards for --resume). */
void vw_builder_cancel(void);

/* Copies the current thread-safe progress snapshot. */
void vw_builder_snapshot(VwBuildSnapshot *out);

#ifdef __cplusplus
}
#endif

#endif /* VW_ANDROID_BUILDER_H */
