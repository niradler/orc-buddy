"""Verify a local Buddy build and optionally inspect a connected board."""

import argparse
import hashlib
import json
import secrets
import time
from pathlib import Path


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def exchange(port, cmd, **fields):
    if cmd == "status":
        fields["probe"] = secrets.randbits(32)
    packet = json.dumps({"cmd": cmd, **fields}).encode() + b"\n"
    port.write(packet)
    until = time.monotonic() + 5
    retry = time.monotonic() + 1
    while time.monotonic() < until:
        if cmd == "status" and time.monotonic() >= retry:
            port.write(packet)
            retry = time.monotonic() + 1
        line = port.readline()
        if cmd == "panel" and line.strip() == b"LCD matches 300/300":
            return
        try:
            row = json.loads(line)
        except ValueError:
            continue
        if isinstance(row, dict) and row.get("ack") == cmd:
            if cmd == "status" and row.get("probe") != fields["probe"]:
                continue
            require(row.get("ok") is True, f"Board rejected {cmd}")
            return row
    raise RuntimeError(
        f"No valid {cmd} reply. Check port, firmware and other serial clients."
    )


def verify(port, both, bench):
    initial = exchange(port, "status")
    original = initial["width"]

    def rotate(width):
        row = exchange(port, "status")
        require(
            row["screen"] == row["trust_screen"] == 0
            and not row["waiting"]
            and not row["sleeping"],
            "Return to idle Home first",
        )
        exchange(
            port,
            "control",
            field="orientation",
            value="portrait" if width == 240 else "landscape",
        )

    try:
        for width in [original, 560 - original] if both else [original]:
            if width != original:
                rotate(width)
            row = exchange(port, "status")
            require(
                (width, row["height"]) in ((240, 320), (320, 240))
                and row["width"] == width,
                "Unexpected geometry",
            )
            require(row["uptime"] >= initial["uptime"], "Board restarted")
            print(
                {
                    k: row[k]
                    for k in ("width", "height", "uptime", "live", "link", "muted")
                }
            )
            if bench:
                exchange(port, "panel")
                print("LCD matches 300/300")
    finally:
        if both and exchange(port, "status")["width"] != original:
            rotate(original)
            require(
                exchange(port, "status")["width"] == original, "Layout not restored"
            )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port")
    parser.add_argument("--both", action="store_true")
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    if (args.both or args.bench) and not args.port:
        parser.error("--both and --bench require --port")
    data = Path(".pio/build/fnk0104b/firmware.bin").read_bytes()
    hooks = [b"compare_code", b"LCD matches", b"FRAME %u", b"tap\x00"]
    require(all((tag in data) == args.bench for tag in hooks), "Unexpected bench hooks")
    print("Local firmware SHA256", hashlib.sha256(data).hexdigest())
    if args.port:
        import serial

        port = serial.Serial(None, 115200, timeout=0.5, write_timeout=2)
        port.dtr = port.rts = False
        port.port = args.port
        with port:
            time.sleep(1)
            verify(port, args.both, args.bench)


if __name__ == "__main__":
    main()
