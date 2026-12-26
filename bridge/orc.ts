import { existsSync, readFileSync } from "node:fs";
import { homedir } from "node:os";
import { join } from "node:path";
import type { ApiResult } from "@orcai/sdk";
import { createOrcClient } from "@orcai/sdk";
import type { Quota } from "./protocol.js";
import type { ChatPendingRequest } from "./snapshot.js";
import type { HumanResponse } from "./types.js";

export type BuddyApiOptions = {
  baseUrl?: string | undefined;
  /** Host-side API secret. */
  secret?: string | undefined;
  /** An already-minted access token; takes precedence over the secret. */
  token?: string | undefined;
};

export type SseMessage = { event: string; data: string };

export type ChatWaitingEntry = {
  thread_id: string;
  title: string;
  agent: string;
  request_key: string;
  kind: "question" | "approval";
  native_session_id: string | null;
  host: string | null;
};

function unwrap<T>(result: ApiResult<T>): T {
  if (result.error) throw new Error(result.error.error);
  return result.data;
}

/** Parses an SSE body into messages; comment keepalives are skipped. */
export async function* sseStream(response: Response): AsyncGenerator<SseMessage> {
  if (!response.body) return;
  const reader = response.body.getReader();
  const decoder = new TextDecoder();
  let buffer = "";
  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      let boundary = buffer.indexOf("\n\n");
      while (boundary !== -1) {
        const frame = buffer.slice(0, boundary);
        buffer = buffer.slice(boundary + 2);
        let event = "message";
        const data: string[] = [];
        for (const line of frame.split("\n")) {
          if (line.startsWith(":")) continue;
          if (line.startsWith("event:")) event = line.slice(6).trim();
          else if (line.startsWith("data:")) data.push(line.slice(5).trimStart());
        }
        if (data.length) yield { event, data: data.join("\n") };
        boundary = buffer.indexOf("\n\n");
      }
    }
  } finally {
    reader.releaseLock();
  }
}

function sleep(ms: number, signal: AbortSignal): Promise<void> {
  return new Promise((resolve) => {
    const timer = setTimeout(done, ms);
    const onAbort = () => done();
    function done() {
      clearTimeout(timer);
      signal.removeEventListener("abort", onAbort);
      resolve();
    }
    if (signal.aborted) done();
    else signal.addEventListener("abort", onAbort, { once: true });
  });
}

function localSecret(): string | undefined {
  if (process.env.ORC_API_SECRET !== undefined) return process.env.ORC_API_SECRET;
  const path = join(process.env.ORC_HOME?.trim() || join(homedir(), ".orc"), "config.json");
  if (!existsSync(path)) return undefined;
  const secret: unknown = JSON.parse(readFileSync(path, "utf8")).api?.secret;
  return typeof secret === "string" ? secret : undefined;
}

