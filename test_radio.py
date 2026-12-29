import asyncio
import base64
import hashlib
import hmac
import json
import secrets
import time
import unittest
from contextlib import asynccontextmanager
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

from cryptography.exceptions import InvalidSignature, InvalidTag
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

from background import guard_scan, record, run_worker, supervise_once
from radio import (
    LinkRequested,
    Outbox,
    Pairing,
    ReleaseMonitor,
    Session,
    UsbAttached,
    authenticated_link,
    connect,
    controls,
    firmware_offer,
    frame_parts,
    install_firmware,
    maintain_link,
    relay,
    watch_usb,
)
from releases import describe, latest, signed_bytes, verify
from usb_link import UsbReader, fingerprint, registered_port, write_frame


class ReleaseTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.status = {
            "ack": "status",
            "board": "fnk0104b",
            "firmware_id": "ORC-BUDDY/fnk0104b/stable/1",
            "app_slot": "app0",
            "ota_size": 6553600,
            "ota_attempt": 0,
        }
        data = bytearray(4224)
        data[0] = 0xE9
        data[23] = 1
        data[32:36] = bytes.fromhex("3254cdab")
        data[176:184] = bytes.fromhex("0123456789abcdef")
        data.extend(b"ORC-BUDDY/fnk0104b/production-v1\0ORC-BUDDY/fnk0104b/stable/2\0")
        self.image = bytes(data) + hashlib.sha256(data).digest()
        self.manifest = describe(self.image, "fnk0104b", 6553600)
        key = ec.generate_private_key(ec.SECP256R1())
        signature = key.sign(signed_bytes(self.manifest), ec.ECDSA(hashes.SHA256()))
        self.manifest["signature"] = base64.b64encode(signature).decode()
        self.enterContext(patch("releases.public_key", return_value=key.public_key()))
        self.release = {
            "draft": False,
            "prerelease": False,
            "tag_name": "v1.1.0",
            "assets": [{"name": "buddy-fnk0104b." + ext} for ext in ("json", "bin")],
        }

    def test_only_newer_signed_matching_production_image(self):
        info = self.manifest
        self.assertEqual(
            signed_bytes(info),
            f"ORC-BUDDY-OTA-V1\nfnk0104b\n2\n{len(self.image)}\n{info['sha256']}\n".encode(),
        )
        for change in (
            {"board": "cyd"},
            {"release": True},
            {"release": 2**32},
            {"size": 6553601},
            {"sha256": "bad"},
            {"extra": True},
        ):
            with self.assertRaises(ValueError):
                verify(info | change, "fnk0104b", 6553600)
        for change in ({"release": 3}, {"sha256": "0" * 64}, {"size": 512}):
            with self.assertRaises(InvalidSignature):
                verify(info | change, "fnk0104b", 6553600)
        for change in (
            {"draft": True},
            {"prerelease": True},
            {"tag_name": "../bad"},
            {"assets": []},
        ):
            with patch(
                "releases.download", return_value=json.dumps(self.release | change)
            ) as fetch:
                self.assertIsNone(latest(self.status))
                fetch.assert_called_once()
        for change in (
            {"ota_attempt": 2},
            {"ota_attempt": 3},
            {"firmware_id": "ORC-BUDDY/fnk0104b/stable/2"},
        ):
            with patch(
                "releases.download",
                side_effect=[json.dumps(self.release), json.dumps(info)],
            ):
                self.assertIsNone(latest(self.status | change))
        for bad in (self.image[:-1], self.image[:-32] + bytes(32)):
            with (
                patch(
                    "releases.download",
                    side_effect=[json.dumps(self.release), json.dumps(info), bad],
                ),
                self.assertRaises(ValueError),
            ):
                latest(self.status)

    async def test_auto_offer_sends_no_bytes_on_denial(self):
        reader = asyncio.StreamReader()
        reader.feed_data(b'{"ack":"update","ok":false}\n')
        send = AsyncMock()
        with self.assertRaises(RuntimeError), patch("builtins.print"):
            await install_firmware(
                self.image,
                dict(self.manifest, cmd="auto_update"),
                SimpleNamespace(pack=bytes, unpack=bytes),
                reader,
                send,
            )
        self.assertEqual(send.await_count, 1)

    async def test_bridge_checks_only_on_authorized_idle_ack_then_verifies_boot(self):
        reader = asyncio.StreamReader()
        stdout = asyncio.StreamReader()
        stdin = SimpleNamespace(
            write=lambda _: None, drain=AsyncMock(), close=lambda: None
        )
        proc = SimpleNamespace(
            stdout=stdout, stdin=stdin, wait=AsyncMock(), returncode=None
        )
        monitor = ReleaseMonitor()
        args = SimpleNamespace(
            wifi=None,
            check=False,
            project=None,
            bridge=["fixture"],
            release_monitor=monitor,
            setup_wifi=False,
        )
        received = bytearray()
        count = 0
        offered = False

        def reply(message):
            reader.feed_data(json.dumps(message).encode() + b"\n")

        async def send(data):
            nonlocal count, offered
            if data[0] == 4:
                self.assertTrue(offered)
                received.extend(data[1:])
                if len(received) in (4096, len(self.image)):
                    reply({"ack": "update", "ok": True, "offset": len(received)})
                return
            msg = json.loads(data)
            if msg.get("cmd") == "status":
                reply(self.status)
            elif msg.get("cmd") == "auto_update":
                self.assertGreaterEqual(count, 4)
                self.assertEqual(msg, dict(self.manifest, cmd="auto_update"))
                offered = True
                reply({"ack": "update", "ok": True, "offset": 0})
            else:
                count += 1
                if count <= 2:
                    fetch.assert_not_called()
                ack = {"ack": "snapshot", "ok": True}
                if count >= 2:
                    ack["auto_update"] = True
                if count == 2:
                    ack["standby"] = True
                loop = asyncio.get_running_loop()
                loop.call_later(0.002, reply, ack)
                loop.call_later(0.012, stdout.feed_data, b'{"sessions":{}}\n')

        stdout.feed_data(b'{"sessions":{}}\n')
        with (
            patch("radio.KEY"),
            patch("radio.connect") as connect,
            patch("radio.Session") as session,
            patch("radio.asyncio.create_subprocess_exec", return_value=proc),
            patch(
                "releases.download",
                side_effect=[
                    json.dumps(self.release),
                    json.dumps(self.manifest),
                    self.image,
                ],
            ) as fetch,
            patch("builtins.print"),
        ):
            connect.return_value.__aenter__.return_value = (b"", reader, send)
            session.return_value.pack.side_effect = bytes
            session.return_value.unpack.side_effect = bytes
            self.assertTrue(await asyncio.wait_for(relay(args), 3))
            self.assertEqual(received, self.image)
            self.assertEqual(fetch.call_count, 3)
            self.assertIsNone(monitor.poll(self.status, None))
            after = self.status | {
                "firmware_id": "ORC-BUDDY/fnk0104b/stable/2",
                "app_slot": "app1",
                "app_elf_sha256": "0123456789abcdef",
                "touch": True,
                "audio": True,
                "updating": False,
            }
            self.assertTrue(monitor.connected(after))
            for change in (
                {"app_slot": "app0"},
                {"updating": True},
                {"app_elf_sha256": "bad"},
                {"audio": False},
            ):
                monitor.begin(self.status, self.image, self.manifest)
                self.assertFalse(monitor.connected(after | change))


class UpdateTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        data = bytearray(4224)
        data[0] = 0xE9
        data[23] = 1
        data[32:36] = bytes.fromhex("3254cdab")
        data.extend(b"ORC-BUDDY/cyd/production-v1\x00")
        self.image = bytes(data) + hashlib.sha256(data).digest()
        self.status = {"board": "cyd", "ota_size": 0x140000}

    def test_rejects_wrong_board_invalid_image_and_busy_device(self):
        for status in (
            {},
            dict(self.status, board="cyd-st7789"),
            dict(self.status, ota_size=2048),
            dict(self.status, live=True),
            dict(self.status, waiting=True),
            dict(self.status, trust_screen=1),
        ):
            with self.assertRaises(ValueError):
                firmware_offer(self.image, status)
        for image in (
            b"",
            b"\0" + self.image[1:],
            self.image[:-1],
            self.image + b"compare_code",
        ):
            with self.assertRaises(ValueError):
                firmware_offer(image, self.status)

    async def test_prompt_receipt_never_substitutes_for_physical_approval(self):
        offer = firmware_offer(self.image, dict(self.status, ota_prompt_ack=True))
        self.assertTrue(offer["prompt_ack"])
        self.assertNotIn("prompt_ack", firmware_offer(self.image, self.status))
        prompt = {"ack": "update_prompt", "hash": offer["sha256"][:12]}
        approved = {"ack": "update", "ok": True, "offset": 0}
        channel = SimpleNamespace(pack=bytes, unpack=bytes)
        for receipt in (None, approved, dict(prompt, hash="wrong"), prompt):
            send = AsyncMock()
            replies = asyncio.StreamReader()
            if receipt:
                replies.feed_data(json.dumps(receipt).encode() + b"\n")
            replies.feed_eof()
            with (
                patch("builtins.print") as log,
                self.assertRaises((RuntimeError, ConnectionError)),
            ):
                await install_firmware(self.image, offer, channel, replies, send)
            self.assertEqual(send.await_count, 1)
            self.assertEqual(json.loads(send.await_args.args[0]), offer)
            instructions = any("hold Install" in c.args[0] for c in log.call_args_list)
            self.assertEqual(instructions, receipt == prompt)

        send = AsyncMock()
        replies = asyncio.StreamReader()
        for ack in (
            prompt,
            approved,
            dict(approved, offset=4096),
            dict(approved, offset=len(self.image)),
        ):
            replies.feed_data(json.dumps(ack).encode() + b"\n")
        replies.feed_eof()
        with patch("builtins.print"):
            await install_firmware(self.image, offer, channel, replies, send)
        self.assertEqual(send.await_count, 6)

    async def test_approval_window_only_extends_the_physical_hold_deadline(self):
        offer = firmware_offer(self.image, dict(self.status, ota_prompt_ack=True))
        channel = SimpleNamespace(pack=bytes, unpack=bytes)
        for seconds in (60, 180):
            reader = asyncio.StreamReader()
            for ack in (
                {"ack": "update_prompt", "hash": offer["sha256"][:12]},
                {"ack": "update", "ok": True, "offset": 0},
                {"ack": "update", "ok": True, "offset": 4096},
                {"ack": "update", "ok": True, "offset": len(self.image)},
            ):
                reader.feed_data(json.dumps(ack).encode() + b"\n")
            reader.feed_eof()
            with (
                patch("builtins.print"),
                patch("radio.asyncio.wait_for", wraps=asyncio.wait_for) as wait,
            ):
                await install_firmware(
                    self.image, offer, channel, reader, AsyncMock(), seconds
                )
            timeouts = [call.args[1] for call in wait.await_args_list]
            self.assertEqual(timeouts, [10, seconds + 5, 18, 18, 18, 18, 25, 18, 25])

        for invalid in (None, "180", True, -1, 181, 180.0):
            send = AsyncMock()
            with self.assertRaises(ValueError):
                await install_firmware(
                    self.image, offer, channel, reader, send, invalid
                )
            send.assert_not_awaited()

    async def test_waits_for_confirmation_and_checks_each_offset(self):
        offer = firmware_offer(self.image, self.status)
        self.assertEqual(offer["sha256"], hashlib.sha256(self.image).hexdigest())

        class Channel:
            @staticmethod
            def pack(data):
                return data

            @staticmethod
            def unpack(data):
                return data

        for offsets in ([1], [0, 4095], [0, 4096, len(self.image)]):
            send_log = []
            replies = asyncio.StreamReader()

            async def send(data, log=send_log):
                log.append(data)

            for offset in offsets:
                replies.feed_data(
                    json.dumps({"ack": "update", "ok": True, "offset": offset}).encode()
                    + b"\n"
                )
            replies.feed_eof()
            with patch("builtins.print"):
                action = install_firmware(self.image, offer, Channel(), replies, send)
                if len(offsets) == 3:
                    await action
                else:
                    with self.assertRaises(RuntimeError):
                        await action
            self.assertEqual(json.loads(send_log[0]), offer)
            self.assertEqual(len(send_log), {1: 1, 2: 5, 3: 6}[len(offsets)])
            self.assertTrue(
                all(packet[0] == 4 and len(packet) <= 1025 for packet in send_log[1:])
            )
            if len(offsets) == 3:
                self.assertEqual(
                    b"".join(packet[1:] for packet in send_log[1:]), self.image
                )


