# USART pinout reference

The UART pins are **configurable**. You pick whichever free STM32H7 GPIOs you
actually wired the Pico to, declare them in
[`shared/target_n0120.h`](../shared/target_n0120.h), and rebuild **both** sides.
This page is a "pick one and set these six macros" guide.

## The six macros you edit

All in the **USER CONFIG** block at the top of `shared/target_n0120.h`:

| Macro | Meaning | Default |
| --- | --- | --- |
| `TGT_USART` | which instance (`TGT_USART1_ID` … `TGT_UART8_ID`) | `TGT_USART1_ID` |
| `TGT_TX_PORT` | GPIO port of the TX pin (`TGT_GPIOA`…`TGT_GPIOH`) | `TGT_GPIOB` |
| `TGT_TX_PIN` | TX pin number (0–15) | `6` (PB6, the TX pad) |
| `TGT_RX_PORT` | GPIO port of the RX pin | `TGT_GPIOB` |
| `TGT_RX_PIN` | RX pin number (0–15) | `7` (PB7, the RX pad) |
| `TGT_GPIO_AF` | alternate-function number for **both** pins | `7` |

Everything else (`TGT_USART_BASE`, the RCC enable register/bit, register
offsets, MPU parameters) is **derived automatically** from `TGT_USART` — you do
not edit it. `TGT_BAUD`, `TGT_HSE_HZ` and `TGT_USART_KERNEL_HZ` are separate
tuning values. The bring-up calibrates the baud itself by sending a test pattern
and keeping the clock the bridge receives correctly (see
[`troubleshooting.md`](troubleshooting.md)).

> **Constraints baked into the header:**
> - Only ports **A–H** exist (`TGT_GPIOA`..`TGT_GPIOH`). Pins on GPIOI/J are not
>   usable here.
> - `TGT_GPIO_AF` is a **single** AF applied to both TX and RX, so pick a TX/RX
>   pair that share the same alternate-function number.

## Candidate pin maps

Representative STM32H7 (RM0468) USART/UART alternate-function pin options. **AF
numbers and exact pads vary by package — always verify against the STM32H725
datasheet for the pins you actually use.** The default is marked ★.

| Instance | `TGT_USART` | TX / RX pins | AF | Keyboard-matrix clash? |
| --- | --- | --- | --- | --- |
| ★ USART1 | `TGT_USART1_ID` | **PB6 / PB7** | 7 | **none — the default: the labelled TX/RX test pads** |
| USART1 | `TGT_USART1_ID` | PA9 / PA10 | 7 | **PA10 is a matrix row** — avoid |
| USART2 | `TGT_USART2_ID` | PD5 / PD6 | 7 | none — good candidate |
| USART2 | `TGT_USART2_ID` | PA2 / PA3 | 7 | **PA2, PA3 are matrix rows** — avoid |
| USART3 | `TGT_USART3_ID` | PD8 / PD9 | 7 | no matrix clash, but **PD8/PD9 = FMC_D13/D14, likely the LCD data bus — avoid** |
| USART3 | `TGT_USART3_ID` | PB10 / PB11 | 7 | none — good candidate |
| USART3 | `TGT_USART3_ID` | PC10 / PC11 | 7 | **PC11 is a matrix column** — avoid |
| UART4 | `TGT_UART4_ID` | PA0 / PA1 | 8 | **PA0, PA1 are matrix rows** — avoid |
| UART4 | `TGT_UART4_ID` | PC10 / PC11 | 8 | **PC11 is a matrix column** — avoid |
| UART4 | `TGT_UART4_ID` | PD1 / PD0 | 8 | none — good candidate |
| UART4 | `TGT_UART4_ID` | PB9 / PB8 | 8 | none — good candidate |
| UART5 | `TGT_UART5_ID` | PC12 / PD2 | 8 | none — good candidate |
| UART5 | `TGT_UART5_ID` | PB13 / PB12 | 14 | none — verify AF (often 14) |
| USART6 | `TGT_USART6_ID` | PC6 / PC7 | 7 | **PC6 is a matrix column** — avoid |
| USART6 | `TGT_USART6_ID` | PG14 / PG9 | 7 | none — good candidate |
| UART7 | `TGT_UART7_ID` | PB4 / PB3 | 11 | none, but **PB4 is not broken out** on the N0120 debug block |
| UART7 | `TGT_UART7_ID` | PE8 / PE7 | 7 | none — good candidate |
| UART7 | `TGT_UART7_ID` | PF7 / PF6 | 7 | none, but PF6–PF9 are often QSPI/OCTOSPI flash — verify |
| UART7 | `TGT_UART7_ID` | PA15 / PA8 | 11 | **PA15, PA8 are matrix rows** — avoid |
| UART8 | `TGT_UART8_ID` | PE1 / PE0 | 8 | none — good candidate |

