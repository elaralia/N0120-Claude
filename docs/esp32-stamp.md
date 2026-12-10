# Stamp-S3Bat bridge (the default)

The M5Stack **Stamp-S3Bat** with the **Cam3660** add-on is the default
bridge. It's the Wi-Fi bridge, the camera, a battery charger and an SWD debug
probe in one small board. The calculator app can't tell which bridge it's
talking to; the Pico 2 W (`pico/`) remains an alternative.

| | Stamp-S3Bat (`esp32/`, default) | Pico 2 W (`pico/`) |
|---|---|---|
| UART bring-up | patched LibreCalc bootloader (SWD as fallback) | over SWD at startup |
| Camera | Cam3660 (OV3660) on the BTB connector, always built | ArduCAM Mega on SPI, optional build |
| Photo | 1600×1200 sensor JPEG, about 80 KB | ArduCAM JPEG, up to 224 KB |
| Preview | decoded from the photo actually sent | separate low-res capture |
| Photos gallery | every photo saved (6 MB, about 65 photos), browsed with the Photos app | none |
| xkcd | downloads and scales comics for the xkcd app | none |
| TLS | checked against ESP-IDF's CA bundle | certificate **not** checked |
| Secrets | NVS flash by default (survives power-down) | RAM only |
| Battery | powered from the calculator, and can charge it over its own USB-C | powered from the calculator |
| Sleep | deep sleep when idle, woken by the calculator's next message (no extra wiring); optionally full power-down via the WAKE pad (~13 µA) | always on |
| USB | CMSIS-DAP probe + calculator UART when plugged into a computer | console |

The calculator-facing logic is shared, not copied. `esp32/` compiles
`pico/src/bridge.c` (the message dispatcher), `swd.c`/`swd_bringup.c`,
`sse_parse.c`, `claude_body.c`, `base64.c` and `cam_preview.c` unchanged. It
implements the same `link.h` / `wifi.h` / `claude_api.h` / `camera.h`
interfaces for ESP-IDF.

**Status:** the UART link, Wi-Fi, verified TLS, streamed replies and photos
all work on real hardware. Charging, sleep/wake and probe mode haven't been
tested yet.

---

## Parts

- **M5Stack Stamp-S3Bat** (SKU S015): ESP32-S3-PICO-1-N8R8, 8 MB flash, 8 MB
  octal PSRAM, M5PM1 power manager, LGS4056 charger, SH1.0 battery connector,
  29.8 × 18 × 5.5 mm.
- **M5Stack Stamp-AddOn Cam3660** (SKU A182): OV3660, 3 MP, **fixed focus**,
  sharp from about **20 cm** to infinity, 60° field of view.

## Wiring

