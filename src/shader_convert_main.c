/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Standalone conversion for PC packages using the v1.7.0 native renderer.
 * Compile together with native_shader.c and native_shader_spirv.c. */
#include "native_shader.h"
#include <stdio.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: shader-convert eboot.bin output-directory\n");
        return 2;
    }
    return ns_convert_all(argv[1], argv[2]) > 0 ? 0 : 1;
}
