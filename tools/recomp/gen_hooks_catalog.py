#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate upstream FEX-IR AOT hook catalogs (v01.04 and HK 1.05) from tools/recomp/uo_hooks.txt."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent.parent
SRC = ROOT / "tools" / "recomp" / "uo_hooks.txt"
OUT_DIR = ROOT / "android" / "app" / "src" / "main" / "assets" / "variants"


def generate(src: Path = SRC, out_dir: Path = OUT_DIR) -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    v0104_lines = [
        "# SPDX-License-Identifier: GPL-2.0-or-later",
        "# Generated from tools/recomp/uo_hooks.txt (Unicorn Overlord CUSA36381 v01.04)",
    ]
    hk105_lines = [
        "# SPDX-License-Identifier: GPL-2.0-or-later",
        "# Generated from tools/recomp/uo_hooks.txt (Unicorn Overlord CUSA36381 HK 1.05)",
    ]
    count = 0
    for raw in src.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        v04_hex, hk_hex, name, mode = line.split()
        v04 = int(v04_hex, 16)
        hk = int(hk_hex, 16)
        kind = "regs"
        v0104_lines.append(f"hook {v04:x} 5 {kind} # {name} ({mode})")
        hk105_lines.append(f"hook {hk:x} 5 {kind} # {name} ({mode})")
        count += 1
    p_v04 = out_dir / "uo_hooks_v0104.txt"
    p_hk = out_dir / "uo_hooks_hk105.txt"
    p_v04.write_text("\n".join(v0104_lines) + "\n", encoding="utf-8")
    p_hk.write_text("\n".join(hk105_lines) + "\n", encoding="utf-8")
    print(f"Generated {count} hooks -> {p_v04.name}, {p_hk.name}")
    return p_v04, p_hk


if __name__ == "__main__":
    generate()
