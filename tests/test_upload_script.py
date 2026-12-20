"""Exercise upload.sh against a local HTTP stub; never contact a real board."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import unittest


class UploadScriptTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="heisha-curl-test-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.script = self.root / "tools/upload.sh"
        self.script.parent.mkdir()
        shutil.copy2(Path(__file__).resolve().parents[1] / "tools/upload.sh", self.script)
        self.firmware = self.root / "build/p4/heisha_panel_p4.bin"
        self.firmware.parent.mkdir(parents=True)
        self.data = bytes(range(256)) * 16
        self.firmware.write_bytes(self.data)
        # A successful upload must not call any firmware build tool.
        tools = self.root / "bin"
        tools.mkdir()
        for path in [tools / "idf.py", tools / "cmake", tools / "ninja", self.root / "build.sh"]:
            path.write_text("#!/bin/sh\necho BUILD_SHOULD_NOT_RUN >&2\nexit 99\n")
            path.chmod(0o755)
        self.environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])

    def invoke(self, *arguments):
        return subprocess.run(
            [str(self.script), *arguments], cwd="/tmp", env=self.environment,
            capture_output=True, text=True, timeout=10,
        )

    def serve(self, status):
        requests = []

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                requests.append((self.path, self.headers.get("Content-Type"),
                                 self.rfile.read(int(self.headers["Content-Length"]))))
                body = b"test-response"
                self.send_response(status)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server, requests

    def test_raw_upload_without_build_from_another_directory(self):
        server, requests = self.serve(202)
        result = self.invoke(f"127.0.0.1:{server.server_port}")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(requests, [("/api/update", "application/octet-stream", self.data)])
        self.assertIn("test-response", result.stdout)
        self.assertIn("Update accepted", result.stdout)
        self.assertEqual(self.firmware.read_bytes(), self.data)

    def test_explicit_s3_uploads_only_s3_application(self):
        s3 = self.root / "build/s3/heisha_panel_s3.bin"
        s3.parent.mkdir(parents=True)
        payload = b"selected-s3-image" * 128
        s3.write_bytes(payload)
        server, requests = self.serve(202)
        result = self.invoke("s3", f"127.0.0.1:{server.server_port}")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(requests, [("/api/update", "application/octet-stream", payload)])
        self.assertNotIn("BUILD_SHOULD_NOT_RUN", result.stderr)

    def test_explicit_p4_and_missing_s3_never_fall_back(self):
        server, requests = self.serve(202)
        result = self.invoke("p4", f"127.0.0.1:{server.server_port}")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(requests[0][2], self.data)
        result = self.invoke("s3", f"127.0.0.1:{server.server_port}")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("build/s3/heisha_panel_s3.bin", result.stderr)
        self.assertEqual(len(requests), 1)

    def test_invalid_profiles_and_missing_destination(self):
        self.assertEqual(self.invoke("s3").returncode, 2)
        self.assertEqual(self.invoke("other", "127.0.0.1:1").returncode, 2)
        self.assertEqual(self.invoke("s3", "127.0.0.1:1", "extra").returncode, 2)

    def test_http_error_is_returned_without_retry(self):
        server, requests = self.serve(400)
        result = self.invoke(f"http://127.0.0.1:{server.server_port}/")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(len(requests), 1)
        self.assertIn("test-response", result.stdout)
        self.assertNotIn("Update accepted", result.stdout)

    def test_other_success_status_is_not_accepted(self):
        server, requests = self.serve(200)
        result = self.invoke(f"http://127.0.0.1:{server.server_port}")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(len(requests), 1)
        self.assertIn("Unexpected HTTP status: 200", result.stderr)

    def test_missing_firmware_does_not_build(self):
        self.firmware.unlink()
        # Never substitute S3 firmware or a stale build at the former P4 path.
        for name in ["build/s3/heisha_panel_s3.bin", "build/heisha_panel.bin", "build/p4/heisha_panel.bin"]:
            other = self.root / name
            other.parent.mkdir(parents=True, exist_ok=True)
            other.write_bytes(b"not-the-selected-p4-firmware")
        result = self.invoke("127.0.0.1:1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("No readable firmware", result.stderr)
        self.assertNotIn("BUILD_SHOULD_NOT_RUN", result.stderr)
        self.assertFalse(self.firmware.exists())

    def test_help_and_missing_argument(self):
        self.assertEqual(self.invoke("--help").returncode, 0)
        self.assertEqual(self.invoke().returncode, 2)


if __name__ == "__main__":
    unittest.main()
