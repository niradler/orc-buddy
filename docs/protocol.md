# ORC Buddy bridge

Run `bun run buddy --help` from this checkout. Use `--device <port>` for USB and `--project <id>` for project filtering.

## Bridge options

- `--simulate` previews live data in a terminal. Simulator actions affect real requests.
- `--url` selects an HTTPS or loopback ORC API. Set `ORC_BUDDY_TOKEN` securely for an alternate API. The bridge keeps API credentials on the computer.
- `--baud` defaults to 115200. `--list-ports` lists connected serial ports.
- `--stdio` exchanges newline-delimited UTF-8 JSON with a trusted local adapter. Logs go to standard error.

## Protocol v1

After accepting a snapshot, Buddy sends `{"ack":"snapshot","ok":true}`. The wireless adapter sends one snapshot at a time and keeps only the newest pending update. Action replies take priority. An 18-second stall triggers reconnection. While the bridge has nothing to send, the adapter requests `status` every ten seconds for up to five minutes. This keeps the link open while ORC is slow to answer and never renews the displayed inbox. Compact BLE reports authenticated progress every 4096 bytes while a larger frame is in flight. Only an increasing byte count below the frame length extends the stall timer. Progress never renews the displayed inbox or enables a decision. Never replay a decision after a connection loss.

Each snapshot carries `v`, Unix seconds `t`, `mood`, `sessions`, `needs_you`, `recent`, `unread` and `tokens_today`. The bridge sends changes and checks the API at ten-second intervals. Frames are limited to 64 KiB. Device commands are validated against the displayed items.

```json
{"cmd":"respond","id":"request-id","version":1,"decision":"deny","seq":42}
```

### Dashboard fields

Dashboard extensions are optional on v1. All timestamps below are Unix seconds.

| Field | Meaning |
| --- | --- |
| `theme` | Optional `dark` or `light` from `GET /api/settings`. The bridge checks in the background about every ten seconds and forwards only this field. A failed read preserves the last successful value. |
| `computer` | Short hostname, up to 24 characters. Only an authenticated wireless connection can replace a generic USB label. |
| `limits` | Up to eight rows with `provider`, `window`, whole percentage `used`, reset time `reset` and optional icon key `brand` (`codex`, `claude`, `alibaba`). Unknown values are null. Missing readings can have status `signed_out` or `unavailable`. |
| `tokens_today` | Sum of `total_tokens` from hourly buckets since local midnight on the bridge. Null when unavailable or scoped to a project. The bridge skips account usage in project mode and otherwise polls quotas independently at most once a minute. |
| `activity` | The last 15 visible sessions by activity plus older waiting and working sessions. Rows contain `name`, `agent`, `state` and `tokens`. Optional fields include stable session `id`, last activity `at`, display label `model` and a `request` ID from `needs_you`. |
| `latest` | Time of the newest notification, or zero. A notification's optional `request` points to a visible pending versioned request. Review that request before acting. |

History comes from the SDK's `active=false` query with project filtering on the bridge. Hidden sessions and automated jobs are excluded. Only a live wait or matching pending request counts as waiting. Waiting and working are mutually exclusive. History alone cannot mark a session as working.

Snapshots fit within 64 KiB and 1,024 JSON member and array slots. Under pressure the bridge shortens recent history and notification lists before dropping whole requests or pinned sessions.

### Session cache measurements

Cache reads refresh separately from the main feed and only query visible session IDs. Each `activity` row can include the following measurements.

- `tokens` covers the session lifetime. When measured, it equals `input_tokens` plus `output_tokens` from the same SDK cache report. `cached` is the reused subset already counted in input.
- `cold_after` comes from `latest.may_be_cold_after`. A passed threshold indicates possible eviction.
- Without a threshold, `last_hit` reports whether the latest request reused input. `cache_at` dates that observation. A miss requires positive input and zero cached reads. Missing or invalid measurements omit the flag. A hit provides no guarantee about the next request.

### Routing and responses

On Freenove a snapshot acknowledgment with `standby: true` keeps a secondary bridge connected without displaying its feed. Replies use the sending connection. User decisions go only to the displayed feed. The device switches when the selected computer supplies a valid snapshot outside review and pending actions. A live USB snapshot feed takes precedence. A USB status check leaves the wireless owner intact.