def blocked_scan(args, pipe):
    def freeze(*args, **kwargs):
        # Like WinRT watcher.start(), this prevents asyncio timers from running.
        time.sleep(8)

    async def try_ble(args):
        args.wifi = None
        async with connect(args):
            raise AssertionError("Unexpected connection")

    with (
        patch("background.maintain_link", try_ble),
        patch("radio.BleakScanner.find_device_by_filter", side_effect=freeze),
    ):
        run_worker(args, pipe)


def finished_scans(args, pipe):
    try:
        with guard_scan(pipe):
            raise OSError
    except OSError:
        pass
    with guard_scan(pipe):
        pass
    time.sleep(0.5)  # A live session must outlast the discovery deadline.


class WatchdogTest(unittest.TestCase):
    def test_blocked_native_scan_restarts_with_original_wifi(self):
        args = SimpleNamespace(wifi="192.0.2.1")
        with patch("background.record") as record_event:
            self.assertTrue(supervise_once(args, worker=blocked_scan, timeout=0.3))
            record_event.assert_called_once_with("scan_timeout", None)
        self.assertEqual(args.wifi, "192.0.2.1")

    def test_failed_and_successful_scans_disarm_the_deadline(self):
        self.assertFalse(supervise_once(None, worker=finished_scans, timeout=0.3))


