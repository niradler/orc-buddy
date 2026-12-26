import { spawn } from "node:child_process";
import { createRequire } from "node:module";
import { StringDecoder } from "node:string_decoder";
import type { BuddyTransport } from "../bridge.js";
import { LineDecoder } from "../protocol.js";

export type SerialPortInfo = {
  path: string;
  manufacturer?: string;
  serialNumber?: string;
  vendorId?: string;
  productId?: string;
};

/** Native bindings load only when a real port is opened; simulate needs none. */
async function loadSerialPort() {
  try {
    return await import("serialport");
  } catch {
    throw new Error(
      "Serial support needs the serialport package. Run bun install in orc-buddy or use --simulate.",
    );
  }
}

export async function listSerialPorts(): Promise<SerialPortInfo[]> {
  const { SerialPort } = await loadSerialPort();
  return SerialPort.list();
}

export async function openSerialTransport(
  path: string,
  baudRate = 115200,
): Promise<BuddyTransport> {
  if (!Number.isSafeInteger(baudRate) || baudRate <= 0 || baudRate > 4000000)
    throw new Error("Invalid serial baud rate.");
  if (process.versions.bun) return openPortInNode(path, baudRate);
  const { SerialPort } = await loadSerialPort();
  const port = new SerialPort({ path, baudRate, autoOpen: false });
  await new Promise<void>((resolve, reject) => {
    port.open((error) => (error ? reject(error) : resolve()));
  });

  const decoder = new LineDecoder();
  const utf8 = new StringDecoder("utf8");
  const messageHandlers: ((value: unknown) => void)[] = [];
  const closeHandlers: (() => void)[] = [];
  let closed = false;

  port.on("data", (chunk: Buffer) => {
    for (const value of decoder.push(utf8.write(chunk))) {
      for (const handler of messageHandlers) handler(value);
    }
  });
  port.on("close", () => {
    if (closed) return;
    closed = true;
    for (const handler of closeHandlers) handler();
  });
  port.on("error", () => {
    // A disconnected USB adapter surfaces as close; nothing else to do here.
  });

  return {
    label: `serial ${path} @ ${baudRate}`,
    send(line) {
      if (closed) return;
      port.write(line);
    },
    onMessage(handler) {
      messageHandlers.push(handler);
    },
    onClose(handler) {
      closeHandlers.push(handler);
    },
    close() {
      if (closed) return;
      closed = true;
      return new Promise<void>((resolve) => port.close(() => resolve()));
    },
  };
}

// The binding can enumerate ports under Bun, but on Windows its overlapped reads
// and writes do not complete and on macOS opening a port crashes Bun.
// Keep Node responsible only for raw bytes.
const portWorker = `
const {SerialPort} = require(process.argv[1]);
const port = new SerialPort({path:process.argv[2],baudRate:Number(process.argv[3]),autoOpen:false});
port.on("error",()=>process.exit(2));
port.on("close",()=>process.exit(0));
port.open(error=>{
  if(error)process.exit(2);
  process.stdin.on("end",()=>port.close());
  port.pipe(process.stdout);
  process.stdin.pipe(port,{end:false});
  process.stderr.write("ready\\n");
});
`;

async function openPortInNode(path: string, baudRate: number): Promise<BuddyTransport> {
  const binding = createRequire(import.meta.url).resolve("serialport");
  const child = spawn("node", ["-e", portWorker, "--", binding, path, String(baudRate)], {
    windowsHide: true,
    stdio: "pipe",
    shell: false,
    env:
      process.platform === "win32"
        ? { SystemRoot: process.env.SystemRoot, Path: process.env.PATH }
        : { PATH: process.env.PATH },
  });
  const decoder = new LineDecoder();
  const utf8 = new StringDecoder("utf8");
  let message: ((value: unknown) => void) | undefined;
  let closed: (() => void) | undefined;
  const finished = new Promise<void>((resolve) =>
    child.once("close", () => {
      resolve();
      closed?.();
    }),
  );
  child.stdin.on("error", () => child.kill());
  child.stdout.on("data", (data: Buffer) => {
    for (const value of decoder.push(utf8.write(data))) message?.(value);
  });
  await new Promise<void>((resolve, reject) => {
    const failure = () => {
      clearTimeout(timeout);
      reject(
        new Error(
          "Could not open the serial port. Check Node.js, the port name and other serial monitors.",
        ),
      );
    };
    const timeout = setTimeout(() => {
      child.kill();
      failure();
    }, 8000);
    child.once("error", failure);
    child.once("close", failure);
    child.stderr.setEncoding("utf8");
    child.stderr.once("data", (data: string) => {
      if (data.trim() !== "ready") {
        child.kill();
        failure();
        return;
      }
      clearTimeout(timeout);
      child.off("close", failure);
      resolve();
    });
  });
  return {
    label: `serial ${path} @ ${baudRate}`,
    onMessage(handler) {
      message = handler;
    },
    onClose(handler) {
      closed = handler;
      if (child.exitCode !== null) handler();
    },
    send(line) {
      if (child.stdin.writable) child.stdin.write(line);
    },
    async close() {
      child.stdin.end();
      const timer = setTimeout(() => child.kill(), 2000);
      await finished;
      clearTimeout(timer);
    },
  };
}
