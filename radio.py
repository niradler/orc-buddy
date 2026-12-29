"""Display or USB pairing and encrypted BLE or Wi-Fi transport for the standalone ORC Buddy bridge."""

import argparse
import asyncio
import base64
import contextlib
import getpass
import hashlib
import ipaddress
import json
import os
import re
import secrets
import socket
import sys
import tempfile
import time
from collections import deque
from http.client import HTTPException
from pathlib import Path

import serial
from bleak import BleakClient, BleakScanner
from cryptography.exceptions import InvalidSignature, InvalidTag, UnsupportedAlgorithm
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

from releases import latest, release_number, validate_image
from usb_link import ENROLLMENT, open_usb, port_id, registered_port

SERVICE = "7857e861-08df-4c18-a9c6-77db6b951501"
CHANNEL = "7857e861-08df-4c18-a9c6-77db6b951502"
HELLO = "7857e861-08df-4c18-a9c6-77db6b951503"
KEY = Path.home() / ".orc" / "buddy.key"


def pair(port, wifi):
    key = secrets.token_bytes(32)
    data = {"cmd": "pair", "key": base64.b64encode(key).decode()}
    if wifi:
        data["ssid"] = input("2.4 GHz SSID: ")
        data["pass"] = getpass.getpass("Wi-Fi password: ")
    KEY.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with serial.Serial(port, 115200, timeout=0.5, write_timeout=3) as usb:
        time.sleep(1)
        usb.write(json.dumps(data).encode() + b"\n")
        until = time.monotonic() + 8
        while time.monotonic() < until:
            try:
                ack = json.loads(usb.readline())
            except (ValueError, UnicodeError):
                continue
            if ack.get("ack") == "pair" and ack.get("ok") is True:
                with os.fdopen(
                    os.open(KEY, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "wb"
                ) as f:
                    f.write(key)
                print("Paired. Allow a few seconds for Buddy to restart.")
                return
    raise RuntimeError("No pairing confirmation. Check the port and firmware.")


def save_key(path, key):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as output:
        output.write(key)
    os.replace(output.name, path)


class Pairing:
    def __init__(self, name, challenge):
        if not re.fullmatch(r"[a-zA-Z0-9_. -]{1,24}", name) or name != name.strip():
            raise ValueError(
                "Use 1–24 letters, numbers, spaces, dots, underscores or hyphens"
            )
        if len(base64.b64decode(challenge, validate=True)) != 16:
            raise ValueError("Invalid device challenge")
        self.private = ec.generate_private_key(ec.SECP256R1())
        self.public = base64.b64encode(
            self.private.public_key().public_bytes(
                serialization.Encoding.X962,
                serialization.PublicFormat.UncompressedPoint,
            )
        )
        self.transcript = b"|".join(
            (b"orc-buddy-v1", challenge, name.encode("ascii"), self.public)
        )
        commitment = base64.b64encode(hashlib.sha256(self.transcript).digest())
        self.offer = b"PAIR1 " + commitment + b" " + name.encode("ascii") + b"\n"

    def derive(self, peer):
        point = base64.b64decode(peer, validate=True)
        if len(point) != 65 or point[0] != 4:
            raise ValueError("Invalid device public key")
        public = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), point)
        shared = self.private.exchange(ec.ECDH(), public)
        result = HKDF(
            algorithm=hashes.SHA256(),
            length=36,
            salt=hashlib.sha256(self.transcript + b"|" + peer).digest(),
            info=b"ORC Buddy BLE pairing v1",
        ).derive(shared)
        return result[:32], f"{int.from_bytes(result[32:], 'big') % 1000000:06d}"


def show_code(name, code):
    print(f"\n  {name}    {code[:3]} {code[3:]}\n", flush=True)
    print(
        "Check both the computer name and code on Buddy. If they match, hold Allow. Otherwise tap Deny.",
        flush=True,
    )


