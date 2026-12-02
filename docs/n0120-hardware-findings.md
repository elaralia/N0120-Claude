# NumWorks N0120 — hardware findings

Research consolidated 2026-11-29. Status tags: **[CONFIRMED]** primary source
verified · **[SECONDARY]** community teardown/report · **[INFERRED]** reasoning.
Pin numbers are never invented here — where a value is unknown it says so.

## Quick facts

| Item | Value | Status |
|------|-------|--------|
| MCU | **STM32H725VET6**, LQFP100, board designator **U1** | [CONFIRMED] |
| FCC ID | **2ALWP-N0120** (NumWorks SAS, granted 2023-04-12) | [CONFIRMED] |
| Board revision | 4.19 (silkscreen near USB-C) | [CONFIRMED] |
| USB | USB-C | [CONFIRMED] |
| **UART console pads** | **labeled gold pads `TX`, `RX`, `VREF+` beside the MCU** | [CONFIRMED physical] |
| UART GPIO / USART instance behind those pads | **TX → PB6, RX → PB7 (USART1, AF7)** | [TRACED on one unit] |
| HSE crystal | ~25 MHz | [INFERRED] |
| SYSCLK / APB (NumWorks runtime) | **NOT PUBLIC** | — |

## 1. UART / serial console — the important one

