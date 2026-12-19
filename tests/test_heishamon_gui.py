#!/usr/bin/env python3
"""Exercise the shared GUI and data model using the already built desktop LVGL."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import http.server
import threading

requests = []
class InstallerHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        requests.append(self.path)
        if self.path == "/json" and self.server.fail_once:
            self.server.fail_once = False
            self.send_error(503)
            return
        body = b'{"Topic":"TOP111","Name":"Z1_Sensor_Settings","Value":0,"Description":"Water Temperature"}'
        if self.path == "/json": body = b'{"heatpump":[]}'
        if self.path == "/getsettings":
            body = self.server.brokers.pop(0)
        self.send_response(200 if self.path in ("/json", "/json?topic=TOP111", "/getsettings") else 404)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *args): pass

root = Path(__file__).resolve().parents[1]
desktop = root / "build/desktop"
sdl_command = (["pkg-config", "--cflags", "--libs", "sdl2"] if shutil.which("pkg-config")
               else ["sdl2-config", "--cflags", "--libs"])
sdl_flags = shlex.split(subprocess.check_output(sdl_command, text=True))
curl_flags = shlex.split(subprocess.check_output(["curl-config", "--libs"], text=True))
with tempfile.TemporaryDirectory(prefix="heisha-live-gui-") as temporary:
    binary = Path(temporary) / "test_gui"
    subprocess.run([
        *shlex.split(os.environ.get("HOST_CC", "cc")),
        "-std=c99", "-DPANEL_WIFI_UI_TEST", "-Wall", "-Wextra", "-Werror", "-pthread",
        f'-DLV_CONF_PATH="{root / "targets/desktop/lv_conf.h"}"', "-DLV_KCONFIG_IGNORE",
        "-I", str(root / "main"), "-I", str(desktop / "_deps/lvgl-src"),
        str(root / "tests/test_heishamon_gui.c"), str(root / "main/panel_gui.c"),
        str(root / "main/panel_heishamon.c"), str(root / "main/panel_control.c"),
        str(root / "tests/panel_master_stub.c"),
        str(desktop / "libheisha_settings.a"), str(desktop / "libheisha_cjson.a"),
        str(desktop / "_deps/lvgl-build/lib/liblvgl.a"), *sdl_flags, "-lm", "-o", str(binary),
        *curl_flags,
    ], check=True)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), InstallerHandler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for size in (720, 480):
                server.fail_once = True
                server.brokers = [
                    b'{"mqtt_server":"192.0.2.44","mqtt_port":"1884","mqtt_tls_enabled":"disabled"}',
                    b'{"mqtt_server":"invalid/path","mqtt_port":"1883"}',
                    b'{"mqtt_server":"tls.local","mqtt_tls_enabled":"enabled"}',
                    b'{"mqtt_server":"broker.local","mqtt_port":1883}',
                ]
                arguments = [str(binary), str(size)]
                settings_screenshot = wifi_screenshot = ""
                if os.environ.get("HEISHA_TEST_SCREENSHOTS"):
                    arguments.append(str(Path(os.environ["HEISHA_TEST_SCREENSHOTS"]) / f"details-{size}.bmp"))
                    wifi_screenshot = str(Path(os.environ["HEISHA_TEST_SCREENSHOTS"]) / f"wifi-{size}.bmp")
                    settings_screenshot = str(Path(os.environ["HEISHA_TEST_SCREENSHOTS"]) / f"settings-{size}.bmp")
                subprocess.run(arguments, check=True, timeout=75,
                               env=dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
                                        HEISHA_TEST_HEISHAMON_HOST=f"127.0.0.1:{server.server_port}",
                                        HEISHA_WIFI_SCREENSHOT=wifi_screenshot,
                                        HEISHA_SETTINGS_SCREENSHOT=settings_screenshot,
                                        HEISHA_SETTINGS_FILE=str(Path(temporary) / f"settings-{size}.conf")))
            assert requests.count("/getsettings") == 8, requests
            assert requests.count("/json") == 6, requests
            assert requests.count("/json?topic=TOP111") == 4, requests
        finally:
            server.shutdown()
