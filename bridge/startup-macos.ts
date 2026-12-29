import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readFileSync, rmSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path/posix";
import { z } from "zod";

const label = "com.niradler.orc-buddy";

export type Worker = {
  root: string;
  python: string;
  bun: string;
  wifi?: string | undefined;
  project?: string | undefined;
};

const statusSchema = z.object({
  pid: z.number().int().positive(),
  time: z.number(),
  link: z.string(),
  event: z.string(),
  ms: z.number().nullable(),
  error: z.string().optional(),
});

export type BoardStatus = z.infer<typeof statusSchema>;

export function launchAgent(worker: Worker, home: string) {
  const log = join(home, ".orc", "logs", "buddy.log");
  return {
    Label: label,
    ProgramArguments: [
      join(home, ".orc", "ORC Buddy.app", "Contents", "MacOS", "orc-buddy"),
      worker.python,
      "-E",
      "-s",
      join(worker.root, "background.py"),
      "--bun",
      worker.bun,
      ...(worker.wifi ? ["--wifi", worker.wifi] : []),
      ...(worker.project ? ["--project", worker.project] : []),
    ],
    RunAtLoad: true,
    KeepAlive: true,
    ThrottleInterval: 60,
    ProcessType: "Background",
    Umask: 0o077,
    StandardOutPath: log,
    StandardErrorPath: log,
  };
}

export function describeStatus(state: BoardStatus, now: number): string {
  const age = Math.floor(now - state.time);
  if (state.event === "ack" && age >= 0 && age < 30)
    return `Online over ${state.link}. Board acknowledged a feed ${age} seconds ago (${state.ms} ms).`;
  switch (state.error) {
    case "BuddyAbsent":
      return "No Buddy in range. The bridge keeps looking and connects when one appears.";
    case "BuddyUnpaired":
      return "A Buddy is nearby but does not trust this computer. Pair it, or turn on the paired one.";
    case "BleakBluetoothNotAvailableError":
      return "Bluetooth is off or not allowed. Allow ORC Buddy in System Settings, Privacy & Security, Bluetooth.";
    default:
      return `Last event = ${state.event} on ${state.link}, ${age} seconds ago${state.error ? ` (${state.error})` : ""}.\nWaiting for a fresh board acknowledgment.`;
  }
}

export function manageMac(operation: string, worker: Worker) {
  const home = homedir();
  const domain = `gui/${process.getuid?.()}`;
  const service = `${domain}/${label}`;
  const agents = join(home, "Library", "LaunchAgents");
  const plist = join(agents, `${label}.plist`);
  const app = join(home, ".orc", "ORC Buddy.app");
  const loaded = () => spawnSync("/bin/launchctl", ["print", service], { encoding: "utf8" });

  if (operation === "status") {
    const job = loaded();
    if (job.status !== 0) {
      console.log(
        existsSync(plist)
          ? "Buddy startup is installed but not loaded. Run buddy install again."
          : "Buddy startup is not installed.",
      );
      return;
    }
    const pid = job.stdout.match(/^\tpid = (\d+)$/m)?.[1];
    console.log(`Startup enabled = true. Running = ${pid !== undefined}.`);
    if (!pid) {
      console.log(`Last exit code = ${job.stdout.match(/last exit code = (.+)/)?.[1]}.`);
      return;
    }
    const path = join(home, ".orc", "buddy-status.json");
    const state = existsSync(path)
      ? statusSchema.safeParse(JSON.parse(readFileSync(path, "utf8"))).data
      : undefined;
    const parent = state
      ? spawnSync("/bin/ps", ["-o", "ppid=", "-p", String(state.pid)], { encoding: "utf8" })
      : undefined;
    console.log(
      state && parent?.stdout.trim() === pid
        ? describeStatus(state, Date.now() / 1000)
        : "Waiting for the bridge to start. Check for macOS prompts about Bluetooth or access to this checkout's folder.",
    );
    return;
  }

  if (loaded().status === 0) {
    execFileSync("/bin/launchctl", ["bootout", service], { stdio: "pipe" });
    const deadline = Date.now() + 10000;
    while (loaded().status === 0) {
      if (Date.now() > deadline) throw new Error("The previous Buddy bridge did not stop.");
      Bun.sleepSync(200);
    }
  }
  if (operation === "uninstall") {
    rmSync(plist, { force: true });
    rmSync(app, { recursive: true, force: true });
    console.log("Buddy startup disabled. Pairing and settings preserved.");
    return;
  }

  mkdirSync(join(app, "Contents", "MacOS"), { recursive: true });
  mkdirSync(join(home, ".orc", "logs"), { recursive: true });
  mkdirSync(agents, { recursive: true });
  execFileSync("/bin/cp", [join(worker.root, "macos", "Info.plist"), join(app, "Contents")]);
  execFileSync("/usr/bin/clang", [
    "-O2",
    "-o",
    join(app, "Contents", "MacOS", "orc-buddy"),
    join(worker.root, "macos", "launcher.c"),
  ]);
  execFileSync("/usr/bin/codesign", ["--force", "--sign", "-", app], { stdio: "pipe" });
  execFileSync("/usr/bin/plutil", ["-convert", "xml1", "-o", plist, "-"], {
    input: JSON.stringify(launchAgent(worker, home)),
  });
  execFileSync("/bin/launchctl", ["enable", service]);
  execFileSync("/bin/launchctl", ["bootstrap", domain, plist]);
  console.log(
    "Buddy startup installed for this Mac user. macOS may ask ORC Buddy for Bluetooth and folder access. Both are required. Run buddy status to check the connection.",
  );
}