- **[CONFIRMED]** The FCC internal photos (report DDT-R21122102-1E01, PCB
  component-side + MCU close-up) show three silkscreen-labeled gold test pads
  immediately next to the STM32: **`TX`**, **`RX`**, **`VREF+`** (the last is the
  ADC reference, co-located). A separate single `TX` pad is visible at the MCU's
  lower-right. This is the factory/bench **serial console**, which NumWorks runs
  at **115200 8N1** (the shared `console_uart.cpp` driver comment: *"We use a
  115200 8N1 serial port"*). **This labeled pad block is almost certainly what a
  "connect to the calculator's UART" instruction refers to.**
- **[NOT PUBLIC]** Which STM32 GPIO pins and which USART instance those pads
  route to is **not published anywhere**. Verified by direct checkout:
  - `numworks/epsilon`: the `n0120/config/` dir has `board.h`, `timing.h`, flash
    and USB headers but **no `console.h` and no clock driver**; a history-wide
    search for `USART(`, `RxPin`, `console_uart` finds nothing for N0120.
  - `UpsilonNumworks/Upsilon` and `Omega-Numworks/Omega` contain only n0100 /
    n0110 / n0115 device folders — **no n0120 at all**.
- **[CONFIRMED]** Do **not** assume PD8/PD9: the community CubeMX bootloader
  project `N120BootloaderCPP.ioc` sets `PD8=FMC_D13`, `PD9=FMC_D14` and enables
  no USART — on this board PD8/PD9 are the external-memory / LCD FMC bus.
- **N0110 reference pattern** (what NumWorks reuses), from Upsilon
  `n0110/.../config/console.h` **[CONFIRMED]**: `USART6`, `TX=PC6`, `RX=PC7`,
  `AF8`, `APB2=96 MHz`, `USARTDIV=833`. On the **N0120** PC6 is a *keyboard
  column* (ayabusa), so the console moved to **different, unknown** GPIOs.

### What this means for this project

Because the exact GPIO/USART is unknown, there are two workable strategies. See
[pinout.md](pinout.md) for how to pick and configure.

1. **Wire to the real `TX`/`RX` pads and let the Pico auto-detect** which USART
   they belong to by reading the target's GPIO alternate-function registers over
   SWD (`swd_autodetect_usart()`), or by continuity-probing the pad to an MCU
   pin. Preferred, because it uses the labeled pads and, if the factory console
   is live, also reveals the baud divisor.
2. **Wire to the JTAG pads and use known pins** — UART7 on PB3 (JTDO) / PB4
   (NJTRST), AF11, which the Pico brings up itself. No discovery needed; this is
   the compiled-in default.

## 2. SWD / debug

- **[SECONDARY]** ayabusa determined the debug block *by probing* (no schematic).
  2×5 block, left | right, top→bottom:

  | Left | Right |
  |------|-------|
  | 3.3V | JIO  → SWDIO (PA13) |
  | GND  | JTCK → SWCLK (PA14) |
  | GND  | JTDO → PB3 |
  | NC   | NC   |
  | NC   | NRST → reset |

  The `JIO/JTCK/JTDO → SWDIO/SWCLK/PB3` mapping is standard ARM/STM32 pin sharing,
  not an on-board label.
- **[SECONDARY]** Parisse: only **GND + SWDIO + SWCLK** are needed, plus an
  optional 4th wire to a small gold pad for "connect under reset" (some N0120
  units need it).
- **[CONFIRMED]** FCC photos independently show labeled `NRST`, `BOOT0` (own
  pad), `SW_RESET`, `3.3V`, `GND` pads — every debug signal ayabusa lists exists.

## 3. Test points

- **[CONFIRMED]** Component side by the MCU: `TX`, `RX`, `VREF+`, `BOOT0`,
  `SW_RESET`, `NRST`, `LD1`, crystal `X2`. By the display FFC: `VBAT`, `3.3V`,
  `GND`. Back (dome) side: keyboard matrix pads `SW_A1`…`SW_I4`.

## 4. Clocks — why the baud divisor is a tuning value

- **HSE: likely 25 MHz [INFERRED]** (community `.ioc` only; must match the real
  crystal to boot, so plausible but not independently confirmed).
- **SYSCLK / AHB / APB: NOT PUBLIC [—]**. The `.ioc`'s 64 MHz SYSCLK is that
  project's config, not NumWorks' runtime. N0110 ran APB2 = 96 MHz; the N0120 on
  an H7 almost certainly runs higher, but the exact value is unknown.
- **Consequence:** the USART kernel clock feeding the console is unconfirmed, so
  `BRR` cannot be computed from public data. The console is 115200 8N1 by
  convention, but `USARTDIV` for the N0120 is undocumented. This is exactly why
  `TGT_USART_KERNEL_HZ` is a tuning value and the Pico also offers
  `swd_measure_usart_clock()` (read the live RCC tree over SWD).

## 5. Memory map (confirmed background)

From epsilon `n0120/config/board.h` **[CONFIRMED]**: internal flash
`0x08000000` (512 KiB), external flash `0x90000000` (8 MiB; slot A `0x90000000`,
slot B `0x90400000`), SRAM `0x24000000` (256 KiB), ST system bootloader
`0x1FF00000`.

### TX/RX pads traced (continuity, one real N0120)

- `TX` pad → MCU **pin 92 = PB6**; `RX` pad → MCU **pin 93 = PB7** (LQFP100).
- On the STM32H725 (DS13311 Table 9) that pair is **USART1, AF7**
  (PB6 = USART1_TX, PB7 = USART1_RX). This is now the compiled-in default.
- **Conflict to keep in mind:** the community CubeMX project (Sources) assigns
  PB6 to `OCTOSPIM_P1_NCS` (external flash chip select, AF10) and PB5 to the
  green LED. The bring-up therefore reads PB6/PB7's live mode/AF over SWD and
  refuses to re-mux them if the running firmware has them on another AF.
- The SWD debug block is `3.3V JIO / GND JTCK / GND JTDO / NC NC / NC NRST`:
  **PB4 (NJTRST) is not broken out**; the fifth pad is the MCU reset.

## Open items (no public data exists)

1. ~~The exact STM32 GPIO + USART instance behind the `TX`/`RX` pads.~~ Traced:
   PB6/PB7, USART1 (above). Still to confirm on the live firmware: that PB6 is
   not the flash chip select (the bring-up checks this).
2. The real SYSCLK/APB clocks NumWorks firmware runs (hence the baud divisor).
3. Independent confirmation of the 25 MHz HSE (read crystal X2's marking). The
   bring-up no longer depends on it: it calibrates the baud on the wire.

The only ways to close (1)–(3) are to **continuity-probe `TX`/`RX`/`VREF+` to the
MCU pins** and read the crystal marking on a real unit, or to let the Pico
**auto-detect over SWD**.

## Sources

- FCC internal photos (PCB + MCU): <https://fccid.io/2ALWP-N0120> — report
  DDT-R21122102-1E01.
- ayabusa teardown: <https://blog.ayabusa.dev/2025/11/07/lets-create-an-os-for-the-numworks-a-different-approach-part-2/>
- Parisse khicas-NW (SWD, RDP, flash map): <https://www-fourier.univ-grenoble-alpes.fr/~parisse/numworks/khicasnw.html>
- CubeMX bootloader project (MCU=STM32H725VET6, FMC on PD8/PD9, no USART):
  <https://github.com/gmtii/Numwork-N120-Crack>
- epsilon (N0120 config; no public console/clock driver):
  <https://github.com/numworks/epsilon>
- Upsilon (N0110 console pattern; shared 115200 8N1 UART driver):
  <https://github.com/UpsilonNumworks/Upsilon>
- TI-Planet (FCC ID, board rev, STM32H725): <https://tiplanet.org/forum/viewtopic.php?f=97&t=25806>
