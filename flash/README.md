# Prebuilt images

Once LibreCalc 1.0 and Epsilon are on the calculator, [`./update`](../update)
installs newer versions of Epsilon and the apps by itself; see
[docs/librecalc-1.0.md](../docs/librecalc-1.0.md#updating).

| File | Goes to | How |
|---|---|---|
| `librecalc-bootloader.dfu` | calculator internal flash | Hold **6** at reset (LibreCalc recovery DFU), then `dfu-util -a 0 -D flash/librecalc-bootloader.dfu`. Built before the after-sleep fix ([CHANGES.md 5b](../bootloader-patches/CHANGES.md)); build from `bootloader-patches/` to get it. |
| `librecalc-1.0/` | LibreCalc 1.0: patched bootloader (`-1wire` and two-wire) and the LibreCalc firmware for slot A | See [docs/librecalc-1.0.md](../docs/librecalc-1.0.md). |
| `stamp-s3/ota.json` | the Stamp, over Wi-Fi | What **Stamp firmware → Check for an update** in the Claude app reads. |
| `stamp-s3/claude_esp32_1wire.bin`, `stamp-s3/claude_esp32_2wire.bin` | Stamp-S3Bat, `0x10000` | The firmware, for single-wire (G7 only, see [docs/single-wire.md](../docs/single-wire.md)) and two-wire links. |
| `stamp-s3/bootloader.bin`, `partition-table.bin`, `ota_data_initial.bin` | `0x0`, `0x8000`, `0x1F0000` | Needed once, over a cable. |
| `stamp-s3/SHA256SUMS` | | Checksums for the Stamp images. |
| `epsilon/epsilon-userland-A.dfu`, `epsilon/epsilon-userland-B.dfu` | calculator external flash, both slots | The patched Epsilon 25.2.0 userland from [epsilon-patches/](../epsilon-patches/) (keeps apps, bigger text, Maths, Physics, Notes, 3D, implicit and Argand graphs...). In LibreCalc DFU mode, `dfu-util -a 0 -D` each file in turn. Checksums in `epsilon/SHA256SUMS`. |

The calculator app isn't prebuilt, because a build can contain your own
baked-in key. Build it with `make` in `numworks-app/`. Build
`photos-app/` and `xkcd-app/` too: Photos is the camera and the photos saved
on the Stamp, and xkcd reads xkcd comics. `nwlink` replaces every installed app, so `make run` in
any of the three directories installs all of them that are built. (By hand,
listing several apps after `install-nwa` needs nwlink 1.0.0; older versions
install only the first.)

## Stamp-S3Bat

**Over Wi-Fi (build 22 and later):** in the Claude app, **Stamp firmware →
Check for an update**. The key, networks, certificates and photos stay. See
[docs/esp32-stamp.md](../docs/esp32-stamp.md#updating).

**Over a cable:** for a new board, or one with older firmware. Disconnect the
Stamp's BAT lead from the calculator and put it in download mode by holding
GPIO0 low while connecting USB-C. Then, from `flash/stamp-s3/`:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 --after watchdog_reset write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 claude_esp32_1wire.bin 0x1F0000 ota_data_initial.bin
```

(`claude_esp32_2wire.bin` for two wires.) That keeps the saved key and
networks. Coming from a build before 22, the photo area moves, so photos
saved on the Stamp are lost: copy them off first.

The images are built from `esp32/` with ESP-IDF v5.5 and collected with
`tools/release_stamp.py`.

## Camera test

`tools/camtest/camtest.bin` is a standalone camera test that logs over USB.
Flash it at `0x10000`; see [tools/camtest/README.md](../tools/camtest/README.md).
Afterwards flash the Stamp over the cable again, as above.
