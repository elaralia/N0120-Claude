# Architecture

## The problem: an unprivileged app cannot turn a UART on

NumWorks Epsilon runs third-party apps (EADK `.nwa` externals) **unprivileged**,
behind the Cortex-M7 **MPU**. In the last public NumWorks kernel source, the MPU
is configured so that peripheral registers — RCC (clocks), GPIO (pin muxing),
the USARTs, and so on — are **privileged-only**. The only peripheral surface a
third-party app is given is USB. On top of that, **EADK exposes no serial/UART
API** at all.

The consequence is hard:

- A normal app cannot enable a USART clock, mux pins to it, or set its baud rate,
  because every one of those registers lives in a privileged-only MPU region.
- If the app writes (or even reads) such a register anyway, the access **faults**
  and the kernel reboots the app. There is no fault handler available to an EADK
  external to catch and recover from this.

The N0120's own kernel and schematics are **not public**, but it is an STM32H7
running the same Epsilon-family OS, so it almost certainly enforces the same MPU
policy. We treat that as the working assumption throughout.

So the calculator app, by itself, has no way to obtain a working UART.

## Two ways to open the window

Something privileged has to switch the USART on and open an MPU window before
the app runs. This project supports two ways.

| | Patched bootloader (default) | SWD-assisted (Pico) |
|---|---|---|
| Who does it | the LibreCalc bootloader, just before it jumps to Epsilon | the bridge, over the debug port, while Epsilon runs |
| MPU region | **8** (Epsilon programs only 0–7) | 7 (left disabled by the public kernel) |
| Wiring | UART + GND only | UART + SWD (JIO/JTCK) + GND |
| Calculator change | bootloader replaced (LibreCalc + [patch](../bootloader-patches/CHANGES.md)) | none |
| Survives a bridge reset | yes, it's set once per calculator boot | no, the bridge must run bring-up again |

With the bootloader, USART1 (PB6/PB7, AF7, 115200 baud, BRR 1172 at 135 MHz
APB2) and region 8 (unprivileged RW over `0x40011000`) are set before the
jump. The app then turns on the USART's FIFO itself (`uart_present()` in
`numworks-app/src/uart.c`). FIFOEN can only be written while UE=0, and
without it a polled 1-byte receive register overruns at 115200.

The rest of this page describes the SWD-assisted path, which came first.

## The insight: a debugger bypasses the MPU

The MPU constrains **software running on the core**. It does **not** constrain
the **debug access port**. A device attached to the SWD port can read and write
any memory-mapped register regardless of the MPU, because it reaches the bus
through the Debug Access Port, not through the privileged/unprivileged core.

In this project the Pico W is wired to the calculator's SWD port anyway (the
Raspberry Pi *debugprobe* arrangement — SWD **and** a UART, see
[`wiring.md`](wiring.md)). So the Pico can do the privileged bring-up work that
the app cannot, and then hand the app a USART that is already alive and reachable.

We call this **SWD-assisted UART**.

## The data path

```
 NumWorks N0120 (unprivileged app)                 Raspberry Pi Pico W
 ┌───────────────────────────────┐
 │ ui.c    menus / console        │
 │   │                            │
 │ link.c  frame encode/decode    │  claude_link_frame.h (shared)
 │   │     (SOF,type,len,CRC)      │
 │ uart.c  polled TDR/RDR + ISR    │
 │   │                            │
 │ USART1 (PB6/PB7, AF7)  ◄────────┼── UART ──►  UART peer
 └───────────────────────────────┘             │
            ▲                                   │ Wi-Fi (CYW43439)
            │ SWD bring-up at startup           │ TLS 1.2/1.3
            └──────── SWD ──────────────────────┤ HTTP POST
                                                ▼
                                   https://api.anthropic.com/v1/messages
```

- **calc app ⇄ USART**: `uart.c` does plain polled I/O — spin on the ISR `TXE`
  (TX FIFO not full) / `RXNE` (RX FIFO not empty) bits, write `TDR`, read `RDR`.
  No interrupts, no DMA.
- **USART ⇄ UART**: the physical 8N1 serial line between the two boards.
- **UART ⇄ Pico**: the Pico's own UART peripheral, buffered.
- **Pico ⇄ Wi-Fi/TLS ⇄ Anthropic**: the Pico joins Wi-Fi, opens a TLS connection
  to `api.anthropic.com`, and POSTs to `/v1/messages`. It streams the reply back
  to the calculator as `CLT_STREAM` frames and ends with `CLT_RESULT` or
  `CLT_ERR`.

The calculator is always the **initiator**; the Pico is the **responder**. See
[`claude_link.h`](../shared/claude_link.h) for the full message set.

## SWD-assisted bring-up, step by step

