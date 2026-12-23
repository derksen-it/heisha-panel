#!/usr/bin/env python3
"""Exercise the S3 RGB hooks with simulated VSYNC, LVGL and DMA events."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    for header in ('esp_attr esp_lcd_panel_rgb esp_log esp_private/gdma esp_timer '
                   'freertos/FreeRTOS lvgl').split():
        path = folder / (header + '.h')
        path.parent.mkdir(exist_ok=True)
        path.touch()
    binary = folder / 'display'
    subprocess.run([*shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=c11',
                    '-Wall', '-Wextra', '-Werror', '-I', tmp, '-I', root / 'main',
                    root / 'tests/test_display_diag.c', '-o', binary], check=True)
    subprocess.run([binary], check=True)
