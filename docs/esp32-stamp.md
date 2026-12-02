# ESP32-S3 bridge: M5Stack Stamp-S3Bat + Cam3660

An alternative to the Pico 2 W: one small board that is **Wi-Fi bridge,
camera, battery charger and SWD debug probe** in one. The calculator app does
not change; it can't tell which bridge it is talking to.

| | Pico 2 W (`pico/`) | Stamp-S3Bat (`esp32/`) |
|---|---|---|
| Camera | ArduCAM Mega on SPI (optional build) | Cam3660 (OV3660, 3 MP) on the BTB connector, always built |
| Preview | separate low-res capture | decoded from the photo actually sent |
| Photo buffer | 224 KB SRAM | 1 MB PSRAM |
| TLS | certificate **not** checked | checked against ESP-IDF's CA bundle |
| Battery | powered from the calculator | powered from the calculator + charges it over its own USB-C |
| Sleep | always on | powers down with the calculator via the WAKE pad (~13 µA) |
| USB | console | **CMSIS-DAP probe + calculator UART** when a computer is plugged in |
| Secrets | RAM only | NVS flash by default (survives power-down) |

The calculator-facing logic is shared, not copied: `esp32/` compiles
`pico/src/bridge.c` (the message dispatcher), `swd.c`/`swd_bringup.c` (USART
bring-up), `sse_parse.c`, `claude_body.c`, `base64.c` and `cam_preview.c`
unchanged, and implements the same `link.h` / `wifi.h` / `claude_api.h` /
`camera.h` interfaces for ESP-IDF.