class StatusTest(unittest.TestCase):
    def test_status_overwrites_only_public_connection_metadata(self):
        with TemporaryDirectory() as folder:
            path = Path(folder) / "state.json"
            with patch("background.STATUS", path):
                record("ack", "192.0.2.10", 64)
                row = json.loads(path.read_text())
                self.assertEqual(set(row), {"pid", "time", "event", "link", "ms"})
                self.assertEqual((row["link"], row["ms"]), ("Wi-Fi", 64))
                record("connecting", None)
                row = json.loads(path.read_text())
                self.assertEqual(
                    (row["event"], row["link"], row["ms"]), ("connecting", "BLE", None)
                )


class ReconnectTest(unittest.IsolatedAsyncioTestCase):
    async def test_auto_reclaims_present_usb_only_after_safe_authenticated_probe(self):
        ready = {
            "ack": "status",
            "ok": True,
            "board": "fnk0104b",
            "link_mode": 0,
            "pending_pc": -1,
        }
        attempts = iter(
            [
                PermissionError(),
                InvalidTag(),
                TimeoutError(),
                ready | {"link_mode": 2},
                ready | {"link_mode": 3},
                ready | {"waiting": True},
                ready | {"pending_pc": 1},
                ready | {"screen": 3},
                ready | {"updating": True},
                ready,
            ]
        )
        probes = []

        @asynccontextmanager
        async def probe(args, key):
            probes.append(args.usb)
            result = next(attempts)
            if isinstance(result, Exception):
                raise result
            yield None, None, None, result

        with (
            patch("radio.authenticated_link", probe),
            patch("radio.registered_port", return_value="COM7"),
            patch("radio.asyncio.sleep") as pause,
            self.assertRaises(UsbAttached),
        ):
            await watch_usb(b"fixture", Outbox(), asyncio.Lock())
        self.assertEqual(probes, ["COM7"] * 10)
        self.assertEqual([c.args[0] for c in pause.await_args_list], [2] + [12] * 9)

    async def test_busy_usb_clears_without_replug_or_wifi_detour(self):
        args = SimpleNamespace(
            auto_usb=True, check=False, wifi=None, fallback_wifi="192.0.2.1"
        )
        seen = []

        async def attempt(options):
            seen.append((options.usb, options.wifi))
            if len(seen) == 1:
                raise PermissionError
            if len(seen) == 2:
                raise UsbAttached

        with (
            patch("radio.registered_port", return_value="COM7"),
            patch("radio.relay", attempt),
        ):
            await maintain_link(args)
        self.assertEqual(seen, [("COM7", None), (None, None), ("COM7", None)])

    async def test_only_the_initial_usb_read_can_retry(self):
        calls = []

        @asynccontextmanager
        async def connect_fixture(_):
            calls.append("open")
            reader = SimpleNamespace(readline=AsyncMock(return_value=b"status"))
            if calls.count("open") == 1:
                reader.readline.side_effect = TimeoutError
            try:
                yield b"fixture", reader, AsyncMock()
            finally:
                calls.append("closed")

        args = SimpleNamespace(usb="COM7", wifi=None)
        with patch("radio.connect", connect_fixture), patch("radio.Session") as session:
            session.return_value.unpack.return_value = b'{"ack":"status"}'
            with self.assertRaisesRegex(TimeoutError, "after authentication"):
                async with authenticated_link(args, b"fixture"):
                    raise TimeoutError("after authentication")
        self.assertEqual(calls, ["open", "closed", "open", "closed"])

    async def test_usb_paces_a_full_frame_and_rejects_short_writes(self):
        chunks = []

        def write(data):
            chunks.append(data)
            return len(data)

        payload = b"x" * 4521 + b"\n"
        with patch("usb_link.asyncio.sleep") as sleep:
            await write_frame(SimpleNamespace(write=write), payload)
        self.assertEqual(b"".join(chunks), payload)
        self.assertEqual(max(map(len, chunks)), 512)
        self.assertEqual(sleep.await_count, len(chunks) - 1)
        with self.assertRaises(ConnectionError):
            await write_frame(SimpleNamespace(write=lambda _: 0), payload)

    async def test_auto_prefers_cable_ble_wifi_and_returns_to_usb(self):
        args = SimpleNamespace(
            auto_usb=True, wifi=None, check=False, fallback_wifi="192.0.2.1"
        )
        seen = []

        async def attempt(options):
            seen.append((options.usb, options.wifi))
            if len(seen) < 4:
                raise ConnectionError

        with (
            patch("radio.registered_port", return_value="COM7"),
            patch("radio.relay", attempt),
            patch("radio.asyncio.sleep"),
        ):
            await maintain_link(args)
        self.assertEqual(
            seen, [("COM7", None), (None, None), (None, "192.0.2.1"), ("COM7", None)]
        )

    async def test_wifi_choice_skips_bluetooth_and_usb(self):
        args = SimpleNamespace(
            auto_usb=True, wifi=None, check=False, fallback_wifi="192.0.2.1"
        )
        with (
            patch("radio.registered_port", return_value="COM7"),
            patch("radio.relay", side_effect=[LinkRequested(3), None]),
            patch("radio.asyncio.sleep"),
        ):
            await maintain_link(args)
        self.assertEqual((args.usb, args.wifi), (None, "192.0.2.1"))

    async def test_usb_identity_moves_ports_but_must_be_unique(self):
        port = SimpleNamespace(
            vid=0x303A, pid=0x1001, serial_number="fixture", device="COM17"
        )
        with TemporaryDirectory() as folder:
            path = Path(folder) / "usb"
            path.write_text(fingerprint(port))
            with (
                patch("usb_link.ENROLLMENT", path),
                patch("usb_link.list_ports.comports", return_value=[port]) as ports,
            ):
                self.assertEqual(registered_port(), "COM17")
                ports.return_value = [port, port]
                self.assertIsNone(registered_port())
                ports.return_value = [port]
                port.serial_number = "other"
                self.assertIsNone(registered_port())

    async def test_usb_lines_handle_fragmentation_padding_and_oversize(self):
        chunks = iter([b"one", b" \ntwo\n"])
        reader = UsbReader(SimpleNamespace(in_waiting=12, read=lambda n: next(chunks)))
        self.assertEqual(await reader.readline(), b"one")
        self.assertEqual(await reader.readline(), b"two")
        reader.pending.extend(b"a" * 90001)
        with self.assertRaises(ConnectionError):
            await reader.readline()

    async def test_fallback_closes_each_link_before_switching(self):
        seen = []

        async def relay(args):
            seen.append(args.wifi)
            if len(seen) < 3:
                raise TimeoutError

        args = SimpleNamespace(wifi=None, check=False, fallback_wifi="192.0.2.1")
        with patch("radio.relay", relay), patch("radio.asyncio.sleep"):
            await maintain_link(args)
        self.assertEqual(seen, [None, "192.0.2.1", None])

    async def test_one_shot_never_retries(self):
        args = SimpleNamespace(wifi=None, check=True, fallback_wifi=None)
        with patch("radio.relay", side_effect=ConnectionError) as attempt:
            with self.assertRaises(ConnectionError):
                await maintain_link(args)
            attempt.assert_awaited_once()


