import assert from "node:assert/strict";
import type { BuddyTransport } from "./bridge.js";
import { stdioTransport } from "./cli.js";
import { BuddyCommandSchema, BuddySnapshotSchema, encodeLine } from "./protocol.js";
import { openSerialTransport } from "./transports/serial.js";

const mode = process.argv[2];
if (!mode) throw Error("Use bun run demo COM3, --check or --stdio");
const pending = BuddySnapshotSchema.parse({
  v: 1,
  t: 0,
  mood: "attention",
  sessions: { total: 3, working: 1, waiting: 2 },
  unread: 0,
  tokens_today: 42100,
  recent: [],
  needs_you: [
    {
      id: "demo-tests",
      kind: "approval",
      project: "Demo",
      title: "Run tests",
      hint: "local /demo | Bash: bun test",
      actionable: true,
    },
    {
      id: "demo-theme",
      kind: "question",
      project: "Demo",
      title: "Theme",
      hint: "Pick a colour",
      actionable: true,
      choices: ["Ocean", "Mint"],
    },
  ],
});
const check = mode === "--check";
const transport: BuddyTransport =
  check || mode === "--stdio" ? stdioTransport() : await openSerialTransport(mode);
function publish() {
  pending.t = Math.floor(Date.now() / 1000);
  pending.sessions.waiting = pending.needs_you.length;
  if (!pending.needs_you.length) pending.mood = "celebrate";
  if (!check) void transport.send(encodeLine(pending));
}
function handle(value: unknown) {
  const result = BuddyCommandSchema.safeParse(value);
  if (!result.success || result.data.cmd === "ping") return false;
  const cmd = result.data;
  const index = pending.needs_you.findIndex((r) => r.id === cmd.id);
  const item = pending.needs_you[index];
  const ok =
    !!item &&
    ((cmd.cmd === "respond" && item.kind === "approval") ||
      (cmd.cmd === "answer" && item.kind === "question" && !!item.choices?.includes(cmd.choice)));
  if (!check) void transport.send(encodeLine({ ack: cmd.cmd, seq: cmd.seq, ok }));
  if (ok) {
    pending.needs_you.splice(index, 1);
    console.error(
      "Demo recorded",
      cmd.cmd === "respond" ? cmd.decision : cmd.cmd === "answer" ? cmd.choice : "",
    );
    publish();
  }
  return ok;
}
if (check) {
  const decision = { cmd: "respond", id: "demo-tests", decision: "deny" };
  assert(!handle({ cmd: "answer", id: "demo-theme", choice: "invalid" }));
  assert(handle(decision));
  assert(!handle(decision));
  assert(handle({ cmd: "answer", id: "demo-theme", choice: "Mint" }));
  assert.equal(pending.needs_you.length, 0);
} else {
  console.error("Offline demo. No commands run. Press Ctrl+C to stop.");
  transport.onMessage(handle);
  const timer = setInterval(publish, 4000);
  const stop = () => {
    clearInterval(timer);
    void transport.close();
  };
  transport.onClose(() => clearInterval(timer));
  process.once("SIGINT", stop);
  publish();
}
