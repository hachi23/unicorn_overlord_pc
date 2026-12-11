/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unit test for on-device AOT builder protocol parser and child-process orchestrator. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "android_builder.h"

int main(void) {
    VwBuildSnapshot s;
    memset(&s, 0, sizeof(s));
    s.state = VW_BUILD_RUNNING;

    assert(vw_builder_parse_line("noise line ignored", &s) == 0);
    assert(vw_builder_parse_line("UOR-PROGRESS scan 1 1", &s) == 1);
    assert(strcmp(s.stage, "scan") == 0);
    assert(fabsf(s.fraction - 0.01f) < 0.001f);

    assert(vw_builder_parse_line("BBR-PROGRESS compile 50 100", &s) == 1);
    assert(strcmp(s.stage, "compile") == 0);
    assert(s.done == 50 && s.total == 100);
    assert(fabsf(s.fraction - (0.05f + 0.93f * 0.5f)) < 0.001f);

    assert(vw_builder_parse_line("UOR-DONE 0", &s) == 1);
    assert(s.state == VW_BUILD_SUCCEEDED);
    assert(fabsf(s.fraction - 1.0f) < 0.001f);

    memset(&s, 0, sizeof(s));
    s.state = VW_BUILD_RUNNING;
    assert(vw_builder_parse_line("BBR-ERROR out of disk space", &s) == 1);
    assert(s.state == VW_BUILD_FAILED);
    assert(strstr(s.message, "out of disk space") != NULL);

    memset(&s, 0, sizeof(s));
    s.state = VW_BUILD_RUNNING;
    assert(vw_builder_parse_line("UOR-DONE 143", &s) == 1);
    assert(s.state == VW_BUILD_CANCELLED);

    /* Spawn a tiny mock worker executable and verify pipe progress + completion. */
    const char *script = "/tmp/vw_mock_recomp.sh";
    FILE *f = fopen(script, "wb");
    assert(f != NULL);
    fputs("#!/bin/sh\n"
          "echo 'UOR-PROGRESS scan 1 1'\n"
          "echo 'UOR-PROGRESS compile 64 64'\n"
          "echo 'UOR-DONE 0'\n", f);
    fclose(f);
    chmod(script, 0755);

    assert(vw_builder_start(script, "/tmp/boot.bin", "/tmp/game", NULL, NULL, "/tmp/out.so", 2) == 1);
    for (int i = 0; i < 200; ++i) {
        vw_builder_snapshot(&s);
        if (s.state != VW_BUILD_RUNNING) break;
        usleep(10000);
    }
    unlink(script);
    assert(s.state == VW_BUILD_SUCCEEDED);
    assert(fabsf(s.fraction - 1.0f) < 0.001f);

    puts("android builder: ok");
    return 0;
}
