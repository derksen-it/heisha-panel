#!/usr/bin/env python3
"""Test the actual desktop broker using Paho MQTT (pip install paho-mqtt==2.1.0).

Build desktop first. Port 1884 must be free. No firmware or real heat pump is used.
Set HEISHA_TEST_MQTT_EXTERNAL=1 to test just the simulator against an already
running localhost broker, using unique test prefixes and leaving it running.
"""

from pathlib import Path
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import uuid

import paho.mqtt.client as mqtt

ROOT = Path(__file__).resolve().parents[1]
BINARY = ROOT / "build/desktop/heisha_panel_desktop"


class DesktopBrokerTest(unittest.TestCase):
    def setUp(self):
        self.clients = []
        self.process = None
        settings = tempfile.TemporaryDirectory(prefix="heisha-mqtt-settings-")
        self.addCleanup(settings.cleanup)
        self.env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
                        HEISHA_SETTINGS_FILE=str(Path(settings.name) / "settings.conf"))
        self.log = tempfile.TemporaryFile(mode="a+")
        self.addCleanup(self.log.close)
        self.addCleanup(self.cleanup)
        self.prefix = "heisha_test/" + uuid.uuid4().hex
        self.external = os.environ.get("HEISHA_TEST_MQTT_EXTERNAL") == "1"
        if self.external:
            if not self._testMethodName.startswith("test_heishamon_simulator_"):
                self.skipTest("External broker mode only runs simulator tests")
        else:
            with socket.socket() as probe:
                probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                probe.bind(("127.0.0.1", 1884))

    def cleanup(self):
        for client in self.clients:
            client.disconnect()
            client.loop_stop()
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
                raise AssertionError("Desktop broker did not shut down within five seconds")

    def start(self, profile, *options):
        if self.external:
            return
        self.process = subprocess.Popen(
            [str(BINARY), profile, *options], cwd=ROOT, stdout=self.log, stderr=self.log,
            env=self.env,
        )
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            self.assertIsNone(self.process.poll(), self.logs())
            if "mosquitto version v2.0.20~9 running" in self.logs():
                return
            time.sleep(0.02)
        self.fail("Broker did not start: " + self.logs())

    def logs(self):
        self.log.seek(0)
        return self.log.read()

    def client(self, will=None):
        connected = threading.Event()
        subscribed = threading.Event()
        received = queue.Queue()
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                             protocol=mqtt.MQTTv311, reconnect_on_failure=False)
        client.on_connect = lambda c, u, f, reason, p: connected.set() if not reason.is_failure else None
        client.on_subscribe = lambda *args: subscribed.set()
        client.on_message = lambda c, u, message: received.put(message)
        if will is not None:
            client.will_set(will, "Offline", qos=1, retain=True)
        self.clients.append(client)
        client.connect("127.0.0.1", 1884, keepalive=10)
        client.loop_start()
        self.assertTrue(connected.wait(3), "Anonymous MQTT connection failed")
        return client, subscribed, received

    def subscribe(self, topic):
        client, subscribed, received = self.client()
        client.subscribe(topic, qos=1)
        self.assertTrue(subscribed.wait(3), "Subscription was not acknowledged")
        return received

    def exercise(self, profile):
        self.start(profile)
        received = self.subscribe(self.prefix + "/#")
        publisher, _, _ = self.client()
        topic = self.prefix + "/main/Outside_Temp"
        publisher.publish(topic, "7", qos=0).wait_for_publish(3)
        message = received.get(timeout=3)
        self.assertEqual((message.topic, message.payload), (topic, b"7"))

        publisher.publish(topic, "8", qos=1, retain=True).wait_for_publish(3)
        self.assertEqual(received.get(timeout=3).payload, b"8")
        retained = self.subscribe(topic).get(timeout=3)
        self.assertEqual(retained.payload, b"8")
        self.assertTrue(retained.retain)

        binary = b"\x00\x01\xff\x00"
        publisher.publish(self.prefix + "/raw/data", binary, qos=1).wait_for_publish(3)
        self.assertEqual(received.get(timeout=3).payload, binary)

        will_topic = self.prefix + "/LWT"
        interrupted, _, _ = self.client(will=will_topic)
        interrupted.socket().shutdown(socket.SHUT_RDWR)
        will = received.get(timeout=3)
        self.assertEqual((will.topic, will.payload), (will_topic, b"Offline"))
        interrupted.loop_stop()

        # Keep a Will-bearing client connected during broker teardown: exercise
        # the Espressif port's deferred mux cleanup with real network clients.
        self.client(will=self.prefix + "/shutdown/LWT")
        self.process.terminate()
        self.assertEqual(self.process.wait(timeout=5), 0, self.logs())
        self.assertIn("terminating", self.logs())

    def test_p4_window(self):
        self.exercise("--p4")

    def test_s3_window(self):
        self.exercise("--s3")

    def test_no_master_yields_and_recovers_when_alone(self):
        self.start("--s3", "--no-master", "--prefix", self.prefix)
        root = f"heisha_panel/{self.prefix}/"
        owners = self.subscribe(root + "cv_master")
        panel = self.subscribe(root + "presence").get(timeout=4).payload
        with self.assertRaises(queue.Empty):
            owners.get(timeout=2)
        self.assertEqual(owners.get(timeout=9).payload, b"online " + panel)
        peer, _, _ = self.client()
        peer.publish(root + "presence", "a" * 32, qos=1).wait_for_publish(3)
        self.assertEqual(owners.get(timeout=4).payload, b"offline " + panel)
        self.assertEqual(owners.get(timeout=10).payload, b"online " + panel)

    def test_no_master_preserves_existing_owner(self):
        self.start("--p4", "--prefix", self.prefix)
        root = f"heisha_panel/{self.prefix}/"
        owners = self.subscribe(root + "cv_master")
        owner = owners.get(timeout=5).payload
        self.assertTrue(owner.startswith(b"online "))
        presence = self.subscribe(root + "presence")
        path = Path(self.env["HEISHA_SETTINGS_FILE"]).with_name("follower.conf")
        Path(str(path) + ".mqtt").write_text("heisha-settings-v1\nmqtt=external 127.0.0.1:1884\n")
        with subprocess.Popen(
            [str(BINARY), "--s3", "--no-master", "--prefix", self.prefix], cwd=ROOT,
            stdout=self.log, stderr=self.log, env=dict(self.env, HEISHA_SETTINGS_FILE=str(path)),
        ) as follower:
            try:
                panels = set()
                deadline = time.monotonic() + 6
                while len(panels) < 2 and time.monotonic() < deadline:
                    self.assertIsNone(follower.poll(), self.logs())
                    panels.add(presence.get(timeout=3).payload)
                self.assertEqual(len(panels), 2)
                self.assertIn(owner[7:], panels)
                for _ in range(5):
                    self.assertEqual(owners.get(timeout=4).payload, owner)
            finally:
                follower.terminate()

    def test_occupied_port_keeps_gui_alive(self):
        with socket.socket() as occupied:
            occupied.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            # BSD permits simultaneous specific-address and wildcard listeners
            # with SO_REUSEADDR. Reserve the same address as the application's listener.
            occupied.bind(("0.0.0.0", 1884))
            occupied.listen(1)
            result = subprocess.run(
                [str(BINARY), "--smoke-test"], cwd=ROOT,
                env=self.env,
                capture_output=True, text=True, timeout=6,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("MQTT broker stopped", result.stderr)
            self.assertIn("Desktop session completed", result.stdout)

    def test_heishamon_simulator_modes(self):
        self.start("--p4")
        for mode in ("heating", "dhw", "standby"):
            with self.subTest(mode=mode):
                prefix = self.prefix + "/" + mode
                received = self.subscribe(prefix + "/#")
                result = subprocess.run(
                    [sys.executable, str(ROOT / "scripts/heishamon_simulator.py"),
                     "127.0.0.1", "--port", "1884", "--mode", mode, "--prefix", prefix,
                     "--count", "2", "--interval", "0.02"],
                    capture_output=True, text=True, timeout=6,
                )
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("Update 2:", result.stdout)
                values = {}
                statuses = []
                while True:
                    message = received.get(timeout=3)
                    relative = message.topic[len(prefix) + 1:]
                    self.assertTrue(relative == "LWT" or relative.startswith("main/"))
                    if relative == "LWT":
                        statuses.append(message.payload)
                        if message.payload == b"Offline":
                            break
                    else:
                        values[relative] = message.payload.decode()
                self.assertEqual(statuses, [b"Online", b"Offline"])
                self.assertEqual(values["main/Error"], "No error")
                self.assertEqual(values["main/DHW_Target_Temp"], "48")
                self.assertEqual(values["main/Heatpump_State"], "0" if mode == "standby" else "1")
                self.assertEqual(values["main/ThreeWay_Valve_State"], "1" if mode == "dhw" else "0")
                self.assertEqual(float(values["main/Pump_Flow"]) == 0, mode == "standby")
                self.assertEqual(int(values["main/Heat_Power_Production"]) > 0, mode == "heating")
                self.assertEqual(int(values["main/DHW_Power_Production"]) > 0, mode == "dhw")
                retained = self.subscribe(prefix + "/main/Main_Outlet_Temp").get(timeout=3)
                self.assertTrue(retained.retain)
                self.assertEqual(retained.payload.decode(), values["main/Main_Outlet_Temp"])

    def test_heishamon_simulator_last_will(self):
        self.start("--s3")
        received = self.subscribe(self.prefix + "/#")
        process = subprocess.Popen(
            [sys.executable, str(ROOT / "scripts/heishamon_simulator.py"),
             "127.0.0.1", "--port", "1884", "--prefix", self.prefix],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        )
        try:
            online = received.get(timeout=3)
            self.assertEqual((online.topic, online.payload), (self.prefix + "/LWT", b"Online"))
            process.kill()  # No graceful Offline publish: the broker must send the Will.
            process.wait(timeout=3)
            while True:
                message = received.get(timeout=3)
                if message.topic == self.prefix + "/LWT":
                    self.assertEqual(message.payload, b"Offline")
                    break
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=3)
            process.stderr.close()

    def test_screenshot_stops_broker(self):
        with tempfile.TemporaryDirectory(prefix="heisha-mqtt-preview-") as temporary:
            output = Path(temporary) / "preview.bmp"
            result = subprocess.run(
                [str(BINARY), "--screenshot", str(output)], cwd=ROOT,
                env=self.env,
                capture_output=True, text=True, timeout=5,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(output.exists())
        # A new listener must be able to bind immediately after shutdown.
        with socket.socket() as probe:
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            probe.bind(("127.0.0.1", 1884))


if __name__ == "__main__":
    unittest.main()
