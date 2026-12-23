#!/usr/bin/env python3
"""Exercise commands through the real local broker on an isolated port.

No HTTP adapter or proxy is linked into this probe. No real heat pump is used.
Requires the built desktop broker and paho-mqtt==2.1.0.
"""
import json
import os
from pathlib import Path
import queue
import shlex
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import paho.mqtt.client as mqtt

ROOT = Path(__file__).resolve().parents[1]
DESKTOP = ROOT / "build/desktop"
HARNESS = r'''
#define _POSIX_C_SOURCE 200809L
#include "panel_control.h"
#include "panel_card_status.h"
#include "panel_heishamon.h"
#include "panel_settings.h"
#include "panel_time.h"
void panel_settings_sync_receive(const char *topic, const void *payload, size_t length, bool replay)
{ (void)topic; (void)payload; (void)length; (void)replay; }
void panel_settings_sync_tick(bool master, bool (*publish)(const char *, const char *))
{ (void)master; (void)publish; }
#include "panel_mqtt_broker.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
extern bool panel_master_test_allowed;
static void *run(void *arg) { (void)arg; panel_mqtt_broker_run(); return NULL; }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    panel_heishamon_configure("panel_test", 360000);
    pthread_t broker;
    if (pthread_create(&broker, NULL, run, NULL)) return 2;
    char line[128];
    while (fgets(line, sizeof(line), stdin)) {
        if (!strncmp(line, "quit", 4)) break;
        static uint64_t incident, session;
        if (!strncmp(line, "observe", 7)) {
            panel_hm_snapshot_t model;
            panel_heishamon_snapshot(panel_now_ms(), &model);
            incident = model.fault_id;
            session = model.mqtt_generation;
        }
        int action, value;
        bool ok = true;
        if (!strncmp(line, "reset", 5)) ok = panel_control_reset_fault(incident, session);
        if (sscanf(line, "request %d %d", &action, &value) == 2)
            ok = panel_control_request((panel_cv_action_t)action, value);
        if (sscanf(line, "timer %d", &value) == 1) panel_control_schedule(PANEL_PLAN_CV, value);
        if (sscanf(line, "tank_timer %d", &value) == 1) panel_control_schedule(PANEL_PLAN_TANK, value);
        if (sscanf(line, "workaround %d", &value) == 1) panel_control_set_tank_control(value != 0);
        if (sscanf(line, "goal %d", &value) == 1) ok = panel_tank_goal_set(value);
        if (sscanf(line, "master %d", &value) == 1) panel_master_test_allowed = value != 0;
        if (sscanf(line, "curve %d", &value) == 1) ok = panel_control_adjust_curve(value);
        if (sscanf(line, "auto %d", &value) == 1) panel_room_set_curve_auto(value != 0);
        if (sscanf(line, "offset %d", &value) == 1) ok = panel_control_startup_offset(value);
        char topic[128];
        if (sscanf(line, "room %127s", topic) == 1) ok = panel_room_select(topic);
        if (sscanf(line, "listen %127s", topic) == 1) ok = panel_target_select(topic);
        int start, stop;
        if (sscanf(line, "rules %d %d", &start, &stop) == 2) panel_room_set_powerful_enabled(start, stop);
        if (sscanf(line, "cutoff %d", &value) == 1) panel_room_set_powerful_stop(value);
        if (sscanf(line, "threshold %d", &value) == 1) panel_room_set_powerful_threshold(value);
        if (sscanf(line, "target %d", &value) == 1) panel_target_apply(value, true);
        if (sscanf(line, "restore %d", &value) == 1) panel_target_restore_local(value, true);
        if (!strncmp(line, "unknown_target", 14)) panel_target_restore_local(0, false);
        if (!strncmp(line, "clear_http", 10)) panel_heishamon_clear_http();
        if (!strncmp(line, "stop", 4)) {
            panel_mqtt_broker_stop(); pthread_join(broker, NULL); broker = 0;
        }
        panel_cv_command_snapshot_t view;
        panel_control_snapshot(&view);
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        panel_hm_snapshot_t model;
        panel_heishamon_snapshot(panel_now_ms(), &model);
        printf("CONTROL {\"cv_status\":\"%s\",\"tank_status\":\"%s\",\"ok\":%s,\"available\":%s,\"busy\":%s,\"inputs_known\":%s,\"curve_pending\":%s,\"curve_target\":%d,\"message\":\"%s\"}\n",
            panel_card_status(&model, &view, false), panel_card_status(&model, &view, true),
            ok ? "true" : "false", view.available ? "true" : "false",
            view.busy ? "true" : "false", room.temperature.known && room.target.known ? "true" : "false",
            view.curve_pending ? "true" : "false", view.curve_target, view.message);
    }
    if (broker) { panel_mqtt_broker_stop(); pthread_join(broker, NULL); }
    return 0;
}
'''

