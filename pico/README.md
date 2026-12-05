# Pico W firmware: the alternative bridge

> The default bridge is now the M5Stack Stamp-S3Bat (`../esp32/`) with the
> patched LibreCalc bootloader; see the [root README](../README.md). The Pico
> still works with the same calculator app. It's useful on a calculator with
> an unmodified bootloader, because it opens the UART itself over SWD. Build
> the app with `make CAMERA=0` unless the Pico has the ArduCAM option.

The Raspberry Pi Pico W half of the NumWorks N0120 ↔ Claude project. The Pico is
wired to the calculator's **SWD debug port** *and* to a **UART**, and it:

1. On boot, over SWD, brings up a USART on the STM32H7 target so the unprivileged
   EADK calculator app can use it (the calc's MPU normally blocks peripheral
   registers for unprivileged apps).
2. Is the UART peer to the calculator (the `claude_link` framed protocol).
3. Joins Wi-Fi (CYW43).
4. Proxies requests to the Claude Messages API over HTTPS/TLS and streams the
   reply back as `CLT_STREAM` frames.

The wire protocol and the STM32H7 register map are the shared source of truth in
[`../shared/`](../shared) (`claude_link.h`, `claude_link_frame.h`,
`target_n0120.h`) and are compiled by both sides.

## Wiring (Raspberry Pi "debugprobe" convention)

| Signal              | Pico pin | Connects to                       |
|---------------------|----------|-----------------------------------|
| SWCLK               | GP2      | STM32 SWCLK                       |
| SWDIO               | GP3      | STM32 SWDIO                       |
| Target UART TX      | GP4      | STM32 USART **RX** (PD9 default)  |
| Target UART RX      | GP5      | STM32 USART **TX** (PD8 default)  |
| GND                 | GND      | STM32 GND (shared, required)      |
| Console log TX (opt)| GP0      | USB-serial adapter RX             |
| Console log RX (opt)| GP1      | USB-serial adapter TX             |

- Target UART is **uart1** at `TGT_BAUD` (115200); uart0 (GP0/GP1) is left free
  as a raw debug console, and the console is also mirrored to **USB-CDC**.
- All Pico-side pin numbers live in [`src/board_config.h`](src/board_config.h);
  the STM32-side pins/params live in `../shared/target_n0120.h`.

## Files

| File | Purpose |
|------|---------|
| `src/board_config.h`       | Pico-side pin map + link tunables (SWD pins, UART pins, baud). |
| `src/swd.{h,c}`            | Bit-banged ADIv5 SW-DP master: attach, power-up, AHB-AP, `mem_read32`/`mem_write32`. |
| `src/swd_bringup.{h,c}`    | The STM32H7 USART bring-up sequence (clocks, GPIO, USART, MPU window) + `swd_measure_usart_clock()`. |
| `src/link.{h,c}`           | `claude_link` framing over uart1 (TX encode, RX decode + dispatch). |
| `src/wifi.{h,c}`           | CYW43 scan / connect / status. |
| `src/claude_api.{h,c}`     | HTTPS client (lwIP altcp + mbedTLS) for `POST /v1/messages`, SSE streaming. |
| `src/sse_parse.{h,c}`      | Pure (host-testable) chunked-body de-framer, SSE line assembler, JSON text-delta decoder. |
| `src/main.c`               | Boot sequence + cooperative main loop. |
| `src/bridge.{h,c}`         | The calculator message dispatcher. Board-independent: the ESP32 firmware (`../esp32`) compiles it unchanged. |
| `src/lwipopts.h`           | lwIP config (NO_SYS background, altcp_tls). |
| `src/mbedtls_config.h`     | mbedTLS 3.x config (TLS 1.2 client, SNI). |
| `src/pico_mbedtls_compat.c`| Bare-metal `mbedtls_ms_time()`/`mbedtls_time()` (RP2040 timer). |
| `test/test_sse.c`          | Host unit test for the SSE/JSON parser. |
| *camera build only* (`-DWITH_CAMERA=ON`, see [`../docs/camera.md`](../docs/camera.md)) | |
| `src/camera.{h,c}`         | Camera abstraction + photo policy: hold the JPEG, capture the preview. |
| `src/camera_arducam_mega.c`| ArduCAM Mega SPI backend (all register constants `VERIFY`-tagged). |
| `src/cam_preview.{h,c}`    | Pure: camera RGB565 row → preview wire format (downscale, GRAY8/RGB332). |
| `src/base64.{h,c}`         | Pure: streaming base64 encoder. |
| `src/claude_body.{h,c}`    | Pure: exact-length, chunked JSON body with an image block. |
| `test/test_base64.c`, `test/test_body.c`, `test/test_preview.c` | Host tests for the three pure modules. |
| `test/test_bringup.c`      | Host test: USART bring-up against a fake STM32H725 (`test/shim/` stands in for pico-sdk). |

