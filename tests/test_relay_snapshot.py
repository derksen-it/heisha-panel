#!/usr/bin/env python3
"""Check real-model relay serialization, including stale, invalid and lost data."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
cjson = root / "build/desktop/_deps/panel_cjson-src"
with tempfile.TemporaryDirectory(prefix="heisha-relay-snapshot-") as temporary:
    binary = Path(temporary) / "snapshot"
    subprocess.run([
        *shlex.split(os.environ.get("HOST_CC", "cc")),
        "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread",
        "-I", str(root / "main/relay"), "-I", str(root / "main"), "-I", str(root / "targets/desktop/relay"), "-I", str(cjson),
        str(root / "main/panel_heishamon.c"), str(root / "main/panel_schedule.c"), str(root / "main/relay/panel_relay_snapshot.c"),
        str(root / "tests/test_relay_snapshot.c"), str(cjson / "cJSON.c"), "-lm", "-o", str(binary),
    ], check=True)
    lines = subprocess.check_output([str(binary)], text=True, timeout=10).splitlines()
    initial, live, invalid, stale, lost, scheduled, paused, modes, combined = map(json.loads, lines)
    assert all(value is None for key, value in initial.items() if key.endswith("temperature"))
    assert initial["heating_on"] is None and initial["cop"] is None
    assert live["type"] == "heisha-panel.cv" and live["version"] == 1
    assert abs(live["room_temperature"] - 20.1) < 0.0001
    assert live["room_target"] == 20.5 and live["heating_on"] is True
    assert live["curve_shift"] == -2 and live["powerful"] == 2 and live["quiet"] == 0
    assert live["cop"] == 4 and live["electrical_power"] == 1000
    assert live["mqtt_status"] == "live"
    assert live["tank_temperature"] == 52 and live["tank_target"] == 55
    assert live["tank_pump_target"] == 47 and live["tank_delta"] == -8
    assert live["tank_on"] is True and initial["tank_on"] is None
    assert stale["tank_temperature"] is None and stale["tank_on"] is None
    assert lost["tank_target"] == 55 and lost["tank_pump_target"] is None
    assert live["tank_schedule_status"] == "empty" and live["tank_next_schedule"] is None
    assert invalid["flow_temperature"] is None
    assert stale["flow_temperature"] is None and stale["outdoor_temperature"] is None
    assert stale["heating_on"] is None and stale["cop"] is None
    assert stale["mqtt_status"] == "stale"
    assert lost["room_temperature"] is None and lost["room_target"] == 20.5
    assert initial["schedule_status"] == "empty" and initial["next_schedule"] is None
    assert scheduled["schedule_status"] == "scheduled" and ":" in scheduled["next_schedule"]
    assert scheduled["tank_schedule_status"] == "scheduled"
    assert scheduled["tank_next_schedule"] != scheduled["next_schedule"]
    assert paused["tank_schedule_status"] == "scheduled"
    assert paused["schedule_status"] == "paused" and paused["next_schedule"] is None
    assert initial["next_schedule_action"] is None and paused["next_schedule_action"] is None
    assert scheduled["next_schedule_action"]["target"] == 21
    assert scheduled["tank_next_schedule_action"]["target"] == 55
    assert modes["next_schedule_action"] == {"target": None, "powerful": 1, "quiet": None, "heating_control": None, "force_dhw": False}
    assert modes["tank_next_schedule_action"] == {"target": None, "powerful": None, "quiet": None, "heating_control": None, "force_dhw": True}
    assert combined["next_schedule_action"] == {"target": 20.5, "powerful": None, "quiet": 2, "heating_control": 1, "force_dhw": False}
    assert all(len(line) < 2048 for line in lines)
    print("Relay snapshots: unknown, live, invalid, stale, lost and bounded output passed.")
