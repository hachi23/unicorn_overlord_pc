# SPDX-License-Identifier: GPL-2.0-or-later
"""Translate known Switch save name keys to PS4 keys (issue #132)."""
from pathlib import Path
import re
import struct

MASK = (1 << 64) - 1
K0, K1, K2, K3 = 0xc3a5c85c97cb3127, 0xb492b66fbe98f273, 0x9ae16a3b2f90404f, 0xc949d7c7509e6557


def _rotate(x, n):
    x &= MASK
    return ((x >> n) | (x << (64 - n))) & MASK


def _mix(x):
    x &= MASK
    return x ^ (x >> 47)


def _pair(a, b):
    k = 0x9ddfea08eb382d69
    return (_mix((_mix((a ^ b) * k) ^ b) * k) * k) & MASK


def switch_key(name):
    """Old libc++ CityHash for the 4..64 byte identifiers we scan."""
    n = len(name)
    if not 4 <= n <= 64:
        raise ValueError('unsupported identifier length')
    if n <= 8:
        # The Switch ABI truncates this shift to 32 bits, even on AArch64.
        a = int.from_bytes(name[:4], 'little')
        return _pair(n + ((a << 3) & 0xffffffff), int.from_bytes(name[-4:], 'little'))

    def word(i):
        return struct.unpack_from('<Q', name, i)[0]

    if n <= 16:
        return _pair(word(0), _rotate(word(-8) + n, n)) ^ word(-8)
    if n <= 32:
        a, b, c, d = word(0) * K1, word(8), word(-8) * K2, word(-16) * K0
        return _pair(_rotate(a - b, 43) + _rotate(c, 30) + d,
                     a + _rotate(b ^ K3, 20) - c + n)

    def half(a, b, c, z):
        r = _rotate(a + z, 52) + _rotate(a, 37)
        a += b
        r += _rotate(a, 7)
        a += c
        return (a + z) & MASK, (r + _rotate(a, 31)) & MASK

    vf, vs = half(word(0) + (n + word(-16)) * K0, word(8), word(16), word(24))
    wf, ws = half(word(16) + word(-32), word(-24), word(-16), word(24) + word(-8))
    r = _mix((vf + ws) * K2 + (wf + vs) * K0)
    return (_mix(r * K0 + vs) * K2) & MASK


def ps4_key(name):
    value = 0xcbf29ce484222325
    for byte in name:
        value = ((value ^ byte) * 0x100000001b3) & MASK
    return value


# NUL-terminated identifiers, including Japanese names. Avoid arbitrary binary
# suffixes and skip long strings instead of hashing a truncated name.
IDENTIFIER = re.compile(rb'(?:^|\x00)([A-Za-z0-9_\x80-\xff]{4,64})(?=\x00)')


def add_names(keys, data):
    add_identifiers(keys, {m[1] for m in IDENTIFIER.finditer(data)})


def add_identifiers(keys, names):
    for name in names:
        try:
            if not name.decode('utf-8').isidentifier():
                continue
        except UnicodeDecodeError:
            continue
        source, target = switch_key(name), ps4_key(name)
        if keys.setdefault(source, target) != target:
            keys[source] = None  # ambiguous, never guess


def add_overworld_names(keys, game_dir):
    """Gathering point names are in the compiled map script, outside the executable."""
    import cpk
    for filename in ('UnicornPatch.CPK', 'Unicorn.CPK'):
        try:
            archive = cpk.Archive(cpk.child_file(game_dir, filename))
            script = archive.extract('Script/Fl_OW.asb')
        except (OSError, KeyError, ValueError, IndexError, struct.error):
            continue
        # Script identifiers can be length-prefixed rather than NUL-terminated.
        names = {name for name in re.findall(rb'[A-Za-z0-9_\x80-\xff]+', script)
                 if 4 <= len(name) <= 64}
        # Adjacent script strings can run together when the next encoded
        # length is itself a letter or digit. Only accept known map prefixes.
        for match in re.finditer(rb'(.)(FL_OW_|ST_OW_|TK_)', script, re.DOTALL):
            start = match.start(2)
            length = match[1][0]
            if length >= 128 or length & 1:
                continue
            end = start + length // 2
            if match.end() < end <= len(script):
                names.add(script[start:end])
        add_identifiers(keys, names)
        break


def dictionary(eboot=None, game_dir=None):
    keys = {}
    # Confirmed examples from #132 also work without a prepared eboot.
    add_names(keys, 'TK_B04港町\0TK_B05城塞都市\0ST_OW_F_1\0'.encode())
    if eboot:
        eboot = Path(eboot)
        if eboot.is_file():
            add_names(keys, eboot.read_bytes())
    if game_dir:
        add_overworld_names(keys, game_dir)
    return keys


def translate(save, base, source=None):
    """Update aligned known keys in place. Leave the Load list header untouched."""
    keys = base.copy()
    add_names(keys, save if source is None else source)
    count = 0
    for offset, (value,) in enumerate(struct.iter_unpack('<Q', memoryview(save)[0x48:]), 0x48 // 8):
        if value:
            replacement = keys.get(value)
            if replacement is not None and replacement != value:
                struct.pack_into('<Q', save, offset * 8, replacement)
                count += 1
    return count
