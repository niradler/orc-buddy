import { Command } from "commander";
import { type BuddyTransport, runBridge } from "./bridge";
import { createBuddyApi } from "./orc";
import { BUDDY_PROTOCOL_VERSION, LineDecoder } from "./protocol";
import { addStartupCommands } from "./startup";
import { listSerialPorts, openSerialTransport } from "./transports/serial";
import { createSimulatorTransport } from "./transports/simulate";

type BuddyOpts = {
  device?: string;
  baud?: string;
  simulate?: boolean;
  url?: string;
  stdio?: boolean;
  project?: string;
  listPorts?: boolean;
};

export function stdioTransport(): BuddyTransport {
  const decoder = new LineDecoder();
  return {
    label: "stdio",
    send(line) {
      process.stdout.write(line);
    },
    onMessage(handler) {
      process.stdin.setEncoding("utf8");
      process.stdin.on("data", (chunk: string) => {
        for (const value of decoder.push(chunk)) handler(value);
      });
    },
    onClose(handler) {
      process.stdin.once("end", handler);
    },
    close() {
      process.stdin.pause();
    },
  };
}

export function buddyCommand(): Command {
  const command = new Command("orc-buddy").description(
    "Desktop buddy: live ORC activity on an ESP32 display (or a terminal simulator)",
  );

  command
    .option("--device <path>", "Serial device path (COM5, /dev/cu.usbmodem101, /dev/ttyUSB0, …)")
    .option("--baud <n>", "Serial baud rate", "115200")
    .option("--simulate", "Render the buddy in the terminal instead of a device")
    .option("--url <url>", "ORC API base URL (default: config)")
    .option("--stdio", "Exchange Buddy JSON lines with a local transport adapter")
    .option("--project <id>", "Only show this project's sessions and alerts")
    .option("--list-ports", "List serial ports and exit")
    .action(async (opts: BuddyOpts) => {
      if (opts.listPorts) {
        const ports = await listSerialPorts();

        if (!ports.length) console.log("No serial ports found.");
        for (const port of ports)
          console.log(`${port.path.padEnd(10)} ${port.manufacturer ?? ""}`.trimEnd());
        return;
      }
      if ([opts.device, opts.simulate, opts.stdio].filter(Boolean).length !== 1) {
        console.error(
          "Pick one of --device <path>, --stdio or --simulate. --list-ports shows yours.",
        );
        process.exitCode = 1;
        return;
      }
      const api = createBuddyApi({ baseUrl: opts.url, token: process.env.ORC_BUDDY_TOKEN });
      const health = await api.client.health.check();
      if (health.error) {
        console.error(`API unreachable at ${api.baseUrl} - is ORC running?`);
        process.exitCode = 1;
        return;
      }
      const transport = opts.stdio
        ? stdioTransport()
        : opts.simulate
          ? createSimulatorTransport()
          : await openSerialTransport(opts.device as string, Number(opts.baud ?? 115200));
      const bridge = await runBridge({
        api,
        transport,
        projectId: opts.project ?? null,
        log: (message) => console.error(`[buddy] ${message}`),
      });
      process.on("SIGINT", () => void bridge.stop());
      await bridge.done;
    });

  addStartupCommands(command);
  command.addHelpText(
    "after",
    `\nWire protocol v${BUDDY_PROTOCOL_VERSION}: https://github.com/niradler/orc-buddy\nQuick start without hardware: bun run buddy --simulate`,
  );

  return command;
}

if (import.meta.main) await buddyCommand().parseAsync(process.argv);
