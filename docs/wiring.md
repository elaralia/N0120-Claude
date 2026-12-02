# Wiring

You wire the Pico W to the calculator in the Raspberry Pi **debugprobe**
arrangement: **two** connections to the calculator at once — the **SWD** debug
port and a **UART**. SWD is used at startup to bring the USART up and open the
MPU window; the UART carries all data afterwards.

> The Pico-side pin numbers below follow the standard debugprobe/picoprobe
> convention. Confirm them against `pico/src/board_config.h` once the Pico
> firmware is in place — that header is the source of truth for the Pico's pins.

## Pin-to-pin table

| Signal | Pico W pin | ⇄ | Calculator pin | Notes |
| --- | --- | --- | --- | --- |
| **SWCLK** | GP2 | → | SWD **CLK** pad | debug clock, Pico drives |
| **SWDIO** | GP3 | ⇄ | SWD **IO** pad | bidirectional debug data |
| **GND** (SWD) | GND | — | SWD **GND** pad | shared ground |
| **UART TX** | GP4 (Pico TX) | → | the **`RX`** test pad (PB7, MCU pin 93) | Pico talks, calc listens |
| **UART RX** | GP5 (Pico RX) | ← | the **`TX`** test pad (PB6, MCU pin 92) | calc talks, Pico listens |
| **GND** (common) | GND | — | calc GND | one common ground is enough |

Optional camera (camera builds only): an ArduCAM Mega on the Pico's SPI0,
GP16–GP19 plus 3V3/GND. It does not touch the calculator. See
[`camera.md`](camera.md#wiring-spi0).

Key points:

- **Cross TX and RX.** Pico **TX → STM32 RX**, Pico **RX ← STM32 TX**. Wiring
  TX→TX is the classic "no bytes ever arrive" mistake.
- **One ground is enough**, but every signal must share it. SWD and UART can use
  the same ground pin.
- The UART uses the calculator's labelled **`TX`/`RX` test pads** beside the
  MCU: USART1 on PB6/PB7, the **default** in
  [`shared/target_n0120.h`](../shared/target_n0120.h). If you wired different
  GPIOs, change the config macros and rebuild **both** sides; see
  [`pinout.md`](pinout.md).
- The SWD debug block is `3.3V JIO / GND JTCK / GND JTDO / NC NC / NC NRST`.
  Use **JIO** (SWDIO), **JTCK** (SWCLK) and a **GND**. Leave **3.3V** and
  **NRST** unconnected: NRST is the MCU reset, and a UART line on it would keep
  resetting the calculator.

```
   Pico W                          NumWorks N0120
  +--------+                      +------------------+
  |   GP2  |----- SWCLK --------> | SWD CLK          |
  |   GP3  |<---- SWDIO --------> | SWD IO           |
  |   GP4  |----- (Pico TX) ----> | RX pad    (PB7)  |
  |   GP5  |<---- (Pico RX) ----- | TX pad    (PB6)  |
  |   GND  |----- GND ----------- | GND              |
  +--------+                      +------------------+
```

## The SWD pads are on the back, and need soldering

The N0120's SWD/debug pads are **not** on an exposed header. As described in the
**ayabusa.dev** N0120 teardown (unofficial), they are small pads on the **back**
of the main board. To attach the Pico you will need to:

1. Open the case and locate the SWD **CLK**, **IO** and **GND** pads.
2. **Solder** fine wires (or a small adapter / pogo jig) to them — there is no
   connector to plug into.
3. Route those wires out to the Pico's GP2/GP3/GND.

This is the fiddly part of the build. Take care not to bridge adjacent pads.

## Voltage caution

- The Pico W runs its GPIO at **3.3 V**.
- The STM32H7 I/O on the N0120 may sit at roughly **~2.8 V** (the exact rail is
  not documented).
- The two are close and both are *broadly* 3.3 V-tolerant, which is why a direct
  connection usually works in practice — **but it is not guaranteed in-spec.**
  If you are cautious, or see unreliable bytes, consider a simple level-shift (or
  at minimum a series resistor on each line). Do **not** connect a 5 V signal to
  either board.
- Do **not** back-feed power between the boards in a way the design did not
  intend; share **ground**, and power each board as usual (the Pico over its own
  USB is fine during bring-up).

## How to find / choose the UART pads

There is **no public schematic** naming the N0120's exposed UART pads, so you
**choose** which STM32 GPIOs to use and wire the Pico to match. Guidance:

1. **Prefer the default: the labelled `TX`/`RX` test pads (USART1 on PB6/PB7,
   AF7).** Traced on a real N0120: TX pad → MCU pin 92 (PB6), RX pad → pin 93
   (PB7). The bring-up refuses to touch them if the running firmware has them
   on another function (PB6 can be the external flash's chip select), so a
   wrong guess fails safely.
2. **Find the pads physically.** Use the ayabusa.dev teardown photos to identify
   accessible test points / pads, and a multimeter in continuity mode to trace a
   pad back to a specific STM32 pin where you can.
3. **Pick a pin pair that:**
   - belongs to a USART/UART and a valid alternate function (see
     [`pinout.md`](pinout.md)),
   - is **not** in the keyboard matrix above,
   - is on a port the header supports (GPIOA..GPIOH),
   - and is physically reachable on the board.
4. **Set the six macros** in `shared/target_n0120.h` (`TGT_USART`,
   `TGT_TX_PORT`, `TGT_TX_PIN`, `TGT_RX_PORT`, `TGT_RX_PIN`, `TGT_GPIO_AF`),
   rebuild both firmwares, and wire to match. See [`pinout.md`](pinout.md) for a
   pick-one-and-set-these table.

When in doubt, **lower the baud** (e.g. 9600) while you confirm the wiring and
clock — see [`troubleshooting.md`](troubleshooting.md).

## Powering the Pico from the calculator's battery

You do not need a separate USB supply for the Pico — the calculator's ~3.7 V
LiPo can drive it:

| Signal | Calculator pad | → | Pico pin | Notes |
| --- | --- | --- | --- | --- |
| Battery + | **`VBAT`** pad | → | **`VSYS`** (pin 39) | VSYS takes 1.8–5.5 V via the onboard buck-boost |
| Ground | calc `GND` | — | Pico `GND` | same ground as SWD/UART |

**Do not** connect the calculator's `3.3V` pad to the Pico's `3V3(OUT)` — that
ties two regulators together. Power enters at `VSYS` only; the Pico makes its own
3.3 V.

Headroom: Wi-Fi/TLS transmit bursts spike to ~200–300 mA but are short (a single
request), not sustained. To give the battery room:

- the calculator app **auto-dims its backlight during a request** (the backlight
  is the biggest single draw) and restores it afterward;
- turning the calculator's screen brightness down generally also helps.

Expect faster battery drain and the occasional brown-out blip under load — fine
for experimental use, but don't rely on it for long unattended sessions.
