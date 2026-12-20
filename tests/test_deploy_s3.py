"""Exercise the shell deployment with simulated panel status and upload commands."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class DeployTest(unittest.TestCase):
    profile = "s3"
    firmware = "heisha_panel_s3.bin"
    other_firmware = "heisha_panel_p4.bin"
    ip = "192.0.2.1"

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.config = self.root / "Projects/etc/heisha-panel" / self.profile
        self.config.parent.mkdir(parents=True)
        self.config.write_text(self.ip + "\n")
        tools = self.root / "tools"
        tools.mkdir()
        self.script = tools / "deploy-panel.sh"
        shutil.copy2(ROOT / "tools/deploy-panel.sh", self.script)
        shutil.copy2(ROOT / "tools/deploy-s3.sh", tools)
        self.environment = dict(os.environ, HOME=str(self.root), PATH=f"{tools}:{os.environ['PATH']}")
        self.environment["EXPECTED_IP"] = self.ip
        self.command = [self.script, self.profile]
        self.uploads = self.root / "uploads"
        self.before = dict(firmware=self.firmware, slot="ota_0", ready=True)
        for path, body in [
            (tools / "curl", '''test "${!#}" = "http://$EXPECTED_IP/api/status" || exit 1
head -1 replies
tail -n +2 replies > remaining && mv remaining replies'''),
            (tools / "sleep", "exit 0"),
            (tools / "upload.sh", 'echo "$@" >> uploads; exit "${UPLOAD_RESULT:-0}"'),
        ]:
            path.write_text("#!/usr/bin/env bash\n" + body + "\n")
            path.chmod(0o755)

    def deploy(self, *statuses):
        (self.root / "replies").write_text("".join(json.dumps(s) + "\n" for s in statuses))
        return subprocess.run(self.command, cwd="/tmp", env=self.environment,
                              capture_output=True, text=True, timeout=5)

    def test_wait_for_new_confirmed_slot(self):
        result = self.deploy(self.before, None, self.before, dict(self.before, slot="ota_1", ready=False),
                             dict(self.before, slot="ota_1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("confirmed on ota_1", result.stdout)
        self.assertEqual(self.uploads.read_text(), f"{self.profile} {self.ip}\n")

    def test_wrong_device_or_unready(self):
        for info in (dict(self.before, firmware=self.other_firmware), dict(self.before, ready=False)):
            self.assertNotEqual(self.deploy(info).returncode, 0)
        self.assertFalse(self.uploads.exists())

    def test_upload_error_is_not_retried(self):
        self.environment["UPLOAD_RESULT"] = "42"
        self.assertEqual(self.deploy(self.before).returncode, 42)
        self.assertEqual(self.uploads.read_text(), f"{self.profile} {self.ip}\n")

    def test_rollback_fails_without_second_upload(self):
        self.script.write_text(self.script.read_text().replace("SECONDS + 120", "SECONDS + 0"))
        result = self.deploy(self.before, self.before)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not confirmed", result.stderr)
        self.assertEqual(self.uploads.read_text(), f"{self.profile} {self.ip}\n")

    def test_config(self):
        self.config.unlink()
        self.assertNotEqual(self.deploy(self.before).returncode, 0)
        for text in ("", "192.0.2.1\n192.0.2.2", "http://host", "192.0.2.999"):
            self.config.write_text(text)
            self.assertIn(f"Expected one {self.profile.upper()} IPv4", self.deploy(self.before).stderr)
        self.assertFalse(self.uploads.exists())


class DeployP4Test(DeployTest):
    profile = "p4"
    firmware = "heisha_panel_p4.bin"
    other_firmware = "heisha_panel_s3.bin"
    ip = "192.0.2.2"

    def test_original_p4_requires_usb(self):
        result = self.deploy(dict(self.before, firmware="heisha_panel.bin"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("USB", result.stderr)
        self.assertFalse(self.uploads.exists())

    def test_p4_reverse_slot_and_mask(self):
        self.environment["GITHUB_ACTIONS"] = "true"
        result = self.deploy(dict(self.before, slot="ota_1"), self.before)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("::add-mask::192.0.2.2", result.stdout)
        self.assertIn("P4 startup confirmed on ota_0", result.stdout)
        self.assertEqual(self.uploads.read_text(), "p4 192.0.2.2\n")

    def test_existing_s3_entrypoint_selects_s3_only(self):
        self.config.with_name("s3").write_text("192.0.2.1\n")
        self.environment["EXPECTED_IP"] = "192.0.2.1"
        self.command = [self.script.with_name("deploy-s3.sh")]
        before = dict(self.before, firmware=self.other_firmware)
        result = self.deploy(before, dict(before, slot="ota_1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.uploads.read_text(), "s3 192.0.2.1\n")


if __name__ == "__main__":
    unittest.main()