class SilentBridgeTest(unittest.IsolatedAsyncioTestCase):
    async def run_bridge(self, answers_after=None):
        reader = asyncio.StreamReader()
        stdout = asyncio.StreamReader()
        forwarded = []
        proc = SimpleNamespace(
            stdout=stdout,
            stdin=SimpleNamespace(
                write=forwarded.append, drain=AsyncMock(), close=lambda: None
            ),
            wait=AsyncMock(),
            returncode=None,
        )
        args = SimpleNamespace(
            wifi=None, check=False, project=None, bridge=["fixture"], setup_wifi=False
        )
        sent = []

        async def send(data):
            message = json.loads(data)
            sent.append(message.get("cmd", "snapshot"))
            if message.get("cmd") == "status":
                reader.feed_data(b'{"ack":"status","ok":true}\n')
                if len(sent) == answers_after:
                    stdout.feed_data(b'{"sessions":{}}\n')
            else:
                reader.feed_data(b'{"ack":"snapshot","ok":true}\n')
                reader.feed_eof()

        sleep = asyncio.sleep
        with (
            patch("radio.KEY"),
            patch("radio.connect") as connect,
            patch("radio.Session") as session,
            patch("radio.asyncio.create_subprocess_exec", return_value=proc),
            patch("radio.asyncio.sleep", lambda _: sleep(0.001)),
            patch("builtins.print"),
        ):
            connect.return_value.__aenter__.return_value = (b"", reader, send)
            session.return_value.pack.side_effect = bytes
            session.return_value.unpack.side_effect = bytes
            task = asyncio.create_task(relay(args))
            await asyncio.wait({task}, timeout=0.5)
            if not task.done():
                task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        return sent, forwarded

    async def test_keeps_the_link_until_orc_answers(self):
        sent, forwarded = await self.run_bridge(answers_after=4)
        self.assertEqual(sent, ["status"] * 4 + ["snapshot"])
        self.assertEqual(
            [json.loads(line) for line in forwarded], [{"ack": "snapshot", "ok": True}]
        )

    async def test_stops_covering_for_a_dead_bridge(self):
        sent, _ = await self.run_bridge()
        self.assertEqual(sent, ["status"] * 31)