> **Status: written, not yet run on hardware.** Pin assignments come from
> M5Stack's documentation and examples. Anything that could not be checked
> without the board is marked `VERIFY` in the code and listed in the
> [bring-up checklist](#bring-up-checklist).

---

## Parts

- **M5Stack Stamp-S3Bat** (SKU S015): ESP32-S3-PICO-1-N8R8, 8 MB flash, 8 MB
  PSRAM, M5PM1 power manager, LGS4056 charger, SH1.0 battery connector,
  29.8 × 18 × 5.5 mm.
- **M5Stack Stamp-AddOn Cam3660** (SKU A182): OV3660, 3 MP, **fixed focus**,
  sharp from about **20 cm** to infinity, 60° field of view.

## Wiring

| Stamp | ⇄ | Calculator | Notes |
|---|---|---|---|
| **G5** | → | debug block **JTCK** | bring-up at boot, and the probe's SWCLK |
| **G6** | ⇄ | debug block **JIO** | |
| **G7** (UART1 TX) | → | the **`RX`** test pad (PB7, MCU pin 93) | cross TX/RX as with the Pico |
| **G8** (UART1 RX) | ← | the **`TX`** test pad (PB6, MCU pin 92) | |
| **BAT** (SH1.0 +/−) | — | calculator battery +/− | powers the Stamp, and the Stamp charges it |
| **GND** | — | GND | one common ground |
| **WAKE** pad | ← | a calculator "on" signal | optional; see [Sleep and wake](#sleep-and-wake) |

- On the calculator's debug block (`3.3V JIO / GND JTCK / GND JTDO / NC NC /
  NC NRST`), use only **JIO**, **JTCK** and a **GND**. Leave **3.3V** and
  **NRST** unconnected.
- The pad labels G5–G8 are the ESP32-S3 GPIO numbers. G3 is avoided because
  it's a boot-strapping pin. To move a pin, edit `esp32/main/board.h`.
- The camera plugs into the 24-pin BTB connector and uses no header pins.
- The calculator's I/O may run at about 2.8 V while the ESP32 runs at 3.3 V.
  The same caution applies as for the Pico; see [wiring.md](wiring.md#voltage-caution).

---

## Power and charging

- **Plug a USB-C charger or a computer into the Stamp** and it charges the
  calculator's battery at **200 mA**. The firmware enables charging at every
  boot and never selects the 650 mA setting.
- **Never have the Stamp's USB-C and the calculator's own USB powered at the
  same time.** With only one plugged in, there is one charger on the cell,
  which is fine. With both in, two chargers fight over it.
- Check that your calculator's cell is happy with 200 mA. It almost certainly
  is, but confirm the cell's rating before relying on it.
- **Keep the calculator's USB port.** It is still the easy way to install apps
  and update Epsilon (my.numworks.com / `nwlink`). Just don't plug it in while
  the Stamp's USB-C is in.
- The board **stays awake while USB power is present**, so charging is never
  cut off by the sleep logic.
- The calculator's charge indicator may read oddly while the Stamp is the one
  charging. That's cosmetic.

## Sleep and wake

The M5PM1 can power the whole board down to about 13 µA, and wake it on an
edge on the **WAKE** pad (M5PM1 G4). The firmware uses one wire for both:

1. Wire WAKE to a calculator signal that is **on while the calculator is on
   and off while it's off**. A rail that the calculator switches off when it
   sleeps works; find one with a multimeter. **Don't** use battery +, which is
   always on.
2. While running, the bridge reads that level through the M5PM1. When the
   calculator has been off for `CONFIG_BRIDGE_SLEEP_DELAY_S` seconds (default
   10), the bridge arms WAKE for the "turning on" edge and powers itself down.
3. When the calculator turns on, the edge wakes the board. It boots in well
   under a second, re-runs the USART bring-up, rejoins Wi-Fi and is ready
   before you open the app.

Safety rails:
- **Auto-sleep only arms after the signal has been seen "on" once since
  boot.** An unwired WAKE pad never puts the board to sleep.
- **No sleep while USB power is present** (charging or probe mode).
- Polarity is set by `CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH`. If the signal is
  high while the calculator is on, keep it on; the pad then has a pull-down.
  If the signal is low while on, turn it off; the pad then has a pull-up.
- Manual control always works: on the Stamp's **PWR** button, a single click
  powers on, a double click powers off.

Because power-down really cuts power to the ESP32, the **API key and Wi-Fi
password are saved in NVS flash** (`CONFIG_BRIDGE_PERSIST_SECRETS`, on by
default). They are stored unencrypted, so anyone with the board and a USB
cable can read them back. Turn the option off to keep them RAM-only, like the
Pico; you'd then re-enter the key after every power-down.

---

## Build and flash

Needs [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) **v5.4 or newer**
(CI builds with v5.5). Two components are fetched automatically on the first
build: `espressif/esp32-camera` and `espressif/esp_tinyusb`.

```bash
cd esp32
idf.py build
```

To flash, put the Stamp in download mode: connect USB-C, then **hold PWR until
the green LED lights**, then release. Then:

```bash
idf.py -p /dev/ttyACM0 flash
```

The firmware's own USB stack takes over the USB-C port, so download mode is
how you reflash it. Settings are under `idf.py menuconfig` → **Claude bridge
(Stamp-S3Bat)**.

Logs go to the calculator as `CLT_LOG` lines, and to UART0 on G43/G44. Those
two pins are on the camera's BTB connector, so UART0 is only reachable with
the camera unplugged.

---

## USB probe mode

Plug the Stamp's USB-C into a **computer** (a charger doesn't count; the host
must enumerate it). The Claude bridge then stops, and the board becomes a
debugprobe-style composite USB device:

- **CMSIS-DAP v2** on the calculator's SWD lines (the same G5/G6 wires),
  driven by the vendored [Free-DAP](../esp32/main/free_dap/README.md) core.
  On Windows it binds to WinUSB automatically.
- **"Calculator UART"**, a USB serial port bridged raw to the calculator's
  USART (G7/G8). The baud rate is fixed at the bridge's 115200; the port's
  line settings are ignored.

Unplug, and the board restarts into bridge mode. It re-runs the bring-up, so
the calculator app works again straight away.

### Using it with OpenOCD

```bash
openocd -f interface/cmsis-dap.cfg -c "transport select swd" \
        -c "adapter speed 1000" -f target/stm32h7x.cfg
```

From the OpenOCD prompt (`telnet localhost 4444`):

| What | Command |
|---|---|
| Halt / inspect | `halt`, `reg`, `mdw 0x08000000 16` |
| Read the RDP level | `stm32h7x option_read 0 0x1c`: bits [15:8] are `0xAA` = level 0, `0xCC` = level 2, anything else = level 1 (`FLASH_OPTSR_CUR`, VERIFY for the H725 in RM0468) |
| Program internal flash | `program image.elf verify` |
| Set RDP level 1 | `stm32h7x lock 0` |
| Back to RDP level 0 | `stm32h7x unlock 0`: **this mass-erases the internal flash** |

**Read the RDP level before doing anything else.**
- **Lowering RDP from 1 to 0 wipes the internal flash by design**, and on the
  N0120 that holds the bootloader. Have a recovery path first; see
  [troubleshooting.md](troubleshooting.md#recovering-a-calculator-that-wont-boot-normally).
- **RDP level 2 is permanent.** The chip can never be debugged again, and that
  would also end this project's SWD bring-up. Don't set it.

What lives where on the N0120 ([n0120-hardware-findings.md](n0120-hardware-findings.md#5-memory-map-confirmed-background)):
the internal flash at `0x08000000` (512 KiB) holds the bootloader. **Epsilon
and installed apps live in the 8 MiB external flash at `0x90000000`**, behind
the OCTOSPI controller. OpenOCD's `stm32h7x` driver only covers internal flash
and the option bytes. Writing the external flash over SWD needs OpenOCD's
`stmqspi` driver set up for the N0120's flash chip. That's possible, but not
configured here, so for Epsilon and apps the calculator's own USB/DFU path
remains the simple option.

Limits:
- **No hardware reset line is wired**, so "connect under reset" isn't
  available. Use a normal attach, then `reset halt`.
- SWD is bit-banged: fine for flashing and stepping, not for high-speed
  tracing. The delay constants in `esp32/main/dap_config.h` are estimates;
  check the real SWCLK rate on a scope if it matters to you.

pyOCD also finds the probe: `pyocd list`.

---

## Using the camera

Same flow as the Pico camera build ([camera.md](camera.md#using-it)): Take
photo → preview → EXE use / DEL retake / Back discard → Ask Claude. The
calculator app must be built with `make CAMERA=1`.

- **Fixed focus, sharp from about 20 cm.** Hold the page about 20–30 cm away,
  not 15 cm. At 1280×1024 that still gives roughly 110–150 dpi across a
  page-width, plenty for printed text.
- The photo is 1280×1024 JPEG (~1.3 MP, about what Claude uses after its own
  downscale).
- The preview is the **same photo**, decoded at 1/8 scale and sent as
  160×120 greyscale (about 1.7 s over the link).
- The sensor is powered only for the capture, about 1 s including
  auto-exposure settling.

---

## Bring-up checklist

Work through these in order. Each `VERIFY` item names the setting to change.

1. **Power-up.** Connect the battery lead. The Stamp should boot by itself;
   if not, single-click PWR. The calculator shows `SWD bring-up OK` once you
   open the app (it arrives as a log line).
   - Bring-up fails: check G5/G6 against the Stamp's pinout picture (VERIFY:
     pad label = GPIO number).
2. **Camera self-test.** The log should show `camera: OV3660 (Cam3660) (PID
   0x3660), fixed focus`.
   - `camera init failed`: reseat the BTB connector.
3. **Wi-Fi and key.** Run Wi-Fi setup and Set API key. Power-cycle with PWR
   (double click, then single click). The board should rejoin Wi-Fi and keep
   the key (`CONFIG_BRIDGE_PERSIST_SECRETS`).
4. **Text question.** It should stream back as on the Pico. TLS now checks
   certificates: a `tls/handshake failed` on a captive-portal network is
   expected.
5. **Photo.**
   - Preview looks like noise: flip `CONFIG_BRIDGE_PREVIEW_RGB565_BE`.
   - Text reads mirrored: turn off `CONFIG_BRIDGE_CAM_HMIRROR`.
   - Upside down: turn on `CONFIG_BRIDGE_CAM_VFLIP`.
6. **Photo question.** The log shows `uploading image 25% … 100%`, then the
   reply.
7. **Charging.** Plug a USB-C charger into the Stamp (calculator USB
   unplugged). The battery voltage should rise over time.
8. **Sleep/wake** (with WAKE wired). Turn the calculator off; about 10 s later
   the Stamp powers down. Turn it on: the app connects again.
   - Never sleeps: check the signal level and
     `CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH`.
   - Never wakes: the edge may be too slow or too small. Try the opposite
     polarity, or a different signal.
9. **Probe.** Plug into a computer; `pyocd list` or the OpenOCD line above
   should find "Stamp-S3Bat CMSIS-DAP". Then `halt`, and read the RDP level.
   Unplug: the app works again.
