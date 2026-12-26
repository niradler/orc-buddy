import { expect, test } from "bun:test";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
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
test("local ORC profile credentials reach only the default local server", () => {
  const { ORC_API_SECRET, ORC_HOME } = process.env;
  const home = mkdtempSync(join(tmpdir(), "buddy-orc-"));
  try {
    writeFileSync(join(home, "config.json"), JSON.stringify({ api: { secret: "profile-test" } }));
    process.env.ORC_HOME = home;
    delete process.env.ORC_API_SECRET;
    const local = "http://127.0.0.1:7700";
    expect(createBuddyApi({ baseUrl: local }).headers).toEqual({
      Authorization: "Bearer profile-test",
    });
    expect(createBuddyApi({ baseUrl: "http://127.0.0.1:7701" }).headers).toEqual({});
    expect(createBuddyApi({ baseUrl: "https://orc.example.com" }).headers).toEqual({});
    process.env.ORC_API_SECRET = "env-test";
    expect(createBuddyApi({ baseUrl: local }).headers).toEqual({
      Authorization: "Bearer env-test",
    });
  } finally {
    rmSync(home, { recursive: true });
    if (ORC_API_SECRET === undefined) delete process.env.ORC_API_SECRET;
    else process.env.ORC_API_SECRET = ORC_API_SECRET;
    if (ORC_HOME === undefined) delete process.env.ORC_HOME;
    else process.env.ORC_HOME = ORC_HOME;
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
      { provider: "Claude Code", brand: "claude", window: "Daily", used: 0, reset: 1767225600 },
      { provider: "Claude Code", brand: "claude", window: "Weekly", used: 51, reset: null },
      {
        provider: "alibaba",
        brand: "alibaba",
        window: "",
        used: null,
        reset: null,
        status: "signed_out",
      },
      {
        provider: "codex",
        brand: "codex",
        window: "",
        used: null,
        reset: null,
        status: "unavailable",
      },
    ]);
  } finally {
    server.stop(true);
  }
});

test("tokens today count hourly consumption across sessions that started yesterday", async () => {
  const start = new Date();
  start.setHours(0, 0, 0, 0);
  const bucket = (offset: number) => new Date(start.getTime() + offset * 3600000).toISOString();
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(req) {
      const url = new URL(req.url);
      if (url.pathname !== "/api/usage/report" || url.searchParams.get("granularity") !== "hour")
        return Response.json({ daily: [] });
      return Response.json({
        granularity: "hour",
        buckets: [
          { bucket: bucket(-1), total_tokens: 900 },
          { bucket: bucket(0), total_tokens: 123 },
          { bucket: bucket(1), total_tokens: 200 },
          { bucket: bucket(26), total_tokens: 800 },
        ],
      });
    },
  });
  try {
    expect(await createBuddyApi({ baseUrl: server.url.origin }).tokensToday()).toBe(323);
  } finally {
    server.stop(true);
  }
});

test("empty usage, incomplete indexing and malformed reports are distinct", async () => {
  let report: unknown;
  const server = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => Response.json(report) });
  const api = createBuddyApi({ baseUrl: server.url.origin });
  try {
    report = { granularity: "hour", buckets: [] };
    expect(await api.tokensToday()).toBe(0);
    report = { granularity: "hour", buckets: [], coverage: { unindexed_sessions: 1 } };
    expect(await api.tokensToday()).toBeNull();
    report = { granularity: "hour", buckets: [{ bucket: "bad date", total_tokens: 56 }] };
    expect(await api.tokensToday()).toBeNull();
  } finally {
    server.stop(true);
  }
});

test("session usage never adds cached input twice or invents an expiry", async () => {
  let report: unknown;
  const server = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => Response.json(report) });
  const api = createBuddyApi({ baseUrl: server.url.origin });
  try {
    const totals = { input_tokens: 1000, cached_input_tokens: 900, cache_write_tokens: 20 };
    report = { totals, output_tokens: 200, latest: { may_be_cold_after: null } };
    expect(await api.sessionCache("s")).toEqual({ tokens: 1200, cached: 900 });
    report = { totals, output_tokens: 200, latest: { may_be_cold_after: "2026-01-01T00:00:00Z" } };
    expect(await api.sessionCache("s")).toEqual({
      tokens: 1200,
      cached: 900,
      cold_after: 1767225600,
    });
    report = { totals: { ...totals, cached_input_tokens: 1001 }, output_tokens: 200 };
    expect(await api.sessionCache("s")).toBeNull();
    report = { totals: null, output_tokens: null };
    expect(await api.sessionCache("s")).toBeNull();
  } finally {
    server.stop(true);
  }
});

test("missing expiry preserves measured hit, miss and time independently of lifetime totals", async () => {
  let latest: unknown;
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch: () =>
      Response.json({
        totals: { input_tokens: 500, cached_input_tokens: 300 },
        output_tokens: 100,
        latest,
      }),
  });
  try {
    const api = createBuddyApi({ baseUrl: server.url.origin });
    const sample = {
      input_tokens: 100,
      cached_input_tokens: 90,
      recorded_at: "2026-01-01T00:00:00Z",
      may_be_cold_after: null,
    };
    latest = sample;
    expect(await api.sessionCache("s")).toEqual({
      tokens: 600,
      cached: 300,
      last_hit: true,
      cache_at: 1767225600,
    });
    latest = { ...sample, cached_input_tokens: 0 };
    expect(await api.sessionCache("s")).toMatchObject({ last_hit: false, cache_at: 1767225600 });
    latest = { ...sample, recorded_at: null };
    expect(await api.sessionCache("s")).toEqual({ tokens: 600, cached: 300, last_hit: true });
    for (const bad of [
      null,
      {},
      { ...sample, input_tokens: 0, cached_input_tokens: 0 },
      { ...sample, cached_input_tokens: 101 },
    ]) {
      latest = bad;
      expect(await api.sessionCache("s")).toEqual({ tokens: 600, cached: 300 });
    }
  } finally {
    server.stop(true);
  }
});

test("only a validated workspace theme leaves settings", async () => {
  let theme: unknown = "light";
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    fetch(req) {
      if (new URL(req.url).pathname !== "/api/settings" || req.method !== "GET")
        return new Response(null, { status: 404 });
      return Response.json({ theme, other: "private" });
    },
  });
  try {
    const api = createBuddyApi({ baseUrl: server.url.origin });
    expect(await api.theme()).toBe("light");
    theme = "dark";
    expect(await api.theme()).toBe("dark");
    for (theme of ["black", { name: "light" }, ["dark"], null, undefined])
      expect(await api.theme()).toBeUndefined();
  } finally {
    server.stop(true);
  }
});
