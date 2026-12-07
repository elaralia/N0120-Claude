# Troubleshooting

Symptoms, likely causes, and fixes. Most problems are one of these: the MPU
window was never opened, a UART wire is bad, or the two sides disagree on the
USART.

The default setup is the patched LibreCalc bootloader with the Stamp-S3Bat, so
start with the first section. The sections after it also cover the Pico/SWD
path.

---

## Stamp-S3Bat + bootloader: first checks

Open **UART diagnostics** in the app.

| What you see | Meaning | Fix |
|---|---|---|
| App says "USART not up yet" | The bootloader didn't configure USART1, so the calculator is running a bootloader without the patch | Install `flash/librecalc-bootloader.dfu` ([README](../README.md#1-install-the-bootloader)) |
| `UE1 RE1 TE1`, `BRR 1172`, but bytes in are mostly `FF` | Broken or intermittent UART wire | Resolder G7→`RX` pad, G8←`TX` pad, and GND |
| Many `ORE` (overrun) errors, fewer replies than pings | The USART FIFO is off, so polling drops bytes | The app enables the FIFO on first use: quit and reopen it. Rebuilds of the app must keep the FIFO code in `uart.c`. |
| Baud test far from about 116000 | Wrong USART clock or BRR | The bootloader sets BRR 1172 for 135 MHz APB2. Check the patch was applied. |
| Everything fine, but **Connect bridge** fails 20 times | The Stamp isn't running the bridge firmware | Check **Bridge log** for the Stamp's `ready; waiting for calculator`. If it's in download mode (GPIO0 held low), replug it without holding GPIO0. |
| Calculator USB not detected under Epsilon | Bootloader built without the stock USB handoff | Use the current `librecalc-bootloader.dfu`; see [bootloader-patches/CHANGES.md](../bootloader-patches/CHANGES.md#3-bounded-usb-waits-hardwaresrcusbrs) |

**The end of every reply is missing:** the app now waits for the whole reply
before drawing it. If you've rebuilt from an older version that redraws on
every chunk, update it.

**Photo fails** with `no frame 0`, `capture timed out` or no reply: open
**Bridge log**, then run [`tools/camtest/`](../tools/camtest/README.md) to test
the camera on its own.

---

## The calculator reboots when I open the Claude app

**What you see:** entering the app (or the first time it touches the UART) resets
the calculator back to the home screen.

**Cause:** the app read a USART register while the MPU window was **not open**, or
while it pointed at the **wrong USART base**. An unprivileged access to a
privileged-only peripheral page faults, and the kernel reboots the app. EADK
externals get no fault handler, so this cannot be caught in software — see the
comment in [`numworks-app/src/uart.c`](../numworks-app/src/uart.c)
(`uart_present()`).

**Fix:**

- With the Stamp: install the patched bootloader. It opens the window before
  Epsilon starts.
- With the Pico: make sure the **Pico ran SWD bring-up** before you opened the app: the Pico
  must be powered, wired to SWD (GP2/GP3/GND), and have completed its startup
  sequence. If the Pico starts after the app, the window isn't open yet.
- Confirm **both sides were built from the same `shared/target_n0120.h`**. If the
  Pico opened a window for USART3 but the app was built for, say, USART1, the app
  pokes an address with no window. Rebuild both after any change — see
  [`pinout.md`](pinout.md).
- Check `TGT_MPU_REGION` is a genuinely free region (default **7**, which the
  public kernel leaves disabled) and that `TGT_USART_BASE` resolves to the
  instance you wired.

---

## "Connecting to bridge over UART..." never succeeds (Pico/SWD path)

The app prints this after 20 failed handshake attempts (see `connect_bridge()` in
`main.c`). The handshake sends `HELLO`+`PING` and waits for `HELLO`/`PONG`.

Work through, in order:

1. **SWD bring-up failed.** The USART was never enabled, so `uart_present()`
   returns false ("USART not up yet"). Check SWD wiring (GP2=SWCLK, GP3=SWDIO,
   common GND) and that the Pico actually halted the core and wrote the clock /
   GPIO / USART / MPU registers. The Pico's own logs (`pico/`) are the place to
   confirm the sequence ran.
2. **Wrong UART pins, or TX/RX not crossed.** Pico **TX (GP4) → STM32 RX**, Pico
   **RX (GP5) ← STM32 TX**. TX→TX means no bytes ever arrive. Confirm the pads
   you soldered match `TGT_TX_PIN`/`TGT_RX_PIN`.
3. **Mismatched macros.** App and Pico built from different `TGT_*` values. See
   [`pinout.md`](pinout.md).
4. **Baud / clock mismatch.** The link is physically fine but every byte is
   mis-sampled, so the CRC never passes and the handshake frame is dropped. See
   the garbled-bytes section below — try **9600 baud** first.
5. **No common ground** between the boards.

---

## Garbled bytes / handshake almost works / occasional frames

**What you see:** some frames get through but many fail CRC; replies are
corrupted; the link is flaky.

**Cause:** the **USART kernel clock guess is wrong**, so `BRR` is off and bytes
are sampled at the wrong rate. The N0120 kernel configures the PLLs and that
clock tree is undocumented, so `TGT_USART_KERNEL_HZ` (default **100 MHz**) is a
**tuning value**, not a measured constant.

**Fixes, in order of preference:**

1. **Let the Pico measure it.** The bring-up can read the live RCC registers over
   SWD (`swd_measure_usart_clock()` in `pico/src/swd_bringup.c`) and compute the
   real USART kernel clock, overriding the default. This is the most reliable
   path — prefer it over guessing.
2. **Lower the baud rate.** Set `TGT_BAUD` to `9600u` in
   [`shared/target_n0120.h`](../shared/target_n0120.h) and rebuild both sides. A
   lower baud tolerates a larger clock error, so the link comes up even if the
   clock estimate is imperfect. Raise it again once stable.
3. **Tune `TGT_USART_KERNEL_HZ` by hand.** If you know (or measured) the real
   USART clock, set it exactly. Remember `BRR = TGT_USART_KERNEL_HZ / TGT_BAUD`,
   so a kernel-clock value that is 2× the truth doubles the effective baud.

Always rebuild **both** firmwares after changing `TGT_BAUD` or
`TGT_USART_KERNEL_HZ`.

---

## Bring-up log lines about the UART

| Log line | Meaning | What to do |
| --- | --- | --- |
| `usart: verified at kernel clock N Hz` | the bridge received its own test pattern from the calculator's USART: baud is right | nothing |
| `usart: no clock verified (check the RX wire ...)` | none of the candidate clocks produced a readable pattern | check the calculator `TX` pad → bridge RX wire (and GND); if wiring is right, read crystal X2 and set `TGT_HSE_HZ` |
| `gpio: TX is already AF10 in the calculator firmware - NOT touching it` | that pin is in use for something else (AF10 on PB6 = external flash chip select) | don't use those pads; pick another pin pair in [pinout.md](pinout.md) |
| `bringup: FAIL at step N` | an SWD step failed; the calculator is resumed, not left frozen | step 1–3: SWD wiring (JIO/JTCK/GND); later steps: see the line before it |

---

## Wi-Fi / network / API errors (the `CLE_*` codes)

Once the link works, failures come back as a `CLT_ERR` frame carrying a
`ClaudeLinkErr` with a `code` from `enum ClaudeLinkError`. The app shows the
human-readable `msg`; the `detail` field often holds an HTTP status. Mapping:

| Code | Meaning | What to check |
| --- | --- | --- |
| `CLE_BAD_REQUEST` (1) | malformed request to the bridge | usually a bug / version mismatch; re-check the handshake version |
| `CLE_WIFI_DOWN` (2) | not associated / no IP | run **Wi-Fi setup**; confirm the AP is in range |
| `CLE_WIFI_AUTH` (3) | wrong PSK | re-enter the Wi-Fi password |
| `CLE_DNS` (4) | DNS lookup failed | Wi-Fi up but no working resolver / no internet |
| `CLE_TLS` (5) | TLS handshake / cert failure | clock skew, captive portal, or MITM proxy on the network |
| `CLE_HTTP` (6) | non-2xx from `api.anthropic.com` | `detail` holds the HTTP status — 401 = bad/absent API key, 429 = rate limited, 5xx = server |
| `CLE_NO_API_KEY` (7) | no key stored on the bridge | run **Set API key** |
| `CLE_TIMEOUT` (8) | request timed out | slow network, or the bridge stalled |
| `CLE_OOM` (9) | bridge ran out of memory | shorten the prompt / `max_tokens` |
| `CLE_CANCELLED` (10) | you cancelled (`CLT_API_CANCEL`) | expected |
| `CLE_INTERNAL` (11) | unexpected bridge-side error | check **Bridge log** |
| `CLE_CAMERA` (12) | camera missing / capture failed / no photo held / firmware without camera | see [camera.md](camera.md#errors) |

Notes:

- **401 under `CLE_HTTP`** means the key reached Anthropic but was rejected —
  re-enter it via **Set API key** (it is stored on the bridge, not the calculator).
- The app trims a prompt that would exceed one 512-byte frame
  (`CLAUDE_LINK_MAX_PAYLOAD`); very long prompts are truncated rather than
  chunked.

---

## "Warning: version mismatch" when the app connects

The app and the bridge firmware speak different `CLAUDE_LINK_VERSION`s (v2 added
the camera messages). Text questions still work, because the structs are
layout-compatible, but rebuild and reflash both sides from the same checkout.

---

## Status screen shows "No answer from bridge"

The link worked earlier but a `CLT_WIFI_STATUS` query got no `CLT_WIFI_STATE`
back within the timeout. Usually the bridge reset (with the Pico, that also
loses the MPU/USART bring-up, so re-run it) or the UART desynced. Re-open the app to re-handshake; if the
calculator now reboots on entry, treat it as the MPU-window case above.

---

## The link stops working after the calculator sleeps

Epsilon's sleep can switch USART1 off. The app checks the USART when it
reads or sends and sets it up again (UART diagnostics, row 6, counts this as
`restored`). That needs a bootloader with the RCC and GPIOB windows
([CHANGES.md 5b](../bootloader-patches/CHANGES.md)); with an older one the
app restarts instead, and the link works after that.

## Recovering a calculator that won't boot normally

A wrong USART base or an unopened MPU window restarts the **app**, not the
device, and normally leaves the calculator fine.

- **No reset pin?** Open the **Reboot** app ([reboot-app/](../reboot-app/))
  while holding **6**. It crashes on purpose, the calculator restarts and
  the bootloader sees 6 held. Disconnecting power works too.
- **Bootloader:** hold **6** while resetting to enter LibreCalc's recovery
  DFU, then reflash `flash/librecalc-bootloader.dfu`. The bootloader
  write-protects its own sectors, so Epsilon updates can't overwrite it.
- **Back to stock:** `tools/flash_epsilon.sh` writes a complete stock Epsilon
  25 (internal and external flash) through the ST ROM DFU. Prepare the images
  with `tools/prepare_flash.py` first. This replaces LibreCalc.
- Afterwards, reinstall the **Claude** app (`make run`, or upload `app.nwa`).

Never change the STM32's RDP level. Going from 1 to 0 mass-erases the
internal flash, and level 2 is permanent.

---

## Quick checklist

- [ ] Stamp: patched bootloader installed; G7→`RX` pad, G8←`TX` pad, GND, BAT.
- [ ] Stamp running the bridge firmware (not stuck in download mode).
- [ ] Pico instead: GP2/GP3/GND (SWD) and GP4/GP5/GND (UART) wired with TX/RX
      crossed, and SWD bring-up ran **before** the app was opened.
- [ ] App and bridge built from the **same** `shared/target_n0120.h`.
- [ ] `TGT_USART` / pins match the pads you actually soldered.
- [ ] Baud sane; if garbled, let the Pico measure the clock or drop to 9600.
- [ ] Wi-Fi joined and API key stored before asking a prompt.
