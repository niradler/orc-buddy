import type { LiveSession, OrcNotification } from "@orcai/sdk";
import { z } from "zod";
import {
  BUDDY_PROTOCOL_VERSION,
  type BuddyMood,
  type BuddyNeedsYou,
  type BuddySnapshot,
  type Quota,
} from "./protocol.js";
import type { HumanRequest } from "./types.js";

/** A pending ORC chat-run request, normalized from the thread's live SSE replay. */
export type ChatPendingRequest = {
  runId: string;
  requestId: string;
  threadId: string;
  kind: "approval" | "question";
  title: string;
  /** Tool + command for approvals; the first question text for questions. */
  hint: string;
  projectId: string | null;
  /** Option labels of the first question, when it has options. */
  choices: string[];
  /** Question ids of a chat question; answering requires all of them. */
  questionIds?: string[];
  /** True when the device can answer: approval, or a single option-based question. */
  answerable: boolean;
};

export type SnapshotInput = {
  /** Unix milliseconds. */
  now: number;
  sessions: LiveSession[];
  history?: LiveSession[];
  notifications: OrcNotification[];
  humanRequests: HumanRequest[];
  chatPending: ChatPendingRequest[];
  projects: { id: string; name: string }[];
  unread: number;
  tokensToday: number | null;
  limits?: Quota[];
  computer?: string;
  theme?: BuddySnapshot["theme"];
  /** Celebrate mood holds until this timestamp (ms) after a fresh completion. */
  celebrateUntil?: number;
};

const truncate = (value: string, max: number): string =>
  value.length <= max ? value : `${value.slice(0, max - 1)}…`;

export function sessionWorking(session: LiveSession): boolean {
  return (
    session.status === "running" ||
    (session.working_children ?? 0) > 0 ||
    session.background_work === true
  );
}

export function sessionWaiting(session: LiveSession): boolean {
  return (
    session.waiting_for_human === true ||
    !!session.waiting_for ||
    (session.waiting_children ?? 0) > 0
  );
}

function projectName(projects: { id: string; name: string }[], id: string | null): string | null {
  if (!id) return null;
  return truncate(projects.find((project) => project.id === id)?.name ?? id, 80);
}

// Codex sends execution metadata alongside the command. Keep new permission
// scopes display-only, and only offer the one-time decision for a matching item.
const codexCommand = z
  .strictObject({
    kind: z.literal("command"),
    command: z.string().min(1),
    cwd: z.string().min(1),
    itemId: z.string().min(1),
    threadId: z.string().optional(),
    turnId: z.string().optional(),
    startedAtMs: z.number().nullish(),
    environmentId: z.string().nullish(),
    reason: z.string().nullish(),
    commandActions: z.array(z.unknown()).optional(),
    proposedExecpolicyAmendment: z.array(z.string()).nullish(),
    availableDecisions: z.array(z.unknown()).refine((values) => values.includes("accept")),
    item: z.strictObject({
      type: z.literal("commandExecution"),
      source: z.literal("agent"),
      id: z.string(),
      command: z.string(),
      cwd: z.string(),
      pluginId: z.null().optional(),
      scriptPath: z.null().optional(),
      processId: z.string().nullish(),
      status: z.literal("inProgress").optional(),
      commandActions: z.array(z.unknown()).optional(),
      aggregatedOutput: z.null().optional(),
      exitCode: z.null().optional(),
      durationMs: z.null().optional(),
      startedAtMs: z.number().nullish(),
      completedAtMs: z.null().optional(),
    }),
  })
  .refine((v) => v.item.id === v.itemId && v.item.command === v.command && v.item.cwd === v.cwd);

