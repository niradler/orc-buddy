# ORC Buddy

Keep device code, CLI, demo and docs here. Use public `@orcai/sdk` exports and ORC APIs. Never depend on an ORC checkout. Pass an explicit empty SDK secret for unauthenticated alternate servers to prevent local credential fallback.

- **Bridge** — `bridge/orc.ts` fetches, `snapshot.ts` filters, `bridge.ts` validates actions. Update [protocol](docs/protocol.md) with wire changes. JSON lines only on stdout. Test writes on isolated ORC. The simulator is live.
- **Display, firmware or hardware** — read [buddy-device](.agents/skills/buddy-device/SKILL.md) before editing or flashing. Keep screenshots private until Nir approves the UI. Never publish keys, logs or backups.
- **Checks** — `bun install --frozen-lockfile`, then `bun run verify`. For radio changes run `python -m unittest test_radio` and Ruff. For firmware run `pio run` and the device checks. Report what ran, what used fixtures and what remains unverified.
