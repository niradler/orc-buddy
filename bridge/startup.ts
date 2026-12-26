import { execFileSync } from "node:child_process";
import { existsSync } from "node:fs";
import { isIPv4 } from "node:net";
import { dirname, join } from "node:path";
import type { Command } from "commander";
import { manageMac } from "./startup-macos";

type Options = { python?: string; wifi?: string; project?: string };

export function checkOptions(opts: Options) {
  if (opts.wifi !== undefined && !isIPv4(opts.wifi))
    throw new Error("Expected Buddy's IPv4 address");
  if (opts.project !== undefined && !/^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$/.test(opts.project))
    throw new Error("Expected an ORC project ID");
}

function manage(operation: string, opts: Options) {
  const mac = process.platform === "darwin";
  if (!mac && process.platform !== "win32")
    throw new Error("Automatic startup requires Windows or macOS");
  checkOptions(opts);
  const root = dirname(import.meta.dir);
  let worker = "";
  if (operation === "install") {
    const local = join(root, ".venv", ...(mac ? ["bin", "python"] : ["Scripts", "python.exe"]));
    const fallback = mac ? "python3" : "python.exe";
    const python = opts.python ?? (existsSync(local) ? local : fallback);
    const exe = execFileSync(
      python,
      [
        "-E",
        "-s",
        "-c",
        "import sys, radio; assert sys.version_info >= (3,11); assert radio.KEY.is_file(), 'Pair Buddy first'; print(sys.executable)",
      ],
      { cwd: root, windowsHide: true, encoding: "utf8", timeout: 15000 },
    ).trim();
    worker = mac ? exe : join(dirname(exe), "pythonw.exe");
    if (!existsSync(worker)) throw new Error("Install Windows Python with pythonw.exe");
  }
  if (mac) {
    manageMac(operation, {
      root,
      python: worker,
      bun: process.execPath,
      wifi: opts.wifi,
      project: opts.project,
    });
    return;
  }
  const shell = join(
    process.env.SystemRoot ?? "C:\\Windows",
    "System32",
    "WindowsPowerShell",
    "v1.0",
    "powershell.exe",
  );
  execFileSync(
    shell,
    ["-NoProfile", "-NonInteractive", "-File", join(root, "startup.ps1"), operation],
    {
      cwd: root,
      windowsHide: true,
      stdio: "inherit",
      timeout: 30000,
      env: {
        ...process.env,
        BUDDY_PYTHON: worker,
        BUDDY_BUN: process.execPath,
        BUDDY_WIFI: opts.wifi ?? "",
        BUDDY_PROJECT: opts.project ?? "",
      },
    },
  );
}

export function addStartupCommands(command: Command) {
  for (const operation of ["install", "status", "uninstall"]) {
    const child = command.command(operation).description(
      {
        install: "Start the Buddy bridge now and at sign-in",
        status: "Check startup and last board acknowledgment",
        uninstall: "Stop the bridge and disable sign-in startup",
      }[operation] ?? "",
    );
    if (operation === "install")
      child
        .option("--wifi <ip>", "Use Wi-Fi last with USB enrollment, first otherwise")
        .option("--python <path>", "Python executable with the radio dependencies");
    child.action((opts: Options) => {
      try {
        manage(operation, { ...opts, project: command.opts().project });
      } catch (error) {
        console.error(error instanceof Error ? error.message : String(error));
        process.exitCode = 1;
      }
    });
  }
}
