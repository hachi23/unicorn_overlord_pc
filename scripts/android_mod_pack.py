# SPDX-License-Identifier: GPL-2.0-or-later
"""Stream a merged CPK overlay as literal bytes and references to unchanged game records."""
import hashlib
import os
from pathlib import Path
import struct
import tempfile

import cpk

# Indices are part of the UOM1 format. Never accept an archive path from the pack.
ARCHIVES = ('UnicornPatch.CPK', 'Unicorn.CPK', 'Unicorn_CN.CPK', 'Unicorn_TW.CPK',
            'Unicorn_US.CPK', 'Unicorn_FR.CPK', 'Unicorn_ES.CPK', 'Unicorn_DE.CPK',
            'Unicorn_IT.CPK', 'Unicorn_KO.CPK')


def _write_archive(out, index, source, merged):
    size = merged.stat().st_size
    out.write(struct.pack('>BQ', index, size))
    digest = hashlib.sha256()
    original = cpk.Archive(source).files if source.is_file() else {}
    files = cpk.Archive(merged).files
    with merged.open('rb') as new, open(source if original else os.devnull, 'rb') as old:
        def emit(end, reference=None):
            while new.tell() < end:
                data = new.read(min(1024 * 1024, end - new.tell()))
                if not data:
                    raise ValueError('Truncated merged archive')
                digest.update(data)
                offset = -1
                if reference is not None:
                    old.seek(reference)
                    if old.read(len(data)) == data:
                        offset = reference
                    reference += len(data)
                out.write(struct.pack('>qI', offset, len(data)))
                if offset == -1:
                    out.write(data)

        for name, (start, length, _) in sorted(files.items(), key=lambda item: item[1][0]):
            if start < new.tell() or start + length > size:
                raise ValueError(f'Invalid CPK extent for {name}')
            emit(start)
            row = original.get(name)
            emit(start + length, row[0] if row and row[1] == length else None)
        emit(size)
    out.write(digest.digest())


def export(game, overlay, output):
    game, overlay, output = map(Path, (game, overlay, output))
    changed = []
    for item in overlay.iterdir():
        base = game / item.name
        if base.exists() and item.samefile(base):
            continue
        if item.name not in ARCHIVES or not item.is_file():
            raise ValueError(f'Android packs only support merged game archives, found {item.name}')
        changed.append((ARCHIVES.index(item.name), base, item))
    if not changed:
        raise ValueError('No changed game archives to export')
    if output.exists() or output.is_symlink():
        raise ValueError('Choose a new output filename')
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        temp = Path(tmp) / 'overlay.uomod'
        with temp.open('wb') as out:
            out.write(b'UOM1' + bytes([len(changed)]))
            for entry in sorted(changed):
                _write_archive(out, *entry)
        temp.replace(output)
