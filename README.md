# Claude on NumWorks (N0120)

Chat with Claude, and show it photos, from a **NumWorks N0120** graphing
calculator.

The calculator has no radio. It also runs third-party apps unprivileged behind
an MPU, so an app can't even switch on a serial port by itself. This project
adds three pieces:

1. **A small patch to the LibreCalc bootloader** (`bootloader-patches/`). Before
   it starts Epsilon, it switches on USART1 on the calculator's `TX`/`RX` pads
   and opens an MPU window so the app may use it.
2. **A bridge board**, by default an **M5Stack Stamp-S3Bat** (ESP32-S3) with
   the **Cam3660** camera (`esp32/`). It talks to the calculator over that
   UART, and to `api.anthropic.com` over Wi-Fi with verified TLS. It also takes
   the photos.
3. **The "Claude" calculator app** (`numworks-app/`). It handles connecting,
   Wi-Fi, the API key, model choice, taking photos and the chat console.

A Raspberry Pi Pico 2 W can stand in for the Stamp (`pico/`). It can also open
the UART itself over SWD, with no bootloader change. See
[Alternative: Pico W bridge](#alternative-pico-w-bridge).

> **Status:** working end to end on a real N0120 with Epsilon 25.2.0: the
> bootloader, the UART link, Wi-Fi, streamed replies and photos.
> See [Known issues](#known-issues).

---

## How it fits together

```
        NumWorks N0120                          M5Stack Stamp-S3Bat
  +------------------------------+          +------------------------------+
  | internal flash:              |          | ESP32-S3, 8 MB PSRAM         |
  |  LibreCalc bootloader        |          |                              |
  |  + USART1/MPU patch          |          |  claude bridge firmware      |
  |      | boots                 |          |   UART peer, Wi-Fi, TLS,     |
  |      v                       |          |   Claude API, camera         |
  | external flash:              |          |                              |
  |  Epsilon 25.2.0              |          |  Cam3660 (OV3660) on the     |
  |   "Claude" app (unpriv.)     |          |  BTB connector               |
  |   polled USART1 via MPU r8   |          |                              |
  |                              |          |                              |
  |  TX pad (PB6) ---------------UART------->  G8  (UART1 RX)            |
  |  RX pad (PB7) <--------------UART-------- G7  (UART1 TX)             |
  |  GND -------------------------GND-------- GND                        |
  |  battery +/- ----------------BAT--------- BAT (SH1.0)                |
  +------------------------------+          +--------------+---------------+
                                                           |
                                               Wi-Fi, TLS (CA-checked)
                                                           v
                                           https://api.anthropic.com/v1/messages
```

The UART runs at 115200 baud and carries CRC-checked frames
(`shared/claude_link.h`). The link resynchronises after noise or a reset.

---

## Features

- **Chat:** type a prompt on the keypad and the reply is shown in a
  scrolling console.
- **Modes:** **Solve** (full working, one mark per step), **Next step**
  (checks your working and gives only the next step), **Calculator** (also
  puts the calculations into the Calculation history and graphs into
  Grapher; needs the patched Epsilon) and **Chat**. See
  [numworks-app/](numworks-app/README.md#modes).
- **Camera:** take a 2048×1536 photo, preview it on the calculator, and attach
  it to your next question, for example "solve this", "what's in this
  picture" or "read this page".
- **Photos:** every photo is also saved on the Stamp (about 45 of them). The
  separate **Photos** app shows them as a gallery of thumbnails and
  full-screen in colour, with 2x and 5x zoom. See
  [photos-app/](photos-app/README.md).
- **xkcd:** read xkcd comics over Wi-Fi: latest, previous/next, random or by
  number, with zoom and the alt text. The Stamp downloads and scales them.
  See [xkcd-app/](xkcd-app/README.md).
- **Wi-Fi setup** on the calculator (scan and pick a network), or
  [baked-in defaults](#optional-bake-in-your-key-and-wi-fi).
- **API key** entry on the calculator. The key is stored on the Stamp (NVS
  flash), never on the calculator.
- **Model choice:** pick a Claude model or enter any model id.
- **Bridge log:** the Stamp's warnings, errors and camera messages appear on
  the calculator.
- **UART diagnostics:** register dump, error counters, and a baud-rate test.
- **Stamp extras** (from the original design; not yet tested on this build):
  battery charging over its USB-C, sleep and wake with the calculator, and a
  CMSIS-DAP debug probe for the calculator over USB. See
  [docs/esp32-stamp.md](docs/esp32-stamp.md).

---

## What you need

| Part | Notes |
|---|---|
| NumWorks **N0120** | Running Epsilon 25.x. Tested with 25.2.0. |
| M5Stack **Stamp-S3Bat** (S015) | ESP32-S3-PICO-1-N8R8: 8 MB flash, 8 MB PSRAM. |
| M5Stack **Stamp-AddOn Cam3660** (A182) | OV3660, 3 MP, fixed focus, sharp from about 20 cm. |
| Fine wire and a soldering iron | For the four connections to the calculator board. |
| A computer with `dfu-util`, `esptool`, `arm-none-eabi-gcc` and Node.js | Prebuilt images are in `flash/`, so you only need the compiler to build. |

---

## Quick start

### 1. Install the bootloader

The patched bootloader lives in the calculator's internal flash. It starts
Epsilon from external flash unchanged, so your apps and data stay where they
are.

1. Hold **6** while resetting the calculator. That opens LibreCalc's
   recovery DFU.
2. Run:

```bash
dfu-util -a 0 -D flash/librecalc-bootloader.dfu
```

The patch and how to rebuild the image are in
[`bootloader-patches/`](bootloader-patches/CHANGES.md). Use the `.dfu` file,
not a raw `.bin`: the raw image overlaps LibreCalc's metadata page, so a
recovery-DFU flash fails at about 96 %.

### 2. Wire the Stamp

| Stamp | | Calculator |
|---|---|---|
| **G7** (UART1 TX) | → | **`RX`** test pad (PB7) |
| **G8** (UART1 RX) | ← | **`TX`** test pad (PB6) |
| **GND** | — | GND |
| **BAT** (SH1.0 +/−) | — | battery +/−, which powers the Stamp |
| G5 / G6 | (optional) | debug block JTCK / JIO. Only needed for the USB debug probe, or to bring the UART up without the bootloader. |

The camera plugs into the Stamp's BTB connector. Full details are in
[docs/esp32-stamp.md](docs/esp32-stamp.md).

> **Don't plug the Stamp's USB-C into a computer while its BAT lead is
> connected to the calculator battery.** Disconnect BAT first whenever you
> flash it.

### 3. Flash the Stamp

Put the Stamp in download mode, with GPIO0 held low as it powers up. Then,
from `flash/stamp-s3/`:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 --after watchdog_reset write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 claude_esp32_2wire.bin 0x1F0000 ota_data_initial.bin
```

(`claude_esp32_1wire.bin` for the single-wire link.) A saved key and networks
are kept. This is needed once: from then on the Stamp updates over Wi-Fi, from
**Stamp firmware** in the Claude app. See
[docs/esp32-stamp.md](docs/esp32-stamp.md#updating).

### 4. Build and install the app

Connect the calculator over USB with Epsilon running, then:

```bash
cd numworks-app
make run
```

This builds `output/app.nwa` and installs it with `nwlink`. Text is twice
the normal size by default; the menu's **Text size** item switches it. Build
[`photos-app/`](photos-app/) and
[`xkcd-app/`](xkcd-app/) first (`make build` in each) to install them
alongside, since `nwlink` replaces every installed app. **Photos** takes
photos with a live preview and browses the ones saved on the Stamp, and
**xkcd** reads xkcd comics. You can also
upload `output/app.nwa` at my.numworks.com. The camera screen is included by
default; `make CAMERA=0` leaves it out. See
[numworks-app/README.md](numworks-app/README.md).

### 5. Use it

Open **Claude**. Choose **Connect bridge**, then **Wi-Fi setup** and
**Set API key** (or use [defaults](#optional-bake-in-your-key-and-wi-fi)),
then **Ask Claude** or **Take photo**.

### Optional: bake in your key and Wi-Fi

```bash
cp numworks-app/src/defaults.h.example numworks-app/src/defaults.h
```

Edit the copy and rebuild the app. After **Connect bridge**, the app sends the
key and network to the Stamp, once. For more networks, or certificates, use
[`stamp-setup.txt`](numworks-app/README.md#the-stamps-settings). Both files are
gitignored. Anyone with the `.nwa` file can read the values back, so keep that
build to yourself.

---


### Later updates

Plug the calculator in and run `./update` in this folder. It gets the newest
version and installs what changed, and keeps your apps, graphs and scripts
([details](docs/librecalc-1.0.md#updating)). The Stamp updates over Wi-Fi, from
**Stamp firmware** in the Claude app.

## The camera

- **Photos are 2048×1536 JPEG**, compressed by the sensor itself.
- **Fixed focus:** hold the page about 20–30 cm away.
- **The preview is the photo itself**, decoded at 1/8 scale and shown at
  160×120 on the calculator.
- **The camera's own pixel clock is used.** If a module gives none (the first
  one here had that line shorted to ground), the firmware falls back to
  XCLK by itself; see
  [docs/esp32-stamp.md](docs/esp32-stamp.md#pixel-clock-from-xclk).
- If the camera misbehaves, [`tools/camtest/`](tools/camtest/README.md) is a
  standalone test firmware. It captures each size and dumps the pictures over
  USB.

More detail: [docs/camera.md](docs/camera.md).

---

## Repository layout

```
N0120-Claude/
├── README.md               <- you are here
├── numworks-app/           <- the "Claude" EADK app that runs ON the calculator
├── esp32/                  <- Stamp-S3Bat bridge firmware (ESP-IDF 5.5), the default
├── pico/                   <- Pico 2 W bridge firmware (pico-sdk), the alternative.
│                              bridge.c and the parsers are shared with esp32/
├── shared/                 <- protocol + register map, compiled by both sides
├── bootloader-patches/     <- LibreCalc patch: USART1 + MPU regions 8-10, USB handoff
├── epsilon-patches/        <- Epsilon 25.2.0 userland: keep apps, bigger text, Distributions,
│                              Claude results, home order, no language/country screens,
│                              implicit curves + Argand loci, any-equation solver, Notes,
│                              Maths (with a CAS), Physics, 3D in Grapher, shut down/restart
├── photos-app/             <- "Photos" app: camera with live preview, gallery and viewer
├── xkcd-app/               <- "xkcd" app: xkcd comics, downloaded and scaled by the Stamp
├── flash/                  <- prebuilt images, see flash/README.md
│   ├── librecalc-bootloader.dfu
│   └── stamp-s3/           <- the Stamp's firmware, and ota.json for updates over Wi-Fi
├── update                  <- brings the calculator up to date: plug it in and run ./update
├── tools/
│   ├── bridge_usb.py       <- talk to the Stamp from a computer
│   ├── qemu_test.py        <- tests of the firmware and the app (app_host/) in an emulator
│   ├── release_stamp.py    <- collect a new Stamp build into flash/
│   ├── camtest/            <- standalone Cam3660 test firmware (logs over USB)
│   ├── flash_epsilon.sh    <- restore a stock Epsilon 25 install
│   ├── prepare_flash.py
│   └── check-builds.sh     <- build every variant (used by CI)
└── docs/
    ├── esp32-stamp.md      <- Stamp wiring, power, build/flash, probe mode
    ├── camera.md           <- camera use and bring-up
    ├── architecture.md     <- the MPU problem, bootloader vs SWD bring-up, protocol
    ├── troubleshooting.md
    ├── wiring.md, pinout.md, n0120-hardware-findings.md
    └── camera-implementation-brief.md
```

---

## Known issues

- **A reply can occasionally stall partway and the app then crashes.**
  Reopening the app and reconnecting works. The cause hasn't been found yet.
- **The Stamp's status LED is off in camera builds.** It shares GPIO21 with
  the camera's D0 line.
- **The Stamp deep-sleeps after 1 minute without traffic** to save the
  calculator's battery. Its next request wakes it, and the app shows "Waking
  the bridge..." for a second or two. Wakes caused by noise on the link go
  straight back to sleep without starting Wi-Fi. A photo waiting to be sent is held
  again from the Photos gallery after it wakes. WAKE isn't wired yet, so the
  deeper power-down doesn't happen. See
  [docs/esp32-stamp.md](docs/esp32-stamp.md#sleep-and-wake).
- **Charging over the Stamp's USB-C and the USB debug probe are untested** in
  this setup.
- **Epsilon deletes installed apps when it restarts** after anything but a
  crash. [epsilon-patches/](epsilon-patches/) has an Epsilon 25.2.0 userland
  that keeps them, draws all text bigger, lets Distributions solve an
  interval with one bound fixed, and takes Calculator mode's results. It
  also adds implicit curves and Argand diagram loci (with tracing and
  intersections) in Grapher, a numerical solver for any system in
  Equations, the negative binomial in Distributions, a formula sheet on
  **Shift** then **Ans**, and a Maths app with a CAS; Notes and all of Maths but its hypothesis tests are hidden in exam mode. Untested on
  hardware.
- **Lost the calculator's TX pad?** There's a single-wire mode that uses the
  RX pad only. It's untested on hardware so far. See
  [docs/single-wire.md](docs/single-wire.md).

---

## Alternative: Pico W bridge

The original design used a **Raspberry Pi Pico 2 W** (or Pico W) wired in the
debugprobe arrangement. Over SWD it brings the USART up and opens the MPU
window at startup, so it works with an unmodified calculator, without the
bootloader patch. An ArduCAM Mega camera is optional. The same app works with
it; build with `make CAMERA=0` if the Pico has no camera. See
[pico/README.md](pico/README.md), [docs/wiring.md](docs/wiring.md) and
[docs/architecture.md](docs/architecture.md).

---

## Safety and scope

> This is an experimental project for your own calculator.

- **Bootloader:** it replaces the calculator's bootloader with LibreCalc, a
  free, independent bootloader, plus a small patch. It write-protects its own
  sectors every boot. Recovery DFU (hold **6** at reset) is always available
  to reflash it. `tools/flash_epsilon.sh` restores a complete stock Epsilon 25
  install from the ST ROM DFU.
- **Unofficial details:** the UART and MPU details are reverse-engineered,
  and an Epsilon update could change them. The bootloader patch relies on
  Epsilon using only MPU regions 0–7.
- **API key:** it's stored on the Stamp in NVS flash, unencrypted. Anyone
  holding the board can read it back. Treat the Stamp as holding a secret,
  and turn off `CONFIG_BRIDGE_PERSIST_SECRETS` to keep the key RAM-only.
- **Battery:** the Stamp runs from the calculator's cell. Don't connect the
  Stamp's USB-C and the calculator battery at the same time unless you've
  checked the charging path for your setup.

---

## License

GPL-3.0. See [`LICENSE`](LICENSE). The LibreCalc patch in
`bootloader-patches/` is GPL-3.0 too, like LibreCalc itself.