For a durable request, echo its `version` on `respond` or `answer`. The bridge rejects mismatches and submits the reviewed version to ORC. If ORC rejects an outdated request, refresh **Requests** before making a new decision. Live chat requests can omit the version.

Other commands are `answer` with `id` and `choice`, `read` with `id`, and `ping`. The bridge responds with `ack` naming the command and a boolean `ok`. For `respond`, `answer` and `read`, it echoes the optional nonzero 32-bit unsigned `seq` number. Update the bridge before the firmware so each confirmation can be matched to its action. Chat requests use `chat:<runId>:<requestId>`. A device must never act on a display-only item.

## Device profiles

The status field `menu_open` is true while Settings covers the underlying `screen`. Check both `menu_open` and `trust_screen` before treating Home as idle. Opening Settings cancels confirmation and resets the current review. A pending response stays visible until it resolves.

USB `{"cmd":"status"}` replies include the compiled `board` environment, `wireless`, `wifi`, `audio`, `touch`, `inverted`, `brightness` and current dimensions. The profile identifies the firmware. It cannot prove which LCD or touch chip is attached. A missing battery reading means that no valid sample is available. All current profiles report `wireless: true` for Bluetooth. All boards support `wifi` and `audio`. The `audio` flag indicates driver initialization. Only Freenove reports battery measurements. Current firmware reports `concurrent_radios: false`. Freenove also reports `auto_link: true`, `wifi_active` for the Wi-Fi controller, and `link_mode` (0 Auto, 1 USB, 2 Bluetooth, 3 Wi-Fi, 4 Disconnect). `ble_active` indicates the current Bluetooth mode, `wifi_saved` means a network is configured, and a nonempty `ip` indicates station association. Saving credentials over authenticated BLE restarts CYD in Wi-Fi mode. Use the Pairing menu to return to BLE without network access.

`active_pc` and `pending_pc` are zero-based computer slots (−1 for none). Status includes `saver`, `battery_sleep` and, on Freenove, `usb_host`. Screen numbers are Home 0, Requests 1, Notifications 2, Confirm 3, Sessions 4, Plans 5 and session details 6.

USB status exposes these additional fields without session names or request contents.

| Scope | Fields |
| --- | --- |
| Computer and plan | `named_pc`, `plans`, `usage_brand`, optional `usage_pct`, `tokens_today`, `daily_label` |
| Displayed list | `sessions`, `session_pages`, `working`, `needs_user`, `requests`, `notifications`, `cache_rows` |
| First session on Home | `focus_state`, `focus_title_len`, `session_tokens`, `session_label`, `cached_tokens`, `cached_label`, `cache_heading`, `cache_hint`, `cache_age` |

USB `sessions` counts displayed rows including history. Snapshot `sessions.total` counts live sessions. `cache_rows` counts rows with measurements.

### Automatic USB on Freenove

On an enrolled native USB port the host sends the exact JSON line `{"cmd":"usb_hello"}`. Buddy returns `{"ack":"usb_hello","nonce":"..."}` with a fresh Base64 challenge or `{"ack":"usb_hello","ok":false}` if USB is disabled. Use the same paired session and sequence numbers as Wi-Fi. The first encrypted status reply must identify the Freenove before sending a snapshot. The host writes up to 512 bytes per burst with 25 ms between bursts. Existing explicit USB tools still use JSON lines.

A manual mode change can send an authenticated `{"ack":"link_mode","mode":2}` notification, using the mode values above. The host closes the previous stream before selecting another. A standby acknowledgment does not establish a live display.

### Compact radio frames

Read the authenticated status before sending snapshots. When `ble_chunk` is absent, send one encrypted JSON frame as usual. A CYD reports `ble_chunk: 1024`. Send JSON of up to 1024 bytes unchanged. For larger frames, split the UTF-8 bytes into pieces of up to 1024 bytes. Prefix each piece with one binary byte, `0x01` for the first, `0x02` for each middle piece and `0x03` for the final piece. Only the last piece may be short. Encrypt and authenticate each piece individually using successive session sequence numbers. Send all pieces in order before sending another message. Expect one final reply for the complete JSON frame. Consume intermediate BLE messages such as `{"ack":"progress","bytes":8192}` inside the adapter.

The device discards incomplete transfers after five seconds without a piece, on disconnect, or when a new message begins. Orphan continuations and frames over 65,536 bytes are ignored. The same framing applies on Wi-Fi. USB and both radios share the receive buffer on CYD. Run one bridge at a time.

