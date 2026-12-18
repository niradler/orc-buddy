# ORC Buddy

This repository contains the touchscreen firmware and wireless adapter. Install [ORC](https://github.com/niradler/orc) with the `orc buddy` command and flash the firmware below before connecting. Until [ORC PR #517](https://github.com/niradler/orc/pull/517) ships, use its source checkout with Bun dependencies installed. Run `bun packages/cli/src/index.ts buddy --help` from that checkout to verify the command.

Connect a Freenove FNK0104B to your computer by USB. Run `orc buddy --list-ports`, then start the bridge with the port you found.

```sh
orc buddy --device COM3
```

The display shows live session counts, active work, daily token usage and alerts. Tap **Inbox** to review an item. Tap **Feed** to review notifications and mark one read. The badge shows the total unread count. Buddy puts unread items first within the latest 50 notifications. Buddy starts muted. Tap **Muted** for a short chime and audible alerts, or **Sound** to mute again. A disconnected Buddy clears its live view after 30 seconds without a fresh snapshot.

Tap **ORC** in the top left to switch between portrait and landscape, even when offline. Buddy remembers the layout after a restart. Turning the display during confirmation cancels the selection. Review the request again to send a response.

## Install the firmware

Update the ORC bridge before flashing Buddy. This target is the 2.8-inch, 240×320 ILI9341 ESP32-S3 with FT6336U capacitive touch, 16 MB flash and 8 MB octal PSRAM. Other boards can use different wiring.

Back up the existing firmware and verify the port before flashing. With PlatformIO Core installed, clone the device repository and build the firmware. Replace `COM3` with the port you verified.

```sh
git clone https://github.com/niradler/orc-buddy.git
cd orc-buddy
pio run
pio run --target upload --upload-port COM3
```

Close other serial monitors before starting the bridge. For USB, use the npm or Bun installation with the native serial binding. On Windows, install Node.js on your PATH as well. Bun uses a Node.js helper for serial I/O. The standalone binary can run the simulator or a standard input/output adapter.

## Try a safe demo

From the ORC repository root with Bun dependencies installed, run `bun scripts/buddy-demo.ts COM3` instead of the live bridge. The demo creates a test approval and a colour choice in a temporary, in-memory ORC database. Neither choice runs a command. The terminal shows the recorded responses. Run it again to start over. For Bluetooth, use `python ../orc-buddy/radio.py --ble --bridge bun scripts/buddy-demo.ts` after pairing, with the two repositories side by side. The adapter restarts the demo when it ends. Stop it with Ctrl+C.

## Answer a request

1. Open **Inbox**. Use **Next** and **Prev** to move between requests.
2. For a permission, check the action and choose **Allow** or **Deny**. For a single-choice question, use **>** to cycle through options and tap the one you want.
3. Check the confirmation screen. Hold the action for one second and release. Wait for **Saved in ORC**. **Waiting for ORC** means your response is still pending. If you see **Verify in ORC** or **Check ORC**, check the original request there. Buddy blocks repeat submissions while the item remains on screen.

Long or unsupported text, complex actions, free text, multiple selections and native terminal waits require review in ORC. Secret requests stay off the device. Anyone holding a paired Buddy can act on displayed requests. Keep the device and its USB connection trusted. Restrict a bridge with `--project <id>` to avoid showing unrelated work. Account-wide token usage is hidden in this mode.

## Wireless pairing

Stop any running bridge first. From the `orc-buddy` checkout, use Python 3.11 or newer in a virtual environment and run `python -m pip install -r requirements.txt`.

### Trust a computer over Bluetooth

![Trusted computers in portrait](docs/portrait-trusted.png) ![Add a PC in landscape](docs/wide-pair.png)

1. Hold **ORC** for a second and release. Tap **Add PC** in **Trusted computers**. You have 90 seconds to start pairing.
2. On the new computer, run `python radio.py --pair-ble --name "Studio laptop"`. Give each computer a distinct name.
3. Check that the name and all six digits match on both screens. If anything differs or you didn't start pairing, tap **Deny**. If they match, hold **Allow** for one second and release within a minute.
4. Wait for **Trusted** in the terminal. Run `python radio.py --ble --check` to check the connection, then `python radio.py --ble` to keep the feed live.

Buddy remembers up to four computers. Stop the previous bridge before switching computers. Hold **ORC**, tap a computer and hold **Forget** to revoke its access. If pairing ends after Buddy saves the computer but before the terminal confirms it, forget that entry and pair again.

The adapter keeps one device key per user in `~/.orc/buddy.key`. Keep it private. To switch devices, use `--replace` with `--pair-ble`. This replaces the local key after verification. Forget the computer on the previous device separately.

### Recover access over USB

Run `python radio.py --pair COM3` with the serial bridge stopped. This replaces **all** trusted computers with the USB computer, clears Wi-Fi settings and restarts Buddy. Anyone with physical USB access can do this.

### Connect over Wi-Fi

For a paired Buddy, stop the bridge and run `python radio.py --ble --setup-wifi` to configure Wi-Fi over encrypted Bluetooth. To configure it during USB pairing, use `python radio.py --pair COM3 --setup-wifi` and enter a 2.4 GHz network and password at the prompts. The board shows its address when offline. Run `python radio.py --wifi <device-ip>`. The computer connects to TCP port 7718 on the board. Use a trusted network. USB recovery without `--setup-wifi` clears the saved network and all previous pairings. The pairing key and Wi-Fi settings are stored in device flash without hardware-backed encryption.

### Run the bridge

Use one bridge at a time. The wireless adapter authenticates the device, then launches `orc buddy --stdio`. Pass `--project <id>` to the adapter to limit visibility. For a source checkout use `python radio.py --ble --bridge bun ../orc/packages/cli/src/index.ts`. Stop with Ctrl+C. If USB disconnects, start the bridge again once the port returns.

To change settings, stop the bridge first. For example, run `python radio.py --ble --volume 65 --no-mute --chime` to test the speaker. Use `--mute` to silence it. Volume ranges from 0 to 100 and persists across restarts. Buddy always starts muted. Use `--brightness 75` (1–100), `--orientation landscape` or `--orientation portrait`, and `--sleep` or `--no-sleep` to control the display. A tap wakes the display. Use `--check` to see device status. Battery percentage is a voltage-based estimate and may read high on USB power.

## Verify a build

Run `python -m unittest test_radio` and `pio run`. The production build excludes USB test commands. Keep backups, pairing keys, logs and network settings out of Git.
