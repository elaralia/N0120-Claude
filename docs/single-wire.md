# Single-wire link (damaged TX pad)

If the calculator's **TX pad** (PB6) is torn off or unusable, the bridge can
run over the **RX pad** (PB7) alone. Both directions share that one wire.

**Status:** this builds, but it hasn't been tested on hardware yet. If it
doesn't work, see [If it doesn't work](#if-it-doesnt-work).

## How it works

- **Calculator:** the single-wire bootloader puts USART1 in half-duplex mode
  (`CR3.HDSEL`) with TX and RX swapped (`CR2.SWAP`). PB7 then carries both
  directions as an open-drain line. PB6 is set to analog and isn't used.
- **Stamp:** G7 is both UART1 TX and RX, open-drain. G8 isn't used.
- **Taking turns:** each end hears everything on the wire, its own bytes
  included. Before sending, each end waits for 2 ms of quiet. While sending,
  it checks that it hears back exactly what it sent. If not, both ended up
  talking at once: it sends two `0x00` bytes so the other end notices too,
  then waits a random time and resends. The calculator waits 6–14 ms and the
  Stamp 20–40 ms, so the calculator goes first. Frames also carry a CRC, so a
  damaged frame is dropped, never acted on.
- **The app** detects the mode from the USART registers, so the same build
  works with either bootloader.

## Wiring

| Stamp | Calculator |
|---|---|
| G7 | RX pad (PB7) |
| GND | GND |
| BAT | battery + |

Add a **4.7 kΩ resistor from G7 to 3V3** on the Stamp (anything from
4.7 kΩ to 10 kΩ works). The internal pull-ups are too weak for 115200 baud on
an open-drain line.

Leave G8 unconnected. Cover the damaged TX pad area with Kapton tape.

## Flash

Each part has to be the single-wire version.

### 1. Bootloader

Build it from LibreCalc with the patch in `bootloader-patches/`, setting
`N0120_SINGLE_WIRE`:

```bash
cd LibreCalc            # at commit f974b6b, with librecalc.patch applied
N0120_SINGLE_WIRE=1 make bootloader
```

Without `N0120_SINGLE_WIRE` the same source builds the normal two-wire
bootloader.

Hold **6** while resetting the calculator to enter recovery DFU, then:

```bash
dfu-util -a 0 -D build/librecalc-bootloader.dfu
```

### 2. Stamp

Disconnect the Stamp's BAT lead from the calculator, and hold G0 low while
plugging in USB-C to enter download mode. Then write the partition table
and the app image, which keeps the saved key and Wi-Fi:

```bash
cd flash/stamp-s3
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 --after watchdog_reset write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 claude_esp32_1wire.bin 0x1F0000 ota_data_initial.bin
```

After that it updates over Wi-Fi, from **Stamp firmware** in the Claude app.
Unplug and replug without G0 so it boots.

To build it yourself:

```bash
cd esp32
idf.py -B build-1wire -D SDKCONFIG=build-1wire/sdkconfig \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.1wire" build
```

This is the normal build with `CONFIG_BRIDGE_SINGLE_WIRE=y`.

### 3. App

Build the app with `make SINGLE_WIRE=1 run` in `numworks-app/`. The app
reads the wiring from the USART, and only uses `SINGLE_WIRE` if sleep wiped
the USART's settings completely.

## Check it

1. Open the app's **UART diagnostics** screen. Row 6 should start with
   `1-wire`.
2. Press **OK** to send hello and ping. `echo` should become `yes`, and
   `bytes in` should grow as the Stamp answers.
3. In the **Bridge log**, the Stamp's boot message should end with
   `ready (single-wire link on G7)`.

A few `single-wire: N collisions (retried)` lines in the bridge log are
normal, for example when the Stamp logs something just as the calculator
sends.

## If it doesn't work

- **Row 6 says `two wires`:** the bootloader isn't the single-wire build.
- **`echo NO`:** the calculator doesn't hear its own bytes, so it can't check
  for collisions. It still sends, with the 2 ms listen-before-talk only. That
  works if the Stamp answers, but a collision can then lose a request; repeat
  it.
- **The Stamp never answers, and `bytes in` stays at 0:** check the pull-up
  and the G7 wire first. If the wiring is right, the STM32 may not apply
  `SWAP` in half-duplex mode on this chip, so the shared line would come out
  on the dead PB6 pin. There's no software workaround for that. Flash the
  normal bootloader back.
- **To go back to two wires:** flash `flash/librecalc-bootloader.dfu` and
  `flash/stamp-s3/claude_esp32_2wire.bin`, then rewire G8 to the TX pad.
