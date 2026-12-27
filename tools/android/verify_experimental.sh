#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Pass the APK and the previous channel APK. Both must be trusted local files.
set -euo pipefail
apk=${1:?Expected new APK}
previous=${2:?Expected previous APK}
certificate() {
    apksigner verify --print-certs "$1" | sed -n 's/^Signer #1 certificate SHA-256 digest: //p'
}
signer=$(certificate "$apk")
[[ -n $signer && $signer == "$(certificate "$previous")" ]] || {
    echo "Signing certificate changed. Existing users cannot update." >&2
    exit 1
}
python3 - "$apk" "$previous" <<'PY'
import re
import struct
import subprocess
import sys
import zipfile


def version(path):
    info = subprocess.check_output(['aapt', 'dump', 'badging', path], text=True)
    if path == sys.argv[1] and "android.permission.MANAGE_EXTERNAL_STORAGE" in info:
        sys.exit("Use the document picker instead of all-files access")
    match = re.search(r"package: name='com.vwport.unicornoverlord' versionCode='(\d+)' versionName='([^']+)'", info)
    if not match:
        sys.exit(f'Unexpected package in {path}')
    return int(match[1]), match[2]


apk, previous = sys.argv[1:]
code, name = version(apk)
if code <= version(previous)[0] or 'experimental' not in name.lower():
    sys.exit('Expected a newer experimental version')
libraries = {'libmain', 'libc++_shared', 'libuopkg', 'libuorecomp', 'libmain_hook',
             'libhook_impl', 'libfile_redirect_hook', 'libgsl_alloc_hook'}
with zipfile.ZipFile(apk) as archive:
    files = set(archive.namelist())
    required = {f'lib/arm64-v8a/{lib}.so' for lib in libraries}
    if required != {f for f in files if f.startswith('lib/') and f.endswith('.so')}:
        sys.exit('Unexpected native libraries or ABI')
    for path in required:
        data = archive.read(path)
        if data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', data, 18)[0] != 183:
            sys.exit(f'{path} is not arm64')
        start, = struct.unpack_from('<Q', data, 32)
        stride, count = struct.unpack_from('<HH', data, 54)
        headers = [struct.unpack_from('<II6Q', data, start + i * stride) for i in range(count)]
        loads = [h for h in headers if h[0] == 1]
        if not loads or any(h[-1] < 16384 or (h[2] - h[3]) % 16384 for h in loads):
            sys.exit(f'{path} lacks 16 KiB page support')
    for path in ('bundle/helpers-aarch64.o', 'bundle/libbbcpu-stub.so', 'bundle/libm.so',
                 'bundle/libclang_rt.builtins-aarch64-android.a', 'licenses/NOTICES.txt',
                 'variants/uo_hooks_hk105.txt', 'variants/uo_hooks_v0104.txt'):
        if 'assets/' + path not in files or not archive.getinfo('assets/' + path).file_size:
            sys.exit(f'Empty asset {path}')
    if any(f.lower().endswith(('.pkg', '.cpk', '.uomod', '.pchtxt', '/eboot.bin', '/boot-linked.bin')) for f in files):
        sys.exit('Game or mod files in APK')
    if archive.testzip() is not None:
        sys.exit('Bad APK checksum')
print(f'{name} ({code}) passed signature, upgrade, arm64, alignment and asset checks')
PY