export function createBuddyApi(options: BuddyApiOptions = {}) {
  const local = "http://127.0.0.1:7700";
  const baseUrl = (options.baseUrl ?? process.env.ORC_API_BASE ?? local).replace(/\/$/, "");
  const target = new URL(baseUrl);
  if (
    target.username ||
    target.password ||
    target.search ||
    target.hash ||
    (target.protocol !== "https:" &&
      !(
        target.protocol === "http:" && ["localhost", "127.0.0.1", "[::1]"].includes(target.hostname)
      ))
  )
    throw new Error("Buddy requires HTTPS or a loopback API URL.");
  const secret = options.secret ?? (target.origin === local ? localSecret() : undefined);
  const credential = options.token ?? secret;
  const headers: Record<string, string> = credential
    ? { Authorization: `Bearer ${credential}` }
    : {};
  // An omitted secret makes the published SDK read the local ORC profile.
  // Never forward that profile to another server.
  const client = createOrcClient({ baseUrl, secret: credential ?? "", actor: {} });

  async function raw<T>(method: string, path: string, body?: unknown): Promise<T> {
    const response = await fetch(`${baseUrl}/api${path}`, {
      method,
      headers: {
        ...headers,
        ...(body !== undefined ? { "Content-Type": "application/json" } : {}),
      },
      ...(body !== undefined ? { body: JSON.stringify(body) } : {}),
    });
    const json = (await response.json().catch(() => ({}))) as { error?: string } & T;
    if (!response.ok) throw new Error(json.error ?? `${method} ${path} → ${response.status}`);
    return json;
  }

  return {
    baseUrl,
    headers,
    client,
    // Workspace settings contain unrelated preferences. Expose only the theme.
    theme: async (): Promise<"light" | "dark" | undefined> => {
      const res = await fetch(`${baseUrl}/api/settings`, {
        headers,
        signal: AbortSignal.timeout(3000),
        redirect: "error",
      });
      if (!res.ok) throw new Error("Workspace settings unavailable");
      const settings: unknown = await res.json();
      if (settings && typeof settings === "object" && "theme" in settings) {
        const { theme } = settings;
        if (theme === "dark" || theme === "light") return theme;
      }
      return undefined;
    },
    sessions: async () => unwrap(await client.sessions.live({ active: true })).sessions,
    sessionCache: async (id: string) => {
      const { totals, output_tokens, latest } = unwrap(await client.sessions.cacheUsage(id));
      if (!totals || output_tokens == null) return null;
      const { input_tokens: input, cached_input_tokens: cached } = totals;
      const tokens = input + output_tokens;
      if (
        ![input, cached, output_tokens, tokens].every((n) => Number.isSafeInteger(n) && n >= 0) ||
        cached > input
      )
        return null;
      // Cache reads are already included in the input count. Use a single
      // accounting source for both numbers, including across compactions.
      const cold = Math.floor(Date.parse(latest?.may_be_cold_after ?? "") / 1000);
      const measured =
        latest &&
        Number.isSafeInteger(latest.input_tokens) &&
        latest.input_tokens > 0 &&
        Number.isSafeInteger(latest.cached_input_tokens) &&
        latest.cached_input_tokens >= 0 &&
        latest.cached_input_tokens <= latest.input_tokens;
      const at = Math.floor(Date.parse(latest?.recorded_at ?? "") / 1000);
      return {
        tokens,
        cached,
        ...(cold > 0 ? { cold_after: cold } : {}),
        ...(measured
          ? { last_hit: latest.cached_input_tokens > 0, ...(at > 0 ? { cache_at: at } : {}) }
          : {}),
      };
    },
    recentSessions: async (projectId?: string | null) => {
      // History is ordered by last activity. The public API has no project filter.
      const recent = unwrap(
        await client.sessions.live({ active: false, limit: projectId ? 500 : 30 }),
      );
      return recent.sessions
        .filter((s) => !s.hidden && !s.automatic && (!projectId || s.project_id === projectId))
        .slice(0, 15);
    },
    notifications: async (query: { project_id?: string } = {}) =>
      unwrap(await client.notifications.list({ limit: 50, ...query })),
    humanRequests: async () => unwrap(await client.humanRequests.list()),
    chatWaiting: async () =>
      (await raw<{ waiting: ChatWaitingEntry[] }>("GET", "/chat/waiting")).waiting,
    projects: async () => {
      const page = unwrap(await client.projects.list({ limit: 100 }));
      return page.projects.map((project) => ({ id: project.id, name: project.name }));
    },
    quotas: async (): Promise<Quota[]> => {
      const { accounts } = unwrap(await client.usage.quotas());
      const rows: Quota[] = [];
      for (const account of accounts) {
        const provider = (account.name?.trim() || account.provider).slice(0, 32);
        const windows =
          account.status === "available"
            ? account.windows.filter((w) => Number.isFinite(w.used_percent))
            : [];
        if (!windows.length)
          rows.push({
            provider,
            brand: account.provider,
            window: "",
            used: null,
            reset: null,
            status: account.status === "signed_out" ? "signed_out" : "unavailable",
          });
        for (const w of windows) {
          const reset = Date.parse(w.resets_at ?? "");
          rows.push({
            provider,
            brand: account.provider,
            window: w.label.slice(0, 32),
            used: Math.max(0, Math.min(100, Math.round(w.used_percent))),
            reset: Number.isFinite(reset) && reset > 0 ? Math.floor(reset / 1000) : null,
          });
        }
      }
      return rows.sort((a, b) => Number(a.used == null) - Number(b.used == null)).slice(0, 8);
    },
    tokensToday: async (): Promise<number | null> => {
      // History groups by session date. Hourly usage records when the work
      // actually happened, including sessions kept open across midnight.
      const start = new Date();
      start.setHours(0, 0, 0, 0);
      const end = new Date(start);
      end.setDate(end.getDate() + 1);
      const days = Date.now() - start.getTime() >= 86_400_000 ? "7" : "1";
      const report = unwrap(await client.usage.report({ days, granularity: "hour" }));
      if (report.granularity !== "hour" || !Array.isArray(report.buckets)) return null;
      let total = 0;
      for (const { bucket, total_tokens: tokens } of report.buckets) {
        const hour = Date.parse(bucket);
        if (!Number.isFinite(hour) || !Number.isSafeInteger(tokens) || tokens < 0) return null;
        if (hour < start.getTime() && hour + 3600000 > start.getTime() && tokens) return null;
        if (hour >= start.getTime() && hour < end.getTime()) total += tokens;
      }
      if (!total && (report.coverage?.unindexed_sessions || report.coverage?.unknown_sessions))
        return null;
      return Number.isSafeInteger(total) ? total : null;
    },
    /** Pass the reviewed version so ORC rejects intervening changes. */
    respondHuman: async (
      id: string,
      response: Extract<HumanResponse, { kind: "approval" | "question" }>,
      version: number,
    ): Promise<void> => {
      unwrap(await client.humanRequests.respond(id, version, response));
    },
    chatPermission: (runId: string, requestId: string, decision: "approved" | "denied") =>
      raw<{ ok: boolean }>("POST", `/chat/runs/${encodeURIComponent(runId)}/permission`, {
        requestId,
        decision,
      }),
    chatAnswer: (runId: string, requestId: string, answers: Record<string, string[]>) =>
      raw<{ ok: boolean }>("POST", `/chat/runs/${encodeURIComponent(runId)}/answer`, {
        requestId,
        answers,
      }),
    markRead: async (id: string): Promise<void> => {
      unwrap(await client.notifications.update(id, { read: true }));
    },
  };
}