def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]

class ControlTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix="heisha-control-")
        cls.port = free_port()
        source = Path(cls.directory.name) / "probe.c"
        source.write_text(HARNESS)
        cls.binary = Path(cls.directory.name) / "probe"
        component = DESKTOP / "_deps/desktop_mosquitto-src"
        subprocess.run([
            *shlex.split(os.environ.get("HOST_CC", "cc")), "-std=c99", "-pthread",
            "-Wall", "-Wextra", "-Werror", "-DPANEL_DESKTOP", f"-DPANEL_MQTT_PORT={cls.port}",
            "-I", str(ROOT / "main"), "-I", str(component / "port/include"),
            "-I", str(component / "mosquitto/include"),
            "-I", str(ROOT / "targets/desktop/mosquitto/compat"), str(source),
            *(str(ROOT / "main" / name) for name in ("panel_control.c", "panel_heishamon.c", "panel_mqtt_broker.c")),
            str(DESKTOP / "mosquitto/libheisha_mosquitto.a"), "-lm",
            str(ROOT / "tests/panel_master_stub.c"), "-DPANEL_MASTER_STUB_PUBLISH",
            "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections",
            "-o", str(cls.binary),
        ], check=True)

    @classmethod
    def tearDownClass(cls): cls.directory.cleanup()

    def setUp(self):
        self.log = tempfile.TemporaryFile(mode="a+")
        self.process = subprocess.Popen([str(self.binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=self.log, text=True, bufsize=1)
        self.clients = []
        self.addCleanup(self.cleanup)
        self.wait(lambda state: state["available"])
        self.client, self.messages = self.connect()
        self.feedback("Heatpump_State", "1")
        self.feedback("Heating_Control", "0")
        self.feedback("Quiet_Mode_Level", "0")
        self.feedback("Powerful_Mode_Time", "0")
        self.feedback("Operating_Mode_State", "4")
        self.feedback("Z1_Sensor_Settings", "0")
        self.feedback("Heating_Mode", "0")
        self.feedback("Z1_Heat_Request_Temp", "-4")

    def cleanup(self):
        for client in self.clients: client.disconnect(); client.loop_stop()
        if self.process.poll() is None:
            self.process.stdin.write("quit\n"); self.process.stdin.flush()
            self.assertEqual(self.process.wait(timeout=5), 0)
        self.process.stdin.close(); self.process.stdout.close(); self.log.close()

    def command(self, value="status"):
        self.process.stdin.write(value + "\n"); self.process.stdin.flush()
        while line := self.process.stdout.readline():
            if line.startswith("CONTROL "): return json.loads(line[8:])
        self.fail("Broker probe exited")

    def wait(self, predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            state = self.command()
            if predicate(state): return state
            time.sleep(.025)
        self.fail(f"Timed out: {state}")

    def connect(self, no_local=False, topic="panel_test/commands/#"):
        connected, subscribed = threading.Event(), threading.Event()
        received = queue.Queue()
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, protocol=mqtt.MQTTv5)
        client.on_connect = lambda c, u, f, r, p: connected.set() if not r.is_failure else None
        client.on_subscribe = lambda *args: subscribed.set()
        client.on_message = lambda c, u, message: received.put(message)
        client.connect("127.0.0.1", self.port)
        client.loop_start(); self.clients.append(client)
        self.assertTrue(connected.wait(3))
        client.subscribe(topic, options=mqtt.SubscribeOptions(qos=0, noLocal=no_local))
        self.assertTrue(subscribed.wait(3))
        return client, received

    def feedback(self, topic, value):
        self.client.publish("panel_test/main/" + topic, value, qos=1).wait_for_publish(3)

    def request(self, action, value, name):
        self.assertTrue(self.command(f"request {action} {value}")["ok"])
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.qos, message.retain),
                         ("panel_test/commands/" + name, str(value).encode(), 0, False))
        self.wait(lambda state: state["busy"] and "Waiting" in state["message"])
        return message

    def test_reset_requires_current_fault_and_never_retries(self):
        self.command("observe")
        self.assertFalse(self.command("reset")["ok"])
        self.feedback("Error", "H76")
        self.command("observe")
        self.assertTrue(self.command("reset")["ok"])
        self.assertFalse(self.command("reset")["ok"])
        msg = self.messages.get(timeout=3)
        self.assertEqual((msg.topic, msg.payload, msg.retain, msg.qos),
                         ("panel_test/commands/SetReset", b"1", False, 0))
        self.feedback("Error", "H76")
        self.assert_no_commands()
        self.feedback("Error", "No error")
        self.feedback("Error", "H76")
        self.assertFalse(self.command("reset")["ok"])
        self.command("observe")
        self.feedback("Error", "F12")
        self.assertFalse(self.command("reset")["ok"])
        self.command("observe")
        self.feedback("Error", "No error")
        self.assertFalse(self.command("reset")["ok"])
        self.assert_no_commands()

    def test_sterilization_skips_force_without_replaying_it(self):
        self.feedback("Defrosting_State", "0")
        self.feedback("Force_DHW_State", "0")
        self.feedback("Sterilization_State", "1")
        self.assertFalse(self.command("request 8 1")["ok"])
        self.command("tank_timer 2")
        self.assert_no_commands()
        self.feedback("Sterilization_State", "0")
        self.assert_no_commands()
        self.request(8, 1, "SetForceDHW")
        self.feedback("Force_DHW_State", "1")
        self.wait(lambda state: not state["busy"])
        self.feedback("Sterilization_State", "1")
        self.request(8, 0, "SetForceDHW")
        self.feedback("Force_DHW_State", "0")
        self.wait(lambda state: not state["busy"])

    def test_sterilization_discards_delayed_force(self):
        self.feedback("Force_DHW_State", "0")
        self.feedback("Sterilization_State", "0")
        self.feedback("Defrosting_State", "1")
        self.command("tank_timer 2")
        self.assert_no_commands()
        self.feedback("Sterilization_State", "1")
        self.assert_no_commands()
        self.feedback("Sterilization_State", "0")
        self.feedback("Defrosting_State", "0")
        self.assert_no_commands()

    def test_timers_cancel_independently_during_defrost(self):
        self.feedback("Sterilization_State", "0")
        for cancel, expected, value, feedback in (
                ("timer 0", "SetForceDHW", "1", "Force_DHW_State"),
                ("tank_timer 0", "SetQuietMode", "2", "Quiet_Mode_Level")):
            self.feedback("Defrosting_State", "1")
            self.feedback("Force_DHW_State", "0")
            self.command("timer 48")
            self.command("tank_timer 2")
            self.assert_no_commands()
            self.command(cancel)
            self.feedback("Defrosting_State", "0")
            msg = self.messages.get(timeout=3)
            self.assertEqual((msg.topic, msg.payload), ("panel_test/commands/" + expected, value.encode()))
            self.feedback(feedback, value)
            self.wait(lambda state: not state["busy"])
            self.assert_no_commands()

    def test_both_timers_survive_missing_feedback_until_handover(self):
        self.feedback("Sterilization_State", "0")
        self.feedback("Defrosting_State", "1")
        self.feedback("Force_DHW_State", "0")
        self.command("timer 2")
        self.command("tank_timer 2")
        self.assert_no_commands()
        self.feedback("Defrosting_State", "0")
        for topic, feedback in (("SetForceDHW", "Force_DHW_State"), ("SetHeatingControl", "Heating_Control")):
            msg = self.messages.get(timeout=3)
            self.assertEqual((msg.topic, msg.payload), ("panel_test/commands/" + topic, b"1"))
            self.feedback(feedback, "1")
        self.wait(lambda state: not state["busy"])
        self.feedback("Defrosting_State", "1")
        self.command("timer 1")
        self.command("master 0")
        self.assert_no_commands()
        self.command("master 1")
        self.feedback("Defrosting_State", "0")
        self.assert_no_commands()

    def test_force_dhw_without_target_feedback(self):
        self.feedback("Defrosting_State", "0")
        self.assertFalse(self.command("request 8 1")["ok"])
        self.feedback("Force_DHW_State", "0")
        self.assertFalse(self.command("request 8 1")["ok"])
        self.feedback("Sterilization_State", "0")
        self.feedback("Operating_Mode_State", "0")
        self.assertFalse(self.command("request 8 1")["ok"])
        self.feedback("Operating_Mode_State", "4")
        self.command("goal 52")
        self.command("tank_timer 2")
        msg = self.messages.get(timeout=3)
        self.assertEqual((msg.topic, msg.payload, msg.retain), ("panel_test/commands/SetForceDHW", b"1", False))
        state = self.command()
        self.assertEqual(state["tank_status"], "Applying settings...")
        self.assertNotEqual(state["cv_status"], "Applying settings...")
        self.feedback("Force_DHW_State", "1")
        self.wait(lambda state: not state["busy"])
        self.feedback("DHW_Target_Temp", "48")
        msg = self.messages.get(timeout=3)
        self.assertEqual((msg.topic, msg.payload), ("panel_test/commands/SetDHWTemp", b"52"))
        self.feedback("DHW_Target_Temp", "52")
        self.wait(lambda state: not state["busy"])
        # A timer cannot stop the forced cycle. Manual cancellation remains available.
        self.command("tank_timer 1")
        self.assert_no_commands()
        self.request(8, 0, "SetForceDHW")
        self.feedback("Force_DHW_State", "0")
        self.wait(lambda state: not state["busy"])

    def test_scheduled_powerful_after_quiet_off_and_early_stop(self):
        self.feedback("Defrosting_State", "0")
        self.feedback("Quiet_Mode_Level", "2")
        self.command("restore 210")
        self.command("room sensors/test_room/temperature")
        self.room_temperature("19.0")
        self.wait(lambda state: state["inputs_known"])
        self.command(f"timer {0x210}")
        for command, value, topic in [("SetQuietMode", "0", "Quiet_Mode_Level"),
                                      ("SetPowerfulMode", "1", "Powerful_Mode_Time")]:
            msg = self.messages.get(timeout=3)
            self.assertEqual((msg.topic, msg.payload), ("panel_test/commands/" + command, value.encode()))
            self.feedback(topic, value)
        self.wait(lambda state: not state["busy"])
        self.room_temperature("20.9")
        msg = self.messages.get(timeout=3)
        self.assertEqual((msg.topic, msg.payload), ("panel_test/commands/SetPowerfulMode", b"0"))
        self.feedback("Powerful_Mode_Time", "0")
        self.wait(lambda state: not state["busy"])
        self.command(f"timer {0x400}")
        self.assert_no_commands()
        self.room_temperature("19.0")
        self.assert_no_commands()

    def test_tank_goal_edits_on_follower_and_fresh_master_confirmation(self):
        self.command("master 0")
        self.feedback("DHW_Target_Temp", "55")
        self.feedback("Defrosting_State", "0")
        for value in (56, 57, 58, 57):
            self.assertTrue(self.command(f"goal {value}")["ok"])
        self.assert_no_commands()
        self.command("master 1")
        final = self.messages.get(timeout=3)
        self.assertEqual((final.topic, final.payload, final.retain),
                         ("panel_test/commands/SetDHWTemp", b"57", False))
        self.feedback("DHW_Target_Temp", "56")
        self.assertTrue(self.command()["busy"])
        self.feedback("DHW_Target_Temp", "57")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
        self.assert_no_commands()

    def test_tank_target_bounds_and_missing_feedback(self):
        self.assertFalse(self.command("request 6 55")["ok"])
        self.feedback("DHW_Target_Temp", "55")
        for value in (39, 76):
            self.assertFalse(self.command(f"goal {value}")["ok"])
            self.assertFalse(self.command(f"request 6 {value}")["ok"])
        self.assert_no_commands()
        self.request(6, 56, "SetDHWTemp")
        self.feedback("DHW_Target_Temp", "56")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])

    def test_independent_tank_goal_and_cv_switch(self):
        for name, value in (("Operating_Mode_State", "3"), ("DHW_Temp", "54"),
                            ("DHW_Target_Temp", "55"), ("DHW_Heat_Delta", "-8"),
                            ("ThreeWay_Valve_State", "0"), ("Compressor_Freq", "0"),
                            ("Heatpump_State", "1"), ("Defrosting_State", "0")):
            self.feedback(name, value)
        self.command("goal 55")
        self.command("workaround 1")
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.retain),
                         ("panel_test/commands/SetDHWTemp", b"47", False))
        self.feedback("DHW_Target_Temp", "47")
        self.wait(lambda state: not state["busy"])
        self.request(5, 4, "SetOperationMode")
        self.feedback("Operating_Mode_State", "4")
        self.wait(lambda state: not state["busy"])
        self.assert_no_commands()

    def test_commands_local_nonretained_and_fresh_confirmation(self):
        for action, value, command, topic in (
            (1, 1, "SetHeatingControl", "Heating_Control"),
            (0, 0, "SetHeatingControl", "Heating_Control"),
            (2, 2, "SetQuietMode", "Quiet_Mode_Level"),
            (3, 3, "SetPowerfulMode", "Powerful_Mode_Time"),
            (4, -3, "SetZ1HeatRequestTemperature", "Z1_Heat_Request_Temp"),
            (5, 3, "SetOperationMode", "Operating_Mode_State"),
        ):
            self.request(action, value, command)
            self.assertFalse(self.command("request 2 0")["ok"])
            self.assertNotIn("Confirmed", self.command()["message"])
            self.feedback(topic, str(value))
            self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
            self.assertTrue(self.messages.empty())
        _, replay = self.connect()
        time.sleep(.2)
        self.assertTrue(replay.empty(), "Commands must not be retained")
        # The proxy relies on MQTT 5 No Local on this exact embedded broker.
        bridge, no_echo = self.connect(no_local=True)
        bridge.publish("panel_test/commands/TestNoLocal", "0", qos=0).wait_for_publish(3)
        self.assertEqual(self.messages.get(timeout=3).payload, b"0")
        time.sleep(.2)
        self.assertTrue(no_echo.empty(), "MQTT 5 No Local must suppress bridge echoes")
        self.command("stop")
        self.assertFalse(self.command("request 2 0")["ok"])

    def room_temperature(self, value):
        self.client.publish("sensors/test_room/temperature", value, qos=1).wait_for_publish(3)

    def enable_room_control(self):
        self.feedback("Heatpump_State", "1")
        self.feedback("Defrosting_State", "0")
        self.feedback("Error", "No error")
        self.command("restore 200")
        self.command("room sensors/test_room/temperature")
        self.room_temperature("20")
        self.wait(lambda state: state["inputs_known"])

    def assert_no_commands(self):
        time.sleep(.15)
        self.assertTrue(self.messages.empty())

    def confirm_room_setting(self, expected):
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.qos, message.retain),
                         ("panel_test/commands/SetZ1HeatRequestTemperature", str(expected).encode(), 0, False))
        self.assertEqual(self.command()["cv_status"], "Setting target...")
        self.feedback("Z1_Heat_Request_Temp", str(expected))
        self.wait(lambda state: not state["busy"])
        self.assertNotEqual(self.command()["cv_status"], "Setting target...")

    def test_internal_thermostat_with_powerful(self):
        self.enable_room_control()
        self.feedback("Room_Thermostat_Temp", "21")
        self.feedback("Z1_Sensor_Settings", "2")
        self.feedback("Z1_Heat_Request_Temp", "20")
        self.assert_no_commands()
        self.command("target 215")
        self.confirm_powerful()
        self.confirm_room_setting(23)
        self.room_temperature("21.29")
        self.assert_no_commands()
        self.room_temperature("21.3")
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("panel_test/commands/SetPowerfulMode", b"0"))
        self.feedback("Powerful_Mode_Time", "0")
        self.wait(lambda state: not state["busy"])
        self.room_temperature("21.5")
        self.assert_no_commands()
        self.room_temperature("21.51")
        self.confirm_room_setting(19)
        self.room_temperature("21.49")
        self.confirm_room_setting(23)

    def test_internal_thermostat_missing_confirmation_does_not_delay_powerful_stop(self):
        self.enable_room_control()
        self.room_temperature("19.5")
        self.feedback("Room_Thermostat_Temp", "21")
        self.feedback("Z1_Sensor_Settings", "2")
        self.feedback("Powerful_Mode_Time", "3")
        self.feedback("Z1_Heat_Request_Temp", "20")
        self.assertEqual(self.messages.get(timeout=3).payload, b"23")
        self.room_temperature("19.8")
        stop = self.messages.get(timeout=3)
        self.assertEqual((stop.topic, stop.payload), ("panel_test/commands/SetPowerfulMode", b"0"))

    def test_internal_thermostat_guards(self):
        self.enable_room_control()
        self.room_temperature("19")
        self.feedback("Room_Thermostat_Temp", "21")
        self.feedback("Z1_Sensor_Settings", "2")
        self.assert_no_commands()  # TOP27 still contains a water offset.
        self.command("master 0")
        self.feedback("Z1_Heat_Request_Temp", "20")
        self.assert_no_commands()
        self.feedback("Defrosting_State", "1")
        self.command("master 1")
        self.assert_no_commands()
        self.feedback("Error", "H76")
        self.feedback("Defrosting_State", "0")
        self.assert_no_commands()
        self.feedback("Heatpump_State", "0")
        self.feedback("Error", "No error")
        self.assert_no_commands()
        self.feedback("Heatpump_State", "1")
        self.confirm_room_setting(23)
        self.room_temperature("18")
        self.assert_no_commands()
        self.feedback("Room_Thermostat_Temp", "29")
        self.confirm_room_setting(30)
        self.room_temperature("21")
        self.confirm_room_setting(27)
        self.feedback("Room_Thermostat_Temp", "11")
        self.confirm_room_setting(10)
        self.assertFalse(self.command("request 9 23")["ok"])

    def test_no_automatic_setpoints_for_other_sensors(self):
        self.enable_room_control()
        self.feedback("Z1_Heat_Request_Temp", "19")
        for sensor in ("1", "3", "bad"):
            self.feedback("Z1_Sensor_Settings", sensor)
            for value in ("19.5", "20", "20.5"):
                self.room_temperature(value)
                self.assert_no_commands()
        self.assertFalse(self.command("curve 1")["ok"])
        self.assertFalse(self.command("request 8 25")["ok"])

    def confirm_powerful(self):
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.qos, message.retain),
                         ("panel_test/commands/SetPowerfulMode", b"3", 0, False))
        self.feedback("Powerful_Mode_Time", "0")
        self.assertTrue(self.command()["busy"])
        self.feedback("Powerful_Mode_Time", "3")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])

    def test_powerful_stop_all_durations_without_target_edit(self):
        self.feedback("Defrosting_State", "0")
        self.command("restore 210")
        self.command("room sensors/test_room/temperature")
        self.room_temperature("20.79")
        self.wait(lambda state: state["inputs_known"])
        for duration in ("1", "2", "3"):
            self.room_temperature("20.79")
            self.feedback("Powerful_Mode_Time", duration)
            self.assert_no_commands()
            self.room_temperature("20.8")
            message = self.messages.get(timeout=3)
            self.assertEqual((message.topic, message.payload, message.retain),
                             ("panel_test/commands/SetPowerfulMode", b"0", False))
            self.feedback("Powerful_Mode_Time", duration)
            self.assertTrue(self.command()["busy"])
            self.feedback("Powerful_Mode_Time", "0")
            self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
            self.assert_no_commands()

    def test_powerful_rules_are_independent(self):
        self.feedback("Defrosting_State", "0")
        self.command("restore 200")
        self.command("room sensors/test_room/temperature")
        self.room_temperature("19")
        self.wait(lambda state: state["inputs_known"])
        self.command("rules 0 1")
        self.command("target 205")
        self.assert_no_commands()
        self.command("rules 1 0")
        self.assert_no_commands()
        self.command("target 210")
        self.confirm_powerful()
        self.room_temperature("20.8")
        self.assert_no_commands()
        self.command("rules 0 1")
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("panel_test/commands/SetPowerfulMode", b"0"))
        self.feedback("Powerful_Mode_Time", "0")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])

    def test_powerful_stop_one_tenth_below_target(self):
        self.feedback("Defrosting_State", "0")
        self.command("restore 210")
        self.command("room sensors/test_room/temperature")
        self.command("cutoff 1")
        self.room_temperature("20.89")
        self.feedback("Powerful_Mode_Time", "3")
        self.assert_no_commands()
        self.room_temperature("20.9")
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("panel_test/commands/SetPowerfulMode", b"0"))
        self.feedback("Powerful_Mode_Time", "0")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])

    def test_powerful_stop_guards_and_overlap(self):
        self.feedback("Defrosting_State", "0")
        self.command("restore 210")
        self.command("room sensors/test_room/temperature")
        self.command("cutoff 0")
        self.feedback("Powerful_Mode_Time", "2")
        self.assert_no_commands()
        self.room_temperature("20.9")
        self.assert_no_commands()
        self.command("master 0")
        self.room_temperature("21")
        self.assert_no_commands()
        self.feedback("Defrosting_State", "1")
        self.command("master 1")
        self.assert_no_commands()
        self.feedback("Defrosting_State", "0")
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("panel_test/commands/SetPowerfulMode", b"0"))
        self.feedback("Powerful_Mode_Time", "0")
        self.wait(lambda state: not state["busy"])
        self.command("cutoff 15")
        self.command("target 225")
        self.assert_no_commands()

    def test_powerful_only_on_changed_target_strictly_over_threshold(self):
        self.feedback("Defrosting_State", "0")
        self.command("restore 190")
        self.command("room sensors/test_room/temperature")
        self.room_temperature("19")
        self.wait(lambda state: state["inputs_known"])
        self.command("target 200")
        self.assert_no_commands()
        self.room_temperature("18.9")
        self.command("target 200")
        self.assert_no_commands()
        self.room_temperature("19")
        self.command("target 205")
        self.confirm_powerful()
        self.command("target 210")
        self.assert_no_commands()
        self.feedback("Powerful_Mode_Time", "0")
        self.command("threshold 15")
        self.room_temperature("19.1")
        self.command("target 206")
        self.assert_no_commands()
        self.command("target 207")
        self.confirm_powerful()
        self.assert_no_commands()

    def test_room_inputs_never_switch_cv(self):
        self.enable_room_control()
        for mode in ("4", "3", "0"):
            self.feedback("Operating_Mode_State", mode)
            for value in ("20.2", "19.8", "20"):
                self.room_temperature(value)
                self.assert_no_commands()
        self.command("target 195")
        self.assert_no_commands()
        self.command("target 205")
        self.assert_no_commands()

    def test_automatic_mqtt_target_and_invalid_inputs(self):
        self.enable_room_control()
        self.command("listen sensors/test_room/target_temperature")
        self.assertFalse(self.command()["inputs_known"])
        self.room_temperature("21")
        self.assert_no_commands()  # No fallback to the saved target with a listen topic selected.
        self.client.publish("sensors/test_room/target_temperature", "20.8", qos=1).wait_for_publish(3)
        self.assert_no_commands()
        self.client.publish("sensors/test_room/target_temperature", "21.1", qos=1).wait_for_publish(3)
        self.assert_no_commands()
        self.client.publish("sensors/test_room/target_temperature", "21.2", qos=1).wait_for_publish(3)
        self.assert_no_commands()
        self.client.publish("sensors/test_room/target_temperature", "bad", qos=1).wait_for_publish(3)
        self.room_temperature("30")
        self.assertFalse(self.command()["inputs_known"])
        self.assert_no_commands()
        self.room_temperature("bad")
        self.client.publish("sensors/test_room/target_temperature", "20", qos=1).wait_for_publish(3)
        self.wait(lambda state: not state["inputs_known"])
        self.assert_no_commands()

    def test_desktop_startup_offset_leaves_auto_enabled(self):
        self.command("auto 1")
        self.command("master 0")
        self.assertFalse(self.command("curve 1")["ok"])
        self.assertTrue(self.command("offset 5")["ok"])
        message = self.messages.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.retain),
                         ("panel_test/commands/SetZ1HeatRequestTemperature", b"5", False))
        self.feedback("Z1_Heat_Request_Temp", "5")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
        self.assertFalse(self.command("curve -1")["ok"])
        self.assertTrue(self.command("offset 5")["ok"])
        self.assertIn("Already set", self.command()["message"])
        with self.assertRaises(queue.Empty):
            self.messages.get(timeout=.4)

    def test_desktop_offset_is_base_for_early_button_press(self):
        state = self.command("offset 2")
        self.assertTrue(state["ok"] and state["curve_pending"])
        self.assertEqual(state["curve_target"], 2)
        self.assertEqual(self.messages.get(timeout=3).payload, b"2")
        state = self.command("curve 1")
        self.assertTrue(state["ok"])
        self.assertEqual(state["curve_target"], 3)
        self.assertEqual(self.messages.get(timeout=3).payload, b"3")
        self.feedback("Z1_Heat_Request_Temp", "2")
        self.assertEqual(self.command()["curve_target"], 3)
        self.feedback("Z1_Heat_Request_Temp", "3")
        self.wait(lambda state: not state["busy"])

    def test_desktop_offset_reports_disconnect_once(self):
        self.assertTrue(self.command("offset -5")["ok"])
        self.assertEqual(self.messages.get(timeout=3).payload, b"-5")
        state = self.command("stop")
        self.assertFalse(state["busy"] or state["curve_pending"])
        self.log.seek(0)
        self.assertEqual(self.log.read().count("Startup offset -5 K: Request cancelled; broker stopped"), 1)

    def test_desktop_offset_guards(self):
        for value in [-6, 6]:
            self.assertFalse(self.command(f"offset {value}")["ok"])
        self.feedback("Heating_Mode", "1")
        self.assertFalse(self.command("offset -5")["ok"])
        self.feedback("Heating_Mode", "0")
        self.feedback("Z1_Sensor_Settings", "2")
        self.assertFalse(self.command("offset -5")["ok"])
        with self.assertRaises(queue.Empty):
            self.messages.get(timeout=.4)

    def test_curve_burst_accumulates_and_sends_only_final_followup(self):
        self.assertTrue(self.command("curve 1")["ok"])
        first = self.messages.get(timeout=3)
        self.assertEqual(first.payload, b"-3")
        for expected in (-2, -1, 0):
            state = self.command("curve 1")
            self.assertTrue(state["ok"])
            self.assertEqual(state["cv_status"], "Applying settings...")
            self.assertNotEqual(state["tank_status"], "Applying settings...")
            self.assertEqual(state["curve_target"], expected)
            self.assertTrue(state["curve_pending"])
        self.feedback("Z1_Heat_Request_Temp", "-3")
        self.assertEqual(self.command()["curve_target"], 0)  # Earlier feedback cannot replace the edit.
        final = self.messages.get(timeout=3)
        self.assertEqual((final.topic, final.payload, final.qos, final.retain),
                         ("panel_test/commands/SetZ1HeatRequestTemperature", b"0", 0, False))
        self.assert_no_commands()
        self.feedback("Z1_Heat_Request_Temp", "-2")
        self.assertTrue(self.command()["busy"])  # Intermediate feedback cannot confirm the final request.
        self.feedback("Z1_Heat_Request_Temp", "0")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
        self.assertFalse(self.command()["curve_pending"])
        self.assert_no_commands()

    def test_curve_final_supersedes_unconfirmed_and_can_return_to_received_value(self):
        self.assertTrue(self.command("curve 1")["ok"])
        self.assertEqual(self.messages.get(timeout=3).payload, b"-3")
        self.assertTrue(self.command("curve -1")["ok"])
        # Received feedback is still -4, but an earlier -3 write may already be in flight.
        self.assertEqual(self.messages.get(timeout=3).payload, b"-4")
        self.feedback("Z1_Heat_Request_Temp", "-3")
        self.assertTrue(self.command()["busy"])
        self.feedback("Z1_Heat_Request_Temp", "-4")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
        self.assert_no_commands()

    def test_curve_edits_wait_behind_other_command_and_keep_bounds(self):
        self.request(2, 1, "SetQuietMode")
        for expected in range(-3, 6):
            state = self.command("curve 1")
            self.assertTrue(state["ok"])
            self.assertEqual(state["curve_target"], expected)
        self.assertFalse(self.command("curve 1")["ok"])
        self.assert_no_commands()  # The quiet request remains in flight.
        self.feedback("Quiet_Mode_Level", "1")
        self.assertEqual(self.messages.get(timeout=3).payload, b"5")
        self.feedback("Z1_Heat_Request_Temp", "5")
        self.wait(lambda state: not state["busy"] and "Confirmed" in state["message"])
        self.assertFalse(self.command("curve 1")["ok"])
        self.assertTrue(self.command("curve -1")["ok"])
        self.assertEqual(self.messages.get(timeout=3).payload, b"4")
        self.feedback("Z1_Heat_Request_Temp", "4")
        self.wait(lambda state: not state["busy"])

    def test_curve_pending_does_not_replay_after_offline(self):
        self.assertTrue(self.command("curve 1")["ok"])
        self.assertEqual(self.messages.get(timeout=3).payload, b"-3")
        self.assertTrue(self.command("curve 1")["ok"])
        self.client.publish("panel_test/LWT", "Offline", qos=1).wait_for_publish(3)
        self.wait(lambda state: not state["busy"])
        self.client.publish("panel_test/LWT", "Online", qos=1).wait_for_publish(3)
        for topic, value in (("Z1_Sensor_Settings", "0"), ("Heating_Mode", "0"), ("Z1_Heat_Request_Temp", "-3")):
            self.feedback(topic, value)
        self.assertFalse(self.command()["curve_pending"])
        time.sleep(.5)
        self.assert_no_commands()

    def test_room_target_topic_is_published_locally_and_never_echoes_received_values(self):
        topic = "sensors/test_room/target_temperature"
        _, updates = self.connect(topic=topic)
        self.command("listen " + topic)
        self.client.publish(topic, "21.6", qos=1, retain=True).wait_for_publish(3)
        self.assertEqual(updates.get(timeout=3).payload, b"21.6")
        time.sleep(.2)
        self.assertTrue(updates.empty(), "Incoming room targets must never be republished")
        self.command("target 221")
        message = updates.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.qos), (topic, b"22.1", 0))
        time.sleep(.2)
        self.assertTrue(updates.empty())
        _, retained = self.connect(topic=topic)
        message = retained.get(timeout=3)
        self.assertEqual(message.payload, b"22.1")
        self.assertTrue(message.retain)
        self.client.publish(topic, "23", qos=1, retain=True).wait_for_publish(3)
        self.assertEqual(updates.get(timeout=3).payload, b"23")
        time.sleep(.2)
        self.assertTrue(updates.empty())
        self.assertTrue(self.messages.empty(), "Without a selected room sensor, state edits must not command the pump")

    def test_active_settings_do_not_republish_commands(self):
        for action, value in ((0, 0), (2, 0), (3, 0), (4, -4), (5, 4)):
            state = self.command(f"request {action} {value}")
            self.assertTrue(state["ok"])
            self.assertFalse(state["busy"])
            self.assertIn("Already set", state["message"])
        time.sleep(.2)
        self.assertTrue(self.messages.empty())

    def test_online_republication_and_http_reset_do_not_cancel_mqtt_request(self):
        for value, event in ((1, "online"), (2, "http_reset")):
            with self.subTest(event=event):
                self.request(2, value, "SetQuietMode")
                if event == "online":
                    self.client.publish("panel_test/LWT", "Online", qos=1).wait_for_publish(3)
                else:
                    self.command("clear_http")
                self.feedback("Quiet_Mode_Level", str(value))
                self.wait(lambda state: not state["busy"])
                self.assertIn("Confirmed", self.command()["message"])

    def test_validation_disconnect_and_no_retry(self):
        for action, value in ((2, 4), (3, -1), (4, -6), (5, 0), (1, 0), (99, 0)):
            self.assertFalse(self.command(f"request {action} {value}")["ok"])
        self.feedback("Heating_Mode", "1")
        self.assertFalse(self.command("request 4 -3")["ok"])
        self.feedback("Heating_Mode", "0")
        self.request(2, 1, "SetQuietMode")
        self.client.publish("panel_test/LWT", "Offline", qos=1).wait_for_publish(3)
        self.client.publish("panel_test/LWT", "Online", qos=1).wait_for_publish(3)
        self.feedback("Quiet_Mode_Level", "1")
        self.wait(lambda state: not state["busy"] and "cancelled" in state["message"])
        self.assertTrue(self.messages.empty())
        self.request(2, 2, "SetQuietMode")
        self.feedback("Quiet_Mode_Level", "1")
        self.wait(lambda state: not state["busy"] and "No fresh confirmation" in state["message"], timeout=17)
        self.assertTrue(self.messages.empty(), "Unconfirmed commands must not be retried")

if __name__ == "__main__": unittest.main()
