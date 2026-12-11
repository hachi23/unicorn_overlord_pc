#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Patch upstream Bloodborne-android-rebuild-tool to support Unicorn Overlord
(G3PROBE5 boot-linked.bin + 5 Unicorn Overlord PRXs)."""
from pathlib import Path
import sys


def main() -> None:
    if len(sys.argv) < 2:
        sys.exit("usage: apply_uo_patch.py <uo-recomp-dir>")
    elf_cpp = Path(sys.argv[1]) / "src" / "elf_image.cpp"
    text = elf_cpp.read_text(encoding="utf-8")

    old_magic = 'memcmp(bf.data(), "BBPROBE5", 8)'
    new_magic = '(memcmp(bf.data(), "BBPROBE5", 8) && memcmp(bf.data(), "G3PROBE5", 8))'
    if old_magic not in text:
        sys.exit(f"Could not find {old_magic} in {elf_cpp}")
    text = text.replace(old_magic, new_magic, 1)

    old_prx = 'mi.name = m < names.size() ? names[m] : (m == 0 ? "libc.prx" : "libSceFios2.prx");'
    new_prx = (
        'static constexpr const char* kUoPrxs[] = {'
        '"libc.prx", "libSceFios2.prx", "libSceNpToolkit2.prx", '
        '"libSceNpCppWebApi.prx", "libSceJobManager.prx"}; '
        'mi.name = m < names.size() ? names[m] : (m < 5 ? kUoPrxs[m] : "libSceFios2.prx");'
    )
    if old_prx not in text:
        sys.exit(f"Could not find PRX fallback line in {elf_cpp}")
    text = text.replace(old_prx, new_prx, 1)

    elf_cpp.write_text(text, encoding="utf-8")
    print(f"Patched {elf_cpp} for Unicorn Overlord (G3PROBE5 + 5 PRXs)")


if __name__ == "__main__":
    main()