async def pair_ble(args, path=KEY, display=show_code):
    if path.exists() and not args.replace:
        raise ValueError(
            "This computer already has a Buddy key. Use --replace to switch."
        )
    name = args.name or socket.gethostname().split(".")[0][:24]
    print(
        "Tap ORC, Pairing, then Add PC on Buddy. Close other bridges first.",
        flush=True,
    )
    async with connect(args) as (challenge, reader, send):
        pairing = Pairing(name, challenge)

        async def read(timeout=10):
            line = await asyncio.wait_for(reader.readline(), timeout)
            if not line:
                raise ConnectionError("Buddy disconnected")
            return line.strip()

        await send(pairing.offer)
        reply = await read()
        if reply == b"NAME_USED":
            raise ValueError(
                "Name already trusted. Use --name or forget the previous computer on Buddy."
            )
        if not reply.startswith(b"KEY "):
            raise PermissionError("Open Add PC on Buddy and try again.")
        key, code = pairing.derive(reply[4:])
        await send(b"OPEN1 " + pairing.public + b"\n")
        if await read() != b"COMPARE":
            raise PermissionError("Pairing declined")
        display(name, code)
        if await read(65) != b"ACCEPTED":
            raise PermissionError("Buddy declined pairing")
        # Verify possession of the new key before replacing a working local key.
        session = Session(key, challenge)
        await send(session.pack(b'{"cmd":"status"}'))
        status = json.loads(session.unpack(await read()))
        if status.get("ack") != "status" or status.get("ok") is not True:
            raise ConnectionError("Pairing could not be verified")
        save_key(path, key)
        print("Trusted. Run radio.py --ble to connect.")


class Session:
    def __init__(self, key, challenge):
        if len(base64.b64decode(challenge, validate=True)) != 16:
            raise ValueError("Invalid device challenge")
        self.box = AESGCM(key)
        self.host = secrets.token_hex(12).encode()
        self.prefix = challenge + b":" + self.host
        self.sent = self.received = 0

    def pack(self, data):
        nonce = secrets.token_bytes(12)
        aad = self.prefix + b":in:" + str(self.sent).encode()
        packet = self.box.encrypt(nonce, data, aad)
        self.sent += 1
        return self.host + b":" + base64.b64encode(nonce + packet) + b"\n"

    def unpack(self, line):
        packet = base64.b64decode(line.strip(), validate=True)
        aad = self.prefix + b":out:" + str(self.received).encode()
        data = self.box.decrypt(packet[:12], packet[12:], aad)
        self.received += 1
        return data


def frame_parts(line, chunk=None):
    """Use independently authenticated pieces only on negotiated compact links."""
    if not 0 < len(line) <= 65536:
        raise ValueError("Expected a 1 to 65536 byte frame")
    if chunk is not None and (type(chunk) is not int or chunk != 1024):
        raise ValueError("Unsupported Buddy chunk size")
    if chunk is None or len(line) <= chunk:
        yield line
        return
    for start in range(0, len(line), chunk):
        marker = 1 if not start else 3 if start + chunk >= len(line) else 2
        yield bytes([marker]) + line[start : start + chunk]


class BuddyAbsent(ConnectionError):
    pass


class BuddyUnpaired(BuddyAbsent):
    pass


@contextlib.asynccontextmanager
async def connect(args):
    if getattr(args, "usb", None):
        async with open_usb(args.usb) as transport:
            yield transport
        return
    if args.wifi:
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection(args.wifi, 7718, limit=90000), 10
        )
        try:

            async def send(packet):
                writer.write(packet)
                await writer.drain()

            yield (await asyncio.wait_for(reader.readline(), 5)).strip(), reader, send
        finally:
            writer.close()
        return
    unpaired = getattr(args, "unpaired", set())
    scan_seconds = getattr(args, "scan_seconds", 30)
    async with asyncio.timeout(scan_seconds + 40) as deadline:
        with getattr(args, "scan_guard", contextlib.nullcontext)():
            device = await BleakScanner.find_device_by_filter(
                lambda d, a: SERVICE in a.service_uuids and d.address not in unpaired,
                timeout=scan_seconds,
            )
        if device is None and unpaired:
            unpaired.clear()
            raise BuddyUnpaired("Only unpaired Buddies in range")
        if device is None:
            raise BuddyAbsent("No Buddy in range")
        args.device = device.address
        reader = asyncio.StreamReader(limit=90000)
        async with BleakClient(
            device,
            disconnected_callback=lambda _: reader.feed_eof(),
            timeout=20,
            winrt={"use_cached_services": False},
        ) as client:
            await client.start_notify(CHANNEL, lambda _, chunk: reader.feed_data(chunk))
            challenge = bytes(await client.read_gatt_char(HELLO, use_cached=False))

            channel = client.services.get_characteristic(CHANNEL)
            if channel is None:
                raise ConnectionError("Buddy channel unavailable")
            fast = "write-without-response" in channel.properties

            burst = 0

            async def send(packet):
                nonlocal burst
                width = max(20, min(240, client.mtu_size - 3))
                if fast:
                    width = min(width, channel.max_write_without_response_size)
                for i in range(0, len(packet), width):
                    # The board authenticates and acknowledges each complete frame.
                    # Limit bursts so a large inbox cannot overrun its receive queue.
                    await client.write_gatt_char(
                        channel, packet[i : i + width], response=not fast
                    )
                    burst = (burst + 1) % 8
                    if fast and not burst:
                        await asyncio.sleep(0.015)

            deadline.reschedule(None)
            try:
                yield challenge, reader, send
            finally:
                deadline.reschedule(asyncio.get_running_loop().time() + 10)