| Stamp | ⇄ | Calculator | Notes |
|---|---|---|---|
| **G7** (UART1 TX) | → | the **`RX`** test pad (PB7, MCU pin 93) | required |
| **G8** (UART1 RX) | ← | the **`TX`** test pad (PB6, MCU pin 92) | required |
| **GND** | — | GND | required, one common ground |
| **BAT** (SH1.0 +/−) | — | calculator battery +/− | powers the Stamp |
| **G5** | → | debug block **JTCK** | optional: probe mode, or SWD bring-up without the bootloader |
| **G6** | ⇄ | debug block **JIO** | optional, as G5 |
| **WAKE** pad | ← | a calculator "on" signal | optional; see [Sleep and wake](#sleep-and-wake) |

- With the patched bootloader, the calculator's USART1 is already running
  when Epsilon starts, so **only the UART, GND and BAT are needed**. At boot
  the firmware still tries SWD bring-up. With G5/G6 unwired, it logs
  `SWD bring-up FAILED at step N; continuing` and carries on normally.
- On the calculator's debug block (`3.3V JIO / GND JTCK / GND JTDO / NC NC /
  NC NRST`), use only **JIO**, **JTCK** and a **GND**. Leave **3.3V** and
  **NRST** unconnected.
- The pad labels G5–G8 are the ESP32-S3 GPIO numbers. G3 is avoided because
  it's a boot-strapping pin. To move a pin, edit `esp32/main/board.h`.
- The camera plugs into the 24-pin BTB connector and uses no header pins.
- A broken or intermittent UART wire shows up as mostly `FF` bytes in the
  app's **UART diagnostics** screen. Check the solder joints first.
- **TX pad damaged?** The link can run over G7 and the RX pad alone, with a
  4.7 kΩ pull-up and the single-wire builds. See
  [single-wire.md](single-wire.md).

---

## Power and charging

> **The rule used so far:** disconnect the BAT lead from the calculator
> before plugging the Stamp's USB-C into a computer, for example to flash it.

What the firmware is designed to do, not yet tested here:

- With a USB-C charger or computer plugged into the Stamp, it charges the
  calculator's battery at **200 mA**. The firmware enables charging at every
  boot and never selects the 650 mA setting. Check your cell's rating first.
- **Never have the Stamp's USB-C and the calculator's own USB powered at the
  same time.** Two chargers would fight over the cell.
- The board **stays awake while USB power is present**, so the sleep logic
  never cuts off charging.
- The calculator's own USB port remains the way to install apps
  (`nwlink`, my.numworks.com).

## Sleep and wake

### Idle deep sleep (no extra wiring)

*Not yet tested on hardware.*

Awake and on Wi-Fi, the Stamp draws tens of mA, which flattens the
calculator's battery in about a day. So by default (`CONFIG_BRIDGE_IDLE_SLEEP`)
it deep-sleeps whenever the calculator has been quiet for a while:

1. After `CONFIG_BRIDGE_IDLE_SLEEP_S` seconds (default 60) with no frame from
   the calculator, it logs "idle: deep sleep…", turns the LED, Wi-Fi and camera
   off, and puts the ESP32-S3 into deep sleep. With a photo waiting to be sent
   the timeout is `CONFIG_BRIDGE_IDLE_SLEEP_PHOTO_S` (default 600). A photo
   still held when it sleeps is held again from the Photos gallery on waking,
   so it stays attached.
2. The link pin the calculator drives (G8, or G7 in single-wire mode) is the
   wake source. The line idles high, so the start bit of the calculator's next
   frame wakes the chip. If the line is low when the Stamp goes to sleep (a
   calculator that pulls it down while off), the pin gets a pull-down so it
   can't float, and it wakes when the line goes high again instead.
3. **Wakes without traffic go straight back to sleep.** After any wake the
   Stamp listens for up to 2.5 s before starting Wi-Fi or the camera. If no
   frame arrives and USB isn't plugged in, it was noise on the line (common
   while the calculator is off), so it sleeps again at once. After three such
   wakes in a row it ignores the line and sleeps on a 30 s timer instead, then
   tries the line again. This stops a noisy line from keeping the Stamp awake
   all night, which used to flatten the battery overnight.
4. The frame that woke it is lost while it boots. The app pings first and
   shows "Waking the bridge..." until the bridge answers (a second or two),
   then waits for "Bridge joining Wi-Fi..." before sending a question.
5. After a wake, the Stamp **skips the SWD bring-up**: the calculator is
   running and its USART already works, and the bring-up would halt it.

The wake log line counts wakes and how many had no traffic, with the battery
voltage, e.g. "woke from idle sleep (12 wakes, 9 without traffic), battery
3950 mV". A wake during a 30 s timer sleep can take up to 30 s to answer;
the app's "Waking the bridge..." retries cover that.

It never sleeps while USB power is present. Deep sleep still draws around
1 mA (estimated, not measured) because the WS2812 LED and the camera's
regulator stay powered, but that's well under the awake draw. For a full
power-down, wire the WAKE pad as below.

### Power-down with the calculator (WAKE pad)

*Not yet tested; WAKE isn't wired in the current build.*

The M5PM1 can power the whole board down to about 13 µA, and wake it on an
edge on the **WAKE** pad (M5PM1 G4). The firmware uses one wire for both:

1. Wire WAKE to a calculator signal that is **on while the calculator is on
   and off while it's off**. A rail that the calculator switches off when it
   sleeps works. **Don't** use battery +, which is always on.
2. While running, the bridge reads that level through the M5PM1. When the
   calculator has been off for `CONFIG_BRIDGE_SLEEP_DELAY_S` seconds (default
   10), the bridge arms WAKE for the "turning on" edge and powers itself down.
3. When the calculator turns on, the edge wakes the board. It boots in under
   a second and rejoins Wi-Fi. (This is a full power-on, so the SWD bring-up
   does run.)

Safety rails:
- **Auto-sleep only arms after the signal has been seen "on" once since
  boot.** An unwired WAKE pad never puts the board to sleep.
- **No sleep while USB power is present.**
- Polarity is set by `CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH`.
- Manual control: on the Stamp's **PWR** button, a single click powers on and
  a double click powers off.

Because power-down really cuts power to the ESP32, the **API key and Wi-Fi
password are saved in NVS flash** (`CONFIG_BRIDGE_PERSIST_SECRETS`, on by
default). They are stored unencrypted. Turn the option off to keep them
RAM-only; you'd then re-enter the key after every power-down.

---

## Photos gallery

*Tested in the Epsilon simulator against this code built for the host. Not
yet tested on the hardware.*

Every photo the camera takes is also saved to flash, in the `photos`
partition (6 MB, see [esp32/partitions.csv](../esp32/partitions.csv)). That's
about 65 photos at 1600×1200; when it's full, the oldest photos make room.
The [Photos app](../photos-app/README.md) on the calculator browses them.

- **Storage** ([esp32/main/gallery.c](../esp32/main/gallery.c)): a ring of
  entries, each a header, a 96×72 thumbnail and the photo's JPEG, starting on
  a 4 KB sector. The header is written last, so a photo cut short by a power
  loss is never listed. Deleting a photo marks its header; its space is reused
  when the ring comes round. At boot the index is rebuilt from the headers.
- **Viewing:** the calculator asks for any part of a photo at any size up to
  320×240. The Stamp decodes that part with the ROM's TJpgDec at 1/1 to 1/8
  scale, averages it down to the size asked for, and sends it as a new JPEG
  (about 10–20 KB), which the calculator decodes itself.
- Saving takes about a second after the photo's preview has been sent, so the
  Claude app is not kept waiting.

**The partition table changed** to make room for the gallery: the app
partition is now 1.9 MB and the last 6 MB of flash hold photos. The NVS
partition stays where it was. To update a Stamp that has the old table and
keep its saved key and Wi-Fi, write the new table along with the app:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x8000 flash/stamp-s3/partition-table.bin 0x10000 flash/stamp-s3/claude_esp32.bin
```

Writing only the app leaves the old table. Everything else works, but the
Bridge log then says "no photos partition" and photos are not saved.

## xkcd

*Tested in the Epsilon simulator against this code built for the host, with
saved copies of xkcd's files in place of the network. Not yet tested on the
hardware.*

For the [xkcd app](../xkcd-app/README.md), the Stamp downloads a comic's
`info.0.json` and image from xkcd.com over HTTPS (checked against the CA
bundle) and decodes the image into PSRAM
([esp32/main/xkcd.c](../esp32/main/xkcd.c)):

- **PNG** with [esp32/main/png_decode.c](../esp32/main/png_decode.c), which
  inflates with the ROM's miniz and handles every PNG colour type and bit
  depth (not interlaced). **JPEG** with the ROM's TJpgDec. GIFs (a few
  animated comics) are refused.
