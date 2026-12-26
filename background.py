"""Background worker. Task Scheduler or launchd owns process recovery."""

import argparse
import asyncio
import ipaddress
import json
import multiprocessing
import os
import stat
import sys
import threading
import time
from contextlib import contextmanager
from functools import partial
from pathlib import Path

from radio import KEY, maintain_link
from usb_link import ENROLLMENT

STATUS = KEY.with_name("buddy-status.json")


def trim_log():
    log = os.fstat(2)
    if stat.S_ISREG(log.st_mode) and log.st_size > 1_000_000:
        os.ftruncate(2, 0)


def record(event, wifi, elapsed=None, error=None):
    state = {
        "pid": os.getpid(),
        "time": time.time(),
        "link": "USB" if wifi == "USB" else "Wi-Fi" if wifi else "BLE",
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


@contextmanager
def guard_scan(pipe):
    # WinRT can block the entire event loop before Bleak's scan timer starts.
    pipe.send_bytes(b"scan")
    try:
        yield
    finally:
        pipe.send_bytes(b"done")
        # Never begin a connection if the supervisor decided to time us out.
        if pipe.recv_bytes() != b"continue":
            raise RuntimeError("Bluetooth scan supervisor disconnected")


def exit_with_supervisor():
    # Task Scheduler can stop just the launcher. The inherited handle identifies
    # this exact parent even if Windows reuses its PID during a restart.
    multiprocessing.parent_process().join()
    os._exit(1)


def run_worker(args, pipe):
    threading.Thread(target=exit_with_supervisor, daemon=True).start()
    args.scan_guard = partial(guard_scan, pipe)
    asyncio.run(maintain_link(args))


def supervise_once(args, *, worker=run_worker, timeout=45):
    """Return True only when discovery wedged and the worker has exited."""
    context = multiprocessing.get_context("spawn")
    parent, child = context.Pipe()
    process = context.Process(target=worker, args=(args, child))
    with parent, child:
        process.start()
        child.close()
        try:
            while True:
                if parent.recv_bytes() != b"scan":
                    raise RuntimeError("Unexpected Bluetooth scan request")
                if not parent.poll(timeout):
                    record("scan_timeout", None)
                    return True
                if parent.recv_bytes() != b"done":
                    raise RuntimeError("Unexpected Bluetooth scan state")
                parent.send_bytes(b"continue")
        except EOFError:
            process.join(5)
            if process.exitcode != 0:
                raise RuntimeError("Buddy worker exited unexpectedly")
            return False
        finally:
            if process.is_alive():
                process.terminate()
            process.join(5)
            if process.is_alive():
                raise RuntimeError("Buddy worker failed to stop")
            process.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bun", required=True)
    parser.add_argument("--wifi", type=ipaddress.IPv4Address)
    parser.add_argument("--project")
    args = parser.parse_args()
    args.wifi = str(args.wifi) if args.wifi else None
    args.fallback_wifi = args.wifi
    args.auto_usb = ENROLLMENT.is_file()
    if args.auto_usb:
        args.wifi = None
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
    if sys.platform == "win32":
        while supervise_once(args):
            # A blocked scanner must not starve the Wi-Fi fallback.
            args.wifi = args.fallback_wifi
            time.sleep(4)
    else:
        asyncio.run(maintain_link(args))


if __name__ == "__main__":
    main()
