# USART pinout reference

The UART pins are **configurable**. You pick whichever free STM32H7 GPIOs you
actually wired the Pico to, declare them in
[`shared/target_n0120.h`](../shared/target_n0120.h), and rebuild **both** sides.
This page is a "pick one and set these six macros" guide.

## The six macros you edit

All in the **USER CONFIG** block at the top of `shared/target_n0120.h`:

| Macro | Meaning | Default |
| --- | --- | --- |
| `TGT_USART` | which instance (`TGT_USART1_ID` … `TGT_UART8_ID`) | `TGT_USART3_ID` |
| `TGT_TX_PORT` | GPIO port of the TX pin (`TGT_GPIOA`…`TGT_GPIOH`) | `TGT_GPIOD` |
| `TGT_TX_PIN` | TX pin number (0–15) | `8` |
| `TGT_RX_PORT` | GPIO port of the RX pin | `TGT_GPIOD` |
| `TGT_RX_PIN` | RX pin number (0–15) | `9` |
| `TGT_GPIO_AF` | alternate-function number for **both** pins | `7` |

Everything else (`TGT_USART_BASE`, the RCC enable register/bit, register
offsets, MPU parameters) is **derived automatically** from `TGT_USART` — you do
not edit it. `TGT_BAUD` and `TGT_USART_KERNEL_HZ` are separate tuning values (see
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
| USART1 | `TGT_USART1_ID` | PB6 / PB7 | 7 | none — good candidate |
| USART1 | `TGT_USART1_ID` | PA9 / PA10 | 7 | **PA10 is a matrix row** — avoid |
| USART2 | `TGT_USART2_ID` | PD5 / PD6 | 7 | none — good candidate |
| USART2 | `TGT_USART2_ID` | PA2 / PA3 | 7 | **PA2, PA3 are matrix rows** — avoid |
| ★ USART3 | `TGT_USART3_ID` | **PD8 / PD9** | 7 | **none — the default** |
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
| UART7 | `TGT_UART7_ID` | PE8 / PE7 | 7 | none — good candidate |
| UART7 | `TGT_UART7_ID` | PF7 / PF6 | 7 | none — good candidate |
| UART7 | `TGT_UART7_ID` | PA15 / PA8 | 11 | **PA15, PA8 are matrix rows** — avoid |
| UART8 | `TGT_UART8_ID` | PE1 / PE0 | 8 | none — good candidate |

**Known N0120 keyboard matrix** (reverse-engineered by ayabusa.dev, unofficial):
columns **PC1, PC4, PC5, PC6, PC9, PC11**; rows on port A: **PA0, PA1, PA2, PA3,
PA6, PA7, PA8, PA10, PA15**. Any pin in this set is off-limits for the UART.

## Worked examples

### Default — USART3 on PD8/PD9 (nothing to change)

```c
#define TGT_USART     TGT_USART3_ID
#define TGT_TX_PORT   TGT_GPIOD
#define TGT_TX_PIN    8
#define TGT_RX_PORT   TGT_GPIOD
#define TGT_RX_PIN    9
#define TGT_GPIO_AF   7
```
Wire: Pico GP4 (TX) → **PD9** (calc RX); Pico GP5 (RX) ← **PD8** (calc TX).

### Alternative — USART1 on PB6/PB7

```c
#define TGT_USART     TGT_USART1_ID
#define TGT_TX_PORT   TGT_GPIOB
#define TGT_TX_PIN    6
#define TGT_RX_PORT   TGT_GPIOB
#define TGT_RX_PIN    7
#define TGT_GPIO_AF   7
```
Wire: Pico GP4 (TX) → **PB7** (calc RX); Pico GP5 (RX) ← **PB6** (calc TX).
The header resolves `TGT_USART_BASE` to `0x40011000` and the RCC enable to
`APB2ENR` bit 4 automatically.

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
