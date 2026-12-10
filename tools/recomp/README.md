# Unicorn Overlord ARM64 AOT Static Recompilation (`libuoaot.so`)

On x86-64 PCs (`vwport`), Unicorn Overlord's PS4 `eboot.bin` executes directly on the host CPU.
On **ARM64 Linux** and **Android (`arm64-v8a`, Snapdragon Adreno)**, `libvwcpu` (`cpu/guest_cpu_aot.cpp`)
executes an ahead-of-time (AOT) recompiled shared library (`libuoaot.so`) built from **your own**
legal dump of `eboot.bin` (CUSA36381 v01.04 or HK 1.05).

## ABI Contract (`cpu/guest_state.h`, ABI v2)
`libvwcpu` implements the exact `GuestState` (1472 bytes, `alignas(64)`) and table ABI v2 used by
PS4 FEX-IR -> LLVM -> ARM64 static recompilers (such as `Bloodborne-android-rebuild-tool`):
- `uint32_t bbr_abi_version` (`>= 2`)
- `uint64_t bbr_abi_flags` (bit 0 = `--resume-entries` enabled)
- `AotUnit bbr_units[]` / `uint32_t bbr_unit_count` (sorted by guest image offset)
- `AotFunc bbr_funcs[]` / `uint32_t bbr_func_count` (FDE function ranges)
- External runtime dispatcher: `void bbr_dispatch(GuestState *s)` exported by `libvwcpu.so`

## Mandatory Hook Slots (`uo_hooks.txt`)
All 29 Gnmx graphics library entry points in `uo_hooks.txt` are intercepted via `guest_cpu_hook_slot`
in `src/native_rec.c` without any runtime code patching. Pass `uo_hooks.txt` to your AOT recompiler
so each of those 29 entry points checks the hook slot (or dispatches through `bbr_dispatch`).

## Placement at Runtime
Place the compiled `libuoaot.so` at any of:
1. `VW_AOT_LIB=/path/to/libuoaot.so`
2. `<game_dir>/aot/libuoaot.so`
3. `<user_dir>/aot/libuoaot.so`
