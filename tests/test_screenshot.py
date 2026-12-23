#!/usr/bin/env python3
"""Render real LVGL snapshots and verify BMP orientation, colors and row padding.

Uses the configured desktop LVGL library; no panel, relay or pump connection.
"""
from pathlib import Path
import os
import shlex
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
build = root / 'build/desktop'
with tempfile.TemporaryDirectory(prefix='heisha-screenshot-') as folder:
    work = Path(folder)
    binary = work / 'screenshot'
    flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'sdl2'], text=True))
    subprocess.run([
        *shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=c11', '-Wall', '-Wextra', '-Werror',
        '-DLV_KCONFIG_IGNORE', f'-DLV_CONF_PATH="{root / "targets/desktop/lv_conf.h"}"',
        '-I', str(root / 'main'), '-I', str(build / '_deps/lvgl-src'),
        str(root / 'tests/test_screenshot.c'), str(root / 'main/panel_screenshot.c'),
        str(build / '_deps/lvgl-build/lib/liblvgl.a'), *flags, '-lm', '-o', str(binary),
    ], check=True)
    for size in (480, 720, 303):
        path = work / f'{size}.bmp'
        subprocess.run([str(binary), str(size), str(path)], check=True, timeout=15)
        data = path.read_bytes()
        stride = (size * 2 + 3) & ~3
        assert data[:2] == b'BM' and struct.unpack_from('<I', data, 2)[0] == len(data)
        assert len(data) == 66 + stride * size
        assert struct.unpack_from('<ii', data, 18) == (size, -size)
        assert struct.unpack_from('<III', data, 54) == (0xf800, 0x7e0, 0x1f)
        for y, expected in ((size // 6, 0xf800), (size // 2, 0x7e0), (size * 5 // 6, 0x1f)):
            pixel = struct.unpack_from('<H', data, 66 + y * stride + size // 2 * 2)[0]
            assert pixel == expected, (size, y, hex(pixel), hex(expected))
        if size % 2:
            assert data[66 + size * 2:66 + stride] == b'\0\0'
print('LVGL BMP snapshots: 480/720 pixels, colors, orientation, row padding and cleanup passed.')
