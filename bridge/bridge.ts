import { createHash } from "node:crypto";
import { hostname } from "node:os";
import { type BuddyApi, chatAnswerFromChoice, subscribeEvents, watchChatThread } from "./orc.js";
import {
  BUDDY_KEEPALIVE_MS,
  BUDDY_LINK_TIMEOUT_MS,
  BUDDY_MAX_LINE_BYTES,
  type BuddyAck,
  BuddyAckSchema,
  BuddyCommandSchema,
  type BuddySnapshot,
  encodeLine,
} from "./protocol.js";
import { type ChatPendingRequest, composeSnapshot, snapshotBodyEqual } from "./snapshot.js";
import type { HumanRequest } from "./types.js";

/** A duplex line channel: serial port, terminal simulator, or a test fake. */
export type BuddyTransport = {
  readonly label: string;
  send(line: string): void | Promise<void>;
  onMessage(handler: (value: unknown) => void): void;
  onClose(handler: () => void): void;
  close(): void | Promise<void>;
};

export type BridgeOptions = {
  api: BuddyApi;
  transport: BuddyTransport;
  /** Restrict sessions, notifications and requests to one project. */
  projectId?: string | null;
  keepaliveMs?: number;
  debounceMs?: number;
  log?: (message: string) => void;
};

export type BridgeHandle = {
  stop(): Promise<void>;
  snapshot(): BuddySnapshot | null;
  /** Resolves when the bridge stops (transport closed, or stop() called). */
  done: Promise<void>;
};

const RELEVANT_RESOURCES = new Set([
  "sessions",
  "session-activity",
  "notifications",
  "human-requests",
  "usage",
]);

const CELEBRATE_MS = 5000;