function humanRequestItems(
  requests: HumanRequest[],
  projects: { id: string; name: string }[],
): BuddyNeedsYou[] {
  const items: BuddyNeedsYou[] = [];
  for (const request of requests) {
    if (request.status !== "pending" || (request.snooze_until && request.snooze_until > Date.now()))
      continue;
    const { input } = request;
    const project = projectName(projects, input.project_id);
    if (input.kind === "approval") {
      const action = input.action;
      const command = action?.input.command;
      const supported =
        action &&
        typeof command === "string" &&
        command.length > 0 &&
        (Object.keys(action.input).length === 1 ||
          (input.origin.backend === "codex" &&
            action.tool === "command" &&
            action.input.cwd === action.cwd &&
            codexCommand.safeParse(action.input).success));
      const hint = supported
        ? `${action.host} ${action.cwd} | ${action.tool}: ${command}`
        : "Open ORC for full action details";
      items.push({
        id: request.id,
        version: request.version,
        kind: "approval",
        title: truncate(input.title ?? "Approval needed", 200),
        hint: truncate(hint, 300),
        project,
        actionable: !!supported && hint.length <= 300 && (input.title?.length ?? 0) <= 200,
      });
    } else if (input.kind === "question") {
      items.push({
        id: request.id,
        version: request.version,
        kind: "question",
        title: truncate(input.title ?? "Question", 200),
        hint: truncate(input.prompt, 300),
        project,
        actionable:
          !input.multi_select &&
          input.choices.length > 0 &&
          input.choices.length <= 20 &&
          input.choices.every((c) => c.length <= 200) &&
          input.prompt.length <= 300,
        ...(input.choices.length
          ? { choices: input.choices.slice(0, 20).map((choice) => truncate(choice, 200)) }
          : {}),
      });
    }
    // Command requests run from the web review card only; they stay in the inbox.
  }
  return items;
}

function chatItems(
  pending: ChatPendingRequest[],
  projects: { id: string; name: string }[],
): BuddyNeedsYou[] {
  return pending.map((request) => ({
    id: `chat:${request.runId}:${request.requestId}`,
    kind: request.kind === "approval" ? ("approval" as const) : ("question" as const),
    title: truncate(request.title, 200),
    hint: truncate(request.hint, 300),
    project: projectName(projects, request.projectId),
    actionable:
      request.answerable &&
      request.hint.length <= 300 &&
      request.title.length <= 200 &&
      request.choices.length <= 20 &&
      request.choices.every((c) => c.length <= 200),
    ...(request.choices.length
      ? { choices: request.choices.slice(0, 20).map((choice) => truncate(choice, 200)) }
      : {}),
  }));
}

/** Native terminal waits the device cannot answer: shown so the mood stays honest. */
function nativeItems(
  sessions: LiveSession[],
  requests: HumanRequest[],
  pending: ChatPendingRequest[],
  projects: { id: string; name: string }[],
): BuddyNeedsYou[] {
  const covered = new Set<string>();
  for (const request of requests) {
    if (request.status === "pending") {
      covered.add(request.input.origin.session_id);
      if (request.input.origin.chat_thread_id) covered.add(request.input.origin.chat_thread_id);
    }
  }
  for (const request of pending) covered.add(request.threadId);
  const items: BuddyNeedsYou[] = [];
  for (const session of sessions) {
    if (
      !sessionWaiting(session) ||
      covered.has(session.id) ||
      (session.session_id && covered.has(session.session_id)) ||
      (session.chat_thread_id && covered.has(session.chat_thread_id))
    )
      continue;
    const reason = session.waiting_for?.reason;
    items.push({
      id: `native:${session.id}`,
      kind: "native",
      title: truncate(session.name ?? session.agent, 200),
      hint: truncate(
        reason === "permission"
          ? `Waiting on ${session.waiting_for?.tool ?? "a permission"} — answer in the terminal`
          : "Waiting for you — answer in the terminal",
        300,
      ),
      project: projectName(projects, session.project_id),
      actionable: false,
    });
  }
  return items;
}

