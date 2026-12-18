# Flash ORC Buddy

Use the **Freenove FNK0104B** ESP32-S3 with the 2.8-inch ILI9341, FT6336U touch, 16 MB flash and 8 MB octal PSRAM. Other boards with similar screens may use different pins. Back up the board first. Flashing replaces existing software. Stop bridges and serial monitors, connect a USB data cable and verify the port. Keep the battery connected only as specified by the board manufacturer.

## Install from a release

Extract the firmware ZIP and open a terminal in that folder. Check the files against `SHA256SUMS` using `sha256sum -c SHA256SUMS` or compare the output of `Get-FileHash *.bin` in PowerShell. Install esptool in a Python virtual environment and check the target. Replace `COM3` with your port throughout.

```sh
python -m pip install "esptool>=4.8,<5"
python -m esptool --chip esp32s3 --port COM3 flash_id
```

**First install** or switching from different firmware uses four files. This writes the bootloader, partition table, boot selection and application. Existing settings from other firmware may be incompatible.

```sh
python -m esptool --chip esp32s3 --port COM3 write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

**Update an existing Buddy** with this same partition layout and the default app slot by writing only the application. Keep the current bridge and firmware on matching versions.

```sh
python -m esptool --chip esp32s3 --port COM3 write_flash 0x10000 firmware.bin
```

Wait for hash verification and restart. The display should show the disconnected screen until you start a bridge. Return to the [quick start](../README.md) to connect. For recovery, reconnect USB, close any process holding the port and recheck the board model and flash size before trying again. Avoid USB pairing unless you intend to replace every trusted computer.

## Build and verify

The release uses the PlatformIO environment pinned in [platformio.ini](../platformio.ini). Run `pio run` with bench flags unset and inspect `.pio/build/fnk0104b`. For a board check, see [buddy-device](../.agents/skills/buddy-device/SKILL.md). The firmware archive includes third-party notices. Its four binaries come from the same build and framework installation.