class RadioTest(unittest.TestCase):
    def setUp(self):
        self.key = secrets.token_bytes(32)
        self.challenge = base64.b64encode(secrets.token_bytes(16))
        self.link = Session(self.key, self.challenge)

    def test_compact_frames(self):
        for size in (1, 1024, 1025, 2048, 2049, 65536):
            line = b"x" * size
            self.assertEqual(list(frame_parts(line)), [line])
            parts = list(frame_parts(line, 1024))
            if size <= 1024:
                self.assertEqual(parts, [line])
                continue
            self.assertEqual([p[0] for p in parts], [1] + [2] * (len(parts) - 2) + [3])
            self.assertTrue(all(len(p) == 1025 for p in parts[:-1]))
            self.assertTrue(1 < len(parts[-1]) <= 1025)
            self.assertEqual(b"".join(p[1:] for p in parts), line)

    def test_invalid_frame_limits(self):
        for size in (0, 65537):
            with self.assertRaises(ValueError):
                list(frame_parts(b"x" * size, 1024))
        for chunk in (0, True, 1024.0, "1024", 8192):
            with self.assertRaises(ValueError):
                list(frame_parts(b"{}", chunk))

    def test_pairing_binds_both_keys_challenge_and_name(self):
        host = Pairing("Studio laptop", self.challenge)
        transcript = b"|".join(
            (b"orc-buddy-v1", self.challenge, b"Studio laptop", host.public)
        )
        self.assertEqual(
            host.offer,
            b"PAIR1 "
            + base64.b64encode(hashlib.sha256(transcript).digest())
            + b" Studio laptop\n",
        )
        device = ec.generate_private_key(ec.SECP256R1())
        public = base64.b64encode(
            device.public_key().public_bytes(
                serialization.Encoding.X962,
                serialization.PublicFormat.UncompressedPoint,
            )
        )
        shared = device.exchange(
            ec.ECDH(),
            ec.EllipticCurvePublicKey.from_encoded_point(
                ec.SECP256R1(), base64.b64decode(host.public)
            ),
        )
        salt = hashlib.sha256(transcript + b"|" + public).digest()
        prk = hmac.digest(salt, shared, "sha256")
        info = b"ORC Buddy BLE pairing v1"
        key = hmac.digest(prk, info + b"\x01", "sha256")
        check = hmac.digest(prk, key + info + b"\x02", "sha256")[:4]
        self.assertEqual(
            host.derive(public), (key, f"{int.from_bytes(check, 'big') % 1000000:06d}")
        )

    def test_pairing_rejects_invalid_name_challenge_and_point(self):
        for name in ("", "x" * 25, "x\ny", "x|y", " ending", "trailing ", "🔓"):
            with self.assertRaises(ValueError):
                Pairing(name, self.challenge)
        with self.assertRaises(ValueError):
            Pairing("Laptop", b"AAAA")
        host = Pairing("Laptop", self.challenge)
        for peer in (
            b"!",
            base64.b64encode(b"\x04" + bytes(64)),
            base64.b64encode(bytes(65)),
        ):
            with self.assertRaises(ValueError):
                host.derive(peer)

    def test_host_packet(self):
        line = self.link.pack(b"hello")
        host, message = line.split(b":")
        packet = base64.b64decode(message)
        aad = self.challenge + b":" + host + b":in:0"
        self.assertEqual(
            AESGCM(self.key).decrypt(packet[:12], packet[12:], aad), b"hello"
        )
        with self.assertRaises(InvalidTag):
            self.link.unpack(message)

    def test_device_packet_replay_and_wrong_connection(self):
        nonce = secrets.token_bytes(12)
        encrypted = AESGCM(self.key).encrypt(
            nonce, b"status", self.link.prefix + b":out:0"
        )
        packet = base64.b64encode(nonce + encrypted)
        with self.assertRaises(InvalidTag):
            Session(self.key, self.challenge).unpack(packet)
        with self.assertRaises(InvalidTag):
            self.link.unpack(
                base64.b64encode(nonce + encrypted[:-1] + bytes([encrypted[-1] ^ 1]))
            )
        self.assertEqual(self.link.unpack(packet), b"status")
        with self.assertRaises(InvalidTag):
            self.link.unpack(packet)