**Known N0120 keyboard matrix** (reverse-engineered by ayabusa.dev, unofficial):
columns **PC1, PC4, PC5, PC6, PC9, PC11**; rows on port A: **PA0, PA1, PA2, PA3,
PA6, PA7, PA8, PA10, PA15**. Any pin in this set is off-limits for the UART.

### Why USART1 on PB6/PB7 is the default

The N0120 has gold test pads labelled **`TX`** and **`RX`** next to the MCU.
Traced by continuity on a real unit (LQFP100 package, see
[n0120-hardware-findings.md](n0120-hardware-findings.md)):

- **TX pad → MCU pin 92 = PB6 = USART1_TX** (AF7)
- **RX pad → MCU pin 93 = PB7 = USART1_RX** (AF7)

Both pins carry USART1 on the same alternate function, which this header
needs, and neither is in the keyboard matrix. Labelled pads on a matching
TX/RX pair look like the factory console.

**The one caution: PB6 can also be the external flash's chip select**
(`OCTOSPIM_P1_NCS`, AF10), and one community CubeMX project for the N0120
assigns it that way. A pad labelled `TX` on the flash chip select would be
odd, but re-muxing that pin would crash the calculator. So the bring-up reads
each pin's current mode first: if the running firmware already has PB6 or PB7
on a *different* alternate function, it logs `gpio: TX is already AF10 ... NOT
touching it`, resumes the calculator and stops. If you see that, the pads
aren't usable and you need another pin pair from the table.

### The previous default: UART7 on PB3/PB4

PB3 (JTDO) and PB4 (NJTRST) are JTAG pins, idle while the calculator debugs
over SWD. PB3 is broken out as the **JTDO** pad in the debug block, but the
block's fifth pad is **NRST** (the MCU reset), not NJTRST: **PB4 is not
reachable** there. Never wire a UART line to NRST; it resets the calculator.

> Remapping JTAG pins to a UART turns off SWO trace and JTAG, but **SWD keeps
> working** (it only needs SWCLK/SWDIO), so the bridge can still re-run bring-up.

## Worked examples

### Default — USART1 on the TX/RX pads (nothing to change)

```c
#define TGT_USART     TGT_USART1_ID
#define TGT_TX_PORT   TGT_GPIOB
#define TGT_TX_PIN    6            /* PB6 = TX pad (pin 92), USART1_TX, AF7 */
#define TGT_RX_PORT   TGT_GPIOB
#define TGT_RX_PIN    7            /* PB7 = RX pad (pin 93), USART1_RX, AF7 */
#define TGT_GPIO_AF   7
```
Wire: bridge TX → the **RX pad** (PB7); bridge RX ← the **TX pad** (PB6).
The header resolves `TGT_USART_BASE` to `0x40011000` and the RCC enable to
`APB2ENR` bit 4 automatically.

### Alternative — UART7 on PB3/PB4 (only if you can reach PB4)

```c
#define TGT_USART     TGT_UART7_ID
#define TGT_TX_PORT   TGT_GPIOB
#define TGT_TX_PIN    4            /* PB4 = NJTRST, UART7_TX, AF11 */
#define TGT_RX_PORT   TGT_GPIOB
#define TGT_RX_PIN    3            /* PB3 = JTDO pad, UART7_RX, AF11 */
#define TGT_GPIO_AF   11
```
Wire: bridge TX → **PB3** (calc RX); bridge RX ← **PB4** (calc TX). PB4 is not on
the N0120's debug block.

### Alternative — UART5 on PC12/PD2 (TX and RX on different ports)

```c
#define TGT_USART     TGT_UART5_ID
#define TGT_TX_PORT   TGT_GPIOC
#define TGT_TX_PIN    12
#define TGT_RX_PORT   TGT_GPIOD
#define TGT_RX_PIN    2
#define TGT_GPIO_AF   8
```
TX and RX need not be on the same port — set each `*_PORT` independently. The
bring-up enables both ports' clocks.

## After editing

1. Rebuild the Pico firmware (it programs these registers over SWD).
2. Rebuild the calculator app (`cd numworks-app && make build`) — it reads the
   same macros to know which `TDR`/`RDR`/`ISR` to poll.
3. Re-wire the Pico's UART to the pins you chose (remember the TX/RX cross).

If the two sides are built from **different** values of these macros, the app
will poll a USART the Pico never brought up — the symptom is the app faulting and
the calculator rebooting, or a dead link. See [`troubleshooting.md`](troubleshooting.md).