## Build

Prerequisites: `arm-none-eabi-gcc`, `cmake`, `make`, and the Pico SDK.

```sh
# 1. Get the Pico SDK (with the submodules this firmware needs)
git clone --depth 1 https://github.com/raspberrypi/pico-sdk.git
cd pico-sdk
git submodule update --init --depth 1 \
    lib/cyw43-driver lib/lwip lib/mbedtls lib/tinyusb
cd ..
export PICO_SDK_PATH=$PWD/pico-sdk

# 2. Configure + build  (default board: Pico 2 W / RP2350)
cd pico              # this directory
mkdir build && cd build
cmake ..                       # defaults to -DPICO_BOARD=pico2_w
make -j4

# 3. Flash: hold BOOTSEL, plug the board in, copy the uf2 onto the RP drive
#    -> build/claude_pico.uf2
```

Output: `build/claude_pico.uf2` (plus `.elf`, `.bin`, `.hex`, map/dis).

### Which board?

The default is the **Pico 2 W (RP2350)** — its 520 KB SRAM and faster M33+FPU make
the mbedTLS handshake to `api.anthropic.com` noticeably smoother. To build for the
original **Pico W (RP2040)** instead:

```sh
cmake -DPICO_BOARD=pico_w ..
```

`pico2_w` needs **Pico SDK ≥ 2.0.0**. Both builds are verified here with
`arm-none-eabi-gcc 13.2.1` + mbedTLS **3.6.6**: `pico_w` → ~980 KB uf2, `pico2_w`
→ ~930 KB uf2 (text 470 KB, BSS 73 KB — comfortably inside the RP2350's 520 KB).

### Powering the board from the calculator's battery

The Pico cannot be powered from the calculator's logic rail, but it **can** run
off the calculator's ~3.7 V LiPo: wire the calc **`VBAT` pad → Pico `VSYS`**
(pin 39; VSYS accepts 1.8–5.5 V via the onboard buck-boost) and share **GND**.
Leave the two 3.3 V rails **disconnected** — never tie the calc 3V3 to the Pico
`3V3(OUT)`. Wi-Fi/TLS bursts spike to ~200–300 mA, so expect extra drain and the
odd brown-out; the calculator app dims its backlight during a request to free up
headroom (the backlight is the calculator's largest draw). Turning screen
brightness down on the calculator helps further.

### Host test for the parser

```sh
cc -std=c11 -Wall -Wextra -Isrc test/test_sse.c src/sse_parse.c -o /tmp/test_sse && /tmp/test_sse
```

Covers JSON escapes + `\uXXXX` surrogate pairs, non-chunked and chunked (fed one
byte at a time) SSE streams, `message_stop`/`error` detection, and ignoring
`input_json_delta`.

Camera-path host tests (no SDK needed either):

```sh
cc -std=c11 -Wall -Wextra -Isrc test/test_base64.c src/base64.c -o /tmp/test_base64 && /tmp/test_base64
cc -std=c11 -Wall -Wextra -Isrc test/test_body.c src/claude_body.c src/base64.c -o /tmp/test_body && /tmp/test_body
cc -std=c11 -Wall -Wextra -Isrc -I../shared test/test_preview.c src/cam_preview.c -o /tmp/test_preview && /tmp/test_preview
```

SWD bring-up against a fake calculator (clock calibration, the PB6 safety
check, always resuming the core):

```sh
cc -std=gnu11 -Wall -Wextra -Itest/shim -I../shared -Isrc test/test_bringup.c src/swd_bringup.c -o /tmp/test_bringup && /tmp/test_bringup
```

`test_body` streams image bodies into memory and checks that the byte count
equals the precomputed `Content-Length`, that the JSON is well-formed, and that
the base64 decodes back to the image. `../tools/check-builds.sh` runs every host
test and builds all four camera/non-camera variants of both sides.

## Runtime behaviour / message flow

The calculator is the initiator; the Pico is a pure responder.

- `CLT_HELLO` / `CLT_PING` → reply `CLT_HELLO` (role=1) + `CLT_PONG`.
- `CLT_WIFI_SCAN` → one `CLT_WIFI_AP` per network, then terminal `CLT_RESULT`.
- `CLT_WIFI_CONNECT` → associate (the calc polls `CLT_WIFI_STATUS`).
- `CLT_WIFI_STATUS` → `CLT_WIFI_STATE` (phase/ssid/ip).
- `CLT_API_KEY_SET` → store key (RAM), reply `CLT_RESULT`.
- `CLT_API_REQUEST` → HTTPS call; stream reply text as `CLT_STREAM` chunks, then
  terminal `CLT_RESULT{http_status}` or `CLT_ERR{code,detail,msg}`.
- `CLT_API_CANCEL` / `CLT_WIFI_FORGET` → best-effort.
- `CLT_LOG` → emitted by the Pico for debug text (bring-up progress, etc.).

SWD bring-up is **best-effort**: if it fails the firmware logs the failing step
and keeps running (the USART may have been brought up another way).

## Assumptions, TODOs and things the other workers should know

- **Confirmed Pico pins** (please mirror in docs / calc-side notes): SWCLK=GP2,
  SWDIO=GP3, target-UART TX=GP4→STM32-RX, RX=GP5←STM32-TX, uart1 @ 115200. These
  match the debugprobe convention the brief specified.
- **TLS certificate verification is DISABLED** (`altcp_tls_create_config_client`
  with a NULL CA ⇒ no verification). This is insecure against MITM and is called
  out in `claude_api.c` and `mbedtls_config.h`. All crypto needed to verify is
  enabled; to turn it on, embed the ISRG Root X1 / Anthropic chain root, pass it
  to the config, and set authmode REQUIRED. **TODO.**
- **USART kernel clock**: `swd_measure_usart_clock()` reads the live RCC PLL /
  prescaler registers over SWD and computes PCLK1 for the default
  (USART mux = PCLK1, PLL source = HSE, assumed **8 MHz** HSE). If anything looks
  non-default/implausible it falls back to `TGT_USART_KERNEL_HZ` (100 MHz) from
  the shared header. If the link shows garbage, the HSE guess or the macro is the
  thing to tune. A true SysTick-based measurement is a **TODO**.
- **Time source**: mbedTLS gets a *monotonic since-boot* clock (RP2040 timer),
  not wall-clock. Fine for handshake/session timing; would need real time for
  cert-validity checks (moot while verification is off).
- **max_tokens** is clamped to ≤ 2048 (`CLAUDE_API_MAX_TOKENS_CEIL`).
- **Prompt size**: one `CLT_API_REQUEST` frame carries the header + up to
  `512 - sizeof(ClaudeLinkApiRequest)` prompt bytes (the calc trims to fit).
- **API key / Wi-Fi creds** are stored in **RAM only**. Optional flash
  persistence (last sector) is noted in `claude_api.c` but left off by default so
  the secret is not written to flash. **TODO if desired.**
- Built for `pico_cyw43_arch_lwip_threadsafe_background`; the `_poll` path is also
  guarded in the code (`cyw43_arch_poll()` under `PICO_CYW43_ARCH_POLL`).
