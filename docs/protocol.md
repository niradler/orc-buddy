# ORC Buddy bridge

Run `bun run buddy --help` from this checkout. Use `--device <port>` for USB and `--project <id>` for project filtering.

## Bridge options

- `--simulate` previews live data in a terminal. Simulator actions affect real requests.
- `--url` selects an HTTPS or loopback ORC API. Set `ORC_BUDDY_TOKEN` securely for an alternate API. The bridge keeps API credentials on the computer.
- `--baud` defaults to 115200. `--list-ports` lists connected serial ports.
- `--stdio` exchanges newline-delimited UTF-8 JSON with a trusted local adapter. Logs go to standard error.

## Protocol v1

After accepting a snapshot, Buddy sends `{"ack":"snapshot","ok":true}`. The wireless adapter sends one snapshot at a time and keeps only the newest pending update. Action replies take priority. An 18-second stall triggers reconnection. Compact BLE reports authenticated progress every 4096 bytes while a larger frame is in flight. Only an increasing byte count below the frame length extends the stall timer. Progress never renews the displayed inbox or enables a decision. Never replay a decision after a connection loss.

Each snapshot carries `v`, Unix seconds `t`, `mood`, `sessions`, `needs_you`, `recent`, `unread` and `tokens_today`. The bridge sends changes and checks the API at ten-second intervals. Frames are limited to 64 KiB. Device commands are validated against the displayed items.

```json
{"cmd":"respond","id":"request-id","version":1,"decision":"deny","seq":42}
```

Dashboard extensions are optional on v1. `computer` is the short hostname (24 characters maximum), used only to replace a generic USB label on an authenticated wireless connection. `limits` has up to eight rows with an optional provider icon key `brand` (codex, claude, alibaba), `provider`, `window`, whole percentage `used` and Unix reset seconds `reset`. Unknown values are null. A missing reading can have status `signed_out` or `unavailable`. The tokens_today field sums total_tokens from hourly usage report buckets for the bridge's local calendar day. A null value indicates unavailable or project-scoped usage. Session tokens are lifetime values. The optional cached count is the cached subset of the session total. When measured, tokens equals input_tokens plus output_tokens from the same SDK session cache report. Cached reads are included once in input. The optional cold_after value is the Unix second indicated by latest.may_be_cold_after. A passed threshold signals possible eviction. When cold_after is absent, optional last_hit reports whether the latest request reused any input tokens, and cache_at records that observation in Unix seconds. A miss requires a positive input count with zero cached reads. Missing or invalid measurements have no hit flag. A hit is historical evidence only. It never sets an expiry. Only visible session IDs are queried. Cache reads refresh separately from the main feed. The bridge skips account usage in project mode and polls quotas independently at most once a minute. `activity` holds the last 15 visible sessions by activity, plus older waiting and working sessions. Waiting and working are mutually exclusive. Rows have name, agent, state and tokens. Optional id is the stable ORC session ID, at is last activity in Unix seconds, model is a display label and request links to a visible needs_you ID. Only a current live wait or a matching pending request can mark a row waiting. History alone cannot claim to be working. Hidden sessions and automated jobs are excluded. History uses the SDK's active=false query, scoped on the bridge to the project when configured. Snapshot limits are 64 KiB and 1024 JSON member and array slots. Under pressure the bridge shortens recent history and notification lists before dropping whole requests or pinned sessions. `latest` is the newest notification time in Unix seconds, or zero. A notification's optional `request` points to a visible pending versioned request. Always review that request before acting.

On Freenove a snapshot acknowledgment with `standby: true` keeps a secondary bridge connected without displaying its feed. Replies use the sending connection. User decisions go only to the displayed feed. The device switches when the selected computer supplies a valid snapshot outside review and pending actions. A live USB snapshot feed takes precedence. A USB status check leaves the wireless owner intact.

For a durable request, echo its `version` on `respond` or `answer`. The bridge rejects mismatches and submits the reviewed version to ORC. If ORC rejects an outdated request, refresh the inbox before making a new decision. Live chat requests can omit the version.

Other commands are `answer` with `id` and `choice`, `read` with `id`, and `ping`. The bridge responds with `ack` naming the command and a boolean `ok`. For `respond`, `answer` and `read`, it echoes the optional nonzero 32-bit unsigned `seq` number. Update the bridge before the firmware so each confirmation can be matched to its action. Chat requests use `chat:<runId>:<requestId>`. A device must never act on a display-only item.

