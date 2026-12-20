"""Run the firmware history writer and HTTP reader on simulated NOR flash."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    for name in ('esp_http_server', 'esp_partition', 'esp_rom_crc', 'esp_log'):
        (tmp / (name + '.h')).touch()
    binary = tmp / 'test'
    subprocess.run([*shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=gnu11', '-Wall',
                    '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', directory,
                    '-I', str(root / 'main'), str(root / 'tests/test_history.c'),
                    '-lm', '-o', str(binary)], check=True)
    subprocess.run([binary], check=True)