class Outbox:
    """Keep only the newest unsent snapshot. Never discard action replies."""

    def __init__(self):
        self.ready = asyncio.Event()
        self.replies = deque()
        self.snapshot = None
        self.sent_at = None
        self.deadline = None

    def progress(self, received):
        # Only forward progress on the current frame extends the stall timer.
        if (
            self.deadline is None
            or type(received) is not int
            or not self.received < received < self.total
        ):
            raise ConnectionError("Unexpected snapshot progress")
        self.received = received
        self.deadline = asyncio.get_running_loop().time() + 18
        self.ready.set()

    def acknowledged(self):
        self.sent_at = None
        self.deadline = None
        self.ready.set()

    def put(self, line):
        if "sessions" in json.loads(line):
            self.snapshot = line
            if self.deadline is not None:
                return
        else:
            if len(self.replies) >= 64:
                raise ConnectionError("Backlog of device replies")
            self.replies.append(line)
        self.ready.set()

    async def get(self):
        # One authenticated snapshot at a time. Action replies may bypass
        # the wait. Reconnect before Buddy expires a silent feed at 30s.
        while not self.replies and (self.snapshot is None or self.deadline is not None):
            self.ready.clear()
            async with asyncio.timeout_at(self.deadline):
                await self.ready.wait()
        if self.replies:
            line = self.replies.popleft()
        else:
            line, self.snapshot = self.snapshot, None
            self.received = 0
            self.total = len(line)
            self.sent_at = time.monotonic()
            self.deadline = asyncio.get_running_loop().time() + 18
        if not self.replies and (self.snapshot is None or self.deadline is not None):
            self.ready.clear()
        return line


def controls(args):
    settings = []
    for field in (
        "volume",
        "brightness",
        "theme",
        "orientation",
        "mute",
        "chime",
        "sleep",
    ):
        value = getattr(args, field, None)
        if value is not None:
            settings.append({"cmd": "control", "field": field, "value": value})
    return settings


def firmware_offer(image, status):
    board = status.get("board")
    validate_image(image, board, status.get("ota_size"))
    if any(
        status.get(k)
        for k in (
            "live",
            "sleeping",
            "waiting",
            "screen",
            "trust_screen",
            "menu_open",
            "updating",
        )
    ):
        raise ValueError("Stop the bridge and wait for offline Home before updating")
    offer = {
        "cmd": "update",
        "board": board,
        "size": len(image),
        "sha256": hashlib.sha256(image).hexdigest(),
    }
    if status.get("ota_prompt_ack") is True:
        offer["prompt_ack"] = True
    return offer


async def install_firmware(image, offer, session, reader, send, approval_seconds=60):
    if type(approval_seconds) is not int or approval_seconds not in (60, 180):
        raise ValueError("Unsupported OTA approval window")

    async def receive(timeout):
        line = await asyncio.wait_for(reader.readline(), timeout)
        if not line:
            raise ConnectionError(
                "Disconnected during update. Check Buddy before retrying."
            )
        return json.loads(session.unpack(line))

    async def expect(offset, timeout):
        ack = await receive(timeout)
        if (
            ack.get("ack") != "update"
            or ack.get("ok") is not True
            or type(ack.get("offset")) is not int
            or ack["offset"] != offset
        ):
            raise RuntimeError("Update declined or failed. Check the board and file.")

    await send(session.pack(json.dumps(offer).encode()))
    automatic = offer["cmd"] == "auto_update"
    if automatic:
        print("Waiting for Buddy to verify the signed release.", flush=True)
    elif offer.get("prompt_ack"):
        print("Waiting for Buddy to draw the Install prompt...", flush=True)
        prompt = await receive(10)
        if prompt != {"ack": "update_prompt", "hash": offer["sha256"][:12]}:
            raise RuntimeError("Buddy did not confirm the expected Install prompt.")
        print("Buddy drew the Install prompt.", flush=True)
    else:
        print("Offer sent. This firmware cannot confirm the display.", flush=True)
    if not automatic:
        print(
            f"Match {offer['sha256'][:12]} on {offer['board']}, "
            f"then hold Install for one second and release within {approval_seconds}s.",
            flush=True,
        )
    await expect(0, 20 if automatic else approval_seconds + 5)
    for start in range(0, len(image), 1024):
        chunk = image[start : start + 1024]
        await asyncio.wait_for(send(session.pack(b"\x04" + chunk)), 18)
        done = start + len(chunk)
        if done % 4096 == 0 or done == len(image):
            await expect(done, 25)
        if done % 65536 == 0:
            print(f"Written {done * 100 // len(image)}%", flush=True)
    print(
        "Image verified. Buddy is restarting. Check the device before resuming the bridge."
    )