class SchedulingTests(unittest.IsolatedAsyncioTestCase):
    async def test_only_forward_progress_extends_the_stall_timer(self):
        box = Outbox()
        box.put(b'{"sessions":{}}'.ljust(65536))
        await box.get()
        box.put(b'{"sessions":{},"t":2}')
        box.deadline = asyncio.get_running_loop().time() + 0.05
        pending = asyncio.create_task(box.get())
        await asyncio.sleep(0)
        box.progress(8192)
        await asyncio.sleep(0.1)
        self.assertFalse(pending.done())
        for value in (0, 8192, 65536, True, "16384"):
            with self.assertRaises(ConnectionError):
                box.progress(value)
        box.acknowledged()
        self.assertEqual(await pending, b'{"sessions":{},"t":2}')
        box.acknowledged()
        with self.assertRaises(ConnectionError):
            box.progress(8192)

    async def test_stalled_feed_keeps_only_latest_and_allows_actions(self):
        box = Outbox()
        box.put(b'{"sessions":{},"t":1}')
        await box.get()
        box.put(b'{"sessions":{},"t":2}')
        box.put(b'{"sessions":{},"t":3}')
        reply = b'{"ack":"respond","seq":8}'
        box.put(reply)
        self.assertEqual(await box.get(), reply)
        waiting = asyncio.create_task(box.get())
        await asyncio.sleep(0)
        self.assertFalse(waiting.done())
        box.acknowledged()
        self.assertEqual(await asyncio.wait_for(waiting, 1), b'{"sessions":{},"t":3}')
        box.deadline = asyncio.get_running_loop().time() - 1
        async with asyncio.timeout(1):
            with self.assertRaises(TimeoutError):
                await box.get()

    async def test_ack_before_next_refresh_clears_deadline(self):
        box = Outbox()
        box.put(b'{"sessions":{}}')
        await box.get()
        waiting = asyncio.create_task(box.get())
        await asyncio.sleep(0)
        box.acknowledged()
        await asyncio.sleep(0)
        self.assertIsNone(box.deadline)
        box.put(b'{"sessions":{},"t":4}')
        self.assertEqual(await asyncio.wait_for(waiting, 1), b'{"sessions":{},"t":4}')

    async def test_replies_precede_latest_snapshot_in_order(self):
        box = Outbox()
        box.put(b'{"sessions":{},"t":1}')
        box.put(b'{"ack":"respond","seq":4}')
        box.put(b'{"sessions":{},"t":2}')
        box.put(b'{"ack":"read","seq":5}')
        self.assertEqual(await box.get(), b'{"ack":"respond","seq":4}')
        self.assertEqual(await box.get(), b'{"ack":"read","seq":5}')
        self.assertEqual(await box.get(), b'{"sessions":{},"t":2}')
        self.assertFalse(box.ready.is_set())