export type BuddyApi = ReturnType<typeof createBuddyApi>;

/**
 * Subscribes to the shared resource-change stream with reconnect. Calls
 * onMessage for `ready` and `change`; the caller refetches snapshots on both.
 */
export function subscribeEvents(
  api: BuddyApi,
  onMessage: (message: SseMessage) => void,
  signal: AbortSignal,
  onError?: (error: unknown) => void,
): void {
  void (async () => {
    let backoff = 1000;
    while (!signal.aborted) {
      try {
        const response = await fetch(`${api.baseUrl}/api/events`, {
          headers: { ...api.headers, Accept: "text/event-stream" },
          signal,
        });
        if (!response.ok || !response.body) throw new Error(`/api/events → ${response.status}`);
        backoff = 1000;
        for await (const message of sseStream(response)) {
          if (signal.aborted) break;
          onMessage(message);
        }
      } catch (error) {
        if (signal.aborted) return;
        onError?.(error);
      }
      if (signal.aborted) return;
      await sleep(backoff, signal);
      backoff = Math.min(backoff * 2, 15_000);
    }
  })();
}

/**
 * Attaches to one chat thread's running turn and tracks its pending requests.
 * The live stream replays the turn on attach, so runId and every outstanding
 * permission/question arrive without any extra endpoint. onUpdate fires with
 * the full pending set on each change; onEnd when the turn settles or the
 * stream drops (the caller re-checks /chat/waiting).
 */
