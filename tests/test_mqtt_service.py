#!/usr/bin/env python3
"""Exercise internal/external switching on isolated brokers and settings files."""
import json
import os
from pathlib import Path
import queue
import select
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
DESKTOP = ROOT / 'build/desktop'
HARNESS = r'''
#define _POSIX_C_SOURCE 200809L
#include "panel_mqtt_service.h"
#include "panel_settings.h"
#include "panel_schedule.h"
#include "panel_heishamon.h"
#include "panel_control.h"
#include "panel_master.h"
#include "panel_time.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static void *run(void *arg) { (void)arg; panel_mqtt_service_run(); return NULL; }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    panel_heishamon_configure("service_test", 360000);
    panel_settings_init();
    if (!panel_settings_start()) return 3;
    pthread_t thread;
    if (pthread_create(&thread, NULL, run, NULL)) return 2;
    char line[PANEL_SCHEDULE_SIZE + 32];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (!strcmp(line, "quit")) break;
        bool ok = true;
        if (!strncmp(line, "external ", 9)) ok = panel_settings_save_mqtt(true, line + 9);
        if (!strcmp(line, "internal")) ok = panel_settings_save_mqtt(false, "");
        int value;
        if (!strncmp(line, "host ", 5)) ok = panel_settings_save_host(line + 5);
        if (!strncmp(line, "share ", 6)) ok = panel_settings_share_meter(line + 6, true);
        if (!strncmp(line, "unshare ", 8)) ok = panel_settings_share_meter(line + 8, false);
        if (!strncmp(line, "meter ", 6)) {
            const panel_meter_t meter = {217, 46, 88, -63};
            ok = panel_room_meter_receive(line + 6, &meter, panel_now_ms());
        }
        if (!strcmp(line, "expire_meters")) {
            panel_room_snapshot_t room;
            panel_room_snapshot(panel_now_ms() + 60000, &room);
        }
        if (!strncmp(line, "sensor ", 7)) ok = panel_settings_save_room_sensor(line + 7);
        if (sscanf(line, "curve_auto %d", &value) == 1) ok = panel_settings_save_curve_auto(value != 0);
        if (sscanf(line, "start_on %d", &value) == 1) ok = panel_settings_save_powerful_enabled(false, value != 0);
        if (sscanf(line, "stop_on %d", &value) == 1) ok = panel_settings_save_powerful_enabled(true, value != 0);
        if (sscanf(line, "cutoff %d", &value) == 1) ok = panel_settings_save_powerful_stop(value);
        if (!strncmp(line, "schedule ", 9) || !strncmp(line, "tank_schedule ", 14)) {
            panel_schedule_t week;
            panel_schedule_kind_t kind = line[0] == 't' ? PANEL_PLAN_TANK : PANEL_PLAN_CV;
            ok = panel_schedule_decode(kind, strchr(line, ' ') + 1, &week) && panel_settings_save_schedule(kind, &week);
        }
        if (!strncmp(line, "up ", 3)) ok = panel_settings_save_cv_step(true, line + 3);
        if (!strncmp(line, "down ", 5)) ok = panel_settings_save_cv_step(false, line + 5);
        if (sscanf(line, "boost %d", &value) == 1) ok = panel_settings_save_powerful_threshold(value);
        if (sscanf(line, "prevent %d", &value) == 1) ok = panel_settings_save_independent_tank_control(value != 0);
        if (sscanf(line, "tank_goal %d", &value) == 1) ok = panel_settings_save_tank_target(value);
        if (sscanf(line, "quiet %d", &value) == 1) ok = panel_control_request(PANEL_CV_QUIET, value);
        if (sscanf(line, "dhw %d", &value) == 1) ok = panel_control_set_function(true, value != 0);
        if (sscanf(line, "heating %d", &value) == 1) ok = panel_control_request(PANEL_CV_HEATING, value);
        if (sscanf(line, "target %d", &value) == 1) ok = panel_settings_save_room_target(value);
        if (!strncmp(line, "topic ", 6)) ok = panel_settings_save_target_topic(line + 6);
        panel_hm_snapshot_t model;
        panel_heishamon_snapshot(panel_now_ms(), &model);
        panel_cv_command_snapshot_t control;
        panel_control_snapshot(&control);
        panel_settings_snapshot_t settings;
        panel_settings_snapshot(&settings);
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        panel_room_snapshot_t display;
        panel_room_snapshot(panel_now_ms(), &display);
        panel_master_snapshot_t master;
        panel_master_snapshot(&master);
        printf("STATE {\"warming\":%s,\"ok\":%s,\"external\":%s,\"live\":%s,\"flow_known\":%s,\"flow\":%.1f,\"available\":%s,\"busy\":%s,\"message\":\"%s\",\"display_known\":%s,\"display\":%.1f,\"room_known\":%s,\"room\":%.1f,\"target_known\":%s,\"target\":%.1f,\"tank_ui\":%d,\"tank_pump\":%.0f,\"prevent\":%s,\"master\":%s,\"panels\":%u,\"id\":\"%s\",\"owner\":\"%s\"}\n",
          model.cv_warming_up ? "true" : "false", ok ? "true" : "false", settings.mqtt_external ? "true" : "false",
          model.mqtt_status == PANEL_HM_LIVE ? "true" : "false",
          model.fields[PANEL_HM_FLOW_TEMP].known ? "true" : "false", (double)model.fields[PANEL_HM_FLOW_TEMP].value,
          control.available ? "true" : "false", control.busy ? "true" : "false", control.message,
          display.temperature.known ? "true" : "false", (double)display.temperature.value,
          room.temperature.known ? "true" : "false", (double)room.temperature.value,
          room.target.known ? "true" : "false", (double)room.target.value,
          control.tank_target, (double)model.fields[PANEL_HM_TANK_TARGET].value,
          control.tank_control ? "true" : "false", master.master ? "true" : "false", master.online_count, master.self, master.owner);
    }
    panel_mqtt_service_stop();
    pthread_join(thread, NULL);
    panel_settings_stop();
    return 0;
}
'''
BROKER = r'''
#include "mosq_broker.h"
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    struct mosq_broker_config config = {.host = "127.0.0.1", .port = atoi(argv[1])};
    return mosq_broker_run(&config);
}
'''


def free_port():
    with socket.socket() as connection:
        connection.bind(('127.0.0.1', 0))
        return connection.getsockname()[1]


def listening(port):
    with socket.socket() as connection:
        connection.settimeout(.1)
        return connection.connect_ex(('127.0.0.1', port)) == 0


class WireProxy:
    """Transparent TCP fixture; selectively interrupt a connection or its replies."""
    def __init__(self, destination, slow_replay=False):
        self.slow_replay = slow_replay
        self.destination = destination
        self.stop = threading.Event()
        self.pairs = []
        self.threads = []
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen()
        self.listener.settimeout(.1)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.accept, daemon=True)
        self.thread.start()

    def accept(self):
        while not self.stop.is_set():
            try:
                client, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                server = socket.create_connection(('127.0.0.1', self.destination), timeout=1)
            except OSError:
                client.close()
                continue
            client.settimeout(.5)
            pair = {'client':client, 'server':server, 'mute':threading.Event()}
            pair['resume'] = threading.Event()
            pair['resume'].set()
            self.pairs.append(pair)
            thread = threading.Thread(target=self.forward, args=(pair,), daemon=True)
            self.threads.append(thread)
            thread.start()

    def forward(self, pair):
        client, server = pair['client'], pair['server']
        try:
            while not self.stop.is_set():
                # Pausing replies must leave the panel's outbound path open.
                # Keep delayed bytes in the socket until the test resumes it.
                sources = [client, server] if pair['resume'].is_set() else [client]
                readable, _, _ = select.select(sources, [], [], .05)
                for source in readable:
                    if source is server and not pair['resume'].is_set():
                        continue
                    # Throttle only the initial telemetry stream, before the last SUBACK.
                    slow = self.slow_replay and source is server and pair is self.pairs[0]
                    data = source.recv(512 if slow else 65536)
                    if slow:
                        time.sleep(.15)
                    if not data:
                        return
                    if source is server and pair['mute'].is_set():
                        continue
                    (server if source is client else client).sendall(data)
        except (OSError, ValueError):
            pass
        finally:
            client.close()
            server.close()

    def close(self):
        self.stop.set()
        self.listener.close()
        self.thread.join(timeout=2)
        for pair in self.pairs:
            pair['client'].close()
            pair['server'].close()
        for thread in self.threads:
            thread.join(timeout=2)


class ServiceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='heisha-service-build-')
        directory = Path(cls.temporary.name)
        cls.local_port = free_port()
        component = DESKTOP / '_deps/desktop_mosquitto-src'
        compiler = [*shlex.split(os.environ.get('HOST_CC', 'cc')), '-std=c11', '-pthread', '-Wall', '-Wextra', '-Werror',
                    '-I', str(ROOT / 'main'), '-I', str(component / 'port/include'),
                    '-I', str(component / 'mosquitto/include'), '-I', str(ROOT / 'targets/desktop/mosquitto/compat')]
        discard = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
        broker_library = str(DESKTOP / 'mosquitto/libheisha_mosquitto.a')
        (directory / 'broker.c').write_text(BROKER)
        cls.broker = directory / 'broker'
        subprocess.run([*compiler, str(directory / 'broker.c'), broker_library, discard, '-o', str(cls.broker)], check=True)
        (directory / 'service.c').write_text(HARNESS)
        cls.binary = directory / 'service'
        curl = shlex.split(subprocess.check_output(['curl-config', '--libs'], text=True))
        sources = [str(directory / 'service.c'),
                   *(str(ROOT / 'main' / name) for name in ['panel_mqtt_service.c', 'panel_mqtt_broker.c',
                                                            'panel_heishamon.c', 'panel_control.c', 'panel_master.c'])]
        libraries = [str(DESKTOP / 'libheisha_cjson.a'), '-L' + str(DESKTOP / 'client'),
                     '-lheisha_mqtt_client', '-Wl,-rpath,' + str(DESKTOP / 'client'), *curl, '-lm', discard]
        # Clock-controlled tests verify the production 30/15-minute intervals.
        compiler.append('-DCURVE_MINUTE_MS=90')
        compiler.append(f'-DPANEL_MQTT_PORT={cls.local_port}')
        subprocess.run([*compiler, *sources, broker_library, str(DESKTOP / 'libheisha_settings.a'),
                        *libraries, '-o', str(cls.binary)], check=True)
        # Rebuild settings with the Android policy and deliberately omit the broker library.
        cls.external_binary = directory / 'external-only'
        subprocess.run([*compiler, '-DPANEL_MQTT_EXTERNAL_ONLY', *sources,
                        '-I', str(DESKTOP / '_deps/panel_cjson-src'), str(ROOT / 'main/panel_settings.c'),
                        str(DESKTOP / 'libheisha_settings.a'), *libraries, '-o', str(cls.external_binary)],
                       check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='heisha-service-data-')
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / 'settings.conf'
        self.clients = []
        self.services = []
        self.brokers = []
        self.service_logs = {}
        self.addCleanup(self.cleanup)

    def cleanup(self):
        for client in self.clients:
            client.disconnect()
            client.loop_stop()
        for process in self.services:
            if process.poll() is None:
                process.stdin.write('quit\n')
                process.stdin.flush()
                self.assertEqual(process.wait(timeout=8), 0)
            process.stdin.close()
            process.stdout.close()
        for process in self.brokers:
            process.terminate()
            process.wait(timeout=5)

    def until(self, condition, timeout=7):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            value = condition()
            if value:
                return value
            time.sleep(.025)
        self.fail('Timed out waiting for isolated MQTT fixture')

    def start_broker(self, port=None):
        port = port or free_port()
        process = subprocess.Popen([str(self.broker), str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.brokers.append(process)
        self.until(lambda: listening(port))
        return port

    def start_service(self, binary=None):
        log_path = Path(self.directory.name) / f'service-{len(self.services)}.log'
        with log_path.open('w') as log:
            process = subprocess.Popen([str(binary or self.binary)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=log, text=True, bufsize=1,
                env=dict(os.environ, HEISHA_SETTINGS_FILE=str(self.path)))
        self.service_logs[process.pid] = log_path
        self.services.append(process)
        return process

    def command(self, process, command='status'):
        process.stdin.write(command + '\n')
        process.stdin.flush()
        while line := process.stdout.readline():
            if line.startswith('STATE '):
                return json.loads(line[6:])
        self.fail('Service probe exited')

    def connect(self, port, topic='service_test/commands/#'):
        connected, subscribed = threading.Event(), threading.Event()
        messages = queue.Queue()
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        client.on_connect = lambda c, u, f, r, p: connected.set() if not r.is_failure else None
        client.on_subscribe = lambda *args: subscribed.set()
        client.on_message = lambda c, u, message: messages.put(message)
        client.connect('127.0.0.1', port, 10)
        client.loop_start()
        self.clients.append(client)
        self.assertTrue(connected.wait(3))
        client.subscribe(topic)
        self.assertTrue(subscribed.wait(3))
        return client, messages

    def feedback(self, client, topic, value):
        client.publish('service_test/' + topic, value, qos=1, retain=True).wait_for_publish(3)

    def test_fault_timestamp_retained_until_clear(self):
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        topic = "heisha_panel/service_test/fault_since"
        client, messages = self.connect(self.local_port, topic)
        self.feedback(client, "main/Error", "H76")
        first = messages.get(timeout=5).payload
        self.assertRegex(first, rb"^H76,[0-9]{10}$")
        _, replay = self.connect(self.local_port, topic)
        self.assertEqual(replay.get(timeout=3).payload, first)
        self.feedback(client, "main/Error", "H76")
        self.feedback(client, "main/Error", "No error")
        self.assertEqual(messages.get(timeout=3).payload, b"")
        _, cleared = self.connect(self.local_port, topic)
        with self.assertRaises(queue.Empty):
            cleared.get(timeout=.4)

    def test_retained_room_temperature_on_internal_broker(self):
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        topic = "heisha_panel/service_test/room_temperature"
        sensor = "sensors/office/temperature"
        self.assertTrue(self.command(service, "sensor " + sensor)["ok"])
        client, messages = self.connect(self.local_port, topic)
        client.publish(sensor, "20.4", qos=1).wait_for_publish(3)
        self.assertEqual(messages.get(timeout=5).payload, b"20.4")
        _, replay = self.connect(self.local_port, topic)
        reading = replay.get(timeout=3)
        self.assertTrue(reading.retain)
        self.assertEqual(reading.payload, b"20.4")
        client.publish(sensor, "20.4", qos=1).wait_for_publish(3)
        client.publish(sensor, "-1.2", qos=1).wait_for_publish(3)
        self.assertEqual(messages.get(timeout=3).payload, b"-1.2")
        client.publish(sensor, "invalid", qos=1).wait_for_publish(3)
        self.assertEqual(messages.get(timeout=3).payload, b"")
        _, cleared = self.connect(self.local_port, topic)
        with self.assertRaises(queue.Empty):
            cleared.get(timeout=.4)

    def test_room_temperature_follows_master_and_private_meter(self):
        port = self.start_broker()
        topic = "heisha_panel/service_test/room_temperature"
        meter = "sensors/switchbot_AABBCCDDEEFF/temperature"
        config = f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n"
        self.path.with_suffix(".conf.mqtt").write_text(config)
        client, messages = self.connect(port, topic)
        _, individual = self.connect(port, meter)
        client.publish(topic, "99", retain=True, qos=1).wait_for_publish(3)
        self.assertEqual(messages.get(timeout=3).payload, b"99")
        first = self.start_service()
        self.until(lambda: self.command(first)["master"])
        self.assertEqual(messages.get(timeout=5).payload, b"")
        self.assertTrue(self.command(first, "sensor " + meter)["ok"])
        self.assertTrue(self.command(first, "meter " + meter)["ok"])
        self.assertEqual(messages.get(timeout=3).payload, b"21.7")
        _, replay = self.connect(port, topic)
        reading = replay.get(timeout=3)
        self.assertTrue(reading.retain)
        self.assertEqual(reading.payload, b"21.7")
        self.path = self.path.with_name("second.conf")
        self.path.with_suffix(".conf.mqtt").write_text(config)
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(first)["master"])
        self.assertEqual(messages.get(timeout=5).payload, b"")
        self.command(first, "expire_meters")
        self.command(first, "meter " + meter)
        with self.assertRaises(queue.Empty):
            messages.get(timeout=.4)
        self.command(second, "meter " + meter)
        self.assertEqual(messages.get(timeout=3).payload, b"21.7")
        self.command(second, "expire_meters")
        self.assertEqual(messages.get(timeout=3).payload, b"")
        self.assertTrue(individual.empty())

    def test_meter_on_internal_broker_without_selection(self):
        service = self.start_service()
        self.until(lambda: listening(self.local_port))
        topic = "sensors/switchbot_112233445566/temperature"
        _, messages = self.connect(self.local_port, topic)
        self.assertTrue(self.command(service, "meter " + topic)["ok"])
        with self.assertRaises(queue.Empty):
            messages.get(timeout=1)
        self.assertTrue(self.command(service, "share 112233445566")["ok"])
        self.assertTrue(self.command(service, "meter " + topic)["ok"])
        self.assertEqual(messages.get(timeout=4).payload, b"21.7")
        self.assertFalse(self.command(service)["room_known"])
        _, replay = self.connect(self.local_port, topic)
        reading = replay.get(timeout=3)
        self.assertTrue(reading.retain)
        self.assertEqual(reading.payload, b"21.7")

    def test_meter_preview_on_new_panel(self):
        port = self.start_broker()
        topic = "sensors/switchbot_AABBCCDDEEFF/temperature"
        client, messages = self.connect(port, topic)
        client.publish(topic, "21.7", qos=1, retain=True).wait_for_publish(3)
        messages.get(timeout=3)
        client.publish("heisha_panel/service_test/room_sensor", topic, qos=1, retain=True).wait_for_publish(3)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        panel = self.start_service()
        self.until(lambda: self.command(panel)["display_known"])
        state = self.command(panel)
        self.assertEqual(state["display"], 21.7)
        self.assertFalse(state["room_known"])
        self.assertTrue(messages.empty())
        client.publish(topic, "21.8", qos=1, retain=True).wait_for_publish(3)
        self.until(lambda: self.command(panel)["room_known"])
        state = self.command(panel)
        self.assertEqual((state["display"], state["room"]), (21.8, 21.8))

    def test_meter_topics_from_follower(self):
        port = self.start_broker()
        first = self.path
        config = f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n"
        first.with_suffix(".conf.mqtt").write_text(config)
        receiver = self.start_service()
        self.until(lambda: self.command(receiver)["master"])
        self.path = first.with_name("peer.conf")
        self.path.with_suffix(".conf.mqtt").write_text(config)
        peer = self.start_service()
        self.until(lambda: self.command(peer)["master"] and not self.command(receiver)["master"])
        topics = ["sensors/switchbot_AABBCCDDEEFF/temperature", "sensors/switchbot_112233445566/temperature"]
        _, messages = self.connect(port, "sensors/+/temperature")
        self.assertTrue(self.command(receiver, "sensor " + topics[0])["ok"])
        self.until(lambda: self.path.with_suffix(".conf.room").exists() and
                   topics[0] in self.path.with_suffix(".conf.room").read_text())
        self.assertTrue(self.command(receiver, "share AABBCCDDEEFF")["ok"])
        self.assertTrue(self.command(receiver, "share 112233445566")["ok"])
        self.assertTrue(self.command(peer, "meter " + topics[1])["ok"])
        for topic in topics:
            self.assertTrue(self.command(receiver, "meter " + topic)["ok"])
        received = [messages.get(timeout=4) for _ in topics]
        self.assertEqual({m.topic for m in received}, set(topics))
        self.assertTrue(all(m.payload == b"21.7" and not m.retain for m in received))
        self.until(lambda: self.command(peer)["room_known"] and self.command(peer)["room"] == 21.7)
        _, replay = self.connect(port, "sensors/+/temperature")
        saved = [replay.get(timeout=3) for _ in topics]
        self.assertEqual({m.topic for m in saved}, set(topics))
        self.assertTrue(all(m.retain and m.payload == b"21.7" for m in saved))
        self.assertTrue(messages.empty())
        # Changing Use on the other panel updates the shared topic without
        # transferring any local publishing permissions.
        self.assertTrue(self.command(peer, "sensor " + topics[1])["ok"])
        self.until(lambda: topics[1] in first.with_suffix(".conf.room").read_text())
        self.assertTrue(self.command(peer, "sensor ")["ok"])
        self.until(lambda: not self.command(receiver)["room_known"] and not self.command(peer)["room_known"])
        self.assertIn("AABBCCDDEEFF,112233445566", first.with_suffix(".conf.ble").read_text())
        self.assertFalse(self.path.with_suffix(".conf.ble").exists())
        self.assertTrue(self.command(receiver, "unshare 112233445566")["ok"])
        self.assertTrue(self.command(peer, "meter " + topics[0])["ok"])
        with self.assertRaises(queue.Empty):
            messages.get(timeout=1)

    def test_retained_host_precedes_saved_address(self):
        port = self.start_broker()
        observer, _ = self.connect(port)
        observer.publish("heisha_panel/service_test/heishamon", "None", qos=1, retain=True).wait_for_publish(3)
        self.path.write_text("heisha-settings-v1\nheishamon=127.0.0.1:1\n")
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"] and "heishamon=\n" in self.path.read_text())
        self.assertNotIn("GET http://127.0.0.1:1/", self.service_logs[service.pid].read_text())

    def test_tank_schedule_fallback_follower_and_takeover(self):
        self.check_week_schedule(tank=True)

    def test_schedule_fallback_follower_and_takeover(self):
        self.check_week_schedule(tank=False)

    def check_week_schedule(self, tank):
        port = self.start_broker()
        root = "heisha_panel/service_test/"
        key = "tank_schedule" if tank else "schedule"
        suffix = ".conf.tank-schedule" if tank else ".conf.schedule"
        field = "tank_ui" if tank else "target"
        temperature = 52 if tank else 19.5
        manual = 47 if tank else 21.7
        observer, events = self.connect(port, root+key)
        config = f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n"
        def settings(name, initial):
            self.path = self.path.with_name(name + ".conf")
            self.path.with_suffix(".conf.mqtt").write_text(config)
            path = self.path.with_suffix(suffix)
            path.write_text(f"heisha-settings-v1\n{key}={initial}\n")
            return path
        fallback = "0" + ("|0000500-000" if tank else "|0000190-000") * 7
        observer.publish(root+key, "1|0700525-000||||||" if tank else "1|2460195-000||||||", retain=True, qos=1).wait_for_publish(3)
        events.get(timeout=3)
        one = settings("one", fallback)
        first = self.start_service()
        self.assertEqual(events.get(timeout=6).payload.decode(), fallback)
        two = settings("two", "0|||||||")
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(first)["master"])
        self.until(lambda: fallback in two.read_text())
        # Leave the next hour free so a real clock boundary cannot end the manual override.
        hours = sorted((time.localtime().tm_hour + i) % 24 for i in range(2, 10))
        options = "002" if tank else "211"
        full = "1" + ("|" + "".join(f"{h:02d}00{int(temperature*10)}{chr(65+i)}{options}" for i, h in enumerate(hours))) * 7
        self.assertTrue(self.command(first, key + " " + full)["ok"])
        self.assertEqual(events.get(timeout=4).payload.decode(), full)
        self.until(lambda: self.command(second)[field] == temperature and self.command(first)[field] == temperature)
        self.until(lambda: full in one.read_text() and full in two.read_text())
        self.assertTrue(self.command(first, "tank_goal 47" if tank else "target 217")["ok"])
        self.until(lambda: self.command(second)[field] == manual)
        third_path = settings("three", fallback)
        third = self.start_service(self.external_binary)
        self.until(lambda: self.command(third)["master"] and self.command(third)[field] == manual)
        self.until(lambda: full in third_path.read_text())
        time.sleep(2.3)
        self.assertEqual(self.command(third)[field], manual)
        self.assertTrue(events.empty(), "Adopting a retained schedule must not echo it")

    def test_preference_fallback_and_follower_edits(self):
        port = self.start_broker()
        root = "heisha_panel/service_test/"
        observer, commands = self.connect(port)
        sensor = "sensors/office/temperature"
        target = "sensors/office/target_temperature"
        for key, value in (("heishamon", "bad host"), ("room_sensor", sensor), ("target_topic", "bad"),
                           ("room_target", "19.5"), ("powerful_delta", "0.3"), ("powerful_start_on", "2"), ("tank_target", "99"),
                           ("cv_step_up", "15"), ("cv_step_down", "10"),
                           ("cv_up_minutes", "0"), ("cv_down_minutes", "1441"),
                           ("prevent_tank_heating", "1"), ("mqtt", "internal")):
            observer.publish(root + key, value, qos=1, retain=True).wait_for_publish(3)
        observer.publish(target, "invalid", qos=1, retain=True).wait_for_publish(3)
        config = f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n"
        self.path.with_suffix(".conf.mqtt").write_text(config)
        for suffix, value in (("room", "room_sensor=sensors/other/temperature"), ("target", "room_target=200"),
                              ("listen", f"target_topic={target} 217"), ("tank", "tank_target=58"),
                              ("cvupminutes", "cv_up_minutes=12"), ("boost", "powerful_delta=15")):
            self.path.with_suffix(".conf." + suffix).write_text(f"heisha-settings-v1\n{value}\n")
        first = self.start_service()
        self.until(lambda: self.command(first)["master"] and self.command(first)["prevent"])
        expected = {"room_sensor": sensor, "target_topic": target, "heishamon": "None", "room_target": "19.5",
                    "cv_up_minutes": "12", "cv_down_minutes": "15",
                    "curve_auto": "0", "powerful_start_on": "1", "powerful_stop_on": "1",
                    "powerful_stop": "0.2", "powerful_delta": "1.5", "tank_target": "58", "prevent_tank_heating": "1"}
        def retained(topic, value):
            _, messages = self.connect(port, topic)
            reply = messages.get(timeout=3)
            self.assertTrue(reply.retain)
            self.assertEqual(reply.payload, value.encode(), topic)
        self.until(lambda: self.command(first)["target"] == 21.7)
        time.sleep(2.2)
        for key, value in expected.items():
            retained(root + key, value)
        retained(target, "21.7")
        self.assertIn("room_target=195", self.path.with_suffix(".conf.target").read_text())
        self.path = self.path.with_name("second.conf")
        mqtt_path = self.path.with_suffix(".conf.mqtt")
        mqtt_path.write_text(config)
        start_path = self.path.with_suffix(".conf.pstart")
        start_path.write_text("heisha-settings-v1\npwr_start_on=0\n")
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(first)["master"])
        self.until(lambda: self.command(second)["target"] == 21.7)
        self.until(lambda: "pwr_start_on=1" in start_path.read_text())
        edits = (("host 127.0.0.1:1", "heishamon", "127.0.0.1:1", "", "heishamon=127.0.0.1:1"),
                 ("sensor sensors/hall/temperature", "room_sensor", "sensors/hall/temperature", ".room",
                  "room_sensor=sensors/hall/temperature"),
                 ("curve_auto 1", "curve_auto", "1", ".curve", "curve_auto=1"),
                 ("start_on 0", "powerful_start_on", "0", ".pstart", "pwr_start_on=0"),
                 ("stop_on 0", "powerful_stop_on", "0", ".pstop", "pwr_stop_on=0"),
                 ("cutoff 4", "powerful_stop", "0.4", ".stop", "powerful_stop=4"),
                 ("up 17", "cv_up_minutes", "17", ".cvupminutes", "cv_up_minutes=17"),
                 ("down 8", "cv_down_minutes", "8", ".cvdownminutes", "cv_down_minutes=8"),
                 ("boost 20", "powerful_delta", "2.0", ".boost", "powerful_delta=20"),
                 ("target 225", "room_target", "22.5", ".target", "room_target=225"),
                 ("tank_goal 60", "tank_target", "60", ".tank", "tank_target=60"),
                 ("prevent 0", "prevent_tank_heating", "0", ".dhw", "dhw_delay=0"),
                 ("topic ", "target_topic", "None", ".listen", "target_topic=\n"))
        for command, key, payload, suffix, stored in edits:
            self.assertTrue(self.command(first, command)["ok"], command)
            path = Path(str(self.path) + suffix)
            self.until(lambda: path.exists() and stored in path.read_text())
            retained(root + key, payload)
        retained(target, "22.5")
        self.assertEqual(self.command(second)["target"], 22.5)
        self.assertEqual(mqtt_path.read_text(), config)
        self.assertTrue(commands.empty())

    def test_powerful_stop_delayed_echo_retains_last_edit(self):
        port = self.start_broker()
        topic = "heisha_panel/service_test/powerful_stop_on"
        _, updates = self.connect(port, topic)
        proxy = WireProxy(port)
        self.addCleanup(proxy.close)
        self.path.with_suffix(".conf.mqtt").write_text(
            f"heisha-settings-v1\nmqtt=external 127.0.0.1:{proxy.port}\n")
        panel = self.start_service()
        self.assertEqual(updates.get(timeout=6).payload, b"1")
        # Delay telemetry replies until the second edit is saved on the panel.
        resume = proxy.pairs[0]["resume"]
        resume.clear()
        try:
            self.assertTrue(self.command(panel, "stop_on 0")["ok"])
            self.assertEqual(updates.get(timeout=2).payload, b"0")
            self.assertTrue(self.command(panel, "stop_on 1")["ok"])
        finally:
            resume.set()
        self.assertEqual(updates.get(timeout=3).payload, b"1")
        _, snapshot = self.connect(port, topic)
        latest = snapshot.get(timeout=3)
        self.assertTrue(latest.retain)
        self.assertEqual(latest.payload, b"1")
        self.assertIn("pwr_stop_on=1", self.path.with_suffix(".conf.pstop").read_text())

    def test_shared_prevention_survives_empty_broker_and_stale_peer(self):
        topic = "heisha_panel/service_test/prevent_tank_heating"
        first_path = self.path.with_suffix(".conf.dhw")
        first_path.write_text("heisha-settings-v1\ndhw_delay=1\n")
        host = self.start_service()
        self.until(lambda: self.command(host)["master"])
        observer, changes = self.connect(self.local_port, topic)
        self.assertEqual(changes.get(timeout=5).payload, b"1")
        self.path = self.path.with_name("second.conf")
        self.path.with_suffix(".conf.mqtt").write_text(
            f"heisha-settings-v1\nmqtt=external 127.0.0.1:{self.local_port}\n")
        peer = self.start_service()
        self.until(lambda: self.command(peer)["master"] and self.command(peer)["prevent"])
        second_path = self.path.with_suffix(".conf.dhw")
        self.until(lambda: second_path.exists() and "dhw_delay=1" in second_path.read_text())
        self.assertTrue(self.command(host, "prevent 0")["ok"])
        self.assertEqual(changes.get(timeout=3).payload, b"0")
        self.until(lambda: not self.command(peer)["prevent"] and "dhw_delay=0" in second_path.read_text())
        self.assertTrue(self.command(peer, "prevent 1")["ok"])
        self.assertEqual(changes.get(timeout=3).payload, b"1")
        self.until(lambda: self.command(host)["prevent"] and "dhw_delay=1" in first_path.read_text())
        observer.publish(topic, "bad", qos=1).wait_for_publish(3)
        self.assertEqual(changes.get(timeout=3).payload, b"bad")
        time.sleep(.3)
        self.assertTrue(changes.empty())
        self.assertTrue(self.command(host)["prevent"] and self.command(peer)["prevent"])
        _, retained = self.connect(self.local_port, topic)
        message = retained.get(timeout=3)
        self.assertTrue(message.retain)
        self.assertEqual(message.payload, b"1")

    def test_shared_tank_goal_and_independent_cv_from_master(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        for name, value in (("Operating_Mode_State", "3"), ("DHW_Temp", "54"),
                            ("DHW_Target_Temp", "47"), ("DHW_Heat_Delta", "-8"),
                            ("Heatpump_State", "1"), ("Defrosting_State", "0"),
                            ("ThreeWay_Valve_State", "0"), ("Compressor_Freq", "0")):
            self.feedback(observer, "main/" + name, value)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n")
        self.path.with_suffix(".conf.tank").write_text("heisha-settings-v1\ntank_target=55\n")
        self.path.with_suffix(".conf.dhw").write_text("heisha-settings-v1\ndhw_delay=1\n")
        first = self.start_service()
        self.until(lambda: self.command(first)["master"] and self.command(first)["live"])
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(first)["master"])
        topic = "heisha_panel/service_test/tank_target"
        _, goals = self.connect(external, topic)
        self.assertTrue(self.command(first, "tank_goal 56")["ok"])
        self.assertEqual(goals.get(timeout=3).payload, b"56")
        self.until(lambda: self.command(second)["tank_ui"] == 56)
        changed = commands.get(timeout=3)
        self.assertEqual(changed.payload, b"48")
        self.feedback(observer, "main/DHW_Target_Temp", "48")
        self.until(lambda: not self.command(second)["busy"])
        _, retained = self.connect(external, topic)
        self.assertTrue(retained.get(timeout=3).retain)
        self.assertTrue(self.command(first, "tank_goal 65")["ok"])
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload, message.retain),
                         ("service_test/commands/SetDHWTemp", b"65", False))
        self.feedback(observer, "main/DHW_Target_Temp", "65")
        self.until(lambda: not self.command(second)["busy"])
        self.assertEqual(self.command(second)["tank_ui"], 65)
        self.assertTrue(self.command(second, "heating 4")["ok"])
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetOperationMode", b"4"))
        self.feedback(observer, "main/Operating_Mode_State", "4")
        self.until(lambda: not self.command(second)["busy"])
        self.assertEqual(self.command(first)["tank_ui"], 65)
        self.assertTrue(self.command(first, "dhw 0")["ok"])
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetOperationMode", b"0"))
        self.feedback(observer, "main/Operating_Mode_State", "0")
        self.until(lambda: not self.command(first)["busy"])
        self.assertTrue(self.command(first, "tank_goal 66")["ok"])
        self.until(lambda: self.command(second)["tank_ui"] == 66)
        time.sleep(.2)
        self.assertTrue(commands.empty(), "Externally disabled DHW must remain untouched")

    def test_tank_only_power_switches_preserve_cv_off(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n")
        for name, value in (("Operating_Mode_State", "3"), ("Heatpump_State", "1")):
            self.feedback(observer, "main/" + name, value)
        service = self.start_service()
        self.until(lambda: self.command(service)["master"] and self.command(service)["available"])
        self.assertTrue(self.command(service, "dhw 0")["ok"])
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetHeatpump", b"0"))
        self.feedback(observer, "main/Heatpump_State", "0")
        self.until(lambda: not self.command(service)["busy"])
        self.assertTrue(self.command(service, "dhw 1")["ok"])
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetHeatpump", b"1"))
        self.feedback(observer, "main/Heatpump_State", "1")
        self.until(lambda: not self.command(service)["busy"])
        self.assertTrue(commands.empty())

    def test_switching_closes_listener_and_preserves_receiving_and_commands(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        service = self.start_service()
        self.until(lambda: listening(self.local_port))
        self.assertTrue(self.command(service, f'external localhost:{external}')['ok'])
        self.until(lambda: not listening(self.local_port))
        self.until(lambda: self.command(service)['available'])
        self.feedback(observer, 'main/Main_Outlet_Temp', '33.5')
        self.feedback(observer, 'main/Quiet_Mode_Level', '0')
        self.until(lambda: self.command(service)['flow_known'])
        self.assertEqual(self.command(service)['flow'], 33.5)
        self.until(lambda: self.command(service, 'quiet 2')['ok'])
        self.assertEqual(commands.get(timeout=3).payload, b'2')
        self.feedback(observer, 'main/Quiet_Mode_Level', '2')
        self.until(lambda: not self.command(service)['busy'])
        self.assertIn('Confirmed', self.command(service)['message'])
        topic = 'sensors/service_room/target_temperature'
        self.assertTrue(self.command(service, 'topic ' + topic)['ok'])
        self.command(service, 'target 225')
        _, values = self.connect(external, topic)
        message = values.get(timeout=3)
        self.assertEqual(message.payload, b'22.5')
        _, retained = self.connect(external, topic)
        message = retained.get(timeout=3)
        self.assertTrue(message.retain)
        time.sleep(.2)
        self.assertTrue(values.empty(), 'Targets must not echo')
        self.assertTrue(commands.empty(), 'No command replay')
        for _ in range(2):
            self.command(service, 'internal')
            self.until(lambda: listening(self.local_port))
            self.command(service, f'external localhost:{external}')
            self.until(lambda: not listening(self.local_port))
            self.until(lambda: self.command(service)['available'])
        self.assertTrue(commands.empty())

    def test_tablet_external_only(self):
        external = self.start_broker()
        for index, config in enumerate((None, 'internal ', f'internal 127.0.0.1:{external}', 'invalid')):
            self.path = Path(self.directory.name) / f'tablet-{index}.conf'
            if config is not None:
                self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt={config}\n')
            panel = self.start_service(self.external_binary)
            state = self.command(panel, 'internal')
            self.assertFalse(state['ok'])
            self.assertTrue(state['external'])
            self.assertFalse(self.command(panel, 'external bad/address')['ok'])
            time.sleep(.15)
            self.assertFalse(self.command(panel)['available'])
            self.assertFalse(listening(self.local_port))
        self.assertTrue(self.command(panel, f'external 127.0.0.1:{external}')['ok'])
        self.until(lambda: self.command(panel)['master'])
        self.assertFalse(self.command(panel, 'internal')['ok'])
        self.assertTrue(self.command(panel)['external'])
        self.assertFalse(listening(self.local_port))
        self.path = Path(self.directory.name) / 'saved.conf'
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        saved = self.start_service(self.external_binary)
        self.until(lambda: self.command(saved)['available'])
        self.assertFalse(listening(self.local_port))

    def test_tablet_clear_address_disconnects_and_stays_disconnected(self):
        port = self.start_broker()
        panel = self.start_service(self.external_binary)
        self.assertTrue(self.command(panel, f'external 127.0.0.1:{port}')['ok'])
        self.until(lambda: self.command(panel)['master'])
        self.assertTrue(self.command(panel, 'external ')['ok'])
        self.until(lambda: not self.command(panel)['available'])
        self.assertFalse(self.command(panel)['master'])
        self.assertEqual(self.path.with_suffix('.conf.mqtt').read_text(), 'heisha-settings-v1\nmqtt=\n')
        reopened = self.start_service(self.external_binary)
        time.sleep(.4)
        self.assertTrue(self.command(reopened)['external'])
        self.assertFalse(self.command(reopened)['available'])
        self.assertFalse(listening(self.local_port))
        self.assertTrue(self.command(reopened, f'external 127.0.0.1:{port}')['ok'])
        self.until(lambda: self.command(reopened)['master'])

    def test_offline_target_survives_failed_reconnect_and_retained_replay(self):
        port = free_port()
        target = 'sensors/office/target_temperature'
        root = 'heisha_panel/service_test/'
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n')
        self.path.with_suffix('.conf.listen').write_text(f'heisha-settings-v1\ntarget_topic={target} 200\n')
        panel = self.start_service(self.external_binary)
        log = self.service_logs[panel.pid]
        self.until(lambda: 'Connecting to external MQTT' in log.read_text())
        self.assertEqual(self.command(panel, 'target 215')['target'], 21.5)
        self.until(lambda: log.read_text().count('Connecting to external MQTT') >= 2)
        time.sleep(.15)
        self.start_broker(port)
        observer, commands = self.connect(port)
        for topic, value in [(target, '20.0'), (root + 'room_target', '20.0'), (root + 'target_topic', target)]:
            observer.publish(topic, value, qos=1, retain=True).wait_for_publish(3)
        self.until(lambda: self.command(panel)['master'])
        time.sleep(2.2)
        for topic in (target, root + 'room_target'):
            _, messages = self.connect(port, topic)
            latest = messages.get(timeout=3)
            self.assertTrue(latest.retain)
            self.assertEqual(latest.payload, b'21.5')
        self.assertEqual(self.command(panel)['target'], 21.5)
        self.assertTrue(commands.empty())

    def test_saved_external_mode_and_reconnect_never_start_internal_listener(self):
        external = free_port()
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        service = self.start_service()
        time.sleep(.3)
        self.assertFalse(listening(self.local_port))
        self.assertFalse(self.command(service)['available'])
        self.start_broker(external)
        observer, commands = self.connect(external)
        self.until(lambda: self.command(service)['available'])
        self.feedback(observer, 'main/Main_Outlet_Temp', '31')
        self.until(lambda: self.command(service)['flow_known'])
        process = self.brokers.pop()
        process.terminate()
        process.wait(timeout=5)
        self.until(lambda: not self.command(service)['available'])
        self.assertFalse(self.command(service)['flow_known'])
        self.assertFalse(listening(self.local_port))
        self.start_broker(external)
        self.until(lambda: self.command(service)['available'])
        self.assertTrue(commands.empty())

    def test_offline_tank_edit_wins_over_retained_goal_on_connection(self):
        external = self.start_broker()
        topic = "heisha_panel/service_test/tank_target"
        observer, goals = self.connect(external, topic)
        observer.publish(topic, "50", qos=1, retain=True).wait_for_publish(3)
        self.assertEqual(goals.get(timeout=3).payload, b"50")
        self.feedback(observer, "main/Main_Outlet_Temp", "32")
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{free_port()}\n")
        service = self.start_service()
        self.assertTrue(self.command(service, "tank_goal 61")["ok"])
        self.assertTrue(self.command(service, f"external 127.0.0.1:{external}")["ok"])
        self.assertEqual(goals.get(timeout=5).payload, b"61")
        self.assertEqual(self.command(service)["tank_ui"], 61)
        _, retained = self.connect(external, topic)
        self.assertEqual(retained.get(timeout=3).payload, b"61")
        observer.publish(topic, "59", qos=1, retain=True).wait_for_publish(3)
        self.until(lambda: self.command(service)["tank_ui"] == 59)

    def test_external_retained_sensor_and_target_feedback_never_echoes(self):
        external = self.start_broker()
        observer, messages = self.connect(external, '#')
        sensor, target = 'sensors/service_room/temperature', 'sensors/service_room/target_temperature'
        for topic, value in [(sensor, '19.6'), (target, '21.5')]:
            observer.publish(topic, value, qos=1, retain=True).wait_for_publish(3)
            self.assertEqual(messages.get(timeout=3).payload, value.encode())
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        self.path.with_suffix('.conf.room').write_text(f'heisha-settings-v1\nroom_sensor={sensor}\n')
        self.path.with_suffix('.conf.listen').write_text(f'heisha-settings-v1\ntarget_topic={target}\n')
        service = self.start_service()
        self.until(lambda: self.command(service)['room_known'] and self.command(service)['target_known'])
        state = self.command(service)
        self.assertEqual((state['room'], state['target']), (19.6, 21.5))
        self.assertFalse(listening(self.local_port))
        time.sleep(.2)
        while not messages.empty():
            self.assertIn(messages.get_nowait().topic, ('heisha_panel/service_test/cv_master',
                                                        'heisha_panel/service_test/presence'),
                             'Receiving retained state must not echo or publish commands')

    def test_slow_retained_startup_keeps_making_progress(self):
        external = self.start_broker()
        publisher, commands = self.connect(external)
        for i in range(180):
            publisher.publish(f'service_test/main/Unused_{i}', "x" * 80, retain=True)
        self.feedback(publisher, 'main/Main_Outlet_Temp', '33.5')
        proxy = WireProxy(external, slow_replay=True)
        self.addCleanup(proxy.close)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{proxy.port}\n')
        service = self.start_service()
        self.until(lambda: self.command(service)['available'], timeout=13)
        self.assertEqual(self.command(service)['flow'], 33.5)
        log = self.service_logs[service.pid].read_text()
        self.assertEqual(log.count('Connecting to external MQTT broker'), 1)
        self.assertTrue(commands.empty())

    def test_large_retained_startup_burst_does_not_trigger_reconnects(self):
        external = self.start_broker()
        publisher, commands = self.connect(external)
        # QoS 0 retained telemetry is delivered before the later subscription
        # acknowledgements. Hundreds of topics must not starve those ACKs.
        for i in range(300):
            publisher.publish(f'service_test/main/Unused_{i}', str(i), retain=True)
        self.feedback(publisher, 'main/Main_Outlet_Temp', '33.5')
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        service = self.start_service()
        started = time.monotonic()
        self.until(lambda: self.command(service)['available'], timeout=7)
        self.assertLess(time.monotonic() - started, 3, 'Retained telemetry must drain promptly')
        state = self.command(service)
        self.assertTrue(state['flow_known'])
        self.assertEqual(state['flow'], 33.5)
        time.sleep(.2)
        log = self.service_logs[service.pid].read_text()
        self.assertEqual(log.count('Connecting to external MQTT broker'), 1)
        self.assertEqual(log.count('External MQTT subscriptions active'), 1)
        self.assertTrue(commands.empty(), 'Startup feedback must not create pump commands')

    def test_newest_panel_is_master_followers_keep_ui_controls_and_failover(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        self.feedback(observer, 'main/Operating_Mode_State', '4')
        self.feedback(observer, 'main/Heatpump_State', '1')
        self.feedback(observer, 'main/Quiet_Mode_Level', '0')
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        first = self.start_service()
        self.until(lambda: self.command(first)['master'])
        first_id = self.command(first)['id']
        second = self.start_service()
        self.until(lambda: self.command(second)['master'] and not self.command(first)['master'])
        self.until(lambda: self.command(first)['panels'] == self.command(second)['panels'] == 2)
        self.assertNotEqual(first_id, self.command(second)['id'])
        self.until(lambda: self.command(first)['owner'] == self.command(second)['id'])
        self.assertFalse(self.command(first, 'heating 3')['ok'], 'Follower must not switch CV')
        self.assertTrue(self.command(second, 'heating 3')['ok'])
        request = commands.get(timeout=3)
        self.assertEqual((request.topic, request.payload), ('service_test/commands/SetOperationMode', b'3'))
        self.feedback(observer, 'main/Operating_Mode_State', '3')
        self.until(lambda: not self.command(second)['busy'])
        self.assertTrue(self.command(first, 'quiet 2')['ok'], 'Follower UI controls stay usable')
        self.assertEqual(commands.get(timeout=3).payload, b'2')
        self.feedback(observer, 'main/Quiet_Mode_Level', '2')
        self.until(lambda: not self.command(first)['busy'])
        # A displaced ownership connection must not keep reconnecting and
        # stealing master status back from the newly started panel.
        time.sleep(3)
        self.assertTrue(self.command(second)['master'])
        self.assertFalse(self.command(first)['master'])
        self.assertTrue(commands.empty())
        second.terminate()
        second.wait(timeout=5)
        self.until(lambda: self.command(first)['master'], timeout=20)
        self.assertEqual(self.command(first)['panels'], 1)
        self.assertTrue(self.command(first, 'heating 4')['ok'])
        self.assertEqual(commands.get(timeout=3).payload, b'4')

    def test_exact_braking_boundary_ignores_saved_margin(self):
        port = self.start_broker()
        observer, commands = self.connect(port)
        topic = "heisha_panel/service_test/cv_margin"
        sensor = "sensors/office/temperature"
        for key, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "4"),
                           ("Heatpump_State", "1"), ("Defrosting_State", "0"), ("Error", "No error")):
            self.feedback(observer, "main/" + key, value)
        for suffix, value in (("mqtt", f"mqtt=external 127.0.0.1:{port}"),
                              ("room", f"room_sensor={sensor}"), ("target", "room_target=200")):
            self.path.with_suffix(".conf." + suffix).write_text(f"heisha-settings-v1\n{value}\n")
        for field in ("Heating_Mode", "Z1_Heat_Request_Temp", "ThreeWay_Valve_State"):
            self.feedback(observer, "main/" + field, "0")
        observer.publish(topic, "0.4", qos=1, retain=True).wait_for_publish(3)
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        self.assertTrue(self.command(service, "curve_auto 1")["ok"])
        observer.publish(sensor, "20.2", qos=1).wait_for_publish(3)
        shift = "service_test/commands/SetZ1HeatRequestTemperature"
        # Retained correction alone cannot authorize an automatic step.
        with self.assertRaises(queue.Empty):
            commands.get(timeout=1.8)
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "0")
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), (shift, b"-5"))
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-5")
        self.until(lambda: not self.command(service)["busy"])
        observer.publish(sensor, "20.21", qos=1).wait_for_publish(3)
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetOperationMode", b"3"))

        self.feedback(observer, "main/Operating_Mode_State", "3")
        saved = "heisha_panel/service_test/cv_before_brake"
        _, replay = self.connect(port, saved)
        message = replay.get(timeout=3)
        self.assertTrue(message.retain)
        self.assertEqual(message.payload, b"200,0")

        # A new master must restore the offset before restarting heating.
        self.path = self.path.with_name("second.conf")
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(service)["master"])
        self.feedback(observer, "main/Operating_Mode_State", "3")
        observer.publish(sensor, "19.9", qos=1).wait_for_publish(3)
        self.assertEqual(replay.get(timeout=5).payload, b"200,0")
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-5")
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), (shift, b"-1"))
        self.assertEqual(replay.get(timeout=3).payload, b"200,0,r")
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-3")
        # A takeover while the return is unconfirmed must not start CV at -3.
        self.path = self.path.with_name("third.conf")
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        third = self.start_service()
        self.until(lambda: self.command(third)["master"] and not self.command(second)["master"])
        self.feedback(observer, "main/Operating_Mode_State", "3")
        observer.publish(sensor, "19.9", qos=1).wait_for_publish(3)
        self.assertEqual(replay.get(timeout=5).payload, b"200,0,r")
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-3")
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), (shift, b"-1"))
        with self.assertRaises(queue.Empty):
            commands.get(timeout=.4)
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-1")
        self.assertEqual(replay.get(timeout=3).payload, b"")
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ("service_test/commands/SetOperationMode", b"4"))

    def test_cv_restart_keeps_current_shift(self):
        port = self.start_broker()
        observer, commands = self.connect(port)
        sensor = "sensors/office/temperature"
        root = "heisha_panel/service_test/"
        for key, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "4"),
                           ("Heatpump_State", "1"), ("Defrosting_State", "0"),
                           ("Heating_Mode", "0"), ("ThreeWay_Valve_State", "0"),
                           ("Powerful_Mode_Time", "3"), ("Z1_Heat_Request_Temp", "-3")):
            self.feedback(observer, "main/" + key, value)
        for topic, value in ((root+"curve_auto","1"), (root+"room_target","20.0"),
                             (root+"room_sensor",sensor), (sensor,"20.21")):
            observer.publish(topic,value,qos=1,retain=True).wait_for_publish(3)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        def expect(key, payload):
            message = commands.get(timeout=6)
            self.assertEqual((message.topic, message.payload, message.retain),
                             ("service_test/commands/" + key, payload, False))
        expect("SetPowerfulMode", b"0")
        self.feedback(observer, "main/Powerful_Mode_Time", "0")
        expect("SetOperationMode", b"3")
        self.feedback(observer, "main/Operating_Mode_State", "3")
        self.until(lambda: not self.command(service)["busy"])
        observer.publish(sensor, "20.01", qos=1).wait_for_publish(3)
        with self.assertRaises(queue.Empty):
            commands.get(timeout=.4)
        observer.publish(sensor, "20", qos=1).wait_for_publish(3)
        expect("SetOperationMode", b"4")
        self.feedback(observer,"main/Operating_Mode_State","4")
        self.until(lambda: not self.command(service)["busy"])

    def test_auto_starts_from_tank_only_after_boot(self):
        port = self.start_broker()
        observer, commands = self.connect(port)
        for key, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "3"),
                           ("Heatpump_State", "1"), ("Defrosting_State", "0"),
                           ("Heating_Mode", "0"), ("ThreeWay_Valve_State", "0")):
            self.feedback(observer, "main/" + key, value)
        root = "heisha_panel/service_test/"
        sensor = "sensors/office/temperature"
        for topic, value in ((root+"curve_auto","1"), (root+"room_target","19.0"),
                             (root+"room_sensor",sensor), (sensor,"18.1"), (root+"flow_min","340,0")):
            observer.publish(topic,value,qos=1,retain=True).wait_for_publish(3)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        with self.assertRaises(queue.Empty):
            commands.get(timeout=2.5)
        self.feedback(observer, "main/Operating_Mode_State", "3")
        message = commands.get(timeout=6)
        self.assertEqual((message.topic, message.payload, message.retain),
                         ("service_test/commands/SetOperationMode", b"4", False))
        self.feedback(observer, "main/Operating_Mode_State", "4")
        self.until(lambda: not self.command(service)["busy"])

        # A cold start bypasses warm-up, but still needs live offset feedback.
        shift = "service_test/commands/SetZ1HeatRequestTemperature"
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "2")
        for value in (5, 4, 3, 2):
            message = commands.get(timeout=3)
            self.assertEqual((message.topic, message.payload, message.retain),
                             (shift, str(value).encode(), False))
            self.feedback(observer, "main/Z1_Heat_Request_Temp", str(value))
            self.until(lambda: not self.command(service)["busy"])
            if value == 5:
                observer.publish(sensor, "18.8", qos=1).wait_for_publish(3)
        with self.assertRaises(queue.Empty):
            commands.get(timeout=.7)

    def test_warmup_deadline_survives_master_change(self):
        port = self.start_broker()
        topic = "heisha_panel/service_test/cv_warmup_until"
        observer, events = self.connect(port, topic)
        config = f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n"
        self.path.with_suffix(".conf.mqtt").write_text(config)
        self.feedback(observer, "main/Heatpump_State", "1")
        self.feedback(observer, "main/Operating_Mode_State", "3")
        first = self.start_service()
        self.until(lambda: self.command(first)["master"])
        self.assertEqual(events.get(timeout=5).payload, b"")
        started = int(time.time()*1000)
        self.feedback(observer, "main/Operating_Mode_State", "4")
        deadline = events.get(timeout=3).payload
        self.assertTrue(started + 1800000 <= int(deadline) <= int(time.time()*1000) + 1800001)
        self.feedback(observer, "main/Compressor_Freq", "0")
        self.feedback(observer, "main/Compressor_Freq", "27")
        with self.assertRaises(queue.Empty):
            events.get(timeout=.5)
        _, replay = self.connect(port, topic)
        message = replay.get(timeout=3)
        self.assertTrue(message.retain)
        self.assertEqual(message.payload, deadline)
        self.path = self.path.with_name("second.conf")
        self.path.with_suffix(".conf.mqtt").write_text(config)
        second = self.start_service()
        self.until(lambda: self.command(second)["master"] and not self.command(first)["master"])
        self.assertEqual(events.get(timeout=5).payload, deadline)
        self.assertTrue(self.command(second)["warming"])
        self.feedback(observer, "main/Operating_Mode_State", "3")
        self.assertEqual(events.get(timeout=3).payload, b"")
        self.until(lambda: not self.command(second)["warming"])
        _, cleared = self.connect(port, topic)
        with self.assertRaises(queue.Empty):
            cleared.get(timeout=.4)

    def test_obsolete_ceiling_cannot_limit_curve(self):
        port = self.start_broker()
        observer, commands = self.connect(port)
        for key, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "4"),
                           ("Heatpump_State", "1"), ("Defrosting_State", "0"),
                           ("Heating_Mode", "0"), ("ThreeWay_Valve_State", "0"),
                           ("Powerful_Mode_Time", "0"), ("Z1_Heat_Request_Temp", "-5")):
            self.feedback(observer, "main/" + key, value)
        root = "heisha_panel/service_test/"
        sensor = "sensors/office/temperature"
        for topic, value in ((root+"curve_auto","1"), (root+"room_target","19.0"),
                             (root+"room_sensor",sensor), (sensor,"18.8"), (root+"cv_max","-5,1")):
            observer.publish(topic,value,qos=1,retain=True).wait_for_publish(3)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "-5")
        shift = commands.get(timeout=5)
        self.assertEqual((shift.topic, shift.payload),
                         ("service_test/commands/SetZ1HeatRequestTemperature", b"-4"))
        self.assertFalse(self.path.with_suffix(".conf.cvmax").exists())

    def test_curve_keeps_increasing_below_target(self):
        port = self.start_broker()
        observer, commands = self.connect(port)
        for key, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "4"),
                           ("Heatpump_State", "1"), ("Defrosting_State", "0"),
                           ("Heating_Mode", "0"), ("ThreeWay_Valve_State", "0"),
                           ("Z1_Heat_Request_Temp", "0")):
            self.feedback(observer, "main/" + key, value)
        root = "heisha_panel/service_test/"
        sensor = "sensors/office/temperature"
        for topic, value in ((root+"curve_auto","1"), (root+"room_target","20.0"),
                             (root+"room_sensor",sensor), (sensor,"19.6")):
            observer.publish(topic,value,qos=1,retain=True).wait_for_publish(3)
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{port}\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "0")
        for expected, reading in (("1", "19.9"), ("2", "19.91"), ("3", "19.91"), ("4", "19.91")):
            message = commands.get(timeout=6)
            self.assertEqual((message.topic, message.payload),
                             ("service_test/commands/SetZ1HeatRequestTemperature", expected.encode()))
            self.feedback(observer, "main/Z1_Heat_Request_Temp", expected)
            self.until(lambda: not self.command(service)["busy"])
            observer.publish(sensor, reading, qos=1).wait_for_publish(3)
            with self.assertRaises(queue.Empty):
                commands.get(timeout=.3)

    def test_curve_only_publishes_from_current_master(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        for topic, value in [('Z1_Sensor_Settings', '0'), ('Operating_Mode_State', '4'), ('Heatpump_State', '1'),
                             ('Defrosting_State', '0'), ('Error', 'No error')]:
            self.feedback(observer, 'main/' + topic, value)
        sensor = 'sensors/service_room/temperature'
        for field in ("Heating_Mode", "Z1_Heat_Request_Temp", "ThreeWay_Valve_State"):
            self.feedback(observer, "main/" + field, "0")
        observer.publish("heisha_panel/service_test/curve_auto", "1", qos=1, retain=True).wait_for_publish(3)
        observer.publish(sensor, '20.1', qos=1, retain=True).wait_for_publish(3)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        self.path.with_suffix('.conf.room').write_text(f'heisha-settings-v1\nroom_sensor={sensor}\n')
        self.path.with_suffix('.conf.target').write_text('heisha-settings-v1\nroom_target=200\n')
        first = self.start_service()
        self.until(lambda: self.command(first)['master'])
        self.feedback(observer, 'main/Z1_Heat_Request_Temp', '0')
        self.assertEqual(commands.get(timeout=6).payload, b'-1')
        self.feedback(observer, 'main/Z1_Heat_Request_Temp', '-1')
        self.until(lambda: not self.command(first)['busy'])
        observer.publish(sensor, '20', qos=1, retain=True).wait_for_publish(3)
        second = self.start_service()
        self.until(lambda: self.command(second)['master'] and not self.command(first)['master'])
        observer.publish(sensor, '19.5', qos=1, retain=True).wait_for_publish(3)
        self.feedback(observer, 'main/Z1_Heat_Request_Temp', '-1')
        self.assertEqual(commands.get(timeout=6).payload, b'5')
        self.feedback(observer, 'main/Z1_Heat_Request_Temp', '5')
        self.until(lambda: not self.command(second)['busy'])
        time.sleep(.2)
        self.assertTrue(commands.empty(), 'Follower must not duplicate automatic CV commands')
        command = 'TX COMMAND topic="service_test/commands/SetZ1HeatRequestTemperature"'
        self.assertEqual(self.service_logs[first.pid].read_text().count(command), 1)
        self.assertEqual(self.service_logs[second.pid].read_text().count(command), 1)

    def test_powerful_only_for_live_target_changes(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        for topic, value in (("Z1_Sensor_Settings", "0"), ("Operating_Mode_State", "4"),
                             ("Heatpump_State", "1"), ("Defrosting_State", "0"), ("Powerful_Mode_Time", "0")):
            self.feedback(observer, "main/" + topic, value)
        sensor, target = 'sensors/service_room/temperature', 'sensors/service_room/target_temperature'
        for topic, value in ((sensor, '19'), (target, '21')):
            observer.publish(topic, value, qos=1, retain=True).wait_for_publish(3)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        self.path.with_suffix('.conf.room').write_text(f'heisha-settings-v1\nroom_sensor={sensor}\n')
        self.path.with_suffix('.conf.listen').write_text(f'heisha-settings-v1\ntarget_topic={target}\n')
        service = self.start_service()
        self.until(lambda: self.command(service)['master'] and self.command(service)['target_known'])
        observer.publish(target, '20', qos=1, retain=True).wait_for_publish(3)
        self.until(lambda: self.command(service)['target'] == 20)
        time.sleep(.2)
        self.assertTrue(commands.empty())
        observer.publish(target, '20.5', qos=1, retain=True).wait_for_publish(3)
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ('service_test/commands/SetPowerfulMode', b'3'))
        self.feedback(observer, 'main/Powerful_Mode_Time', '3')
        self.until(lambda: not self.command(service)['busy'])
        observer.publish(sensor, '20.29', qos=1).wait_for_publish(3)
        time.sleep(.2)
        self.assertTrue(commands.empty())
        observer.publish(sensor, '20.3', qos=1).wait_for_publish(3)
        message = commands.get(timeout=3)
        self.assertEqual((message.topic, message.payload), ('service_test/commands/SetPowerfulMode', b'0'))
        self.feedback(observer, 'main/Powerful_Mode_Time', '0')
        self.until(lambda: not self.command(service)['busy'])
        observer.publish(target, '20.5', qos=1, retain=True).wait_for_publish(3)
        time.sleep(.2)
        self.assertTrue(commands.empty())

    def test_internal_thermostat_requires_live_feedback(self):
        external = self.start_broker()
        observer, commands = self.connect(external)
        for topic, value in (("Z1_Sensor_Settings", "2"), ("Z1_Heat_Request_Temp", "20"),
                             ("Operating_Mode_State", "4"), ("Heatpump_State", "1"), ("Defrosting_State", "0")):
            self.feedback(observer, "main/" + topic, value)
        sensor = "sensors/service_room/temperature"
        self.path.with_suffix(".conf.mqtt").write_text(f"heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n")
        self.path.with_suffix(".conf.room").write_text(f"heisha-settings-v1\nroom_sensor={sensor}\n")
        self.path.with_suffix(".conf.target").write_text("heisha-settings-v1\nroom_target=205\n")
        service = self.start_service()
        self.until(lambda: self.command(service)["master"])
        self.assertTrue(self.command(service, "curve_auto 1")["ok"])
        observer.publish(sensor, "19", qos=1).wait_for_publish(3)
        self.until(lambda: self.command(service)["room"] == 19)
        with self.assertRaises(queue.Empty):
            commands.get(timeout=2.2)
        self.feedback(observer, "main/Z1_Heat_Request_Temp", "20")
        with self.assertRaises(queue.Empty):
            commands.get(timeout=.5)  # No TOP33 yet.
        self.feedback(observer, "main/Room_Thermostat_Temp", "21")
        for temperature, expected in (("19", "23"), ("20.5", None), ("22", "19")):
            observer.publish(sensor, temperature, qos=1).wait_for_publish(3)
            self.until(lambda: self.command(service)["room"] == float(temperature))
            if expected:
                message = commands.get(timeout=4)
                self.assertEqual((message.topic, message.payload, message.retain),
                                 ("service_test/commands/SetZ1HeatRequestTemperature", expected.encode(), False))
                self.feedback(observer, "main/Z1_Heat_Request_Temp", expected)
                self.until(lambda: not self.command(service)["busy"])
            with self.assertRaises(queue.Empty):
                commands.get(timeout=.3)

    def test_single_internal_panel_becomes_master_after_listener_is_ready(self):
        service = self.start_service()
        self.until(lambda: self.command(service)['master'], timeout=5)
        self.assertTrue(listening(self.local_port))

    def test_external_panel_can_take_over_from_the_shared_internal_broker_host(self):
        host = self.start_service()
        self.until(lambda: self.command(host)['master'], timeout=5)
        self.path.with_suffix('.conf.mqtt').write_text(
            f'heisha-settings-v1\nmqtt=external 127.0.0.1:{self.local_port}\n')
        follower = self.start_service()
        self.until(lambda: self.command(follower)['master'] and not self.command(host)['master'])
        self.until(lambda: self.command(host)['panels'] == self.command(follower)['panels'] == 2)
        self.assertFalse(self.command(host)['external'])
        self.assertTrue(self.command(follower)['external'])
        self.assertTrue(listening(self.local_port), 'Master handover must keep the shared broker running')

    def test_four_panels_settle_on_one_master_and_fail_over_without_fighting(self):
        external = self.start_broker()
        _, commands = self.connect(external)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        panels = []
        for _ in range(4):
            panel = self.start_service()
            self.until(lambda: self.command(panel)['master'])
            self.until(lambda: all(not self.command(old)['master'] for old in panels))
            panels.append(panel)
        self.until(lambda: all(self.command(panel)['panels'] == 4 for panel in panels))
        panels[-1].terminate()
        panels[-1].wait(timeout=5)
        remaining = panels[:-1]
        self.until(lambda: sum(self.command(panel)['master'] for panel in remaining) == 1, timeout=20)
        time.sleep(1)
        self.assertTrue(all(self.command(panel)['panels'] == 3 for panel in remaining))
        winners = [panel for panel in remaining if self.command(panel)['master']]
        self.assertEqual(len(winners), 1)
        owner = self.command(winners[0])['id']
        time.sleep(3)
        self.assertEqual([self.command(panel)['id'] for panel in remaining if self.command(panel)['master']], [owner])
        self.assertTrue(commands.empty(), 'Election traffic must not issue heat-pump commands')

    def test_ownership_ack_stall_revokes_master_and_does_not_accumulate_heartbeats(self):
        external = self.start_broker()
        _, announcements = self.connect(external, 'heisha_panel/service_test/cv_master')
        proxy = WireProxy(external)
        self.addCleanup(proxy.close)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{proxy.port}\n')
        panel = self.start_service()
        self.until(lambda: self.command(panel)['master'])
        self.until(lambda: len(proxy.pairs) >= 2)
        # Telemetry is connection 0; the ownership connection is 1. Keep the
        # data client working while dropping all ownership acknowledgements.
        proxy.pairs[1]['mute'].set()
        while not announcements.empty():
            announcements.get_nowait()
        self.until(lambda: not self.command(panel)['master'], timeout=9)
        self.assertTrue(self.command(panel)['available'])
        online = 0
        while not announcements.empty():
            online += announcements.get_nowait().payload.startswith(b'online ')
        self.assertLessEqual(online, 1, 'Only one heartbeat may wait for PUBACK')

    def test_data_reconnect_does_not_preempt_a_healthy_newer_master(self):
        external = self.start_broker()
        proxy = WireProxy(external)
        self.addCleanup(proxy.close)
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{proxy.port}\n')
        first = self.start_service()
        self.until(lambda: self.command(first)['master'])
        self.path.with_suffix('.conf.mqtt').write_text(f'heisha-settings-v1\nmqtt=external 127.0.0.1:{external}\n')
        second = self.start_service()
        self.until(lambda: self.command(second)['master'] and not self.command(first)['master'])
        proxy.pairs[0]['server'].shutdown(socket.SHUT_RDWR)
        self.until(lambda: len(proxy.pairs) >= 3)
        self.until(lambda: self.command(first)['available'])
        time.sleep(3)
        self.assertFalse(self.command(first)['master'])
        self.assertTrue(self.command(second)['master'])


if __name__ == '__main__':
    unittest.main()