export function composeSnapshot(input: SnapshotInput): BuddySnapshot {
  const { now, sessions, notifications, humanRequests, chatPending, projects } = input;
  const needsYou = [
    ...humanRequestItems(humanRequests, projects),
    ...chatItems(chatPending, projects),
    ...nativeItems(sessions, humanRequests, chatPending, projects),
  ];
  // Actionable first, then the rest; the device shows the head of the list.
  needsYou.sort((a, b) => Number(b.actionable) - Number(a.actionable));

  const visibleRequests = needsYou.slice(0, 20);
  const live = new Set(sessions.map((s) => s.id));
  const byId = new Map(
    (input.history ?? []).filter((s) => !s.hidden && !s.automatic).map((s) => [s.id, s]),
  );
  for (const s of sessions) byId.set(s.id, s);
  const requestFor = (s: LiveSession) =>
    visibleRequests.find((r) => {
      if (r.id === `native:${s.id}`) return true;
      const origin = humanRequests.find((h) => h.id === r.id)?.input.origin;
      if (origin)
        return (
          origin.session_id === s.id ||
          (!!s.session_id && origin.session_id === s.session_id) ||
          (!!s.chat_thread_id && origin.chat_thread_id === s.chat_thread_id)
        );
      return (
        !!s.chat_thread_id &&
        chatPending.some(
          (c) => c.threadId === s.chat_thread_id && r.id === `chat:${c.runId}:${c.requestId}`,
        )
      );
    })?.id;
  const ranked = [...byId.values()]
    .map((s) => {
      const request = requestFor(s);
      const state =
        request || (live.has(s.id) && sessionWaiting(s))
          ? ("Waiting" as const)
          : live.has(s.id) && sessionWorking(s)
            ? ("Working" as const)
            : s.status === "error"
              ? ("Error" as const)
              : ("Idle" as const);
      const stamp = Date.parse(s.last_activity_at ?? s.created_at);
      return {
        id: s.id,
        at: Number.isFinite(stamp) ? Math.max(0, Math.floor(stamp / 1000)) : 0,
        name: (s.name || s.task?.title || s.agent).slice(0, 72),
        agent: s.agent.slice(0, 24),
        ...(s.model ? { model: s.model.slice(0, 64) } : {}),
        ...(request ? { request } : {}),
        state,
        tokens: s.tokens_used ?? null,
      };
    })
    .sort((a, b) => b.at - a.at);
  // Pin current work even if it started before all fifteen recent sessions.
  const priority = { Waiting: 0, Working: 1, Error: 2, Idle: 2 };
  const activity = ranked
    .filter((row, i) => i < 15 || priority[row.state] < 2)
    .sort((a, b) => priority[a.state] - priority[b.state]);
  const working = activity.filter((r) => r.state === "Working").length;
  const waiting = activity.filter((r) => r.state === "Waiting").length;

  let mood: BuddyMood = "idle";
  if (needsYou.length > 0) mood = "attention";
  else if (working > 0) mood = "busy";
  else if (sessions.some((session) => session.status === "error")) mood = "error";
  else if ((input.celebrateUntil ?? 0) > now) mood = "celebrate";

  const isUnread = (n: OrcNotification) => n.read_at === null && n.dismissed_at === null;
  const recent = [...notifications]
    .sort((a, b) => Number(isUnread(b)) - Number(isUnread(a)) || b.created_at - a.created_at)
    .slice(0, Math.min(50, Math.max(6, input.unread)))
    .map((notification) => {
      const at = new Date(notification.created_at);
      const hh = String(at.getHours()).padStart(2, "0");
      const mm = String(at.getMinutes()).padStart(2, "0");
      return {
        id: notification.id,
        line: truncate(`${hh}:${mm} ${notification.title}`, 160),
        unread: isUnread(notification),
        ...(notification.type === "human.request" &&
        notification.requires_action &&
        visibleRequests.some((r) => r.id === notification.source_id && r.version != null)
          ? { request: notification.source_id }
          : {}),
      };
    });

  return {
    v: BUDDY_PROTOCOL_VERSION,
    t: Math.floor(now / 1000),
    mood,
    ...(input.theme ? { theme: input.theme } : {}),
    ...(input.computer ? { computer: input.computer } : {}),
    ...(input.limits?.length ? { limits: input.limits } : {}),
    latest: Math.max(0, ...notifications.map((n) => Math.floor(n.created_at / 1000))),
    activity,
    sessions: { total: sessions.length, working, waiting },
    needs_you: visibleRequests,
    recent,
    unread: input.unread,
    tokens_today: input.tokensToday,
  };
}

/** Snapshots equal apart from their timestamp: the bridge skips re-sending those. */
export function snapshotBodyEqual(a: BuddySnapshot, b: BuddySnapshot): boolean {
  return JSON.stringify({ ...a, t: 0 }) === JSON.stringify({ ...b, t: 0 });
}
