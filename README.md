# ORC Buddy

Review [ORC](https://github.com/niradler/orc) notifications and answer requests on a Freenove FNK0104B or a supported 2.8-inch Cheap Yellow Display (CYD). This repository includes the firmware, bridge, simulator and wireless adapter. The bridge uses the published `@orcai/sdk` and ORC API. It needs no custom ORC build.

## Choose your board

All three profiles share the same usage, session, notification and request screens. Choose the firmware by board and LCD controller. The number of USB sockets is only a clue.

| Board | PlatformIO environment | Connection | Display defaults |
| --- | --- | --- | --- |
| Freenove FNK0104B, ESP32-S3 | `fnk0104b` | USB, Bluetooth or Wi-Fi | 50% brightness, inversion on |
| 2.8-inch ESP32 CYD, ILI9341 | `cyd` | USB + Bluetooth or Wi-Fi | 50% brightness, inversion on |
| 2.8-inch ESP32 CYD, ST7789 (often dual USB) | `cyd-st7789` | USB + Bluetooth or Wi-Fi | 50% brightness, inversion off |

The CYD profiles support classic 4 MB ESP32 boards with XPT2046 resistive touch. All boards support USB, Bluetooth, Wi-Fi and the same sound controls. CYD uses one radio at a time. Freenove has capacitive touch, battery readings and automatic link selection. All three profiles support [Bluetooth Low Energy (BLE) pairing](#trust-a-computer-over-bluetooth) and automatic Bluetooth startup on Windows.

**Updating a Buddy you already use?** Use [USB](#build-firmware-from-source) when a data cable connects it to the computer. Without a data cable, [update over the air](#update-firmware-over-the-air) using its paired Wi-Fi or Bluetooth connection. First installation and recovery require USB.

1. Get the [source checkout](#build-firmware-from-source) and [flash the matching firmware](docs/firmware.md). The Freenove release bundle is for `fnk0104b` only.
2. Run `bun install --frozen-lockfile`, then `bun run buddy --list-ports` to find the board.
3. [Try the offline demo](#try-a-safe-demo) or [connect to ORC](#connect-to-orc).

**Switching devices?** Stop the previous bridge and recheck the port. Windows can reuse a COM number when you swap boards. If two adapters look identical, connect one at a time to identify them. Each USB bridge process opens one port.

## Connect to ORC

Install Bun 1.4 or later. USB also requires Node.js on PATH.

Start ORC. For the default local server at `http://127.0.0.1:7700`, the bridge reads the secret from your ORC profile in `~/.orc/config.json`. Set `ORC_API_SECRET` to override it. For a different endpoint, set `ORC_API_BASE` to the server origin and provide `ORC_BUDDY_TOKEN` securely. The token takes precedence. Keep credentials out of shell history and Git.

Connect Buddy by USB and run `bun run buddy --list-ports`. Replace `COM3` with the verified port and keep the bridge running. On macOS, ports look like `/dev/cu.usbmodem101`. If the list shows a `/dev/tty.` name, use the matching `/dev/cu.` name.

```sh
bun run buddy --device COM3
```

### Read the dashboard

| Tap on Home | What opens |
| --- | --- |
| Usage card | **Plans** lists up to eight subscription windows, including unavailable or signed-out accounts. Tap a row to save it across restarts. Percentages come from the provider. Home also shows daily tokens when the plan reports 0% and falls back to the daily total without plan data. |
| Session row | **Sessions** shows five rows per page. Buddy keeps the 15 most recently active sessions and pins waiting and working sessions, even older ones. Tap a row for the title, agent, model, last activity and token usage. |
| **Requests** | Review and [answer a pending decision](#answer-a-request). You can also tap **View request** in a linked session. |
| **Notifications** | Browse up to 50 items, unread first. **Review request** opens a linked pending decision. Other unread items offer **Mark read**. |

When several sessions run at once, Home shows how many are working and how many need you. Waiting sessions come first. Amber means waiting, green means working, red indicates an error and grey shows recent activity. When work stops, Home keeps the latest session and its age until the screensaver starts.

### Read cache usage

The **Session tokens** figure counts input and output over the whole session. **Cached** shows how much of that total was reused input. For example, 6,000 cached tokens out of 10,000 total is 60%. Those tokens are already included in the total and stay counted after a cache window closes.

- With a provider cache window, green means the window is open and amber means the cache may have gone cold.
- Without a window, the total stays grey. A green **Cache hit** or amber **Cache miss** describes the last measured request. The age tells you when it happened. The next request may differ.
- **No data** means ORC has no measurement.

### Idle screen and sound

On Freenove, a USB data host keeps the dashboard visible indefinitely. Connecting one dismisses the screensaver. Unplugging starts a fresh idle timer. A charge-only cable counts as unplugged.

Without a USB host, Freenove shows a slowly rotating ORC diamond after **20 quiet minutes** on Home and enters deep sleep after **60 quiet minutes total**. CYD keeps its 20-minute screensaver while connected to the bridge. Work, pending requests, unread or new notifications and taps keep Home awake or bring it back. Deep sleep turns off the display, microphone and radios. **Tap the screen or briefly press BOOT** to restart Buddy and let the bridge reconnect. Sound and incoming work cannot wake it from deep sleep.

Buddy starts muted. On a CYD, connect a speaker to the amplified **P4** output. Firmware can detect the audio driver but cannot tell if a speaker is attached. Tap **Muted** for a short chime and audible alerts, or **Sound** to mute again. A disconnected Buddy clears its live view after 30 seconds without a fresh snapshot.

## Device settings

Tap the **ORC** diamond button in the top left to open **Settings**, even when offline. Tap **Back** to close it. Opening Settings cancels an unfinished confirmation and restarts the request review. If a response is being sent, wait for its result first.

- Tap **Appearance** at the top right of Settings to open the theme picker. **Follow ORC** (the default) follows the active bridge's workspace setting. Dark maps to **Charcoal** and Light maps to **Light**. Choose **Black** for ORC's black background, which the web app stores only in the browser. Selecting **Charcoal**, **Black** or **Light** overrides the bridge until you select **Follow ORC** again. The choice is saved on the board.
- **Rotate** switches between portrait and landscape. **Invert colors** toggles the panel colors. Buddy remembers both settings after a restart.
- Use **−** and **+** to adjust **Brightness**. Buddy starts at 50% and remembers your last setting after a restart. **Sleep** requests immediate deep sleep on Freenove, even on USB. On CYD it turns off the backlight until a tap or an alert.
- On Freenove, tap **Mic wake** to cycle through **Off** (default), **Low**, **Medium** and **High**. Try **Medium** first. Choose **Low** if background noise wakes the screen, or **High** for quieter sounds. Buddy remembers the setting. Allow about half a second after the screensaver starts, then clap or speak nearby. A detected sound returns to Home and restarts the idle timer, even with the speaker muted.
  Buddy measures sound levels locally only during the screensaver. Listening uses extra power. Buddy does not save or transmit audio.
- **Pairing** opens the trusted computer list. Tap **Add PC** to pair over Bluetooth on any supported board.

## Build firmware from source

Install PlatformIO Core and keep the bridge and firmware on matching versions. For a first install, back up any existing firmware you need to keep. Stop the bridge and serial monitor before flashing. This USB example targets the ILI9341 CYD on COM3. Substitute your [board environment](#choose-your-board) and verified port. If the target is already running Buddy and has no USB data connection, follow the [OTA instructions](#update-firmware-over-the-air) instead.

```sh
git clone https://github.com/niradler/orc-buddy.git
cd orc-buddy
pio device list
pio run -e cyd
pio run -e cyd -t upload --upload-port COM3
```

Close the serial monitor before starting the bridge. Run `bun run buddy --simulate` to preview live data in a terminal. **Simulator actions affect real requests.**

## Try a safe demo

Stop the live bridge. Run `bun run demo COM3`, open **Requests**, choose **Allow** or **Deny** and hold to confirm. Answer the colour question and watch the terminal record both choices. This demo keeps sample data in memory and never contacts ORC or runs commands. Stop with Ctrl+C and restart to replay.

For Bluetooth, pair first and run `python radio.py --ble --bridge bun bridge/demo.ts`. Use `bun run demo --check` to test without hardware.

## Answer a request

1. Open **Requests**. Use **Next** and **Prev** to move between requests.
2. If **Read more** appears, tap through every page. Rotating the screen restarts the review. For a permission, check the action and choose **Allow** or **Deny**. For a single-choice question, use **>** to cycle through options and tap the one you want.
3. Check the confirmation screen. Hold the action for one second and release. Wait for **Saved in ORC**. **Waiting for ORC** means your response is still pending. If you see **Verify in ORC** or **Check ORC**, check the original request there. Buddy blocks repeat submissions while the item remains on screen.

Text that cannot be shown completely, complex actions, free text, multiple selections and native terminal waits require review in ORC. Secret questions stay off the device. Commands and notifications may still contain sensitive text. Anyone holding a paired Buddy can act on displayed requests. Keep the device and its USB connection trusted. Restrict a bridge with `--project <id>` to avoid showing unrelated work. Account-wide token usage and subscription limits are hidden in this mode.

## Wireless pairing

Stop any running bridge first. Keep only the target Buddy powered during Bluetooth discovery. Update the firmware and `radio.py` together so large CYD inboxes transfer in small encrypted pieces. From the `orc-buddy` checkout, use Python 3.11 or newer in a virtual environment and run `python -m pip install -r requirements.txt`.

### Trust a computer over Bluetooth

1. Tap **ORC** → **Pairing** → **Add PC**. You have 90 seconds to start pairing.
2. On the new computer, run `python radio.py --pair-ble --name "Studio laptop"`. Give each computer a distinct name.
3. Check that the name and all six digits match on both screens. If anything differs or you didn't start pairing, tap **Deny**. If they match, hold **Allow** for one second and release within a minute.
4. Wait for **Trusted** in the terminal. Run `python radio.py --ble --check` to check the connection, then `python radio.py --ble` to keep the feed live.

Buddy remembers up to four computers. Reconnecting uses the same entry. A legacy **USB computer** entry learns the computer name on its next authenticated wireless feed when the name is unique. Plugging a cable in does not pair a computer.

On Freenove, open **ORC** → **Pairing** to see names and connection status. The active computer is highlighted. Tap a name to switch when its next valid snapshot arrives. When switching from USB to another computer, Buddy releases USB and uses Bluetooth. For another computer on Wi-Fi, choose Wi-Fi first. Tap **Cancel** on the waiting row to stay on the current computer. Tap **…** to manage a computer. On CYD, stop the previous bridge before switching and tap the name to manage it. To revoke access, choose **Forget computer** if shown, then hold **Forget**.

If pairing ends after Buddy saves the computer but before the terminal confirms it, forget that entry and pair again.

The adapter keeps one device key per user in `~/.orc/buddy.key`. Keep it private. To switch devices, use `--replace` with `--pair-ble`. This replaces the local key after verification. Forget the computer on the previous device separately.

### Recover access over USB

Run `python radio.py --pair COM3` with the serial bridge stopped. This replaces **all** trusted computers with the USB computer, clears Wi-Fi settings and restarts Buddy. Anyone with physical USB access can do this.

### Choose a connection on Freenove

Open **Settings → Pairing → Connection**. **Auto** starts at every boot. An active USB feed turns both radios off. Otherwise Buddy tries Bluetooth for 40 seconds, then a saved Wi-Fi network for 55 seconds. It keeps the working radio on and the other one off. When a Wi-Fi feed ends it returns to Bluetooth. A charging cable alone does not claim the feed.

**USB**, **Bluetooth** and **Wi-Fi** select just that transport. **Disconnect** stops feeds without forgetting computers or network settings. Tap **Auto** to resume. Adding a computer starts Bluetooth. Select **Auto** again after pairing to use automatic switching.

To enable automatic USB on a computer, stop its bridge, connect the already paired Freenove by data cable, then run `python radio.py --bind-usb COM3` with the verified serial port. Restart the background bridge. It remembers a fingerprint of the USB serial number and authenticates the device using the existing pairing key. Close the background bridge before opening the port in another program.

### Connect over Wi-Fi

For a paired Buddy, stop the bridge and run `python radio.py --ble --setup-wifi` to configure Wi-Fi over encrypted Bluetooth. To configure it during USB pairing, use `python radio.py --pair COM3 --setup-wifi` and enter a 2.4 GHz network and password at the prompts. The board shows its address when offline. Run `python radio.py --wifi <device-ip>`. The computer connects to TCP port 7718 on the board. Use a trusted network. USB recovery without `--setup-wifi` clears the saved network and all previous pairings. The pairing key and Wi-Fi settings are stored in device flash without hardware-backed encryption.

On **CYD**, saving a network restarts Buddy in Wi-Fi mode. Read its IP on Home and run `python radio.py --wifi <device-ip>`. To switch back, tap **ORC → Pairing → Use BLE** even if the network is unavailable. To use the saved network again, tap **ORC → Pairing → Use Wi-Fi**. Switching restarts the board and keeps trusted computers. USB works in either mode. To change the password, switch back to BLE and repeat setup.

### Run the bridge

For automatic recovery on a trusted network with Freenove, run `python radio.py --ble --fallback-wifi <device-ip>`. The bridge starts on Bluetooth. After a disconnect or timeout it tries the other link, authenticates again and stays on the working link. It never retries a tap across connections. Check ORC before repeating an interrupted decision. Bluetooth discovery and timeouts can take tens of seconds. Use Wi-Fi directly if Bluetooth is unreliable.

Use one bridge per trusted computer on Freenove and only one bridge at a time on CYD. The adapter authenticates Buddy before launching `bridge/cli.ts --stdio` with Bun. Pass `--project <id>` to limit visibility. Wireless mode retries automatically. Restart the USB bridge after unplugging. See the [bridge options and protocol](docs/protocol.md).

### Automatic updates from a trusted computer

Automatic updates are off by default. First install firmware with a trusted release public key using USB or the [manual OTA procedure](#update-firmware-over-the-air). Run the wireless PC bridge from the matching checkout. Builds with an empty `src/release_key.inc` and bench builds support manual updates only.

1. On Buddy, open **ORC → Pairing**. Tap **…** next to the chosen computer on Freenove or tap the computer name on CYD.
2. Hold **On 1s** and release. Check that **Auto updates: On** appears. This selects one computer and replaces any previous selection. It uses the existing pairing key.
3. To stop automatic updates, hold **Off 1s** on that screen. Forgetting the computer or replacing the pairings over USB also revokes access.

The active wireless bridge checks [Buddy releases](https://github.com/niradler/orc-buddy/releases) on an eligible dashboard refresh, at most once every six hours while the process runs. Only the latest stable release with a valid signature, a newer release number and a matching board image qualifies. A beta or a ZIP with a checksum alone cannot install automatically. The PC downloads and verifies the candidate while the dashboard stays connected.

Buddy rechecks permission and the release signature before it writes. It waits for Home, a minute without touch, a fresh feed, no active work, unread alerts or pending actions, and working touch and audio. Freenove also requires a USB data host or an estimated battery voltage of 3.75–4.35 V. Keep power connected during the update. The bridge reconnects and checks the running release, build and slot. If a write fails, that release number is blocked from automatic retry. Check the device before using manual recovery. See [preparing signed releases](docs/firmware.md#prepare-a-signed-automatic-update).

### Update firmware over the air

Use OTA when there is no USB data cable. Keep Buddy powered and stop any running bridge, including the background bridge. Wait for the display to return to offline Home. The board must already have OTA-capable firmware and this computer must be [paired](#trust-a-computer-over-bluetooth). Install the [radio dependencies](#wireless-pairing) first.

1. **Identify the target.** Use Wi-Fi if Buddy shows a reachable IP address. Otherwise use BLE if Buddy is in Bluetooth mode. On CYD, [switch radios](#connect-over-wi-fi) if needed. Keep only the intended Buddy in range for BLE discovery.
2. **Check the running firmware.** Run the matching `--check` command below. Confirm `board`, note `app_slot` and check that `ota_size` is positive. If OTA support is missing, install the current firmware over USB first.
3. **Build from trusted source.** For a board reporting `cyd-st7789`, run `pio run -e cyd-st7789`. Substitute the exact reported [board environment](#choose-your-board) in the build and file path. Use only the production `firmware.bin` for that profile.
4. **Send the update.** Choose one row. Replace the example IP with the address on Buddy.

| Connection | Check before and after | Install |
| --- | --- | --- |
| Wi-Fi | `python radio.py --wifi 192.0.2.10 --check` | `python radio.py --wifi 192.0.2.10 --update .pio/build/cyd-st7789/firmware.bin` |
| Bluetooth | `python radio.py --ble --check` | `python radio.py --ble --update .pio/build/cyd-st7789/firmware.bin` |

Home stays visible while the computer finds and authenticates Buddy. Use the current Wi-Fi address when available to avoid Bluetooth discovery. Wait for the terminal to confirm that Buddy drew the prompt. Older versions may only report that the offer was sent.

Match the board name and all 12 hash characters on the display and in the terminal. If they match, hold **Install** for one second and release. Otherwise tap **Cancel**. With current firmware and `radio.py`, you have **three minutes** from the first complete prompt frame. The firmware already running on Buddy controls this countdown, so an upgrade from a one-minute version still gives you one minute. Older updaters can disconnect early. If Home stays visible, check the connection and running version before trying again. BLE can take several minutes. Keep power connected through the restart.

Run the same check again, using the new IP if it changed. Confirm the same board, the other app slot and `updating: false` before restarting the bridge. An interrupted write leaves the original slot selected. If the final acknowledgement is lost, check which slot booted before doing anything else. Use [USB recovery](docs/firmware.md#build-and-flash-from-source) if neither paired connection works.

### Start automatically at sign-in

This works on Windows and macOS. Pair Buddy first and stop any foreground bridge. Install the radio dependencies in a virtual environment named `.venv` in this checkout, or pass `--python <path>` to the installer. Use a stable checkout and Bun installation. The bridge uses your local ORC profile. A variable set only in the current terminal will not reach the background bridge.

```sh
bun run buddy install
bun run buddy status
bun run buddy uninstall
```

Install starts one background bridge immediately and at each sign-in. On an enrolled Freenove, add `--wifi <device-ip>` for USB → Bluetooth → Wi-Fi recovery. Without USB enrollment, this flag retains Wi-Fi first with Bluetooth fallback. Omit the flag to skip Wi-Fi. Include `--project <id>` to restrict the feed. Reinstall with the desired options after moving the checkout, changing interpreters or changing the board address. The startup entry runs as you without storing a password or ORC secret. It contains local paths and optional device IP and project ID. Keep this checkout trusted.

Buddy does not need to be nearby. The bridge retries connection errors itself and connects when Buddy appears. Status reports the last authenticated feed acknowledgment and stops reporting online after 30 seconds without one. The latest timestamp, transport, process ID, event, latency and error type are kept in `~/.orc/buddy-status.json`. Uninstall stops the bridge and preserves pairing. The bridge needs the computer awake, the user signed in and ORC available.

**Windows** checks every minute and starts the worker if it has stopped. Duplicate starts are ignored. If Bluetooth discovery hangs for 45 seconds, the supervisor restarts the worker on the configured Wi-Fi address, or on Bluetooth if no address was provided. This deadline ends before a device connection begins.

**macOS** requires the Xcode Command Line Tools (`xcode-select --install`). Install builds a small **ORC Buddy** app in `~/.orc` because macOS grants Bluetooth access to apps, and adds a LaunchAgent that restarts the worker if it stops. macOS asks for Bluetooth access, and for folder access if the checkout is in Documents, Desktop or Downloads. Allow both. To change them later, open **System Settings → Privacy & Security**. If several Buddies are nearby, the bridge skips the ones that don't answer with this computer's key. While no paired Buddy is in range, a Bluetooth-only bridge scans for 20 seconds, then waits 20 seconds. Logs are in `~/.orc/logs/buddy.log`.

When you run `radio.py` yourself on macOS, Bluetooth access belongs to the terminal app. If Python stops with `Abort trap: 6`, that app cannot request Bluetooth access. Use Terminal instead.

### Change device settings

To change settings, stop the bridge first. For example, run `python radio.py --ble --volume 65 --no-mute --chime` to test the speaker. Use `--mute` to silence it. Volume ranges from 0 to 100 and persists across restarts. Buddy always starts muted. Use `--theme follow`, `--theme charcoal`, `--theme black` or `--theme light` to save a theme. Use `--brightness 75` (1–100, saved across restarts), `--orientation landscape` or `--orientation portrait` to control the display. On CYD, use `--sleep` or `--no-sleep` for the backlight. On Freenove, `--sleep` disconnects the radio after acknowledgment. Wake it locally before sending more commands. Use `--check` to see device status. Only Freenove measures battery voltage. Its battery percentage is a voltage-based estimate and may read high on USB power.

## Verify a build

Follow the [development and verification checklist](AGENTS.md).