## Device profiles

The status field `menu_open` is true while Settings covers the underlying `screen`. Check both `menu_open` and `trust_screen` before treating Home as idle. Opening Settings cancels confirmation and resets the current review. A pending response stays visible until it resolves.

USB `{"cmd":"status"}` replies include the compiled `board` environment, `wireless`, `wifi`, `audio`, `touch`, `inverted`, `brightness` and current dimensions. The profile identifies the firmware. It cannot prove which LCD or touch chip is attached. A missing battery reading means that no valid sample is available. All current profiles report `wireless: true` for Bluetooth. All boards support `wifi` and `audio`. The `audio` flag indicates driver initialization. Only Freenove reports battery measurements. On CYD, `concurrent_radios` is false. `ble_active` indicates the current Bluetooth mode, `wifi_saved` means a network is configured, and a nonempty `ip` indicates station association. Saving credentials over authenticated BLE restarts CYD in Wi-Fi mode. Use the Pairing menu to return to BLE without network access.

Status includes zero-based `active_pc` and `pending_pc` (−1 for none), `saver`, `battery_sleep` and on Freenove `usb_host`. USB also reports `named_pc`, `plans`, optional `usage_pct`, and counts `sessions`, `requests`, `notifications` for the displayed snapshot. USB status also reports the selected usage_brand, tokens_today and session_tokens, formatted daily_label and session_label, focus_state and focus_title_len. USB also reports cached_tokens, cached_label, cache_heading, cache_hint and cache_age for the first session and cache_rows for the number with measurements. These values describe the first session on Home and the current list. No session names or request contents are included. Screen numbers are Home 0, Requests 1, Notifications 2, Confirm 3, Sessions 4, Plans 5 and session details 6. USB status includes session_pages, working and needs_user. The sessions field in USB status counts displayed rows, including history. The sessions.total field in a snapshot retains the live count.

### Compact radio frames

Read the authenticated status before sending snapshots. When `ble_chunk` is absent, send one encrypted JSON frame as usual. A CYD reports `ble_chunk: 1024`. Send JSON of up to 1024 bytes unchanged. For larger frames, split the UTF-8 bytes into pieces of up to 1024 bytes. Prefix each piece with one binary byte, `0x01` for the first, `0x02` for each middle piece and `0x03` for the final piece. Only the last piece may be short. Encrypt and authenticate each piece individually using successive session sequence numbers. Send all pieces in order before sending another message. Expect one final reply for the complete JSON frame. Consume intermediate BLE messages such as `{"ack":"progress","bytes":8192}` inside the adapter.

The device discards incomplete transfers after five seconds without a piece, on disconnect, or when a new message begins. Orphan continuations and frames over 65,536 bytes are ignored. The same framing applies on Wi-Fi. USB and both radios share the receive buffer on CYD. Run one bridge at a time.

### Display controls

Send `{"cmd":"control","field":"inverted","value":true}` to enable and save panel inversion, or use `false` to disable it. The `brightness` control accepts an integer from 1 to 100 and saves it across restarts. The default is 50. Controls return `{"ack":"control","ok":true}` on success. Stop any competing serial client first.

## Firmware updates

The firmware uses the existing paired session on BLE or Wi-Fi. No update server or extra port is opened. Status includes `ota_size` (the inactive slot capacity), `app_slot` and `updating`. After checking the production image, send `{"cmd":"update","board":"cyd","size":123456,"sha256":"<64 lowercase hex characters>"}` while Buddy is idle on offline Home.

The device shows the board and first 12 digest characters. Approval requires a one-second hold within 60 seconds. The device acknowledges with `{"ack":"update","ok":true,"offset":0}` only after acceptance and opening the inactive slot. A denial or error returns `ok: false`. Never retry automatically.

Encrypt each binary frame with the normal session sequence and direction. The first plaintext byte is `0x04`, followed by 1024 application bytes, except that the final chunk can be shorter. Require the exact cumulative `offset` acknowledgement at each 4096 bytes and at the end. The final acknowledgement follows digest, profile, ESP image and boot selection checks. A disconnect or 20 seconds without a chunk aborts the current write. The board checks initialization on its next boot before marking the app valid. A compatible rollback-enabled bootloader is required for automatic rollback. This protocol authenticates a trusted computer, not a release publisher.
