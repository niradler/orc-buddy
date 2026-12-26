"""Background worker. Task Scheduler or launchd owns process recovery."""

import argparse
import asyncio
import ipaddress
import json
import os
import stat
import sys
import time
from pathlib import Path

from radio import KEY, maintain_link

STATUS = KEY.with_name("buddy-status.json")


def trim_log():
    log = os.fstat(2)
    if stat.S_ISREG(log.st_mode) and log.st_size > 1_000_000:
        os.ftruncate(2, 0)


def record(event, wifi, elapsed=None, error=None):
    state = {
        "pid": os.getpid(),
        "time": time.time(),
        "link": "Wi-Fi" if wifi else "BLE",
        "event": event,
        "ms": elapsed,
    }
    if error:
        state["error"] = error
    try:
        tmp = STATUS.with_suffix(".tmp")
        tmp.write_text(json.dumps(state), encoding="utf8")
        tmp.replace(STATUS)
    except OSError:
        # A reader or antivirus may briefly lock the file on Windows.
        pass


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bun", required=True)
    parser.add_argument("--wifi", type=ipaddress.IPv4Address)
    parser.add_argument("--project")
    args = parser.parse_args()
    args.wifi = str(args.wifi) if args.wifi else None
    args.fallback_wifi = args.wifi
    args.check = False
    args.observe = record
    if sys.platform == "darwin":
        args.scan_seconds = 20
        args.absent_pause = 20

        def observe(*event, **detail):
            trim_log()
            record(*event, **detail)

        args.observe = observe
    cli = Path(__file__).resolve().parent / "bridge" / "cli.ts"
    args.bridge = [args.bun, "--no-env-file", str(cli)]
    asyncio.run(maintain_link(args))


if __name__ == "__main__":
    main()
