# ORC Buddy

Review [ORC](https://github.com/niradler/orc) notifications and answer requests on a Freenove FNK0104B or a supported 2.8-inch Cheap Yellow Display (CYD). This repository includes the firmware, bridge, simulator and wireless adapter. The bridge uses the published `@orcai/sdk` and ORC API. It needs no custom ORC build.

## Choose your board

All three profiles share the same Home, Inbox, Feed and confirmation screens. Choose the firmware by board and LCD controller. The number of USB sockets is only a clue.

| Board | PlatformIO environment | Connection | Display defaults |
| --- | --- | --- | --- |
| Freenove FNK0104B, ESP32-S3 | `fnk0104b` | USB, Bluetooth or Wi-Fi | 100% brightness, inversion on |
| 2.8-inch ESP32 CYD, ILI9341 | `cyd` | USB + Bluetooth or Wi-Fi | 60% brightness, inversion on |
| 2.8-inch ESP32 CYD, ST7789 (often dual USB) | `cyd-st7789` | USB + Bluetooth or Wi-Fi | 60% brightness, inversion off |

The CYD profiles support classic 4 MB ESP32 boards with XPT2046 resistive touch. All boards support USB, Bluetooth, Wi-Fi and the same sound controls. CYD uses one radio at a time. Freenove has capacitive touch, battery readings and concurrent radios. All three profiles support [Bluetooth Low Energy (BLE) pairing](#trust-a-computer-over-bluetooth) and automatic Bluetooth startup on Windows.

1. Get the [source checkout](#build-firmware-from-source) and [flash the matching firmware](docs/firmware.md). The Freenove release bundle is for `fnk0104b` only.
2. Run `bun install --frozen-lockfile`, then `bun run buddy --list-ports` to find the board.
3. [Try the offline demo](#try-a-safe-demo) or [connect to ORC](#connect-to-orc).

**Switching devices?** Stop the previous bridge and recheck the port. Windows can reuse a COM number when you swap boards. If two adapters look identical, connect one at a time to identify them. Each USB bridge process opens one port.

## Connect to ORC

Install Bun 1.4 or later. Windows USB also requires Node.js on PATH.

Start ORC. Supply its existing `ORC_API_SECRET` through the environment for the default local server at `http://127.0.0.1:7700`. For a different endpoint, set `ORC_API_BASE` to the server origin and provide `ORC_BUDDY_TOKEN` securely. The token takes precedence. Keep credentials out of shell history and Git.

Connect Buddy by USB and run `bun run buddy --list-ports`. Replace `COM3` with the verified port and keep the bridge running.

```sh
bun run buddy --device COM3
```

The display shows live session counts, active work, daily token usage and alerts. Tap **Inbox** to review an item. Tap **Feed** to review notifications and mark one read. The badge shows the total unread count. Buddy puts unread items first within the latest 50 notifications. Buddy starts muted. On a CYD, connect a speaker to the amplified **P4** output. Firmware can detect the audio driver but cannot tell if a speaker is attached. Tap **Muted** for a short chime and audible alerts, or **Sound** to mute again. A disconnected Buddy clears its live view after 30 seconds without a fresh snapshot.

## Device settings

Tap **ORC ☰** in the top left to open **Settings**, even when offline. Tap **Back** to close it. Opening Settings cancels an unfinished confirmation and restarts the request review. If a response is being sent, wait for its result first.

- **Rotate** switches between portrait and landscape. **Invert colors** toggles the panel colors. Buddy remembers both settings after a restart.
- Use **−** and **+** to adjust **Brightness** for the current session. **Sleep** turns the screen off. Tap the screen to wake it.
- **Pairing** opens the trusted computer list. Tap **Add PC** to pair over Bluetooth on any supported board.

## Build firmware from source

Back up the board first. Install PlatformIO Core and update the bridge and firmware together. This example targets the ILI9341 CYD on COM3. Replace `cyd` in both commands with your [board's environment](#choose-your-board) and `COM3` with the verified port.

```sh
git clone https://github.com/niradler/orc-buddy.git
cd orc-buddy
pio device list
pio run -e cyd
pio run -e cyd -t upload --upload-port COM3
```

Close the serial monitor before starting the bridge. Run `bun run buddy --simulate` to preview live data in a terminal. **Simulator actions affect real requests.**

## Try a safe demo

Stop the live bridge. Run `bun run demo COM3`, open **Inbox**, choose **Allow** or **Deny** and hold to confirm. Answer the colour question and watch the terminal record both choices. This demo keeps sample data in memory and never contacts ORC or runs commands. Stop with Ctrl+C and restart to replay.

For Bluetooth, pair first and run `python radio.py --ble --bridge bun bridge/demo.ts`. Use `bun run demo --check` to test without hardware.

## Answer a request

1. Open **Inbox**. Use **Next** and **Prev** to move between requests.
2. If **Read more** appears, tap through every page. Rotating the screen restarts the review. For a permission, check the action and choose **Allow** or **Deny**. For a single-choice question, use **>** to cycle through options and tap the one you want.
3. Check the confirmation screen. Hold the action for one second and release. Wait for **Saved in ORC**. **Waiting for ORC** means your response is still pending. If you see **Verify in ORC** or **Check ORC**, check the original request there. Buddy blocks repeat submissions while the item remains on screen.

Text that cannot be shown completely, complex actions, free text, multiple selections and native terminal waits require review in ORC. Secret questions stay off the device. Commands and notifications may still contain sensitive text. Anyone holding a paired Buddy can act on displayed requests. Keep the device and its USB connection trusted. Restrict a bridge with `--project <id>` to avoid showing unrelated work. Account-wide token usage is hidden in this mode.

## Wireless pairing

Stop any running bridge first. Keep only the target Buddy powered during Bluetooth discovery. Update the firmware and `radio.py` together so large CYD inboxes transfer in small encrypted pieces. From the `orc-buddy` checkout, use Python 3.11 or newer in a virtual environment and run `python -m pip install -r requirements.txt`.

### Trust a computer over Bluetooth

1. Tap **ORC ☰** → **Pairing** → **Add PC**. You have 90 seconds to start pairing.
2. On the new computer, run `python radio.py --pair-ble --name "Studio laptop"`. Give each computer a distinct name.
3. Check that the name and all six digits match on both screens. If anything differs or you didn't start pairing, tap **Deny**. If they match, hold **Allow** for one second and release within a minute.
4. Wait for **Trusted** in the terminal. Run `python radio.py --ble --check` to check the connection, then `python radio.py --ble` to keep the feed live.

Buddy remembers up to four computers. Stop the previous bridge before switching computers. Tap **ORC ☰** → **Pairing**, select a computer and hold **Forget** to revoke access. If pairing ends after Buddy saves the computer but before the terminal confirms it, forget that entry and pair again.

The adapter keeps one device key per user in `~/.orc/buddy.key`. Keep it private. To switch devices, use `--replace` with `--pair-ble`. This replaces the local key after verification. Forget the computer on the previous device separately.

### Recover access over USB

Run `python radio.py --pair COM3` with the serial bridge stopped. This replaces **all** trusted computers with the USB computer, clears Wi-Fi settings and restarts Buddy. Anyone with physical USB access can do this.

### Connect over Wi-Fi

For a paired Buddy, stop the bridge and run `python radio.py --ble --setup-wifi` to configure Wi-Fi over encrypted Bluetooth. To configure it during USB pairing, use `python radio.py --pair COM3 --setup-wifi` and enter a 2.4 GHz network and password at the prompts. The board shows its address when offline. Run `python radio.py --wifi <device-ip>`. The computer connects to TCP port 7718 on the board. Use a trusted network. USB recovery without `--setup-wifi` clears the saved network and all previous pairings. The pairing key and Wi-Fi settings are stored in device flash without hardware-backed encryption.

On **CYD**, saving a network restarts Buddy in Wi-Fi mode. Read its IP on Home and run `python radio.py --wifi <device-ip>`. To switch back, tap **ORC → Pairing → Use BLE** even if the network is unavailable. To use the saved network again, tap **ORC → Pairing → Use Wi-Fi**. Switching restarts the board and keeps trusted computers. USB works in either mode. To change the password, switch back to BLE and repeat setup.

### Run the bridge

For automatic recovery on a trusted network with Freenove, run `python radio.py --ble --fallback-wifi <device-ip>`. The bridge starts on Bluetooth. After a disconnect or timeout it tries the other link, authenticates again and stays on the working link. It never retries a tap across connections. Check ORC before repeating an interrupted decision. Bluetooth discovery and timeouts can take tens of seconds. Use Wi-Fi directly if Bluetooth is unreliable.

Use one bridge at a time. The adapter authenticates Buddy before launching `bridge/cli.ts --stdio` with Bun. Pass `--project <id>` to limit visibility. Wireless mode retries automatically. Restart the USB bridge after unplugging. See the [bridge options and protocol](docs/protocol.md).

### Update firmware over the air

Install the OTA-capable firmware once by [USB](docs/firmware.md) and pair the board. After that, use an application image you built from trusted source. Stop any running bridge and wait for offline Home. Keep Buddy powered until it restarts.

For a CYD with an ST7789 panel in Wi-Fi mode, replace the example address with the address on Home.

```sh
pio run -e cyd-st7789
python radio.py --wifi 192.0.2.10 --update .pio/build/cyd-st7789/firmware.bin
```

For Bluetooth use `--ble` in place of `--wifi <device-ip>`. Large transfers can take much longer over BLE. Choose the matching [board environment](#choose-your-board) in both commands. Use the production `firmware.bin` alone. Bootloaders, partition tables, combined flash images and bench builds are unsuitable.

Match the 12 characters on Buddy and the terminal. Hold **Install** for a second to approve, or tap **Cancel**. An update writes the inactive app slot. An incomplete transfer leaves the running firmware selected. After reboot, use `--check` over the same transport and verify the board before starting the bridge again. Keep USB available for recovery. The paired link and image hash protect the transfer. They cannot establish who published the file.

### Start automatically on Windows

Pair Buddy first and stop any foreground bridge. Install the radio dependencies in a virtual environment named `.venv` in this checkout, or pass `--python <path-to-python.exe>` to the installer. Use a stable checkout and Bun installation. Make sure the usual ORC credentials are available to your Windows user at sign-in. A variable set only in the current terminal will not reach Task Scheduler.

```powershell
bun run buddy install
bun run buddy status
bun run buddy uninstall
```

Install starts one windowless bridge immediately and at each Windows sign-in. On Freenove, add `--wifi <device-ip>` to the install command to start on Wi-Fi and try Bluetooth if the link drops. Omit the flag for Bluetooth only. Include `--project <id>` to restrict the feed. Reinstall with the desired options after moving the checkout, changing interpreters or changing the board address. The task uses your interactive account without storing a password. The task definition contains local paths and optional device IP and project ID. Keep this checkout trusted.

Windows checks every minute and starts the worker if it has stopped. Duplicate starts are ignored. The bridge retries connection errors itself. Status reports the last authenticated feed acknowledgment and stops reporting online after 30 seconds without one. The latest timestamp, transport, process ID, event and latency are kept in `~/.orc/buddy-status.json`. Uninstall stops the task and preserves pairing. The bridge needs the PC awake, the user signed in and ORC available.

### Change device settings

To change settings, stop the bridge first. For example, run `python radio.py --ble --volume 65 --no-mute --chime` to test the speaker. Use `--mute` to silence it. Volume ranges from 0 to 100 and persists across restarts. Buddy always starts muted. Use `--brightness 75` (1–100), `--orientation landscape` or `--orientation portrait`, and `--sleep` or `--no-sleep` to control the display. A tap wakes the display. Use `--check` to see device status. Only Freenove measures battery voltage. Its battery percentage is a voltage-based estimate and may read high on USB power.

## Verify a build

Follow the [development and verification checklist](AGENTS.md).