At startup the Pico performs the sequence below over SWD. Every address, pin and
bit it programs comes from [`shared/target_n0120.h`](../shared/target_n0120.h),
which is compiled into **both** firmwares so the two sides agree exactly. The
real code lives in `pico/src/swd_bringup.c` (and `pico/src/board_config.h` for
the Pico's own pin assignments).

> **Register names below are the `TGT_*` macros from `target_n0120.h`.**

1. **Connect and halt the core.**
   Write the debug key + `C_DEBUGEN | C_HALT` to `TGT_DHCSR`
   (`0xA05F0000 | DBGKEY`), and poll `S_HALT`. *Why:* writing peripheral config
   registers while the kernel is also touching them would race; halting makes the
   bring-up atomic from the kernel's point of view.

2. **Enable the peripheral clocks.**
   - GPIO port clock: set the port's bit in `TGT_RCC_AHB4ENR`.
   - USART clock: set `TGT_USART_EN_BIT` in `TGT_USART_EN_REG` (for USART3 that
     is bit 4 of `TGT_RCC_APB2ENR` for USART1).
   *Why:* an STM32 peripheral is dead — reads return 0, writes are dropped —
   until its bus clock is enabled in RCC. This is the single most common cause of
   "nothing happens."

3. **Mux the GPIO pins to the USART.**
   For the TX and RX pins (`TGT_TX_PORT`/`TGT_TX_PIN`, `TGT_RX_PORT`/`TGT_RX_PIN`):
   set the pin's `MODER` field to *alternate function* (0b10), and write the
   alternate-function number `TGT_GPIO_AF` into the pin's `AFRL`/`AFRH` nibble
   (`TGT_AFR_OFF` / `TGT_AFR_SHIFT` pick the register and shift). *Why:* by
   default these pads are plain GPIO (or analog); until they are switched to the
   USART's alternate function, the USART is not actually connected to the pins.

4. **Set the baud rate.**
   Write `BRR = TGT_USART_KERNEL_HZ / TGT_BAUD` to `TGT_USART_BRR` (oversampling
   by 16, the reset value). *Why:* the divisor depends on the USART kernel clock,
   which the N0120 kernel has already configured via the PLLs — and that clock
   tree is **not documented**. `TGT_USART_KERNEL_HZ` is therefore a **tuning
   value**, not a measured constant (default guess: 100 MHz). The bring-up code
   can instead read the live RCC registers over SWD
   (`swd_measure_usart_clock()`) to compute the real clock and override the
   guess; when that succeeds it is far more reliable than the default. See
   [`troubleshooting.md`](troubleshooting.md) for tuning.

5. **Enable the USART.**
   Set `UE | TE | RE` (and `FIFOEN`) in `TGT_USART_CR1`. *Why:* this actually
   turns the transmitter and receiver on, now that clock, pins and baud are set.

6. **Open one MPU region for the app.**
   Program MPU region `TGT_MPU_REGION` (default **7**, which the public kernel
   explicitly leaves disabled, so we are not clobbering a live region):
   - `TGT_MPU_RNR` = region number,
   - `TGT_MPU_RBAR` = the USART peripheral base (`TGT_USART_BASE`),
   - `TGT_MPU_RASR` = `ENABLE | SIZE(9) | AP_FULL | XN | device-type`
     — i.e. unprivileged **read/write** (`AP_FULL`), execute-**never** (`XN`),
     device-typed, and 2^(9+1)=**1024 bytes**, just big enough to cover the one
     USART's peripheral page.
   *Why:* this is the whole trick. It punches a single, minimal hole in the MPU
   so the unprivileged app can touch **only** the USART data/status registers —
   nothing else — without faulting. `uart.c` relies on this window existing; a
   read of the USART with the window closed is exactly what reboots the app.

7. **Resume the core.**
   Clear `C_HALT` (keep `C_DEBUGEN` as needed) in `TGT_DHCSR`. *Why:* the kernel
   and the calculator UI go back to running normally; from here the app does
   ordinary polled UART I/O and the Pico is just its UART peer.

After step 7 the SWD link is no longer required for data flow. It can be kept
attached (it is, physically, in the debugprobe wiring) but all calculator <->
Pico traffic is now UART.

## Why region 7, 1 KiB, device-typed, XN?

- **Region 7 (`TGT_MPU_REGION`)**: the last public NumWorks kernel programs MPU
  regions 0..7 and deliberately leaves **region 7 disabled**. Reusing that free
  slot avoids disturbing a region the kernel is actively using.
- **1 KiB (`TGT_MPU_REGION_SIZE_POW2 = 9`)**: an STM32H7 USART occupies a 1 KiB
  peripheral page. A larger region would needlessly expose neighbouring
  peripherals to unprivileged code.
- **`AP_FULL`**: grants both privileged and unprivileged read/write — the app is
  unprivileged, so it needs the unprivileged RW bits.
- **`XN` (execute-never)** and **device memory type** (`TEX=0,S,B`): correct
  attributes for a peripheral — never fetch instructions from it, never cache it.

## Where the real code is

| Concern | File |
| --- | --- |
| Register map, pins, MPU params (shared, source of truth) | [`shared/target_n0120.h`](../shared/target_n0120.h) |
| SWD bring-up sequence + clock measurement | `pico/src/swd_bringup.c`, `pico/src/swd_bringup.h` |
| Pico pin assignments (SWCLK/SWDIO/TX/RX) | `pico/src/board_config.h` |
| Polled USART access from the app | [`numworks-app/src/uart.c`](../numworks-app/src/uart.c) |
| Framed message layer on the app side | [`numworks-app/src/link.c`](../numworks-app/src/link.c) |

## Wire protocol summary

The link carries length-delimited, CRC-checked frames. Full details and the
message/error enums are in [`claude_link.h`](../shared/claude_link.h); the
encoder/decoder is [`claude_link_frame.h`](../shared/claude_link_frame.h).

### Frame layout

```
 +------+------+--------+--------+------------------+--------+--------+
 | 0x7E | TYPE | LEN_LO | LEN_HI |  PAYLOAD (LEN B) | CRC_LO | CRC_HI |
 +------+------+--------+--------+------------------+--------+--------+
   SOF    u8     u16 little-endian    0..512 bytes      u16 LE
```

- **SOF** `0x7E` — start-of-frame marker.
- **TYPE** — one of `enum ClaudeLinkType`.
- **LEN** — payload length, little-endian, `0..CLAUDE_LINK_MAX_PAYLOAD` (512).
- **CRC16** — **CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`, no
  reflection) computed over `TYPE`, `LEN_LO`, `LEN_HI`, and `PAYLOAD`.

There is **no byte stuffing**. `0x7E` inside a frame is not escaped; because
`LEN` is bounded and the CRC is verified, a false SOF inside a payload just
yields a CRC failure and the decoder resynchronises on the next real SOF. This
keeps both encoders trivial, which matters on the calculator where bytes are
pushed one at a time out of the USART data register.

### Message set

| Direction | Type | Purpose |
| --- | --- | --- |
| either | `CLT_HELLO` (0x01) | version/role/max-payload handshake (`ClaudeLinkHello`) |
| either | `CLT_PING` / `CLT_PONG` (0x02/0x03) | liveness |
| calc → Pico | `CLT_WIFI_SCAN` (0x10) | start a scan |
| calc → Pico | `CLT_WIFI_CONNECT` (0x11) | join SSID/PSK (`ClaudeLinkWifiConnect`) |
| calc → Pico | `CLT_WIFI_STATUS` (0x12) | request current state |
| calc → Pico | `CLT_WIFI_FORGET` (0x13) | drop stored credentials |
| calc → Pico | `CLT_API_KEY_SET` (0x20) | store the Anthropic key on the Pico |
| calc → Pico | `CLT_API_REQUEST` (0x21) | `ClaudeLinkApiRequest` header + prompt |
| calc → Pico | `CLT_API_CANCEL` (0x22) | cancel the in-flight request |
| calc → Pico | `CLT_CAM_CAPTURE` (0x23) | take a photo (`ClaudeLinkCamReq`); camera builds, see [camera.md](camera.md) |
| calc → Pico | `CLT_CAM_DISCARD` (0x24) | drop the held photo |
| Pico → calc | `CLT_WIFI_AP` (0x30) | one scan result (`ClaudeLinkWifiAp`), streamed |
| Pico → calc | `CLT_WIFI_STATE` (0x31) | Wi-Fi state (`ClaudeLinkWifiState`) |
| Pico → calc | `CLT_STREAM` (0x40) | a UTF-8 chunk of the reply |
| Pico → calc | `CLT_RESULT` (0x41) | terminal success (`ClaudeLinkResult`) |
| Pico → calc | `CLT_ERR` (0x42) | terminal failure (`ClaudeLinkErr`, `CLE_*` code) |
| Pico → calc | `CLT_LOG` (0x43) | advisory debug text |
| Pico → calc | `CLT_CAM_PREVIEW_INFO` (0x44) | preview size/format + held JPEG info (`ClaudeLinkCamPreview`) |
| Pico → calc | `CLT_CAM_PREVIEW_DATA` (0x45) | preview pixels: `u32` offset + ≤508 bytes |

`ClaudeLinkApiRequest.attach_image` (protocol v2, a former reserved byte)
attaches the held photo to that request.

Every calculator request is answered by zero or more streamed frames and exactly
one terminal frame (`CLT_RESULT`/`CLT_WIFI_STATE` on success, `CLT_ERR` on
failure). `HELLO`/`PING` may be sent by either side at any time.
