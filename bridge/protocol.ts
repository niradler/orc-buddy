import { z } from "zod";

/**
 * Wire contract between the ORC buddy bridge and a device (ESP32-S3 firmware).
 * One UTF-8 JSON object per line, terminated with "\n". docs/protocol.md is
 * the human-readable spec; the firmware (issue #514) implements the same shapes.
 * Bump the version on any breaking change.
 */
export const BUDDY_PROTOCOL_VERSION = 1;
/** Lines larger than this are dropped: ESP32 RAM is finite and snapshots are compact. */
export const BUDDY_MAX_LINE_BYTES = 64 * 1024;
/** Bridge re-sends the snapshot this often so the device can detect a dead link. */
export const BUDDY_KEEPALIVE_MS = 10_000;
/** Device goes to sleep after this long without a snapshot. */
export const BUDDY_LINK_TIMEOUT_MS = 30_000;

/** `sleep` is device-side (link loss); the bridge never sends it. */
export const BuddyMoodSchema = z.enum(["idle", "busy", "attention", "celebrate", "error"]);
export type BuddyMood = z.infer<typeof BuddyMoodSchema>;

export const BuddyNeedsYouSchema = z
  .object({
    /**
     * Human request id as-is; chat-run requests as `chat:<runId>:<requestId>`;
     * native terminal waits as `native:<sessionId>` (display-only).
     */
    id: z.string().min(1).max(300),
    version: z.number().int().positive().optional(),
    kind: z.enum(["approval", "question", "native"]),
    title: z.string().max(200),
    hint: z.string().max(300),
    project: z.string().max(80).nullable(),
    /** False when the device cannot answer it (free-text question, native prompt). */
    actionable: z.boolean(),
    choices: z.array(z.string().max(200)).max(20).optional(),
  })
  .strict();
export type BuddyNeedsYou = z.infer<typeof BuddyNeedsYouSchema>;

export const QuotaSchema = z
  .object({
    provider: z.string().min(1).max(32),
    brand: z.enum(["codex", "claude", "alibaba"]).optional(),
    window: z.string().max(32),
    used: z.number().min(0).max(100).nullable(),
    status: z.enum(["available", "signed_out", "unavailable"]).optional(),
    reset: z.number().int().nonnegative().nullable(),
  })
  .strict();
export type Quota = z.infer<typeof QuotaSchema>;

export const BuddySnapshotSchema = z
  .object({
    v: z.literal(BUDDY_PROTOCOL_VERSION),
    /** Unix seconds. */
    t: z.number().int().nonnegative(),
    mood: BuddyMoodSchema,
    theme: z.enum(["dark", "light"]).optional(),
    computer: z.string().min(1).max(24).optional(),
    limits: z.array(QuotaSchema).max(8).optional(),
    activity: z
      .array(
        z
          .object({
            id: z.string().min(1).max(128).optional(),
            at: z.number().int().nonnegative().optional(),
            model: z.string().max(64).optional(),
            request: z.string().max(300).optional(),
            name: z.string().max(72),
            agent: z.string().max(24),
            state: z.enum(["Waiting", "Working", "Idle", "Error"]),
            tokens: z.number().int().nonnegative().nullable(),
            cached: z.number().int().nonnegative().optional(),
            cold_after: z.number().int().positive().optional(),
            last_hit: z.boolean().optional(),
            cache_at: z.number().int().positive().optional(),
          })
          .strict(),
      )
      .optional(),
    latest: z.number().int().nonnegative().optional(),
    sessions: z
      .object({
        total: z.number().int().nonnegative(),
        working: z.number().int().nonnegative(),
        waiting: z.number().int().nonnegative(),
      })
      .strict(),
    needs_you: z.array(BuddyNeedsYouSchema).max(20),
    recent: z
      .array(
        z
          .object({
            id: z.string().min(1).max(300),
            line: z.string().max(160),
            unread: z.boolean(),
            request: z.string().min(1).max(300).optional(),
          })
          .strict(),
      )
      .max(50),
    unread: z.number().int().nonnegative(),
    tokens_today: z.number().int().nonnegative().nullable(),
  })
  .strict();
export type BuddySnapshot = z.infer<typeof BuddySnapshotSchema>;

/** Device → bridge. Every command expects a matching ack. */
const actionSeq = z.number().int().min(1).max(0xffffffff).optional();
export const BuddyCommandSchema = z.discriminatedUnion("cmd", [
  z
    .object({
      cmd: z.literal("respond"),
      seq: actionSeq,
      version: z.number().int().positive().optional(),
      id: z.string().min(1).max(300),
      decision: z.enum(["approve", "deny"]),
    })
    .strict(),
  z
    .object({
      cmd: z.literal("answer"),
      seq: actionSeq,
      version: z.number().int().positive().optional(),
      id: z.string().min(1).max(300),
      choice: z.string().min(1).max(2000),
    })
    .strict(),
  z.object({ cmd: z.literal("read"), seq: actionSeq, id: z.string().min(1).max(300) }).strict(),
  z.object({ cmd: z.literal("ping") }).strict(),
]);
export type BuddyCommand = z.infer<typeof BuddyCommandSchema>;

export const BuddyAckSchema = z
  .object({
    seq: actionSeq,
    ack: z.string().min(1).max(40),
    ok: z.boolean(),
    error: z.string().max(300).optional(),
    data: z.unknown().optional(),
  })
  .strict();
export type BuddyAck = z.infer<typeof BuddyAckSchema>;

export function encodeLine(value: unknown): string {
  return `${JSON.stringify(value)}\n`;
}

/**
 * Accumulates serial/TCP chunks into parsed JSON lines. Non-JSON lines are
 * skipped: the ESP32 boot ROM and firmware logs share the same UART.
 */
export class LineDecoder {
  private buffer = "";
  private dropping = false;

  push(chunk: string): unknown[] {
    if (this.dropping) {
      const end = chunk.indexOf("\n");
      if (end < 0) return [];
      this.dropping = false;
      chunk = chunk.slice(end + 1);
    }
    this.buffer += chunk;
    const out: unknown[] = [];
    let index = this.buffer.indexOf("\n");
    while (index !== -1) {
      const line = this.buffer.slice(0, index).trim();
      this.buffer = this.buffer.slice(index + 1);
      if (line && Buffer.byteLength(line, "utf8") <= BUDDY_MAX_LINE_BYTES) {
        try {
          out.push(JSON.parse(line));
        } catch {
          // Boot noise or a partial write; not a protocol line.
        }
      }
      index = this.buffer.indexOf("\n");
    }
    if (Buffer.byteLength(this.buffer, "utf8") > BUDDY_MAX_LINE_BYTES) {
      this.buffer = "";
      this.dropping = true;
    }
    return out;
  }
}
