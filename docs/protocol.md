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

## Device profiles

The status field `menu_open` is true while Settings covers the underlying `screen`. Check both `menu_open` and `trust_screen` before treating Home as idle. Opening Settings cancels confirmation and resets the current review. A pending response stays visible until it resolves.

USB `{"cmd":"status"}` replies include the compiled `board` environment, `wireless`, `audio`, `touch`, `inverted`, `brightness` and current dimensions. The profile identifies the firmware. It cannot prove which LCD or touch chip is attached. A missing battery reading means that no valid sample is available. USB-only boards reject pairing, network and sound controls.

Send `{"cmd":"control","field":"inverted","value":true}` to enable and save panel inversion, or use `false` to disable it. The existing `brightness` control accepts an integer from 1 to 100 for the current boot. Controls return `{"ack":"control","ok":true}` on success. Stop any competing serial client first.
