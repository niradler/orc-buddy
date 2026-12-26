"""Authenticated USB transport for a specifically enrolled Freenove."""

import asyncio
import hashlib
import json
from contextlib import asynccontextmanager
from pathlib import Path

import serial
from serial.tools import list_ports

ENROLLMENT = Path.home() / ".orc" / "buddy-usb"


def fingerprint(port):
    if (port.vid, port.pid) != (0x303A, 0x1001) or not port.serial_number:
        return None
    return hashlib.sha256(port.serial_number.casefold().encode()).hexdigest()


def registered_port():
    try:
        target = ENROLLMENT.read_text(encoding="ascii").strip()
    except (OSError, UnicodeError):
        return None
    matches = [p.device for p in list_ports.comports() if fingerprint(p) == target]
    return matches[0] if len(matches) == 1 else None


def port_id(path):
    return next(
        (fingerprint(p) for p in list_ports.comports() if p.device == path), None
    )


async def write_frame(port, packet):
    # ESP32-S3 HWCDC discards bytes when its 4096-byte ISR queue fills.
    # Leave time for the display loop to drain it between bursts.
    for offset in range(0, len(packet), 512):
        if offset:
            await asyncio.sleep(0.025)
        chunk = packet[offset : offset + 512]
        if await asyncio.to_thread(port.write, chunk) != len(chunk):
            raise ConnectionError("Incomplete Buddy USB frame")


class UsbReader:
    def __init__(self, port):
        self.port = port
        self.pending = bytearray()

    async def readline(self):
        while True:
            end = self.pending.find(b"\n")
            if end > 90000:
                raise ConnectionError("Oversized Buddy USB frame")
            if end >= 0:
                line = bytes(self.pending[:end]).strip()
                self.pending = self.pending[end + 1 :]
                if line:
                    return line
            elif len(self.pending) > 90000:
                raise ConnectionError("Oversized Buddy USB frame")
            else:
                size = min(4096, self.port.in_waiting or 1)
                self.pending.extend(await asyncio.to_thread(self.port.read, size))


@asynccontextmanager
async def open_usb(path):
    port = serial.Serial(None, 115200, timeout=0.2, write_timeout=5)
    port.dtr = port.rts = False
    port.port = path
    with port:
        reader = UsbReader(port)

        async def send(packet):
            await write_frame(port, packet)

        await send(b'{"cmd":"usb_hello"}\n')
        async with asyncio.timeout(3):
            while True:
                try:
                    row = json.loads(await reader.readline())
                except ValueError:
                    continue
                if isinstance(row, dict) and row.get("ack") == "usb_hello":
                    if not isinstance(row.get("nonce"), str):
                        raise ConnectionError("Buddy declined USB")
                    challenge = row["nonce"].encode("ascii")
                    break
        yield challenge, reader, send
