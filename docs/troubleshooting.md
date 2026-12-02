# Troubleshooting

Symptoms, likely causes, and fixes. Most problems are one of: the MPU window was
never opened, the two sides disagree on the USART, or the baud/clock guess is
wrong.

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

- Make sure the **Pico ran SWD bring-up** before you opened the app: the Pico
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

## "Could not reach the Pico" / "Connecting to Pico over UART..." never succeeds

The app prints this after 20 failed handshake attempts (see `connect_pico()` in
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
| `CLE_BAD_REQUEST` (1) | malformed request to the Pico | usually a bug / version mismatch; re-check the handshake version |
| `CLE_WIFI_DOWN` (2) | not associated / no IP | run **Wi-Fi setup**; confirm the AP is in range |
| `CLE_WIFI_AUTH` (3) | wrong PSK | re-enter the Wi-Fi password |
| `CLE_DNS` (4) | DNS lookup failed | Wi-Fi up but no working resolver / no internet |
| `CLE_TLS` (5) | TLS handshake / cert failure | clock skew, captive portal, or MITM proxy on the network |
| `CLE_HTTP` (6) | non-2xx from `api.anthropic.com` | `detail` holds the HTTP status — 401 = bad/absent API key, 429 = rate limited, 5xx = server |
| `CLE_NO_API_KEY` (7) | no key stored on the Pico | run **Set API key** |
| `CLE_TIMEOUT` (8) | request timed out | slow network, or the Pico stalled |
| `CLE_OOM` (9) | Pico ran out of memory | shorten the prompt / `max_tokens` |
| `CLE_CANCELLED` (10) | you cancelled (`CLT_API_CANCEL`) | expected |
| `CLE_INTERNAL` (11) | unexpected Pico-side error | check the Pico logs |
| `CLE_CAMERA` (12) | camera missing / capture failed / no photo held / firmware without camera | see [camera.md](camera.md#errors) |

Notes:

- **401 under `CLE_HTTP`** means the key reached Anthropic but was rejected —
  re-enter it via **Set API key** (it is stored on the Pico, not the calculator).
- The app trims a prompt that would exceed one 512-byte frame
  (`CLAUDE_LINK_MAX_PAYLOAD`); very long prompts are truncated rather than
  chunked.

---

## "Warning: version mismatch" when the app connects

The app and the Pico firmware speak different `CLAUDE_LINK_VERSION`s (v2 added
the camera messages). Text questions still work, because the structs are
layout-compatible, but rebuild and reflash both sides from the same checkout.

---

## Status screen shows "No answer from Pico"

The link worked earlier but a `CLT_WIFI_STATUS` query got no `CLT_WIFI_STATE`
back within the timeout. Usually the Pico reset (so the MPU/USART bring-up is
gone — re-run it) or the UART desynced. Re-open the app to re-handshake; if the
calculator now reboots on entry, treat it as the MPU-window case above.

---

## Recovering a calculator that won't boot normally

A wrong USART base or un-opened MPU window reboots the **app**, not the device,
and normally leaves the calculator fine. If you have flashed something that
leaves the calculator unresponsive, recover over USB with **DFU**:

1. Put the calculator into its bootloader/DFU mode (hold the reset combination
   for your model while plugging in USB).
2. Reflash the **stock NumWorks firmware** from `my.numworks.com` (or with
   `dfu-util` if you prefer the command line).
3. Reinstall the **Claude** app afterward (`make run`, or upload `app.nwa`).

Because the app is a third-party external and the Pico does the register pokes
only at runtime, a clean stock reflash returns the calculator to normal; nothing
this project does is written permanently into the kernel.

---

## Quick checklist

- [ ] Pico powered and wired: GP2/GP3/GND (SWD), GP4/GP5/GND (UART), TX/RX crossed.
- [ ] Pico ran SWD bring-up **before** the app was opened.
- [ ] App and Pico built from the **same** `shared/target_n0120.h`.
- [ ] `TGT_USART` / pins match the pads you actually soldered.
- [ ] Baud sane; if garbled, let the Pico measure the clock or drop to 9600.
- [ ] Wi-Fi joined and API key stored before asking a prompt.