class ControlTests(unittest.IsolatedAsyncioTestCase):
    async def test_deep_sleep_ack_finishes_without_polling_offline_radio(self):
        args = SimpleNamespace(wifi=None, chime=True, sleep=True)
        reader, send = AsyncMock(), AsyncMock()
        reader.readline.side_effect = [
            b'{"ack":"status"}',
            b'{"ack":"control","ok":true}',
            b'{"ack":"control","ok":true,"deep_sleep":true}',
        ]
        with (
            patch("radio.KEY"),
            patch("radio.connect") as connect,
            patch("radio.Session") as session,
            patch("builtins.print") as output,
        ):
            connect.return_value.__aenter__.return_value = (b"", reader, send)
            session.return_value.pack.side_effect = bytes
            session.return_value.unpack.side_effect = bytes
            await relay(args)
            self.assertTrue(json.loads(output.call_args.args[0])["deep_sleep"])
        self.assertEqual(
            [json.loads(call.args[0]).get("field") for call in send.await_args_list],
            [None, "chime", "sleep"],
        )

    def test_false_and_zero_are_not_omitted(self):
        self.assertEqual(
            controls(SimpleNamespace(volume=0, sleep=False, mute=False)),
            [
                {"cmd": "control", "field": "volume", "value": 0},
                {"cmd": "control", "field": "mute", "value": False},
                {"cmd": "control", "field": "sleep", "value": False},
            ],
        )

    def test_theme_control_only_when_selected(self):
        self.assertEqual(controls(SimpleNamespace(theme=None)), [])
        for theme in ("follow", "charcoal", "black", "light"):
            self.assertEqual(
                controls(SimpleNamespace(theme=theme)),
                [{"cmd": "control", "field": "theme", "value": theme}],
            )

    def test_chime_is_explicit_and_last(self):
        self.assertEqual(controls(SimpleNamespace(chime=None)), [])
        self.assertEqual(
            [
                item["field"]
                for item in controls(
                    SimpleNamespace(
                        chime=True,
                        volume=80,
                        mute=False,
                        brightness=90,
                        orientation="portrait",
                    )
                )
            ],
            ["volume", "brightness", "orientation", "mute", "chime"],
        )


if __name__ == "__main__":
    unittest.main()
