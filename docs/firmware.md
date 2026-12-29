# Flash ORC Buddy

## Choose a board

All profiles use a 240×320 panel. Check the actual controller and wiring. USB connector count is a clue and the USB serial adapter cannot identify the panel.

| PlatformIO environment | Hardware | Touch | Links | Default colors and backlight |
| --- | --- | --- | --- | --- |
| `fnk0104b` | Freenove FNK0104B, ESP32-S3, 16 MB flash, 8 MB octal PSRAM, ILI9341 | FT6336U | USB, BLE, Wi-Fi | Inversion on, 50% |
| `cyd` | ESP32-2432S028R, classic ESP32, 4 MB flash, ILI9341 | XPT2046 | USB + BLE or Wi-Fi | Inversion on, 50% |
| `cyd-st7789` | Classic 4 MB CYD with ST7789, often dual USB | XPT2046 | USB + BLE or Wi-Fi | Inversion off, 50% |

Freenove uses the ES8311, powers only the selected radio and measures battery voltage through its onboard divider. The standard CYD routes DAC2 on GPIO26 to its amplified P4 speaker connector. It has no dedicated battery sensing circuit. See the [CYD pinout](https://github.com/witnessmenow/ESP32-Cheap-Yellow-Display/blob/main/PINS.md) and [schematic](https://www.ardboard.com/downloads/ESP32_2432S028R_Schematics.pdf).

Both CYDs start with Bluetooth and switch to Wi-Fi after [network setup](../README.md#connect-over-wi-fi). Switching radios in **ORC → Pairing** restarts the board. USB stays available in either mode. Both CYD builds draw a 16-color screen in four strips and parse USB, Bluetooth and Wi-Fi frames in place. This leaves room for a complete 64 KiB inbox without PSRAM. Tap **ORC** then **Pairing** to [trust a computer over Bluetooth](../README.md#trust-a-computer-over-bluetooth). Use a stylus or steady pressure on its resistive screen.

## Verify the dashboard after an update

1. Check the upload hashes. With the bridge stopped and Home idle, run the `--both` check below. It restores the original orientation. On a CYD, check colors and touch on the panel as well. USB status can confirm driver initialization only.
2. Start the [USB bridge](../README.md#connect-to-orc). Open **Plans**, select a window, then open **Sessions**. With 15 recent sessions and no extra pinned work, expect three pages of five. A session can show totals before its cache reading arrives.
3. Open **ORC → Appearance** and select **Light**, **Black** and **Charcoal**. Check text, provider icons and status colors in both orientations. Select **Follow ORC** to return to the workspace theme. On CYD, check the diamond rotates after 20 quiet minutes on connected Home until a tap or new work.
4. Change brightness, restart the board and check that the value and selected plan persist after reconnecting. Restore your preferred settings. Use the [offline demo](../README.md#try-a-safe-demo) for practice decisions. Actions on the live bridge reach ORC.
5. On Freenove, check **Mic wake** beside **Rotate** in both orientations. With **Off**, a clap should leave the 20-minute screensaver running. Select **Medium**, restart and confirm the setting. Test a clap after a second of quiet on the screensaver. Compare Low and High at the same distance. Both CYDs should still show a full-width Rotate row.
6. Connect a USB data host while the Freenove screensaver is active. Verify it returns to Home and stays there past both idle thresholds. Unplug and check that the screensaver starts after 20 quiet minutes and deep sleep after 60 quiet minutes total. Check current draw, loss of the radio link and no wake on a clap. Tap to wake and confirm a fresh boot, no accidental action and a restored bridge. Repeat with manual **Sleep** and a short BOOT press. Verify a held wake touch does nothing until released.

## Choose the update connection

| Situation | Update path |
| --- | --- |
| First install, recovery, partition change or bench build | Use a USB data cable and the correct board profile. |
| Existing Buddy connected by USB | Use the verified serial port and the PlatformIO upload command below. |
| Existing Buddy without a data cable | Use [paired OTA](../README.md#update-firmware-over-the-air) over Wi-Fi if reachable, otherwise over active BLE. |

For OTA, verify the running profile and inactive slot capacity before sending the production app. Keep the bootloader, partition table and combined flash images out of the OTA command. The paired connection authenticates the computer. The hash verifies the file transfer. Only install images you trust.

## Build and flash from source

Flashing replaces existing software. Back up the complete flash privately. Stop serial monitors and bridges. Use a data cable, check the USB port and select just one environment. If two adapters look identical, connect them one at a time. Run these commands in the checkout with PlatformIO Core installed. Replace `COM3` and `cyd` throughout with your port and environment. On macOS, use the `/dev/cu.` port name.

```sh
pio device list
pio run -e cyd
pio run -e cyd -t upload --upload-port COM3
python .agents/skills/buddy-device/scripts/check.py --board cyd --port COM3 --both
bun run demo COM3
```

The optional check requires pyserial. It verifies the local build and the running profile, rotates from idle Home and restores the layout. Check upload hashes, then test **Requests** and **Notifications** with the offline demo. Stop the demo before running the [USB bridge](../README.md#connect-to-orc).

Tap **ORC** to open [Settings](../README.md#device-settings). Choose **Rotate** or **Invert colors** and tap **Back** when finished. Brightness starts at 50% on a fresh install. Rotation, inversion and the selected brightness survive restarts and normal firmware updates. If the display is blank or distorted, verify the panel and wiring before changing profiles. Both CYD profiles use the same MCU and a successful upload cannot distinguish them.

## Prepare a signed automatic update

The release owner uses the project's Python environment, with PowerShell 7.2 or later on Windows. On macOS, use `sign_release.py`. Keep signing separate from operating a bridge. The public key in `src/release_key.inc` is shared by the bridge and firmware. An empty string disables automatic updates.

* For a new publisher only, run `./sign-release.ps1 -Initialize` once from a trusted checkout. This creates a P-256 key protected by Windows DPAPI for the current user in `~/.orc/buddy-release.dpapi`. The tool refuses to replace an existing key or pin. Protect the signing account and preserve its recovery material privately. Other processes running under that account can use DPAPI too. Never distribute the private file.
* On macOS, `python sign_release.py --initialize` does the same for a new publisher and keeps the key in your login Keychain. To sign for the key that is already pinned, run `python sign_release.py --import-key` and paste its Base64-encoded PKCS#8 DER. The tool accepts only the pinned key and refuses to replace a saved one. Other processes running as you may be able to read it.
* Ship the public pin to devices and bridges through a trusted initial installation. A key change requires another trusted installation. Increment `BUDDY_RELEASE` in `src/release.h` before each stable release. Release numbers are positive 32-bit integers and must increase even for a replacement build.
* Build clean production profiles with bench flags unset. For each profile run the local image check, then `./sign-release.ps1 -Board fnk0104b -Python ./.venv/Scripts/python.exe` on Windows or `python sign_release.py --board fnk0104b` on macOS, with the matching board name. The signer checks the production marker, release identity, pin, image size and checksum. It writes `buddy-fnk0104b.bin` and `buddy-fnk0104b.json` under `.pio/build/fnk0104b/`. Use the corresponding pairs for CYD.
* After review, attach both files for each supported board to the same stable GitHub release in `niradler/orc-buddy`. Use a tag such as `v1.2.3`. The script never publishes. Never include a bootloader, partition image or credentials in an OTA asset.

Before rollout, test on a spare board with a separate signing identity. Verify manual mode, opt-in, revocation, a different paired computer, an interrupted write, a newer valid release and a reboot into the opposite slot. Never use a test signing key for release builds.

For GitHub Actions signing, the repository secret `BUDDY_RELEASE_SIGNING_KEY` holds Base64-encoded PKCS#8 DER. Only a trusted release job should receive it. Import it in memory, compare the derived public key with the checked-in pin, and sign the [canonical manifest](protocol.md#signed-automatic-updates). Never give the secret to pull-request code or include it in commands, logs, caches or artifacts. The bridge needs only the public pin. The local signing tools use Windows DPAPI or the macOS Keychain and never call GitHub. Keep separate recovery material because GitHub only returns secret metadata.

## Install a Freenove release bundle

Use the FNK0104B bundle from [Releases](https://github.com/niradler/orc-buddy/releases) only with that board. Classic ESP32 uses a different bootloader offset. Use the source instructions above for CYD.

Extract the firmware ZIP and open a terminal in that folder. Check the files against `SHA256SUMS` using `sha256sum -c SHA256SUMS`, `shasum -a 256 -c SHA256SUMS` on macOS, or compare the output of `Get-FileHash *.bin` in PowerShell. Install esptool in a Python virtual environment and check the target. Replace `COM3` with your port throughout.

```sh
python -m pip install "esptool>=4.8,<5"
python -m esptool --chip esp32s3 --port COM3 flash_id
```

**First install** or switching from different firmware uses four files. This writes the bootloader, partition table, boot selection and application. Existing settings from other firmware may be incompatible.

```sh
python -m esptool --chip esp32s3 --port COM3 write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

**Application-only USB update for Freenove.** The command below assumes the same partition layout and `app0` selected. OTA alternates slots. If `app1` is selected or the current slot is unknown, use the [PlatformIO USB procedure](#build-and-flash-from-source) instead. Keep the bridge and firmware on matching versions.

```sh
python -m esptool --chip esp32s3 --port COM3 write_flash 0x10000 firmware.bin
```

Wait for hash verification and restart. The display should show the disconnected screen until you start a bridge. Return to the [quick start](../README.md) to connect. For recovery, reconnect USB, close any process holding the port and recheck the board model and flash size before trying again. Avoid USB pairing unless you intend to replace every trusted computer.

## Maintain the board profiles

Keep shared flags and pinned dependencies in `[env]` in [platformio.ini](../platformio.ini). Extend `cyd_base` for a different controller on the same wiring. For a new hardware family, define the MCU, partitions, display pins, source filter and dependencies in its environment. Set capabilities, touch pins and brightness in [board.h](../src/board.h). All profiles use `link.cpp` and `trust.cpp`. Set `board::concurrentRadios` according to the runtime RAM budget. The classic ESP32 releases Bluetooth controller memory for Wi-Fi until the next boot. Profiles without PSRAM also compile `usb.cpp` and share two bounded buffers across USB, BLE and Wi-Fi. One holds the visible snapshot while the next is assembled. A filtered read identifies each complete message before parsing it. Commands use a small document so a status poll cannot replace the visible inbox. The larger document is reserved for snapshots. PSRAM profiles copy snapshot strings into the document. Size the sprite and JSON pools together, then check free and largest byte-addressable heap blocks during pairing and a full inbox transfer.

Each touch driver returns portrait pixels through [touch.h](../src/touch.h). Keep rotation, drawing, request review and actions shared. New resolutions require layout and hit-test work. The sprite reuses its allocation across rotations, so recheck geometry and LCD readback when upgrading TFT_eSPI.

```sh
pio run -e fnk0104b -e cyd -e cyd-st7789
```

Use one PlatformIO invocation for the build matrix. Plain `pio run` retains the Freenove default. Run the [device checks](../.agents/skills/buddy-device/SKILL.md) on the selected board before claiming hardware support. Never distribute bench builds.
