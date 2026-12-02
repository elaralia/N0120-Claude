# Claude on NumWorks (N0120)

Chat with the Claude API from a **NumWorks N0120** graphing calculator.

The calculator has no radio and runs third-party apps unprivileged behind an
MPU, so it cannot do networking (or even turn on a UART) by itself. A
**Raspberry Pi Pico 2 W** (or the original Pico W), wired to the calculator in a Raspberry Pi *debugprobe*
arrangement, does two jobs:

1. At startup it uses the calculator's **SWD** debug port to bring a USART to
   life and open a tiny MPU window so the unprivileged app may use it.
2. It then acts as the calculator's network stack: UART on one side, Wi-Fi +
   TLS to `api.anthropic.com` on the other.

The on-calculator app (`numworks-app/`) is the front end: Wi-Fi setup, API-key
entry, model choice, and a prompt/response console.

---

## Hardware block diagram

```
      NumWorks N0120 calculator                 Raspberry Pi Pico W
  +---------------------------------+        +-------------------------+
  |  STM32H725  (Cortex-M7, MPU)    |        |  RP2350 + CYW43439 WiFi  |
  |                                 |        |                         |
  |  "Claude" EADK app (unpriv.)    |        |  claude-link firmware    |
  |    UI  -> link -> polled UART   |        |    UART peer + bridge    |
  |                                 |        |                         |
  |   SWD debug port  <=============SWD======> GP2 SWCLK / GP3 SWDIO    |
  |     (bypasses MPU)              |        |   (brings up the USART,  |
  |                                 |        |    opens the MPU window) |
  |                                 |        |                         |
  |   USART  RX  <------------------UART----- GP4  Pico TX              |
  |   (TX/RX pads, PB6/PB7) --------UART----> GP5  Pico RX              |
  |          GND ===================GND====== GND                      |
  +---------------------------------+        +-----------+-------------+
                                                         |
                                               Wi-Fi + TLS 1.2/1.3
                                                         |
                                                         v
                                              https://api.anthropic.com
                                                   /v1/messages
```

The SWD link is used **only at startup** to configure the USART and MPU. After
that, all calculator <-> Pico traffic is ordinary polled UART.

---

## Features

- Scan and join a Wi-Fi network from the calculator keypad.
- Enter your Anthropic API key on the calculator; it is **stored on the Pico**,
  never in the calculator's flash.
- Pick a model (`claude-opus-4-8`, `claude-sonnet-4-5`, `claude-haiku-4-5`, or a
  custom id).
- Ask a prompt and watch the reply **stream** back into a scrolling console.
- **Optional camera (vision):** photograph a page with an ArduCAM Mega on the
  Pico, preview it on the calculator, and attach it to your next question.
  Compile-time option on both sides (`make CAMERA=1`, `-DWITH_CAMERA=ON`); see
  [`docs/camera.md`](docs/camera.md).
- **Alternative bridge board:** an M5Stack **Stamp-S3Bat** (ESP32-S3) with its
  OV3660 camera add-on. It's camera, battery charger and Wi-Fi bridge in one,
  sleeps and wakes with the calculator, and becomes a **CMSIS-DAP debug probe**
  for the calculator when plugged into a computer. See
  [`docs/esp32-stamp.md`](docs/esp32-stamp.md).
- A compact, CRC-checked framed link (`shared/claude_link.h`) that resynchronises
  after noise or a reset.

---

## Repository layout

```
N0120-Claude/
├── README.md            <- you are here
├── numworks-app/        <- EADK external app that runs ON the calculator
│   ├── Makefile         <- builds output/app.nwa (arm-none-eabi-gcc + nwlink)
│   └── src/             <- main.c, ui.c, uart.c, link.c
├── pico/                <- Raspberry Pi Pico W firmware (pico-sdk)
│   └── src/             <- swd_bringup.*, board_config.h, Wi-Fi/API bridge;
│                           bridge.c + the pure modules are shared with esp32/
├── esp32/               <- ESP-IDF firmware for the M5Stack Stamp-S3Bat (+ Cam3660)
│   └── main/            <- board implementations, CMSIS-DAP probe (Free-DAP)
├── shared/              <- headers compiled by BOTH sides (source of truth)
│   ├── target_n0120.h       <- register map + configurable UART/MPU bring-up
│   ├── claude_link.h        <- wire protocol: message set + CRC
│   └── claude_link_frame.h  <- header-only frame encoder/decoder
└── docs/
    ├── architecture.md  <- the MPU problem and the SWD-assisted-UART solution
    ├── wiring.md        <- pin-to-pin wiring, SWD pads, voltage notes
    ├── pinout.md        <- candidate USART pin maps; which macros to edit
    ├── camera.md        <- optional camera: wiring, build switch, focus, bring-up
    ├── esp32-stamp.md   <- Stamp-S3Bat bridge: wiring, charging, sleep, probe mode
    └── troubleshooting.md
```

---

## Quick start

1. **Wire the Pico to the calculator.** SWD (GP2/GP3) to the calculator's debug
   pads, UART (GP4/GP5) to the USART pins you chose, common ground. See
   [`docs/wiring.md`](docs/wiring.md).
2. **Choose your UART pins.** The default is USART1 on the calculator's
   labelled `TX`/`RX` test pads (PB6/PB7). If you wired different GPIOs, edit the
   macros in `shared/target_n0120.h` (see [`docs/pinout.md`](docs/pinout.md))
   and rebuild **both** sides.
3. **Build and flash the Pico firmware.** See `pico/README.md`.
4. **Build and install the calculator app:**
   ```sh
   cd numworks-app
   make run        # builds output/app.nwa and installs over USB via nwlink
   ```
   (or `make build` and upload `output/app.nwa` through my.numworks.com). See
   `numworks-app/README.md`.
5. Open **Claude** on the calculator, set Wi-Fi, paste your API key, and ask.

If the app says *"Could not reach the Pico"*, start with
[`docs/troubleshooting.md`](docs/troubleshooting.md).

---

## Safety / scope

> **This is an experimental project for your own calculator.** Read this before
> wiring anything.

- The Pico **pokes a running calculator kernel over SWD**: it halts the
  Cortex-M7, writes clock/GPIO/USART registers, and opens an MPU region. This is
  not an officially supported NumWorks mechanism and relies on reverse-engineered
  and *unofficial* details of the N0120 (its kernel and schematics are not
  public). It may break with a firmware update.
- Use it **only on a device you own** and are willing to risk. If a wrong USART
  base address or an un-opened MPU window makes the app fault, the calculator
  reboots.
- **Recovery:** a mis-wire or a bad config does not normally brick the device —
  worst case, reflash the stock firmware over USB in **DFU** mode
  (`my.numworks.com` / `dfu-util`). See the recovery section in
  [`docs/troubleshooting.md`](docs/troubleshooting.md).
- **The UART pinout must match your wiring.** There is no public schematic naming
  the N0120's exposed UART pads, so you pick free GPIOs, set them in
  `shared/target_n0120.h`, and wire to match. Build both sides from the same
  header.
- **API key:** you enter it on the calculator; it is sent to the Pico and stored
  there. Treat the Pico as holding a secret.

---

## License

See [`LICENSE`](LICENSE).