- Black-and-white comics are kept at one byte a pixel. A comic too big for
  the PSRAM left (over about 1.5 million pixels) is averaged down by a whole
  factor while it is decoded.
- Views work like the Photos gallery's: the calculator asks for any part at
  any size up to 320×240, and gets a JPEG (grey for black-and-white comics).
- The latest comic's number is remembered for half an hour.

## Build and flash

### Prebuilt

`flash/stamp-s3/` has the current build. See [flash/README.md](../flash/README.md).

```bash
# fresh board: bootloader + partition table + app
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x0 flash/stamp-s3/claude_esp32_merged.bin
# update: partition table + app, keeps the saved key and Wi-Fi (NVS)
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x8000 flash/stamp-s3/partition-table.bin 0x10000 flash/stamp-s3/claude_esp32.bin
```

### From source

You need [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) **v5.4 or
newer**; it's built and tested with v5.5. Two components are fetched on the
first build: `espressif/esp32-camera` and `espressif/esp_tinyusb`.

```bash
cd esp32
idf.py set-target esp32s3     # first time only
idf.py build
idf.py -p /dev/ttyACM0 partition-table-flash app-flash   # or: flash (everything)
```

Settings are under `idf.py menuconfig` → **Claude bridge (Stamp-S3Bat)**:
mirror and flip, preview byte order, secret persistence, sleep.

### Download mode

The firmware's own USB stack (TinyUSB) takes over the USB-C port, so flashing
goes through the ESP32-S3 ROM's download mode:

1. Disconnect BAT from the calculator.
2. Hold **GPIO0 low** while connecting USB-C. The board appears as
   `303a:1001 Espressif USB JTAG/serial debug unit`.
3. Flash, then **release GPIO0** before the reset at the end.

If the serial console shows `boot:0x0 ... waiting for download` after
flashing, GPIO0 was still low. Unplug and replug without holding it.

### Logs

- On the calculator: **Bridge log**. The firmware forwards every warning and
  error, and info lines mentioning the camera, as `CLT_LOG` frames, at most
  10 a second.
