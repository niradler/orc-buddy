---
name: buddy-device
description: Develop and verify ORC Buddy screen layouts, touch actions, ESP32-S3 firmware, audio, battery and USB, BLE or Wi-Fi behavior on the Freenove FNK0104B and classic ESP32 CYD profiles. Skip for bridge-only edits.
---

# Buddy device

Read only the relevant section. Run commands from the repo root.

## Screen changes

- In `src/main.cpp`, change `Layout`, drawing and hit tests together. Portrait 240×320 uses action/nav Y 214/269. Landscape 320×240 uses 140/189. Buttons are 41 px high. Raw landscape touch maps to (y, 239−x). Verify edge taps, release and drag cancellation.
- Use `bodyFont` (FreeSansBold9) for requests and labels. Font 2 alone is too thin. Reserve the extra stroke in `textWidth`. Measure with the actual font before wrapping, truncating or enabling an action. Restore the canvas font after free-font draws. Test long names, 3-digit badges and 343.5M tokens. Check first/last glyphs, descenders and dividers at desk distance.
- Rehearse with `bun run demo <port>` after stopping other bridges. Check Home → Inbox → Confirm, option cycling, Feed, waiting, offline and both rotations. Tap ORC to open Settings. Verify Rotate, Invert colors, brightness, Sleep and Back. On every board, Pairing opens Trusted computers and Back returns to Settings. A hold on ORC must never activate a setting. Opening Settings cancels confirmation. Verify **Read more** gates decisions until all pages are seen. Restart review on rotation or changed content. Clipped or unsupported request text must force **Review in ORC**. Never shorten a command to make it actionable.
- A short press must send nothing. Hold and release once. Check rapid repeats, a changed request, delayed/wrong sequence replies and a disconnect. Show pending immediately. Match link, command and sequence. Verify exactly one stored response against isolated ORC. Offline demo and injected taps cannot prove that.

## Board checks

Identify the actual port with `pio device list` and `bun run buddy --list-ports`. Check wiring in `platformio.ini` and `src/board.h`, preserve unfamiliar firmware, close serial clients. Flash only the intended device with `pio run -e <board> -t upload --upload-port <port>`. Confirm upload hash. Monitor separately at 115200. Correlate uptime with resets and serial open/close.

```sh
python .agents/skills/buddy-device/scripts/check.py --board <board> --port <port> --both
```

Choose the environment in [the board table](../../../docs/firmware.md). Requires pyserial. Start on idle Home. The check reads status, rotates and restores the original layout. Omit `--both` for read-only status. With no port it checks the local production binary only. It never sends an approval or captures a screen.

For bench work only, set `PLATFORMIO_BUILD_SRC_FLAGS=-DBUDDY_BENCH` in the build process. Use synthetic data. Run the same check with `--bench --both` for 300 LCD samples per layout. Readback checks drawing, not human readability. Unset the flag, rebuild, flash production and rerun the production check. Record SHA, uptime, live link and remaining gaps.

On an offline CYD bench build, run `python .agents/skills/buddy-device/scripts/exercise.py --board <board> --port <port>` for synthetic USB boundary, rotation and decision checks. The script injects a test denial. It has no ORC connection. Verify physical touch and visible colors separately. CYD omits PSRAM frame capture. Check the comparison hook only on bench firmware.

## Radio and power

- One bridge at a time. Prove USB, BLE and Wi-Fi separately on each profile with changing counts and a confirmed action. On CYD, verify a 64 KiB snapshot, orphan fragment rejection, USB recovery and switching back to BLE when Wi-Fi is unreachable. Bench builds use a separate namespace for trust and Wi-Fi. On Freenove, unplug USB for battery proof. Test reconnect after interruption. Distinguish feed latency from tap-to-confirm time and voltage estimates from endurance.
- Compare all six digits. Test denial, timeout, short hold, reconnect and revocation with a disposable identity. Preserve original access. USB recovery replaces all keys and Wi-Fi. Use a fresh GCM context for each candidate key. Never log pairing data.
- Start muted. Freenove GPIO 1 amplifier enable is active low. CYD uses GPIO26 DAC2 and the P4 speaker connector. Leave GPIO25 for touch. Test sound only when requested. Confirm on the speaker separately from PC audio. Restore mute.

## Firmware updates

Verify both app slots and the exact production image tag for each environment. Refuse bench, mismatched, damaged and oversized files. Use only the existing authenticated connection, test denial, short hold, interruption and successful boot into the opposite slot. Keep test credentials separate from production. State whether the transfer used physical Wi-Fi, BLE, TCP loopback or a host fixture. Leave the board on production firmware, muted. Report features omitted on each hardware profile and any unverified behavior.
