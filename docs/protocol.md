# ORC Buddy bridge

Run `bun run buddy --help` from this checkout. Use `--device <port>` for USB and `--project <id>` for project filtering.

## Bridge options

- `--simulate` previews live data in a terminal. Simulator actions affect real requests.
- `--url` selects an HTTPS or loopback ORC API. Set `ORC_BUDDY_TOKEN` securely for an alternate API. The bridge keeps API credentials on the computer.
- `--baud` defaults to 115200. `--list-ports` lists connected serial ports.
- `--stdio` exchanges newline-delimited UTF-8 JSON with a trusted local adapter. Logs go to standard error.

## Protocol v1

After accepting a snapshot, Buddy sends `{"ack":"snapshot","ok":true}`. The wireless adapter sends one snapshot at a time and keeps only the newest pending update. Action replies take priority. An 18-second acknowledgement timeout triggers reconnection. Never replay a decision after a connection loss.

Each snapshot carries `v`, Unix seconds `t`, `mood`, `sessions`, `needs_you`, `recent`, `unread` and `tokens_today`. The bridge sends changes and checks the API at ten-second intervals. Frames are limited to 64 KiB. Device commands are validated against the displayed items.

```json
{"cmd":"respond","id":"request-id","version":1,"decision":"deny","seq":42}
```

For a durable request, echo its `version` on `respond` or `answer`. The bridge rejects mismatches and submits the reviewed version to ORC. If ORC rejects an outdated request, refresh the inbox before making a new decision. Live chat requests can omit the version.

Other commands are `answer` with `id` and `choice`, `read` with `id`, and `ping`. The bridge responds with `ack` naming the command and a boolean `ok`. For `respond`, `answer` and `read`, it echoes the optional nonzero 32-bit unsigned `seq` number. Update the bridge before the firmware so each confirmation can be matched to its action. Chat requests use `chat:<runId>:<requestId>`. A device must never act on a display-only item.