- UART0 on G43/G44. Those pins are on the camera's BTB connector, so UART0 is
  only reachable with the camera unplugged.

---

## The camera

Same flow as everywhere else: **Take photo** → preview → **EXE** use /
**DEL** retake / **Back** discard → **Ask Claude**. The app includes the
camera screen by default.

- **1600×1200 JPEG** (`FRAMESIZE_UXGA`, quality 12), about 80 KB. The sensor
  compresses it itself.
- **Fixed focus, sharp from about 20 cm.** Hold a page about 20–30 cm away.
- **The preview is the same photo**, decoded at 1/8 scale (200×150), scaled
  to 160×120 and sent to the calculator.
- The sensor is powered only for the capture. Four frames are discarded
  first so auto-exposure and white balance can settle.

### Pixel clock from XCLK

`esp32/main/cam_esp.c` doesn't use the sensor's PCLK pin (GPIO13). At each
power-up it:

1. **Switches off the sensor's PCLK pad** (OV3660 register `0x3017` bit 4).
2. **Sets the sensor's PLL so that PCLK equals XCLK.** XCLK is 10 MHz, the
   VCO 160 MHz, SYSCLK 40 MHz and the PCLK divider 8: the same SYSCLK:PCLK
   ratio the driver uses for JPEG.
3. **Feeds XCLK into the LCD_CAM's PCLK input** by reading GPIO46 back through
   its own pad (`pin_pclk = pin_xclk`, input enabled on GPIO46).

The sensor's data, HREF and VSYNC are all timed from XCLK, so sampling them
on XCLK gives exactly one sample per byte. The first Cam3660 used here had its
PCLK line shorted to ground on the module (about 1.7 Ω), and this is what made
it work. A healthy module works the same way. It was tested at 640×480 up to
2048×1536 sensor JPEG, and at 320×240 to 800×600 RGB565, on both XCLK edges,
with no frame errors.

To diagnose a module, use [`tools/camtest/`](../tools/camtest/README.md).

---

## USB probe mode

*Not yet tested on this build.*

Plug the Stamp's USB-C into a **computer** (a charger doesn't count). The
Claude bridge then stops, and the board becomes a debugprobe-style USB
device:

- **CMSIS-DAP v2** on the calculator's SWD lines (G5/G6), driven by the
  vendored [Free-DAP](../esp32/main/free_dap/README.md) core.
- **"Calculator UART"**, a USB serial port bridged raw to the calculator's
  USART (G7/G8) at 115200.

Unplug it, and the board restarts into bridge mode.

```bash
openocd -f interface/cmsis-dap.cfg -c "transport select swd" \
        -c "adapter speed 1000" -f target/stm32h7x.cfg
```

**Never change the RDP level.** Lowering RDP from 1 to 0 mass-erases the
internal flash, which holds the bootloader. Level 2 is permanent and ends all
SWD access. Read-only inspection (`halt`, `reg`, `mdw`) is safe. There's no
hardware reset line, so use a normal attach, then `reset halt`. `pyocd list`
also finds the probe.

---

## Bring-up checklist

1. **Bootloader.** The calculator boots Epsilon normally, and USB to a
   computer still works ("calculator is connected").
2. **Link.** In the app, **Connect bridge** succeeds. If it fails, open
   **UART diagnostics**:
   - `UE1 RE1 TE1` and `BRR 1172`: the bootloader set the USART up.
   - The baud test reports about 116000.
   - Mostly `FF` bytes means a bad wire. Overrun errors (`ORE`) mean the FIFO
     isn't on; reopen the app, since it enables the FIFO on first use.
3. **Camera self-test.** The **Bridge log** shows `camera: OV3660 (Cam3660)
   (PID 0x3660)`. If it shows `camera init failed`, reseat the BTB connector.
4. **Wi-Fi and key.** Run **Wi-Fi setup** and **Set API key**, or use
   defaults. The **Status** screen shows an IP.
5. **Text question.** The reply arrives in full. `tls/handshake failed` on a
   captive-portal network is expected.
6. **Photo.** The log shows `camera: capturing 1600x1200`, then
   `camera: JPEG NNNNN bytes`, and the preview appears.
   - Text in the preview reads mirrored: toggle `CONFIG_BRIDGE_CAM_HMIRROR`.
   - Upside down: toggle `CONFIG_BRIDGE_CAM_VFLIP`.
   - Preview looks like noise: flip `CONFIG_BRIDGE_PREVIEW_RGB565_BE`.
   - `no frame 0` or `capture timed out`: run `tools/camtest/`.
7. **Photo question.** The log shows the upload progress, then the reply.
