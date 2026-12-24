import { expect, test } from "bun:test";
import { createBuddyApi } from "./orc.js";

test("alternate API gets only explicitly provided credentials", async () => {
  const previous = process.env.ORC_API_SECRET;
  const received: (string | null)[] = [];
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(req) {
      received.push(req.headers.get("authorization"));
      return Response.json({ waiting: [], ok: true });
    },
  });
  try {
    process.env.ORC_API_SECRET = "local-test-only";
    const baseUrl = server.url.origin;
    const api = createBuddyApi({ baseUrl });
    await api.client.health.check();
    await api.chatWaiting();
    const explicit = createBuddyApi({ baseUrl, token: "demo-token" });
    await explicit.client.health.check();
    await explicit.chatWaiting();
    expect(received).toEqual([null, null, "Bearer demo-token", "Bearer demo-token"]);
  } finally {
    server.stop(true);
    if (previous === undefined) delete process.env.ORC_API_SECRET;
    else process.env.ORC_API_SECRET = previous;
  }
});
test("rejects remote plaintext and credentials embedded in URLs", () => {
  for (const baseUrl of [
    "http://example.com",
    "https://user@example.com",
    "https://example.com/?token=x",
  ])
    expect(() => createBuddyApi({ baseUrl })).toThrow();
});

test("usage keeps provider windows and distinguishes signed out from zero", async () => {
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch() {
      return Response.json({
        accounts: [
          { provider: "alibaba", status: "signed_out" },
          {
            provider: "claude",
            name: "Claude Code",
            status: "available",
            windows: [
              { label: "Daily", used_percent: 0, resets_at: "2026-01-01T00:00:00Z" },
              { label: "Weekly", used_percent: 50.6, resets_at: null },
            ],
          },
          { provider: "codex", status: "unavailable" },
        ],
      });
    },
  });
  try {
    const api = createBuddyApi({ baseUrl: server.url.origin });
    expect(await api.quotas()).toEqual([
      { provider: "Claude Code", window: "Daily", used: 0, reset: 1767225600 },
      { provider: "Claude Code", window: "Weekly", used: 51, reset: null },
      { provider: "alibaba", window: "", used: null, reset: null, status: "signed_out" },
      { provider: "codex", window: "", used: null, reset: null, status: "unavailable" },
    ]);
  } finally {
    server.stop(true);
  }
});