class UpdateReady(Exception):
    """Yield the authenticated stream after the final snapshot acknowledgment."""


class UsbAttached(ConnectionError):
    pass


class LinkRequested(ConnectionError):
    def __init__(self, mode):
        self.mode = mode


class ReleaseMonitor:
    def __init__(self):
        self.next_check = 0
        self.pending = None

    def connected(self, status):
        if self.pending is None:
            return
        board, number, slot, elf = self.pending
        self.pending = None
        if (
            status.get("board") == board
            and status.get("app_slot") == slot
            and status.get("firmware_id") == f"ORC-BUDDY/{board}/stable/{number}"
            and status.get("app_elf_sha256", "").lower() == elf
            and status.get("updating") is False
            and status.get("touch")
            and status.get("audio")
        ):
            print(f"Verified Buddy release {number} on {slot}", file=sys.stderr)
            return True
        print("Buddy update could not be verified. Check the board.", file=sys.stderr)
        return False

    async def check(self, status):
        try:
            return await asyncio.to_thread(latest, status)
        except (
            OSError,
            HTTPException,
            InvalidSignature,
            UnsupportedAlgorithm,
            ValueError,
            TypeError,
            KeyError,
            RecursionError,
        ) as exc:
            print(f"Buddy release check failed ({type(exc).__name__})", file=sys.stderr)
            return None

    def poll(self, status, task):
        if task is not None or time.monotonic() < self.next_check:
            return task
        self.next_check = time.monotonic() + 6 * 3600
        return asyncio.create_task(self.check(status))

    def begin(self, status, image, offer):
        board = status["board"]
        number = offer["release"]
        if number <= max(
            release_number(board, status["firmware_id"]), status["ota_attempt"]
        ):
            raise ValueError("Stale Buddy update")
        slot = {"app0": "app1", "app1": "app0"}[status["app_slot"]]
        self.pending = (board, number, slot, image[176:184].hex())


@contextlib.asynccontextmanager
async def authenticated_link(args, key):
    usb = getattr(args, "usb", None)
    # A native USB port can open before its first complete response arrives.
    # Retry only the initial status read, with a new port and challenge.
    for attempt in range(2):
        async with contextlib.AsyncExitStack() as stack:
            try:
                challenge, reader, send = await stack.enter_async_context(connect(args))
                session = Session(key, challenge)
                await send(session.pack(b'{"cmd":"status"}'))
                try:
                    line = await asyncio.wait_for(reader.readline(), 3 if usb else 8)
                except TimeoutError:
                    if not args.wifi and not usb and hasattr(args, "unpaired"):
                        args.unpaired.add(args.device)
                    raise
            except TimeoutError:
                if not usb or attempt:
                    raise
                continue
            yield session, reader, send, json.loads(session.unpack(line))
            return


async def watch_usb(key, outbox, sending):
    """Keep the radio feed until the enrolled USB endpoint is ready again."""
    delay = 2
    while True:
        await asyncio.sleep(delay)
        delay = 2
        if outbox.replies or sending.locked() or outbox.sent_at is not None:
            continue
        try:
            port = await asyncio.to_thread(registered_port)
            if not port:
                continue
            delay = 12
            probe = argparse.Namespace(usb=port, wifi=None)
            async with authenticated_link(probe, key) as (_, _, _, state):
                if (
                    not isinstance(state, dict)
                    or state.get("ack") != "status"
                    or state.get("ok") is not True
                    or state.get("board") != "fnk0104b"
                    or state.get("link_mode") != 0
                    or state.get("pending_pc") != -1
                    or state.get("waiting")
                    or state.get("updating")
                    or state.get("trust_screen")
                    or state.get("screen") in (1, 2, 3)
                ):
                    continue
        except (OSError, ValueError, InvalidTag):
            # A busy port or failed probe must never take down a working radio.
            continue
        if not outbox.replies and not sending.locked() and outbox.sent_at is None:
            raise UsbAttached


