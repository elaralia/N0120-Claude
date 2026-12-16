# Prebuilt images

| File | Goes to | How |
|---|---|---|
| `librecalc-bootloader.dfu` | calculator internal flash | Hold **6** at reset (LibreCalc recovery DFU), then `dfu-util -a 0 -D flash/librecalc-bootloader.dfu`. Built before the after-sleep fix ([CHANGES.md 5b](../bootloader-patches/CHANGES.md)); build from `bootloader-patches/` to get it. |
| `librecalc-1.0/` | LibreCalc 1.0: patched bootloader (`-1wire` and two-wire) and the LibreCalc firmware for slot A | See [docs/librecalc-1.0.md](../docs/librecalc-1.0.md). |
| `stamp-s3/claude_esp32_merged.bin` | Stamp-S3Bat, offset `0x0` | Full image: bootloader + partition table + app. Use for a fresh board. |
| `stamp-s3/claude_esp32.bin` | Stamp-S3Bat, offset `0x10000` | App only. Keeps the saved API key and Wi-Fi (NVS). |
| `stamp-s3/partition-table.bin` | Stamp-S3Bat, offset `0x8000` | Partition table with the 6 MB Photos gallery. Write it with the app when updating from a build before the gallery. |
| `stamp-s3/claude_esp32_1wire.bin`, `stamp-s3/claude_esp32_1wire_merged.bin` | Stamp-S3Bat, `0x10000` / `0x0` | Single-wire builds (G7 only), for a calculator with a damaged TX pad. Need the single-wire bootloader; see [docs/single-wire.md](../docs/single-wire.md). |
| `stamp-s3/SHA256SUMS` | | Checksums for the Stamp images. |
| `epsilon/epsilon-userland-A.dfu`, `epsilon/epsilon-userland-B.dfu` | calculator external flash, both slots | The patched Epsilon 25.2.0 userland from [epsilon-patches/](../epsilon-patches/) (keeps apps, bigger text, Algebra, Notes, implicit and Argand graphs...). In LibreCalc DFU mode, `dfu-util -a 0 -D` each file in turn, then reinstall the apps. Checksums in `epsilon/SHA256SUMS`. |

The calculator app isn't prebuilt, because a build can contain your own
baked-in key. Build it with `make` in `numworks-app/`. Build `reboot-app/`,
`photos-app/` and `xkcd-app/` too: Reboot is how to reach the bootloader
without the reset pin, Photos shows the photos saved on the Stamp, and xkcd
reads xkcd comics. `nwlink install-nwa` replaces every installed app, so
`make run` in any of the four directories installs all of them that are
built.

## Stamp-S3Bat

Disconnect the Stamp's BAT lead from the calculator, then put it in download
mode by holding GPIO0 low while connecting USB-C:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x0 flash/stamp-s3/claude_esp32_merged.bin
```

To update and keep the saved key and Wi-Fi, write the partition table and
the app image (the table changed for the Photos gallery):

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x8000 flash/stamp-s3/partition-table.bin 0x10000 flash/stamp-s3/claude_esp32.bin
```

Release GPIO0 before the final reset, or the board stays in download mode.

The images are built from `esp32/` with ESP-IDF v5.5, camera on: 1600×1200
JPEG, with the pixel clock taken from XCLK (see
[docs/esp32-stamp.md](../docs/esp32-stamp.md#pixel-clock-from-xclk)).

## Camera test

`tools/camtest/camtest.bin` is a standalone camera test that logs over USB.
Flash it at `0x10000`; see [tools/camtest/README.md](../tools/camtest/README.md).
Flash `stamp-s3/claude_esp32.bin` again afterwards.
