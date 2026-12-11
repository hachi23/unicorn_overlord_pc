# SPDX-License-Identifier: GPL-2.0-or-later
"""Byte-for-byte differential parity tests for C++ src/prepare_boot.cpp vs Python
scripts/prepare.py + scripts/link_modules.py + scripts/content_profile.py."""
from paths import ROOT
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path
import prepare
import link_modules
import content_profile


def build_sfo(entries):
    keys = bytearray()
    vals = bytearray()
    table = bytearray()
    for k, v in entries:
        koff = len(keys)
        keys += k.encode('ascii') + b'\0'
        while len(vals) % 4:
            vals += b'\0'
        voff = len(vals)
        if isinstance(v, int):
            raw = struct.pack('<I', v)
            fmt, sz, cap = 0x404, 4, 4
        else:
            raw = v.encode('utf-8') + b'\0'
            fmt, sz, cap = 0x204, len(raw), len(raw)
        vals += raw
        table += struct.pack('<HHIII', koff, fmt, sz, cap, voff)
    keys_off = 20 + len(table)
    vals_off = keys_off + len(keys)
    while vals_off % 4:
        keys += b'\0'
        vals_off += 1
    hdr = struct.pack('<4sIIII', b'\0PSF', 0x101, keys_off, vals_off, len(entries))
    return bytes(hdr + table + keys + vals)


def build_self(code, *, libs, mods, syms, relocs=(), entry=0, has_tls=False, has_procparam=False, init_off=0):
    # Build dynlibdata blob: strings, symtab, jmprel (empty), rela
    strtab = bytearray(b'\0')
    str_map = {'': 0}

    def add_str(s):
        if s not in str_map:
            str_map[s] = len(strtab)
            strtab.extend(s.encode('ascii') + b'\0')
        return str_map[s]

    dyn = []
    for tag, lid, ver, name in libs:
        dyn.append((tag, (lid << 48) | (ver << 32) | add_str(name)))
    for tag, mid, ver, name in mods:
        dyn.append((tag, (mid << 48) | (ver << 32) | add_str(name)))
    if init_off:
        dyn.append((12, init_off))

    sym_bytes = bytearray(24)  # null symbol 0
    for name, info, shndx, val, sz in syms:
        sym_bytes += struct.pack('<IBBHQQ', add_str(name), info, 0, shndx, val, sz)

    rela_bytes = bytearray()
    for target, kind, sym_idx, addend in relocs:
        rela_bytes += struct.pack('<QQq', target, (sym_idx << 32) | kind, addend)

    blob = bytearray()
    str_off = len(blob)
    blob += strtab
    while len(blob) % 8:
        blob += b'\0'
    sym_off = len(blob)
    blob += sym_bytes
    jmp_off = len(blob)
    rela_off = len(blob)
    blob += rela_bytes

    dyn.extend([
        (0x61000035, str_off), (0x61000037, len(strtab)),
        (0x61000039, sym_off), (0x6100003f, len(sym_bytes)),
        (0x61000029, jmp_off), (0x6100002d, 0),
        (0x6100002f, rela_off), (0x61000031, len(rela_bytes)),
        (0, 0),
    ])
    dyn_bytes = b''.join(struct.pack('<QQ', t, v) for t, v in dyn)

    code_bytes = bytearray(code)
    if len(code_bytes) < 0x100:
        code_bytes += bytes(0x100 - len(code_bytes))

    phdrs = [
        (1, 5, 0x1000, 0, 0, len(code_bytes), len(code_bytes), 0x1000),  # PT_LOAD RX
        (0x61000000, 4, 0x2000, 0, 0, len(blob), 0, 16),                 # PT_SCE_DYNLIBDATA
        (2, 4, 0x3000, 0, 0, len(dyn_bytes), len(dyn_bytes), 8),         # PT_DYNAMIC
    ]
    if has_tls:
        phdrs.append((7, 4, 0x1000 + 0x80, 0x80, 0x80, 16, 32, 16))
    if has_procparam:
        phdrs.append((0x61000001, 4, 0x1000 + 0xc0, 0xc0, 0xc0, 16, 16, 8))

    self_segs = [
        (0, code_bytes),
        (1, blob),
        (2, dyn_bytes),
    ]
    base = 32 + len(self_segs) * 32
    elf_hdr_size = 64 + len(phdrs) * 56
    data_start = (base + elf_hdr_size + 0xff) & ~0xff

    out = bytearray(data_start)
    out[:4] = b'O\x15=\x1d'
    struct.pack_into('<H', out, 24, len(self_segs))
    struct.pack_into('<16sHHIQQQIHHHHHH', out, base,
                     b'\x7fELF\x02\x01\x01\x09', 0xfe10, 62, 1, entry, 64, 0, 0, 64, 56, len(phdrs), 0, 0, 0)
    for i, ph in enumerate(phdrs):
        struct.pack_into('<IIQQQQQQ', out, base + 64 + i * 56, *ph)
    for i, (ph_idx, payload) in enumerate(self_segs):
        off = len(out)
        out += payload
        flags = 0x800 | (ph_idx << 20)
        struct.pack_into('<QQQQ', out, 32 + i * 32, flags, off, len(payload), len(payload))
    return bytes(out)