async def relay(args):
    key = KEY.read_bytes()
    async with authenticated_link(args, key) as (session, reader, send, status):
        if status.get("ack") != "status":
            raise ConnectionError("Unexpected handshake")
        if getattr(args, "usb", None):
            if status.get("board") != "fnk0104b" or status.get("ok") is not True:
                raise ConnectionError("Unexpected USB board")
            if getattr(args, "bind_usb", None):
                if port_id(args.usb) != args.usb_id or not args.usb_id:
                    raise ConnectionError("USB identity changed during enrollment")
                ENROLLMENT.write_text(args.usb_id, encoding="ascii")
                print("Paired Freenove verified for automatic USB.")
                return
        monitor = getattr(args, "release_monitor", None)
        if monitor:
            monitor.connected(status)
        transport = (
            "USB" if getattr(args, "usb", None) else "Wi-Fi" if args.wifi else "BLE"
        )
        print("Buddy authenticated via", transport, file=sys.stderr)
        if getattr(args, "update", None):
            with args.update.open("rb") as file:
                image = file.read(16 * 1024 * 1024 + 1)
            offer = firmware_offer(image, status)
            await install_firmware(
                image, offer, session, reader, send, status.get("ota_approval_s", 60)
            )
            return
        commands = controls(args)
        if getattr(args, "setup_wifi", False):
            if status.get("wifi") is False:
                raise RuntimeError("This Buddy build supports USB and BLE only")
            if not sys.stdin.isatty():
                raise RuntimeError("Use an interactive terminal for Wi-Fi setup")
            name = input("2.4 GHz SSID: ")
            password = getpass.getpass("Wi-Fi password: ")
            if not (
                1 <= len(name.encode()) <= 32 and 8 <= len(password.encode()) <= 63
            ):
                raise ValueError("Expected a 1–32 byte SSID and 8–63 byte password")
            commands.append({"cmd": "network", "ssid": name, "pass": password})
        for command in commands:
            await send(session.pack(json.dumps(command, ensure_ascii=False).encode()))
            response = json.loads(
                session.unpack(await asyncio.wait_for(reader.readline(), 8))
            )
            if response.get("ack") != command["cmd"] or response.get("ok") is not True:
                raise RuntimeError("Buddy rejected " + command.get("field", "network"))
            if (
                command.get("field") == "sleep"
                and command.get("value") is True
                and response.get("deep_sleep") is True
            ):
                # The radio goes offline before a follow-up status can arrive.
                print(json.dumps(response))
                return
            if command["cmd"] == "network":
                if status.get("auto_link") is True:
                    print(
                        "Network saved. Buddy will restart and try Bluetooth before Wi-Fi."
                    )
                elif status.get("concurrent_radios") is False:
                    print(
                        "Restarting in Wi-Fi mode. Read the IP on Buddy and run "
                        "radio.py --wifi <device-ip>. To return, tap ORC, Pairing, Use BLE."
                    )
                else:
                    print(
                        "Network saved. Buddy is restarting. Use --ble --check to get its IP."
                    )
                return
        if commands:
            await send(session.pack(b'{"cmd":"status"}'))
            status = json.loads(
                session.unpack(await asyncio.wait_for(reader.readline(), 8))
            )
            if status.get("ack") != "status":
                raise ConnectionError("Expected status")
        if args.check or commands:
            print(json.dumps(status))
            return
        cmd = args.bridge or [
            "bun",
            str(Path(__file__).resolve().parent / "bridge" / "cli.ts"),
        ]
        proc = await asyncio.create_subprocess_exec(
            *cmd,
            "--stdio",
            *(["--project", args.project] if args.project else []),
            stdout=asyncio.subprocess.PIPE,
            stdin=asyncio.subprocess.PIPE,
            limit=90000,
            creationflags=0x08000000 if os.name == "nt" else 0,
        )

        check = None

        async def upstream():
            nonlocal check
            while line := await asyncio.wait_for(reader.readline(), 35):
                data = session.unpack(line)
                message = json.loads(data)
                if message.get("ack") == "link_mode" and getattr(
                    args, "auto_usb", False
                ):
                    raise LinkRequested(message.get("mode"))
                if message.get("ack") == "progress":
                    outbox.progress(message.get("bytes"))
                    continue
                if message.get("ack") == "status":
                    continue
                if message.get("ack") == "snapshot":
                    if (
                        monitor
                        and message.get("auto_update") is True
                        and message.get("ok") is True
                        and not message.get("standby")
                        and outbox.sent_at is not None
                        and not outbox.replies
                        and not sending.locked()
                    ):
                        check = monitor.poll(status, check)
                        if check is not None and check.done():
                            candidate = check.result()
                            check = None
                            if candidate:
                                raise UpdateReady(*candidate)
                    if (
                        getattr(args, "observe", None)
                        and outbox.sent_at is not None
                        and message.get("ok") is True
                        and not message.get("standby")
                    ):
                        args.observe(
                            "ack",
                            observed_link(args),
                            round((time.monotonic() - outbox.sent_at) * 1000),
                        )
                    outbox.acknowledged()
                    print("Buddy received live snapshot", file=sys.stderr)
                proc.stdin.write(data + b"\n")
                await proc.stdin.drain()
            raise ConnectionError("Device disconnected")

        outbox = Outbox()
        sending = asyncio.Lock()
        silent = 0

        async def writer():
            while True:
                # Allocate the authenticated sequence number only after scheduling.
                line = await outbox.get()
                async with sending:
                    for part in frame_parts(line, status.get("ble_chunk")):
                        await asyncio.wait_for(send(session.pack(part)), 18)

        async def heartbeat():
            nonlocal silent
            while True:
                await asyncio.sleep(10)
                async with sending:
                    if outbox.deadline is None and silent < 30:
                        silent += 1
                        await asyncio.wait_for(
                            send(session.pack(b'{"cmd":"status"}')), 18
                        )

        async def downstream():
            nonlocal silent
            while line := await proc.stdout.readline():
                silent = 0
                if line.startswith(b"{"):
                    outbox.put(line.strip())
            raise RuntimeError("Bridge exited")

        tasks = [
            asyncio.create_task(f()) for f in (upstream, downstream, writer, heartbeat)
        ]
        if (
            getattr(args, "auto_usb", False)
            and not args.usb
            and status.get("link_mode") == 0
        ):
            tasks.append(asyncio.create_task(watch_usb(key, outbox, sending)))
        try:
            await asyncio.gather(*tasks)
        except UpdateReady as ready:
            image, offer = ready.args
        finally:
            if check is not None:
                check.cancel()
                await asyncio.gather(check, return_exceptions=True)
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            if proc.returncode is None:
                proc.stdin.close()
                try:
                    await asyncio.wait_for(proc.wait(), 2)
                except TimeoutError:
                    proc.terminate()
                    await proc.wait()
        monitor.begin(status, image, offer)
        await install_firmware(image, offer, session, reader, send)
        return True


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--pair", metavar="PORT")
    mode.add_argument(
        "--bind-usb", metavar="PORT", help="Verify a paired Freenove for automatic USB"
    )
    mode.add_argument("--ble", action="store_true")
    mode.add_argument(
        "--pair-ble",
        action="store_true",
        help="Trust this computer using the Buddy display",
    )
    parser.add_argument("--name", help="Computer name displayed during pairing")
    parser.add_argument(
        "--replace",
        action="store_true",
        help="Replace this computer's previous Buddy key",
    )
    mode.add_argument("--wifi", metavar="DEVICE_IP")
    parser.add_argument(
        "--fallback-wifi",
        type=ipaddress.IPv4Address,
        metavar="DEVICE_IP",
        help="Alternate BLE and Wi-Fi on live bridge disconnects, starting with BLE",
    )
    parser.add_argument(
        "--update",
        type=Path,
        metavar="FIRMWARE.BIN",
        help="Install a matching production image over a paired connection",
    )
    parser.add_argument("--setup-wifi", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--volume", type=int, metavar="0..100", choices=range(101))
    parser.add_argument(
        "--brightness", type=int, metavar="1..100", choices=range(1, 101)
    )
    parser.add_argument("--theme", choices=("follow", "charcoal", "black", "light"))
    parser.add_argument("--orientation", choices=("portrait", "landscape"))
    parser.add_argument("--mute", action=argparse.BooleanOptionalAction)
    parser.add_argument("--sleep", action=argparse.BooleanOptionalAction)
    parser.add_argument("--chime", action="store_true", default=None)
    parser.add_argument("--project")
    parser.add_argument(
        "--bridge",
        nargs=argparse.REMAINDER,
        help="Command to launch the bridge, before --stdio",
    )
    args = parser.parse_args()
    if args.bind_usb:
        if any(
            v
            for k, v in vars(args).items()
            if k != "bind_usb" and v is not None and v is not False
        ):
            parser.error("Run --bind-usb on its own")
        args.usb = args.bind_usb
        args.usb_id = port_id(args.usb)
        if not args.usb_id:
            parser.error("Expected a Freenove native USB port with a serial number")
        args.check = True
    if args.update and (
        not (args.ble or args.wifi)
        or args.check
        or args.setup_wifi
        or args.fallback_wifi
        or args.bridge
        or args.project
        or controls(args)
    ):
        parser.error("Use --update only with --ble or --wifi and no other operations")
    if args.fallback_wifi and (
        not args.ble or args.check or args.setup_wifi or controls(args)
    ):
        parser.error("--fallback-wifi requires a live --ble bridge without controls")
    if args.pair_ble:
        if (
            args.setup_wifi
            or args.check
            or args.bridge
            or args.project
            or controls(args)
        ):
            parser.error("Run --pair-ble separately from other commands")
        try:
            await pair_ble(args)
        except (ConnectionError, TimeoutError, ValueError, PermissionError) as exc:
            parser.error(str(exc) or "Pairing timed out. Open Add PC and try again.")
        return
    if args.replace or args.name:
        parser.error("--replace and --name require --pair-ble")
    if args.setup_wifi and args.wifi:
        parser.error("Wi-Fi provisioning requires --pair or --ble")
    if controls(args) and (args.pair or args.setup_wifi or args.bridge):
        parser.error("Run controls separately from pairing, setup and bridging")
    if args.pair:
        pair(args.pair, args.setup_wifi)
        return
    if args.setup_wifi and args.bridge:
        parser.error("Run setup separately from the bridge")
    if not KEY.is_file():
        parser.error("Pair first using --pair-ble or --pair PORT")
    if args.update:
        try:
            await relay(args)
        except (ValueError, RuntimeError, OSError, TimeoutError) as exc:
            parser.error(str(exc) or "Update timed out. Check Buddy before retrying.")
        return
    if args.setup_wifi or controls(args):
        await relay(args)
        return
    await maintain_link(args)


def observed_link(args):
    return "USB" if getattr(args, "usb", None) else args.wifi


async def maintain_link(args):
    args.unpaired = set()
    if not args.check:
        args.release_monitor = ReleaseMonitor()
    automatic = getattr(args, "auto_usb", False)
    try_usb = automatic
    if automatic:
        args.usb = None
    while True:
        try:
            if automatic:
                args.usb = await asyncio.to_thread(registered_port) if try_usb else None
                if args.usb:
                    args.wifi = None
            if getattr(args, "observe", None):
                args.observe("connecting", observed_link(args))
            if await relay(args):
                await asyncio.sleep(5)
                continue
            return
        except Exception as error:
            if getattr(args, "observe", None):
                args.observe(
                    "retrying", observed_link(args), error=type(error).__name__
                )
            if args.check:
                raise
            if automatic and isinstance(error, LinkRequested):
                args.wifi = args.fallback_wifi if error.mode == 3 else None
                try_usb = error.mode in (0, 1)
                await asyncio.sleep(1)
                continue
            if automatic and isinstance(error, UsbAttached):
                try_usb = True
                args.wifi = None
                continue
            if automatic and args.usb:
                try_usb = False
                args.usb = None
                args.wifi = None
                continue
            if args.fallback_wifi:
                args.wifi = None if args.wifi else str(args.fallback_wifi)
            try_usb = automatic and not args.wifi
            transport = "Wi-Fi" if args.wifi else "BLE"
            absent = isinstance(error, BuddyAbsent) and not args.fallback_wifi
            pause = getattr(args, "absent_pause", 4) if absent else 4
            print(
                f"Link lost ({type(error).__name__}). Trying {transport} in {pause} seconds.",
                file=sys.stderr,
            )
            await asyncio.sleep(pause)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
