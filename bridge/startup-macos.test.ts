import { expect, test } from "bun:test";
import { describeStatus, launchAgent } from "./startup-macos";

const worker = { root: "/src/orc buddy", python: "/venv/bin/python", bun: "/bin/bun" };

test("launch agent starts at sign-in, restarts and carries no credentials", () => {
  const agent = launchAgent({ ...worker, wifi: "192.0.2.12", project: "demo" }, "/Users/me");
  expect(agent.RunAtLoad && agent.KeepAlive).toBe(true);
  expect(agent.ProgramArguments).toEqual([
    "/Users/me/.orc/ORC Buddy.app/Contents/MacOS/orc-buddy",
    "/venv/bin/python",
    "-E",
    "-s",
    "/src/orc buddy/background.py",
    "--bun",
    "/bin/bun",
    "--wifi",
    "192.0.2.12",
    "--project",
    "demo",
  ]);
  expect(agent).not.toHaveProperty("EnvironmentVariables");
  expect(launchAgent(worker, "/Users/me").ProgramArguments).not.toContain("--wifi");
});

test("status separates online, absent and blocked Bluetooth", () => {
  const state = { pid: 1, time: 100, link: "BLE", event: "ack", ms: 64 };
  expect(describeStatus(state, 105)).toContain("Online over BLE");
  expect(describeStatus(state, 131)).toContain("Waiting for a fresh board acknowledgment");
  const retry = { ...state, event: "retrying", ms: null };
  expect(describeStatus({ ...retry, error: "BuddyAbsent" }, 105)).toContain("No Buddy in range");
  expect(describeStatus({ ...retry, error: "BuddyUnpaired" }, 105)).toContain("does not trust");
  expect(describeStatus({ ...retry, error: "BleakBluetoothNotAvailableError" }, 105)).toContain(
    "Privacy & Security",
  );
});
