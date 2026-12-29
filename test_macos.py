import asyncio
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
from radio import (
    HELLO,
    SERVICE,
    BuddyAbsent,
    BuddyUnpaired,
    connect,
    maintain_link,
    relay,
)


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


class SeveralBuddiesTest(unittest.IsolatedAsyncioTestCase):
    async def test_skips_a_buddy_that_ignores_this_computer(self):
        nearby = ["stranger", "paired"]

        class Client:
            mtu_size = 255

            def __init__(self, device, **_):
                self.services = SimpleNamespace(
                    get_characteristic=lambda _: SimpleNamespace(
                        properties=["write"], max_write_without_response_size=240
                    )
                )

            async def __aenter__(self):
                return self

            async def __aexit__(self, *_):
                pass

            async def start_notify(self, *_):
                pass

            async def read_gatt_char(self, characteristic, **_):
                assert characteristic == HELLO
                return base64.b64encode(bytes(16))

            async def write_gatt_char(self, *_, **__):
                pass

        async def find(accepts, timeout):
            advert = SimpleNamespace(service_uuids=[SERVICE])
            devices = [SimpleNamespace(address=name) for name in nearby]
            return next((d for d in devices if accepts(d, advert)), None)

        wait_for = asyncio.wait_for
        args = SimpleNamespace(wifi=None, check=True, unpaired=set())
        with (
            patch("radio.KEY", SimpleNamespace(read_bytes=lambda: bytes(32))),
            patch("radio.BleakClient", Client),
            patch("radio.BleakScanner.find_device_by_filter", find),
            patch("radio.asyncio.wait_for", lambda task, _: wait_for(task, 0.01)),
        ):
            with self.assertRaises(TimeoutError):
                await relay(args)
            self.assertEqual(args.unpaired, {"stranger"})
            async with connect(args):
                self.assertEqual(args.device, "paired")
            nearby.remove("paired")
            with self.assertRaises(BuddyUnpaired):
                await relay(args)
            self.assertEqual(args.unpaired, set())


class StuckBluetoothTest(unittest.IsolatedAsyncioTestCase):
    async def gives_up(self, find, client=None):
        async def attempt():
            with self.assertRaises(TimeoutError):
                async with connect(SimpleNamespace(wifi=None)):
                    pass

        timeout = asyncio.timeout
        with (
            patch("radio.BleakScanner.find_device_by_filter", find),
            patch("radio.BleakClient", client),
            patch("radio.asyncio.timeout", lambda _: timeout(0.01)),
        ):
            task = asyncio.create_task(attempt())
            done, _ = await asyncio.wait({task}, timeout=1)
            if not done:
                task.cancel()
                self.fail("connect never returned")
            await task

    async def test_retries_when_a_scan_never_starts(self):
        async def find(*_, **__):
            await asyncio.Event().wait()

        await self.gives_up(find)

    async def test_retries_when_a_connection_never_settles(self):
        class Client:
            def __init__(self, *_, **__):
                pass

            async def __aenter__(self):
                await asyncio.Event().wait()

            async def __aexit__(self, *_):
                pass

        async def find(*_, **__):
            return SimpleNamespace(address="paired")

        await self.gives_up(find, Client)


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
