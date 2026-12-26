import base64
import hashlib
import json
import os
import select
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec

import releases
import sign_release
from background import record
from radio import BuddyAbsent, maintain_link


class AbsentBuddyTest(unittest.IsolatedAsyncioTestCase):
    async def pauses(self, error, fallback=None):
        args = SimpleNamespace(
            wifi=None, check=False, fallback_wifi=fallback, absent_pause=20
        )
        with (
            patch("radio.relay", side_effect=[error, None]),
            patch("radio.asyncio.sleep", new_callable=AsyncMock) as sleep,
        ):
            await maintain_link(args)
        return [call.args[0] for call in sleep.await_args_list]

    async def test_waits_longer_only_when_no_buddy_is_around(self):
        self.assertEqual(await self.pauses(BuddyAbsent()), [20])
        self.assertEqual(await self.pauses(ConnectionError()), [4])
        self.assertEqual(await self.pauses(BuddyAbsent(), "192.0.2.1"), [4])

    async def test_reports_why_the_link_is_down(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "state.json"
            with patch("background.STATUS", path):
                record("retrying", None, error="BuddyAbsent")
            self.assertEqual(json.loads(path.read_text())["error"], "BuddyAbsent")


@unittest.skipUnless(sys.platform == "darwin", "Requires the macOS Keychain")
class SigningTest(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(TemporaryDirectory())).resolve()
        self.pin = self.folder / "release_key.inc"
        self.pin.write_text('""\n')
        self.enterContext(patch("releases.PUBLIC_KEY", self.pin))
        self.enterContext(patch("builtins.print"))
        path = str(self.folder / "test.keychain-db")
        self.keychain = [path]
        subprocess.run(["security", "create-keychain", "-p", "test", path], check=True)
        self.addCleanup(subprocess.run, ["security", "delete-keychain", path])

    def write_image(self):
        data = bytearray(4224)
        data[0] = 0xE9
        data[23] = 1
        data[32:36] = bytes.fromhex("3254cdab")
        data.extend(b"ORC-BUDDY/cyd/production-v1\0ORC-BUDDY/cyd/stable/2\0")
        data.extend(json.loads(self.pin.read_text()).encode())
        image = bytes(data) + hashlib.sha256(data).digest()
        (self.folder / "firmware.bin").write_bytes(image)

    def test_signs_with_the_keychain_key_and_passes_bridge_verification(self):
        sign_release.initialize(self.keychain)
        self.write_image()
        sign_release.sign("cyd", self.keychain, self.folder)
        info = json.loads((self.folder / "buddy-cyd.json").read_text())
        releases.verify(info, "cyd", 1310720)
        self.assertEqual(info["release"], 2)
        with self.assertRaisesRegex(ValueError, "already pinned"):
            sign_release.initialize(self.keychain)

    def test_imports_only_the_pinned_key_once(self):
        key = ec.generate_private_key(ec.SECP256R1())
        encoded = base64.b64encode(
            key.private_bytes(
                serialization.Encoding.DER,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            )
        ).decode()
        with self.assertRaisesRegex(ValueError, "does not match"):
            sign_release.import_key(encoded, self.keychain)
        self.pin.write_text(json.dumps(sign_release.public_text(key)))
        sign_release.import_key(encoded, self.keychain)
        self.assertEqual(sign_release.find_secret(self.keychain), encoded)
        with self.assertRaisesRegex(ValueError, "already has"):
            sign_release.import_key(encoded, self.keychain)


@unittest.skipUnless(sys.platform == "darwin", "Requires a macOS serial device")
class SerialTest(unittest.TestCase):
    def test_usb_bridge_exchanges_lines_with_a_port(self):
        controller, device = os.openpty()
        self.addCleanup(os.close, controller)
        subprocess.run(["stty", "raw", "-echo"], stdin=device, check=True)
        demo = Path(__file__).resolve().parent / "bridge" / "demo.ts"
        process = subprocess.Popen(
            ["bun", str(demo), os.ttyname(device)], stderr=subprocess.DEVNULL
        )
        self.addCleanup(process.wait)
        self.addCleanup(process.terminate)
        self.addCleanup(os.close, device)
        pending = b""

        def read_line():
            nonlocal pending
            while b"\n" not in pending:
                self.assertTrue(select.select([controller], [], [], 10)[0])
                pending += os.read(controller, 65536)
            line, pending = pending.split(b"\n", 1)
            return json.loads(line)

        self.assertEqual(len(read_line()["needs_you"]), 2)
        command = {"cmd": "respond", "id": "demo-tests", "decision": "deny", "seq": 7}
        os.write(controller, json.dumps(command).encode() + b"\n")
        self.assertEqual(read_line(), {"ack": "respond", "seq": 7, "ok": True})


if __name__ == "__main__":
    unittest.main()