### Display controls

Status includes `theme` (saved choice), `effective_theme` (rendered palette) and `appearance_open`. Send `{"cmd":"control","field":"theme","value":"follow"}` to follow the active workspace. The board uses Charcoal for dark or missing metadata and Light for light. Only accepted snapshots affect the palette. Standby peers have no effect. Local overrides `charcoal`, `black` and `light` persist across restarts without changing ORC settings. Inversion remains an independent LCD setting.

Send `{"cmd":"control","field":"sleep","value":true}` last. On Freenove, `{"ack":"control","ok":true,"deep_sleep":true}` means the board accepted deep sleep and will disconnect. Do not poll for status until a tap or BOOT press restarts it. The board rejects sleep if it cannot arm wake or would lose an outstanding action lock. A live status retains `battery_sleep:false` for compatibility. On CYD, the usual control acknowledgment applies and `false` wakes the backlight. Mic wake is a local screensaver setting only.

Send `{"cmd":"control","field":"inverted","value":true}` to enable and save panel inversion, or use `false` to disable it. The `brightness` control accepts an integer from 1 to 100 and saves it across restarts. The default is 50. Controls return `{"ack":"control","ok":true}` on success. Stop any competing serial client first.

## Firmware updates

The firmware uses the existing paired session on BLE or Wi-Fi. No update server or extra port is opened. Status includes `ota_size` (the inactive slot capacity), `app_slot` and `updating`. For a manual update, after checking the production image, send `{"cmd":"update","board":"cyd","size":123456,"sha256":"<64 lowercase hex characters>"}` while Buddy is idle on offline Home.

When status advertises `ota_prompt_ack: true`, the client can add `"prompt_ack":true` to the offer. After pushing the complete prompt frame to the panel, Buddy sends `{"ack":"update_prompt","hash":"<first 12 digest characters>"}` once. Check the hash before showing instructions. This message never authorizes transfer. Older clients omit the field and receive no extra message. Status also reports `app_elf_sha256`, the SDK-configured prefix of the running build's ELF hash (16 hexadecimal characters on Freenove). Compare it with the same prefix of the local ELF hash. The OTA binary has a separate digest.

The device shows the board and first 12 digest characters. Status advertises the physical approval window in seconds as `ota_approval_s: 180`. A missing field means 60 seconds. The client accepts only 60 or 180 and allows five additional seconds to receive the reply. The device starts the countdown after it pushes the first complete prompt frame. A redraw never restarts it. Hold Install for one second and release before expiry. The device acknowledges with `{"ack":"update","ok":true,"offset":0}` only after acceptance and opening the inactive slot. A denial or error returns `ok: false`. Never retry automatically.

### Signed automatic updates

Status reports `firmware_id` as `ORC-BUDDY/<board>/stable/<number>`, `ota_attempt` as the highest attempted automatic release, and `auto_update` for the requesting paired key. No remote command grants this permission. Only an eligible active session receives `auto_update: true` in a successful snapshot acknowledgment. The bridge waits for another eligible acknowledgment after checking the release, then pauses normal traffic on that connection.

The JSON manifest contains exactly `board`, `release`, `size`, `sha256` and `signature`. Add `cmd` set to `auto_update` for the offer. Sign the ASCII bytes below with ECDSA P-256 and SHA-256. Use LF after every line including the last, decimal integers without leading zeroes, a lowercase hex image digest and a Base64-encoded DER signature.

```text
ORC-BUDDY-OTA-V1
<board>
<release>
<size>
<sha256>
```

Both sides reject stale numbers, wrong profiles and invalid signatures. The board checks the current paired identity and idle conditions again and saves the attempted number before opening the inactive slot. A declined automatic offer cannot become a manual approval. No image data flows before the successful offset-zero reply. Manual offers always keep the display confirmation.

### Transfer and reboot

Encrypt each binary frame with the normal session sequence and direction. The first plaintext byte is `0x04`, followed by 1024 application bytes, except that the final chunk can be shorter. Require the exact cumulative `offset` acknowledgement at each 4096 bytes and at the end. The final acknowledgement follows digest, profile, ESP image and boot selection checks. A disconnect or 20 seconds without a chunk aborts the current write. The board checks initialization on its next boot before marking the app valid. A compatible rollback-enabled bootloader is required for automatic rollback. Only the signed automatic path authenticates the release publisher.