class PrepareBootParityTests(unittest.TestCase):
    def test_cpp_prepare_matches_python_byte_for_byte_with_5_prxs(self):
        cli = ROOT / 'out' / 'prepare-boot-cli'
        if not cli.exists():
            self.skipTest('out/prepare-boot-cli not built (run bash build.sh --test)')

        modules = (
            'libc.prx',
            'libSceFios2.prx',
            'libSceNpToolkit2.prx',
            'libSceNpCppWebApi.prx',
            'libSceJobManager.prx',
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            game = root / 'game'
            (game / 'sce_module').mkdir(parents=True)
            (game / 'sce_sys').mkdir(parents=True)
            (game / 'dvdroot_ps4').mkdir(parents=True)

            (game / 'sce_sys' / 'param.sfo').write_bytes(build_sfo([
                ('APP_VER', '01.04'),
                ('TITLE', 'Unicorn Overlord'),
                ('TITLE_ID', 'CUSA36381'),
                ('USER_DEFINED_PARAM_1', 13),
                ('USER_DEFINED_PARAM_2', 0),
                ('USER_DEFINED_PARAM_3', 0),
                ('USER_DEFINED_PARAM_4', 0xffffffff),
                ('VERSION', '01.00'),
            ]))

            # eboot.bin: contains mov rax, fs:[0] (should be patched to gs:[0]),
            # an import from libc, an import from libSceLibcInternal (fallback to libc),
            # an import from libSceFios2, and an unresolved host import.
            eboot_code = bytearray(0x100)
            eboot_code[0x10:0x19] = bytes.fromhex('64488b042500000000')
            (game / 'eboot.bin').write_bytes(build_self(
                eboot_code,
                libs=[
                    (0x61000015, 0, 1, 'libc'),
                    (0x61000015, 1, 1, 'libSceLibcInternal'),
                    (0x61000015, 2, 1, 'libSceFios2'),
                    (0x61000015, 3, 1, 'libkernel'),
                ],
                mods=[
                    (0x6100000f, 0, 1, 'libc'),
                    (0x6100000f, 1, 1, 'libSceFios2'),
                    (0x6100000f, 2, 1, 'libkernel'),
                ],
                syms=[
                    ('bzQExy189ZI#A#A', 0x12, 0, 0, 0),  # _init_env from libc
                    ('libcFn11111#B#A', 0x12, 0, 0, 0),  # libSceLibcInternal fallback -> libc
                    ('fiosFn22222#C#B', 0x12, 0, 0, 0),  # from libSceFios2
                    ('kernFn33333#D#C', 0x12, 0, 0, 0),  # unresolved host import
                ],
                relocs=[
                    (0x20, 8, 0, 0x10),
                    (0x28, 7, 1, 0),
                    (0x30, 7, 2, 0),
                    (0x38, 7, 3, 0),
                    (0x40, 7, 4, 0),
                ],
                entry=0x10,
                has_tls=True,
                has_procparam=True,
            ))

            # libc.prx: _init_env at offset 0 is 0xC3 (RET), exports libcFn11111, has PT_TLS + DTPMOD64 reloc
            libc_code = bytearray(0x100)
            libc_code[0] = 0xc3
            libc_code[0x10:0x19] = bytes.fromhex('64488b042500000000')
            (game / 'sce_module' / 'libc.prx').write_bytes(build_self(
                libc_code,
                libs=[(0x61000013, 0, 1, 'libc')],
                mods=[(0x6100000d, 0, 1, 'libc')],
                syms=[
                    ('bzQExy189ZI#A#A', 0x12, 1, 0, 1),
                    ('libcFn11111#A#A', 0x12, 1, 0x20, 4),
                    ('', 0x03, 1, 0, 0),  # STT_SECTION for DTPMOD64
                ],
                relocs=[(0x40, 16, 3, 0)],
                has_tls=True,
                init_off=0x10,
            ))

            # libSceFios2.prx + 3 remaining profile PRXs
            for idx, mname in enumerate(modules[1:], start=1):
                libname = mname[:-4]
                mcode = bytearray(0x100)
                mcode[0] = 0xc3
                syms = [(f'fiosFn22222#A#A' if idx == 1 else f'modFn{idx}00000#A#A', 0x12, 1, 0, 1)]
                (game / 'sce_module' / mname).write_bytes(build_self(
                    mcode,
                    libs=[(0x61000013, 0, 1, libname)],
                    mods=[(0x6100000d, 0, 1, libname)],
                    syms=syms,
                    has_tls=(idx == 1),
                    init_off=0,
                ))

            py_out = root / 'py_out'
            prepare.prepare(game, py_out)
            link_modules.link(game, py_out, modules)
            content_profile.prepare(game, py_out, sku='full')

            cpp_boot = root / 'cpp-boot-linked.bin'
            cpp_cont = root / 'cpp-content.bin'
            r = subprocess.run([str(cli), str(game), str(cpp_boot), str(cpp_cont)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(cpp_boot.read_bytes(), (py_out / 'boot-linked.bin').read_bytes())
            self.assertEqual(cpp_cont.read_bytes(), (py_out / 'content.bin').read_bytes())

            # Malformed / encrypted SELF must be rejected cleanly.
            bad_game = root / 'bad_game'
            (bad_game / 'sce_module').mkdir(parents=True)
            (bad_game / 'eboot.bin').write_bytes(b'NOT_A_SELF')
            rb = subprocess.run([str(cli), str(bad_game), str(root / 'bad.bin')],
                                capture_output=True, text=True)
            self.assertNotEqual(rb.returncode, 0)
            self.assertIn('SELF', rb.stderr)


if __name__ == '__main__':
    unittest.main()
