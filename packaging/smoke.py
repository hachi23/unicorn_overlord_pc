# SPDX-License-Identifier: GPL-2.0-or-later
"""Run with the packaged launcher's --script option without game files."""
import sys
import tempfile
import tkinter
from pathlib import Path

import graphics_options
import launch_panel
import mod_manager
import save_library

runtime = Path(sys._MEIPASS) / 'runtime'
assert (runtime / 'VERSION').read_text().strip()
assert (runtime / 'bin' / ('vwport.exe' if sys.platform == 'win32' else 'vwport')).is_file()
assert tkinter.Tcl().eval('info patchlevel')
assert launch_panel.Panel and mod_manager.ModManagerModel
pad = launch_panel.Pad()
try:
    pad.poll()
finally:
    pad.close()
assert not any(p.suffix.lower() in {'.cpk', '.pkg', '.prx'} or
               p.name.lower() in {'eboot.elf', 'eboot.bin', 'ucsavefile.data'} for p in runtime.rglob('*'))
with tempfile.TemporaryDirectory() as folder:
    options = {}
    graphics_options.safe_launch(options, Path(folder))
    assert graphics_options.read_ini(options['VW_CONFIG'])['render_resolution'] == '720p'
    assert not save_library.slots(Path(folder))
Path(sys.argv[1]).write_text('ok')
