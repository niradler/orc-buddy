"""Exercise an idle bench build over USB with synthetic requests only."""

import argparse
import json
import time

import serial
from check import exchange, require


def exercise(port, board):
    def send(row, size=0):
        data = json.dumps(row, separators=(",", ":")).encode()
        require(not size or len(data) <= size, "Fixture too large")
        port.write(data.ljust(size) + b"\n")

    def expect(key, value):
        row = json.loads(port.readline())
        require(row.get(key) == value, f"Expected {key}={value}")
        return row

    def status():
        return exchange(port, "status")

    def tap(x, y, ms=100):
        send({"cmd": "tap", "x": x, "y": y, "ms": ms})

    initial = status()
    require(initial["board"] == board and "reviewed" in initial, "Wrong bench build")
    require(
        not any(
            initial[k]
            for k in ("live", "waiting", "sleeping", "screen", "trust_screen")
        ),
        "Requires idle offline Home",
    )
    require(
        not initial["wireless"]
        and not initial["audio"]
        and "battery_mv" not in initial,
        "Expected USB-only hardware",
    )
    for _ in range(5):
        for orientation in ["landscape", "portrait"]:
            exchange(port, "control", field="orientation", value=orientation)
            row = status()
            require(
                row["width"] == (320 if orientation == "landscape" else 240),
                "Rotation failed",
            )
            require(row["uptime"] >= initial["uptime"], "Restarted")
    for value in [False, True]:
        exchange(port, "control", field="inverted", value=value)
        require(status()["inverted"] == value, "Inversion failed")
    exchange(port, "control", field="inverted", value=initial["inverted"])
    print("Rotations and color controls passed")
    item = {
        "kind": "approval",
        "id": "bench",
        "version": 1,
        "title": "Run tests",
        "hint": "bun test",
        "project": "Demo",
        "actionable": True,
    }
    snapshot = {
        "v": 1,
        "t": 1,
        "mood": "attention",
        "sessions": {"total": 999, "working": 3, "waiting": 2},
        "tokens_today": 343500000,
        "unread": 123,
        "recent": [],
        "needs_you": [item],
    }
    full = dict(
        snapshot,
        recent=[{"id": str(i), "line": "x" * 160, "unread": True} for i in range(50)],
        needs_you=[
            dict(item, id=str(i), kind="question", choices=["a" * 100] * 20)
            for i in range(20)
        ],
    )
    send(full, 65536)
    require(expect("ack", "snapshot")["ok"], "Full frame rejected")
    send(snapshot, 65537)
    send({"cmd": "status"})
    require(expect("ack", "status")["live"], "Oversized frame accepted or link lost")
    print("64 KiB accepted, oversized frame discarded, status recovered")
    send(snapshot)
    expect("ack", "snapshot")
    tap(40, 285)
    require(status()["reviewed"], "Request not rendered")
    tap(50, 230)
    require(status()["screen"] == 3, "Missing confirmation")
    tap(160, 230, 100)
    send({"cmd": "status"})
    require(not expect("ack", "status")["waiting"], "Short press submitted")
    time.sleep(2.2)
    tap(160, 230, 1050)
    action = expect("cmd", "respond")
    require(
        action["decision"] == "deny"
        and action["id"] == "bench"
        and action["version"] == 1,
        "Wrong action",
    )
    send({"ack": "respond", "seq": 0, "ok": True})
    require(status()["waiting"], "Wrong sequence cleared pending state")
    send({"ack": "respond", "seq": action["seq"], "ok": True})
    require(not status()["waiting"], "Response not accepted")
    send(snapshot)
    expect("ack", "snapshot")
    time.sleep(2.2)
    tap(40, 285)
    require(not status()["reviewed"], "Submitted item unlocked")
    tap(40, 285)
    require(status()["screen"] == 0, "Expected Home")
    exchange(
        port,
        "control",
        field="orientation",
        value="portrait" if initial["width"] == 240 else "landscape",
    )
    print("Short press, hold, sequence check and duplicate protection passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--board", required=True)
    args = parser.parse_args()
    device = serial.Serial(None, 115200, timeout=3, write_timeout=12)
    device.dtr = device.rts = False
    device.port = args.port
    with device:
        time.sleep(1)
        exercise(device, args.board)
