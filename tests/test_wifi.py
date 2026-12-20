#!/usr/bin/env python3
"""Run the ESP station worker with simulated IDF events, time and NVS."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="panel-wifi-") as temp:
    directory = Path(temp)
    for name in ("esp_err esp_event esp_log esp_netif esp_netif_sntp esp_timer esp_wifi "
                 "freertos/FreeRTOS freertos/event_groups freertos/task nvs nvs_flash sdkconfig").split():
        path = directory / (name + ".h")
        path.parent.mkdir(exist_ok=True)
        path.touch()
    binary = directory / "wifi"
    for board in ("ESP32S3", "ESP32P4"):
        subprocess.run([*shlex.split(os.environ.get("HOST_CC", "cc")), "-std=c11", f"-DCONFIG_IDF_TARGET_{board}=1",
                        "-Wall", "-Wextra", "-Werror", "-I", temp, "-I", str(root / "main"),
                        str(root / "tests/test_wifi.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=5)
        subprocess.run([str(binary), "fail-first-sync-init"], check=True, timeout=5)
