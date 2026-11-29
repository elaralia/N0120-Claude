# NumWorks N0120 — "Claude" app

The calculator-side half of the project: an [EADK](https://github.com/numworks/epsilon-sample-app-c)
external app (`.nwa`) that talks to a Raspberry Pi Pico W over UART to set up
Wi-Fi and chat with the Claude API. See the repo [root README](../README.md) and
[docs/architecture.md](../docs/architecture.md) for how the two halves fit
together.

## What it does

- **Ask Claude** — type a prompt on the keypad, stream the reply into a
  scrolling console.
- **Wi-Fi setup** — scan, pick a network, enter the password; the Pico stores it.
- **Set API key** — paste your Anthropic key (masked); it is sent to and kept on
  the Pico, never on the calculator.
- **Choose model** — pick a Claude model or enter a custom id.
- **Status** — show Wi-Fi phase, SSID and IP.

## How it reaches the UART

An EADK app runs *unprivileged*, and the MPU blocks peripheral registers, so the
app cannot turn a USART on by itself. The Pico W — wired to the calculator's SWD
port as well — does that over the debug link and opens an MPU window for the
USART (see [docs/architecture.md](../docs/architecture.md)). This app then does
plain polled reads/writes of the USART data registers (`src/uart.c`). The USART
instance, pins, alternate function and baud all come from
[`../shared/target_n0120.h`](../shared/target_n0120.h) — **edit that one header
to match your wiring and rebuild both sides.**

## Build

Requirements:

- `arm-none-eabi-gcc` (Arm GNU toolchain)
- Node.js (the `nwlink` packager is fetched automatically by `npx`)

```bash
make build
```

Produces `output/app.nwa`. `make CAMERA=1 build` adds the **Take photo**
screen (needs Pico firmware built with `-DWITH_CAMERA=ON`; see
[`../docs/camera.md`](../docs/camera.md)). Install it either by uploading `output/app.nwa` at
[my.numworks.com/apps](https://my.numworks.com/apps), or over USB:

```bash
make run        # calls `nwlink install-nwa`
make clean
```

### Node 22 note

`nwlink@0.0.16` assigns the now read-only global `navigator` and crashes on
Node ≥ 21. The Makefile routes nwlink through `tools/nwlink-shim.js`, which
redefines that global first. To use the stock invocation on an older Node:

```bash
make build NWLINK='npx --yes -- nwlink@0.0.16'
```

## Layout

| File | Purpose |
|------|---------|
| `src/main.c`  | App flow: handshake, menu, and each screen. |
| `src/ui.c/.h` | Screen drawing, keypad→ASCII text entry, scrolling console. |
| `src/link.c/.h` | Message layer over the shared framing (send/pump/handshake). |
| `src/uart.c/.h` | Polled USART register access (needs the Pico's MPU window). |
| `src/icon.png` | 55×56 app icon. |
| `tools/nwlink-shim.js` | Node ≥ 21 workaround for nwlink. |

The wire protocol and target register map are shared with the Pico in
[`../shared/`](../shared/).
