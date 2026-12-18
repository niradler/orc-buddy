import type { createOrcClient } from "@orcai/sdk";

type Requests = ReturnType<typeof createOrcClient>["humanRequests"];
export type HumanRequest = NonNullable<Awaited<ReturnType<Requests["get"]>>["data"]>;
export type HumanResponse = Parameters<Requests["respond"]>[2];
