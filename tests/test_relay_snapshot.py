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
    initial, live, invalid, stale, lost, scheduled, paused, modes, combined, thermostat, unknown, direct, idle, dhw, pending, defrost, standby = map(json.loads, lines)
    assert initial["request_phone_name"] and "request_phone_name" not in live
    assert all(initial[k] is None for k in ("operating_mode", "heating_mode", "zone_sensor", "pump_power"))
    assert live["operating_mode"] == 4 and live["pump_power"] == 1
    assert live["heating_mode"] == live["zone_sensor"] == 0
    assert thermostat["zone_sensor"] == 2 and unknown["zone_sensor"] == 2
    assert direct["heating_mode"] == 1 and direct["operating_mode"] == 3 and direct["zone_sensor"] == 0
    assert direct["curve_shift"] is None
    assert idle["heating_on"] and idle["cv_status"] == idle["tank_status"] == "Idle", idle
    assert live["cv_status"] == "Heating" and live["tank_status"] == "Ready"
    assert dhw["cv_status"] == "Paused" and dhw["tank_status"] == "Heating water"
    assert pending["tank_status"] == "Setting target..." and pending["cv_status"] == "Paused"
    assert defrost["cv_status"] == "Defrosting" and defrost["tank_status"] == "Paused"
    assert standby["cv_status"] == standby["tank_status"] == "Standby"
    assert "room_pump_target" not in live
    assert thermostat["room_pump_target"] == 23 and thermostat["room_target"] == 20.5
    assert unknown["room_pump_target"] is None
    assert all(value is None for key, value in initial.items() if key.endswith("temperature"))
    assert initial["heating_on"] is None and initial["cop"] is None
    assert live["control_seq"] == 10 and live["controls"] == 1023 and live["control_result"] == 0
    assert stale["controls"] & (1 << 2 | 1 << 3 | 1 << 9) == 0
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
