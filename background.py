"""Windowless Windows worker. Task Scheduler owns process recovery."""

import argparse
import asyncio
import ipaddress
import json
import os
import time
from pathlib import Path

from radio import KEY, maintain_link

STATUS = KEY.with_name("buddy-status.json")


def record(event, wifi, elapsed=None):
    state = {
        "pid": os.getpid(),
        "time": time.time(),
        "link": "Wi-Fi" if wifi else "BLE",
        "event": event,
        "ms": elapsed,
    }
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
    cli = Path(__file__).resolve().parent / "bridge" / "cli.ts"
    args.bridge = [args.bun, "--no-env-file", str(cli)]
    asyncio.run(maintain_link(args))


if __name__ == "__main__":
    main()