export async function runBridge(options: BridgeOptions): Promise<BridgeHandle> {
  const { api, transport } = options;
  const log = options.log ?? (() => {});
  const keepaliveMs = options.keepaliveMs ?? BUDDY_KEEPALIVE_MS;
  const debounceMs = options.debounceMs ?? 300;
  const projectId = options.projectId ?? null;
  const controller = new AbortController();
  const startedAt = Date.now();
  let resolveDone!: () => void;
  const done = new Promise<void>((resolve) => {
    resolveDone = resolve;
  });

  let sessions: Awaited<ReturnType<BuddyApi["sessions"]>> = [];
  let history: typeof sessions = [];
  let notifications: Awaited<ReturnType<BuddyApi["notifications"]>> = {
    notifications: [],
    unread: 0,
    has_more: false,
    snoozed: [],
  };
  let humanRequests: HumanRequest[] = [];
  let projects: { id: string; name: string }[] = [];
  let tokensToday: number | null = null;
  const computer =
    hostname()
      .split(".")[0]
      ?.replace(/[^a-zA-Z0-9 _.-]/g, "")
      .trim()
      .slice(0, 24) || "Computer";
  let limits: NonNullable<BuddySnapshot["limits"]> = [];
  let quotaDue = 0;
  let theme: BuddySnapshot["theme"];
  let themeDue = 0;
  const chatPending = new Map<string, ChatPendingRequest[]>();
  const mirrored = new Set<string>();
  const watchers = new Map<string, AbortController>();
  const seenDone = new Set<string>();
  let celebrateUntil = 0;
  let last: BuddySnapshot | null = null;
  let refreshTimer: ReturnType<typeof setTimeout> | null = null;
  let refreshing = false;
  let pendingRefresh = false;
  let stopped = false;
  let sentAt = 0;

  const send = (value: unknown) => {
    if (!stopped) void transport.send(encodeLine(value));
  };
  const ack = (command: string, ok: boolean, error?: string, data?: unknown, seq?: number) =>
    send({
      ack: command,
      ...(seq !== undefined ? { seq } : {}),
      ok,
      ...(error ? { error: error.slice(0, 300) } : {}),
      ...(data !== undefined ? { data } : {}),
    } satisfies BuddyAck);

  function allChatPending(): ChatPendingRequest[] {
    return [...chatPending.values()].flat().filter((request) => {
      if (projectId && request.projectId !== projectId) return false;
      // A thread can contain both durable requests and live-only prompts.
      const key = createHash("sha256").update(request.requestId).digest("hex");
      return !mirrored.has(`${request.threadId}:${key}`);
    });
  }

  type Usage = Awaited<ReturnType<BuddyApi["sessionCache"]>>;
  const usage = new Map<string, { value: Usage; due: number; active: boolean }>();
  let loadingUsage = false;
  function addSessionUsage(snapshot: BuddySnapshot) {
    const rows = snapshot.activity ?? [];
    const visible = new Set(rows.map((r) => r.id));
    for (const id of usage.keys()) if (!visible.has(id)) usage.delete(id);
    const pending: { id: string; active: boolean }[] = [];
    for (const row of rows) {
      if (!row.id) continue;
      const saved = usage.get(row.id);
      if (saved?.value) Object.assign(row, saved.value);
      const active = row.state === "Working" || row.state === "Waiting";
      if (!saved || saved.due <= Date.now() || active !== saved.active)
        pending.push({ id: row.id, active });
    }
    if (loadingUsage || !pending.length) return;
    loadingUsage = true;
    // Read only scoped, visible sessions. Two concurrent reads keep transcript
    // indexing off the critical path for live approvals and keepalives.
    async function readUsage() {
      while (!stopped) {
        const job = pending.shift();
        if (!job) return;
        const value = await api.sessionCache(job.id).catch(() => null);
        usage.set(job.id, {
          value,
          active: job.active,
          due: Date.now() + (job.active || !value ? 10000 : 300000),
        });
      }
    }
    void Promise.all([readUsage(), readUsage()]).finally(() => {
      loadingUsage = false;
      if (!stopped) scheduleRefresh();
    });
  }

  function compose(): BuddySnapshot {
    return composeSnapshot({
      now: Date.now(),
      sessions: projectId
        ? sessions.filter((session) => session.project_id === projectId)
        : sessions,
      history: projectId ? history.filter((s) => s.project_id === projectId) : history,
      notifications: notifications.notifications,
      humanRequests: projectId
        ? humanRequests.filter((request) => request.input.project_id === projectId)
        : humanRequests,
      chatPending: allChatPending(),
      projects,
      unread: notifications.unread,
      tokensToday,
      computer,
      theme,
      limits,
      celebrateUntil,
    });
  }

  async function refresh(): Promise<void> {
    if (stopped) return;
    if (refreshing) {
      pendingRefresh = true;
      return;
    }
    refreshing = true;
    try {
      // Keep settings off the critical path. A temporary failure leaves the last
      // good value intact and an older server can still serve the dashboard.
      if (Date.now() >= themeDue) {
        themeDue = Date.now() + BUDDY_KEEPALIVE_MS;
        void api
          .theme()
          .then((next) => {
            if (stopped || theme === next) return;
            theme = next;
            scheduleRefresh();
          })
          .catch(() => {});
      }
      if (!projectId && api.quotas && Date.now() >= quotaDue) {
        quotaDue = Date.now() + 60000;
        void api
          .quotas()
          .catch(() => [])
          .then((rows) => {
            if (stopped) return;
            limits = rows;
            scheduleRefresh();
          });
      }
      const [sessionRows, notificationPage, requests, waiting, projectRows, tokens, recentRows] =
        await Promise.all([
          api.sessions(),
          api.notifications(projectId ? { project_id: projectId } : {}),
          api.humanRequests(),
          api.chatWaiting(),
          api.projects(),
          projectId ? null : api.tokensToday().catch(() => null),
          api.recentSessions(projectId).catch(() => []),
        ]);
      sessions = sessionRows.filter((s) => !s.hidden && !s.automatic);
      history = recentRows;
      notifications = notificationPage;
      humanRequests = requests;
      projects = projectRows;
      tokensToday = tokens;

      for (const notification of notificationPage.notifications) {
        if (
          notification.level === "done" &&
          notification.created_at > startedAt &&
          !seenDone.has(notification.id)
        ) {
          seenDone.add(notification.id);
          celebrateUntil = Date.now() + CELEBRATE_MS;
        }
      }

      // Prefer durable inbox records. Replaying the same request from chat
      // would duplicate it and could expose a snoozed or display-only action.
      mirrored.clear();
      for (const request of requests) {
        const origin = request.input.origin;
        if (origin.chat_thread_id && origin.native_request_key)
          mirrored.add(`${origin.chat_thread_id}:${origin.native_request_key}`);
      }
      syncWatchers(
        waiting
          .filter((entry) => !mirrored.has(`${entry.thread_id}:${entry.request_key}`))
          .map((entry) => entry.thread_id),
      );

      const snapshot = compose();
      addSessionUsage(snapshot);
      fitDeviceSnapshot(snapshot);
      if (!last || !snapshotBodyEqual(last, snapshot) || Date.now() - sentAt >= keepaliveMs - 100) {
        send(snapshot);
        sentAt = Date.now();
      }
      last = snapshot;
    } catch (error) {
      last = null;
      log(`refresh failed: ${error instanceof Error ? error.message : String(error)}`);
    } finally {
      refreshing = false;
      if (pendingRefresh && !stopped) {
        pendingRefresh = false;
        scheduleRefresh(0);
      }
    }
  }

  function scheduleRefresh(delay = debounceMs): void {
    if (stopped || refreshTimer) return;
    refreshTimer = setTimeout(() => {
      refreshTimer = null;
      void refresh();
    }, delay);
  }

  function syncWatchers(threadIds: string[]): void {
    const wanted = new Set(threadIds);
    for (const [threadId, watcher] of watchers) {
      if (!wanted.has(threadId)) {
        watcher.abort();
        watchers.delete(threadId);
        chatPending.delete(threadId);
      }
    }
    for (const threadId of wanted) {
      if (watchers.has(threadId)) continue;
      const watcher = new AbortController();
      watchers.set(threadId, watcher);
      watchChatThread(
        api,
        threadId,
        (pending) => {
          if (watcher.signal.aborted) return;
          chatPending.set(threadId, pending);
          scheduleRefresh();
        },
        () => {
          if (watcher.signal.aborted) return;
          watchers.delete(threadId);
          chatPending.delete(threadId);
          scheduleRefresh();
        },
        watcher.signal,
      );
    }
  }

  async function handleRespond(id: string, decision: "approve" | "deny"): Promise<void> {
    if (id.startsWith("chat:")) {
      const pending = allChatPending().find(
        (request) => `chat:${request.runId}:${request.requestId}` === id,
      );
      if (pending?.kind !== "approval") throw new Error("Approval is no longer pending.");
      await api.chatPermission(
        pending.runId,
        pending.requestId,
        decision === "approve" ? "approved" : "denied",
      );
      return;
    }
    const request = humanRequests.find((candidate) => candidate.id === id);
    if (request?.status !== "pending") throw new Error("Request is no longer pending.");
    if (request.input.kind !== "approval") throw new Error("Request is not an approval.");
    await api.respondHuman(
      id,
      { kind: "approval", approved: decision === "approve" },
      request.version,
    );
  }

  async function handleAnswer(id: string, choice: string): Promise<void> {
    if (id.startsWith("chat:")) {
      const pending = allChatPending().find(
        (request) => `chat:${request.runId}:${request.requestId}` === id,
      );
      if (pending?.kind !== "question" || !pending.answerable)
        throw new Error("Question cannot be answered from the device.");
      const answers = chatAnswerFromChoice(pending, choice);
      if (!answers) throw new Error("Question cannot be answered from the device.");
      await api.chatAnswer(pending.runId, pending.requestId, answers);
      return;
    }
    const request = humanRequests.find((candidate) => candidate.id === id);
    if (request?.status !== "pending") throw new Error("Request is no longer pending.");
    if (request.input.kind !== "question") throw new Error("Request is not a question.");
    if (request.input.choices.length && !request.input.choices.includes(choice))
      throw new Error("Choice is not one of the offered options.");
    await api.respondHuman(id, { kind: "question", answer: choice }, request.version);
  }

  const inFlight = new Set<string>();
  transport.onMessage((value) => {
    const ackParsed = BuddyAckSchema.safeParse(value);
    if (ackParsed.success) {
      if (/^[a-z_]{1,40}$/.test(ackParsed.data.ack))
        log(`device ack ${ackParsed.data.ack}: ${ackParsed.data.ok ? "ok" : "failed"}`);
      return;
    }
    const parsed = BuddyCommandSchema.safeParse(value);
    if (!parsed.success) {
      const cmd = (value as { cmd?: unknown } | null)?.cmd;
      if (typeof cmd === "string") ack(cmd.slice(0, 40), false, "Malformed command.");
      return;
    }
    const command = parsed.data;
    const result = (ok: boolean, error?: string) =>
      ack(command.cmd, ok, error, undefined, "seq" in command ? command.seq : undefined);
    const key = command.cmd === "ping" ? null : command.id;
    if (key && inFlight.has(key)) {
      result(false, "Request already in progress.");
      return;
    }
    if (key) inFlight.add(key);
    void (async () => {
      try {
        if (command.cmd !== "ping" && Date.now() - sentAt > BUDDY_LINK_TIMEOUT_MS)
          throw new Error("Link expired.");
        if (command.cmd === "read" && !last?.recent.some((item) => item.id === command.id))
          throw new Error("Notification unavailable.");
        if (command.cmd === "respond" || command.cmd === "answer") {
          const item = last?.needs_you.find((entry) => entry.id === command.id);
          if (
            !item?.actionable ||
            (command.version !== undefined && item.version !== command.version) ||
            (command.cmd === "respond"
              ? item.kind !== "approval"
              : item.kind !== "question" || !item.choices?.includes(command.choice))
          )
            throw new Error("Request unavailable.");
        }
        if (command.cmd === "respond") {
          await handleRespond(command.id, command.decision);
          result(true);
        } else if (command.cmd === "answer") {
          await handleAnswer(command.id, command.choice);
          result(true);
        } else if (command.cmd === "read") {
          await api.markRead(command.id);
          result(true);
        } else {
          ack("ping", true, undefined, { t: Math.floor(Date.now() / 1000) });
        }
        if (command.cmd !== "ping") scheduleRefresh();
      } catch {
        result(false, "Action failed. Check ORC.");
      } finally {
        if (key) inFlight.delete(key);
      }
    })();
  });

  transport.onClose(() => {
    log("transport closed");
    void stop();
  });

  subscribeEvents(
    api,
    (message) => {
      if (message.event === "ready") {
        scheduleRefresh(0);
        return;
      }
      if (message.event !== "change") return;
      try {
        const change = JSON.parse(message.data) as { resources?: string[] };
        if (change.resources?.some((resource) => RELEVANT_RESOURCES.has(resource)))
          scheduleRefresh();
      } catch {
        scheduleRefresh();
      }
    },
    controller.signal,
    (error) => log(`events stream: ${error instanceof Error ? error.message : String(error)}`),
  );

  const keepalive = setInterval(() => {
    void refresh();
  }, keepaliveMs);

  async function stop(): Promise<void> {
    if (stopped) return;
    stopped = true;
    controller.abort();
    for (const watcher of watchers.values()) watcher.abort();
    watchers.clear();
    if (refreshTimer) clearTimeout(refreshTimer);
    clearInterval(keepalive);
    await transport.close();
    resolveDone();
  }

  await refresh();
  log(`bridge up on ${transport.label} → ${api.baseUrl}`);
  return { stop, snapshot: () => last, done };
}

// The smallest profile parses in place with 1024 ArduinoJson slots.
// Keep complete requests and pinned work ahead of optional history.
function slots(value: unknown): number {
  if (!value || typeof value !== "object") return 0;
  let count = 0;
  for (const child of Object.values(value)) count += 1 + slots(child);
  return count;
}
export function fitDeviceSnapshot(snapshot: BuddySnapshot): void {
  const rows = snapshot.activity ?? [];
  const pinned = snapshot.sessions.working + snapshot.sessions.waiting;
  while (slots(snapshot) > 1024 || Buffer.byteLength(encodeLine(snapshot)) > BUDDY_MAX_LINE_BYTES) {
    if (rows.length > pinned) rows.pop();
    else if (snapshot.recent.length) snapshot.recent.pop();
    else if (snapshot.needs_you.length) snapshot.needs_you.pop();
    else if (rows.length) rows.pop();
    else throw new Error("Snapshot exceeds the device limits");
  }
  const visible = new Set(snapshot.needs_you.map((r) => r.id));
  for (const row of [...rows, ...snapshot.recent]) {
    if (row.request && !visible.has(row.request)) delete row.request;
  }
}
