#!/usr/bin/env python3
"""Exercise remote access and the QR screen with a simulated relay and LVGL pointer."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
desktop = root / 'build/desktop'
flags = (['sdl2-config', '--cflags', '--libs'] if shutil.which('sdl2-config')
         else ['pkg-config', '--cflags', '--libs', 'sdl2'])
with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / 'remote_gui'
    subprocess.run([
        *shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=gnu11', '-O2',
        '-ffunction-sections', '-fdata-sections',
        '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections',
        '-DPANEL_DESKTOP', '-DLV_KCONFIG_IGNORE',
        f'-DLV_CONF_PATH="{root / "targets/desktop/lv_conf.h"}"',
        '-I', root / 'main', '-I', root / 'main/relay', '-I', desktop / '_deps/lvgl-src',
        root / 'tests/test_remote_gui.c', desktop / '_deps/lvgl-build/lib/liblvgl.a',
        *shlex.split(subprocess.check_output(flags, text=True)), '-lm', '-o', binary,
    ], check=True)
    for size in ('720', '480'):
        subprocess.run([binary, size], check=True, timeout=10)