export function watchChatThread(
  api: BuddyApi,
  threadId: string,
  onUpdate: (pending: ChatPendingRequest[]) => void,
  onEnd: () => void,
  signal: AbortSignal,
): void {
  void (async () => {
    let runId: string | null = null;
    let title = "Chat session";
    let projectId: string | null = null;
    const permissions = new Map<string, { tool: string; command: string; complete: boolean }>();
    const questions = new Map<
      string,
      { hint: string; choices: string[]; answerable: boolean; questionIds: string[] }
    >();

    const emit = () => {
      const currentRunId = runId;
      if (!currentRunId) return;
      const pending: ChatPendingRequest[] = [
        ...[...permissions.entries()].map(([requestId, request]) => ({
          runId: currentRunId,
          requestId,
          threadId,
          kind: "approval" as const,
          title,
          hint: request.command ? `${request.tool}: ${request.command}` : request.tool,
          projectId,
          choices: [],
          answerable: request.complete,
        })),
        ...[...questions.entries()].map(([requestId, question]) => ({
          runId: currentRunId,
          requestId,
          threadId,
          kind: "question" as const,
          title,
          hint: question.hint,
          projectId,
          choices: question.choices,
          questionIds: question.questionIds,
          answerable: question.answerable,
        })),
      ];
      onUpdate(pending);
    };

    try {
      const response = await fetch(
        `${api.baseUrl}/api/chat/threads/${encodeURIComponent(threadId)}/live`,
        { headers: { ...api.headers, Accept: "text/event-stream" }, signal },
      );
      if (response.status === 204 || !response.body) {
        onEnd();
        return;
      }
      if (!response.ok) throw new Error(`chat live → ${response.status}`);
      for await (const message of sseStream(response)) {
        if (signal.aborted) break;
        let event: { type?: string; [key: string]: unknown };
        try {
          event = JSON.parse(message.data);
        } catch {
          continue;
        }
        if (event.type === "thread") {
          runId = typeof event.runId === "string" ? event.runId : null;
          const thread = event.thread as { title?: string; projectId?: string | null } | undefined;
          title = thread?.title || "Chat session";
          projectId = thread?.projectId ?? null;
        } else if (event.type === "permission_request") {
          const data = event.data as {
            requestId: string;
            tool: string;
            command: string;
            input?: Record<string, unknown>;
          };
          const complete =
            !!data.command &&
            (!data.input ||
              Object.keys(data.input).every(
                (k) => k === "command" && data.input?.[k] === data.command,
              ));
          permissions.set(data.requestId, { tool: data.tool, command: data.command, complete });
          emit();
        } else if (event.type === "question_request") {
          const data = event.data as {
            requestId: string;
            questions: {
              id: string;
              question: string;
              options?: { label: string }[] | null;
              isSecret?: boolean;
              multiSelect?: boolean;
              multi_select?: boolean;
            }[];
          };
          const first = data.questions[0];
          if (data.questions.some((q) => q.isSecret)) continue;
          const choices = (first?.options ?? []).map((option) => option.label);
          questions.set(data.requestId, {
            hint: first?.question ?? "The agent is waiting for your answer.",
            choices,
            answerable:
              data.questions.length === 1 &&
              !first?.multiSelect &&
              !first?.multi_select &&
              choices.length > 0,
            questionIds: data.questions.map((question) => question.id),
          });
          emit();
        } else if (event.type === "request_resolved") {
          const requestId = typeof event.requestId === "string" ? event.requestId : "";
          permissions.delete(requestId);
          questions.delete(requestId);
          emit();
        }
      }
    } catch {
      // Reconnects are the caller's job: /chat/waiting re-lists live threads.
    }
    onEnd();
  })();
}

/** Question answers need every question id; the device picks one option for the first. */
export function chatAnswerFromChoice(
  pending: ChatPendingRequest,
  choice: string,
): Record<string, string[]> | null {
  const ids = pending.questionIds;
  const first = ids?.[0];
  if (ids?.length !== 1 || !first) return null;
  return { [first]: [choice] };
}
