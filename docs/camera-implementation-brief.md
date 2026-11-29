# Implementation brief: add a camera (vision) to the Claude-on-NumWorks bridge

**Audience:** an engineer/model implementing this feature from scratch in a fresh
session on this repo. This document is self-contained: read it top to bottom and
you should not need any prior conversation. Where it says *VERIFY*, you must check
a datasheet/library before trusting a constant.

**Goal:** let the user photograph something (e.g. a printed exam question at
~15 cm), preview it on the calculator, accept/retry, and attach it to their next
Claude request so Claude can see it (vision). The camera is on the **Pico**, not
the calculator.

**Hard rule:** everything camera-related must be behind a **compile-time switch**
so the project still builds and runs with **no camera** (two build variants:
camera / non-camera), on both sides.

---

## 1. System as it exists today (read this first)

Two devices, one UART link:

```
   NumWorks N0120 (STM32H725, Cortex-M7)                 Raspberry Pi Pico 2 W (RP2350)
   ┌───────────────────────────────┐                    ┌──────────────────────────────┐
   │ EADK external app (.nwa)       │                    │ firmware (pico-sdk)          │
   │  - unprivileged, MPU-sandboxed │                    │  - SWD master (bit-banged)   │
   │  - no OS UART/network API       │      UART         │  - UART peer                 │
   │  - polls USART regs directly ◄──┼── TX/RX ── 8N1 ──►│  - CYW43 Wi-Fi               │
   │                                 │                    │  - HTTPS/TLS to Claude API   │
   │             SWDIO/SWCLK ◄───────┼──── SWD ──────────►│  - (NEW) camera + vision     │
   └───────────────────────────────┘                    └──────────────────────────────┘
```

Why the SWD link exists: a NumWorks external app runs **unprivileged** behind the
Cortex-M7 MPU, which makes peripheral registers (incl. the USART) privileged-only,
and EADK exposes no serial API. So the Pico — also wired to the calculator's SWD
debug port — **brings the USART up over SWD** (enables its clock, muxes the pins,
sets the baud, and opens one MPU region so the unprivileged app may touch the
USART data registers). After that the app does plain polled UART I/O. None of this
changes for the camera feature; you inherit a working byte pipe between the two
devices.

**Data path for a normal text request today:**
```
app: ui_input_line() prompt
  -> CLT_API_REQUEST (header + prompt) over UART
     -> Pico: handle_api_request() -> claude_api_request()
        -> HTTPS POST /v1/messages (mbedTLS), SSE stream
        -> decoded text -> CLT_STREAM frames -> app console
     -> CLT_RESULT / CLT_ERR (terminal)
```

### Current pin usage (Pico 2 W) — do not reuse these

| Pins | Use |
|------|-----|
| GP2 (SWCLK), GP3 (SWDIO) | SWD to STM32 |
| GP4 (TX), GP5 (RX) | uart1 → STM32 USART (the data link) |
| GP0 (TX), GP1 (RX) | uart0 console/debug log |
| GP23/24/25/29 | CYW43 wireless (internal) |

Free for the camera: **GP6–GP22, GP26–28**. Use **SPI0** on **GP16 (MISO), GP17
(CS), GP18 (SCK), GP19 (MOSI)** — all free, and a valid SPI0 pinset.

### Default target UART pins (STM32 side)

Set in `shared/target_n0120.h`: currently **UART7, PB3 (RX) / PB4 (TX), AF11**,
115200 baud. Not relevant to the camera except that the UART throughput (≈11 KB/s
at 115200) bounds how fast a preview image can cross the link — see §7.

---

## 2. Repo layout and the files you will touch

```
shared/
  claude_link.h         wire protocol: message enum + packed structs (BOTH sides compile this)  ← EDIT
  claude_link_frame.h   header-only frame encode/decode (0x7E SOF, u16 len, CRC-16). Reuse as-is.
  target_n0120.h        STM32 register map + UART/pin/MPU config. (no change)
numworks-app/           the calculator EADK app (arm-none-eabi-gcc + nwlink)
  Makefile              ← EDIT (add CAMERA=1 define)
  src/main.c            screens + menu + ask_claude()  ← EDIT (new "Take photo" screen, attach flag)
  src/ui.{c,h}          display/menu/console/text-input helpers. Reuse; maybe add an image-blit helper.
  src/link.{c,h}        link_send()/link_pump() over the shared framing. Reuse.
  src/uart.{c,h}        polled USART regs. Reuse.
pico/                   the Pico firmware (pico-sdk + mbedTLS)
  CMakeLists.txt        ← EDIT (WITH_CAMERA option, new sources, link hardware_spi)
  src/board_config.h    Pico pin map  ← EDIT (camera SPI pins, WITH_CAMERA defaults)
  src/main.c            boot + dispatch() frame handler  ← EDIT (handle capture; attach on request)
  src/claude_api.{c,h}  HTTPS client + JSON body builder  ← EDIT (image content block, streaming body)
  src/link.{c,h}        framing over uart1 (link_send/link_poll/link_log). Reuse.
  src/sse_parse.{c,h}   SSE/JSON text-delta parser (host-tested). Reuse unchanged.
  src/wifi.{c,h}        CYW43 scan/connect/status. Reuse.
  src/camera.{c,h}      ← NEW camera abstraction
  src/camera_arducam_mega.c  ← NEW ArduCAM Mega SPI backend
  src/base64.{c,h}      ← NEW streaming base64 encoder
  test/                 host unit tests (add base64 + JSON-builder tests)
```

### Key existing symbols you will integrate with

**shared/claude_link.h**
- `enum ClaudeLinkType` (message types). Existing camera-relevant ones: `CLT_API_REQUEST=0x21`, `CLT_STREAM=0x40`, `CLT_RESULT=0x41`, `CLT_ERR=0x42`, `CLT_LOG=0x43`.
- `struct ClaudeLinkApiRequest { uint16_t prompt_len; uint16_t max_tokens; char model[48]; uint8_t stream; uint8_t reserved[3]; }` — payload is this header followed by `prompt_len` prompt bytes.
- `CLAUDE_LINK_MAX_PAYLOAD = 512` (max bytes per frame).
- Error enum `CLE_*` (`CLE_BAD_REQUEST`, `CLE_OOM`, `CLE_INTERNAL`, …). Add `CLE_CAMERA`.

**pico/src/main.c**
- `static void dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user)` — the frame handler. While `g_in_request` is true it only honours PING/CANCEL; add camera capture handling in the normal branch.
- `handle_api_request(payload, len)` — copies the header+prompt, calls `claude_api_request()`. You will read the new `attach_image` flag here and pass the held JPEG through.
- Helpers: `link_send(type, ptr, len)`, `link_log(str)`, `send_result()`, `send_err()`.

**pico/src/claude_api.{c,h}**
- `struct claude_request { const char *model; const char *prompt; size_t prompt_len; uint16_t max_tokens; uint8_t stream; on_text/should_cancel/user; results... }`. Add `const uint8_t *image_jpeg; size_t image_len;`.
- `build_body()` currently writes JSON into a **static `char body[1024]`** and the whole HTTP request into `static char req[1024+512]`, then one `altcp_write(..., TCP_WRITE_FLAG_COPY)`. **This cannot hold an image.** See §6 for the required streaming rewrite.
- TLS: `altcp_tls_create_config_client(NULL,0)` → **cert verification is OFF** (known TODO). Leave as-is unless asked.

**numworks-app/src/main.c**
- `ask_claude()` builds a `ClaudeLinkApiRequest`, `memcpy`s header+prompt into one buffer, `link_send(CLT_API_REQUEST, payload, total)`, then `link_pump(ask_cb, &a, 60000)` to receive `CLT_STREAM`/`CLT_RESULT`/`CLT_ERR`. Note: it already **dims the backlight to 0 during the request** and restores it after.
- The main menu array (add an item): currently `{"Ask Claude","Wi-Fi setup","Set API key","Choose model","Status","Quit"}` handled by a `switch` on the `ui_menu()` index.
- UI helpers in `ui.h`: `ui_menu()`, `ui_input_line()`, `ui_console_*`, `ui_clear()/ui_title()/ui_text()`. Display primitive from EADK: `void eadk_display_push_rect(eadk_rect_t rect, const eadk_color_t* pixels)` where `eadk_color_t` is `uint16_t` **RGB565**. Screen is **320×240**.
- `link.h`: `bool link_send(uint8_t type, const void*, uint16_t)`, `int link_pump(link_frame_cb cb, void *ctx, uint32_t timeout_ms)`, callback `typedef bool (*link_frame_cb)(uint8_t type, const uint8_t *payload, uint16_t len, void *ctx)`.

---

## 3. Hardware: the camera

**Chosen module:** ArduCAM **Mega** (SPI), 3MP (`fixed-focus`) or **5MP
(autofocus)**. Prefer **5MP** if the main use is reading text at ~15 cm, because
its autofocus guarantees sharpness there; the extra pixels are otherwise wasted
(the Claude API downsizes images to ≤~1.15 MP / 1568 px long edge). The driver
must support both and expose an autofocus trigger for the 5MP.

**Why Mega over a bare OV2640:** the Mega outputs **JPEG directly over SPI**, so
no sensor-level DVP/PIO/SCCB work and no on-Pico JPEG encoder is needed. (A bare
OV2640 is smaller/cheaper and has an adjustable-focus lens, but needs a PIO DVP
capture path + SCCB config — a much larger job. If the user switches to it later,
the `camera.h` abstraction below is where a second backend slots in.)

**Wiring (SPI0):**

| Camera | Pico 2 W |
|--------|----------|
| SCK  | GP18 |
| MOSI | GP19 |
| MISO | GP16 |
| CS   | GP17 |
| VCC  | 3V3 (OUT) — Mega accepts 3.3–5 V; the 3V3 rail sources enough for it |
| GND  | GND |

The Mega uses **SPI only** (control + data over the same bus, no separate I²C).
SPI mode 0, MSB-first. Reads can run up to ~8 MHz; keep writes slower
(VERIFY against the Mega SPI datasheet; start at ~4–8 MHz).

### ArduCAM Mega SPI protocol — summary (VERIFY every constant)

Use the official library as the source of truth:
`https://github.com/ArduCAM/Arducam_Mega` (see `Arducam_Mega.cpp` / `.h` and the
"Arducam Mega SPI camera application note"). The shape of it:

- **Register write:** CS low; send `addr | 0x80`; send value; CS high.
- **Register read:** CS low; send `addr & 0x7F`; read 1 dummy byte then the value
  (the exact dummy handling is in the library — VERIFY); CS high.
- **Reset / probe:** reset via `CAM_REG_SENSOR_RESET` (VERIFY addr, e.g. 0x07 ← 0x40);
  read a sensor-ID register to confirm presence.
- **Set format + resolution, then capture:** write `CAM_REG_FORMAT` (JPEG vs
  RGB565) and `CAM_REG_CAPTURE_RESOLUTION` (a `CAM_IMAGE_MODE`); that triggers the
  capture. Poll `CAM_REG_SENSOR_STATE` until idle.
- **Read image length:** 3 FIFO-length registers → a 24-bit byte count.
- **Burst read image:** send the **BURST FIFO read** command byte (VERIFY, ~0x3C)
  with CS held low, then stream `length` bytes out of MISO.
- **Pixel formats (VERIFY):** JPEG, RGB565, YUV. **Resolutions (VERIFY):** QQVGA
  160×120, QVGA 320×240, VGA, SVGA, HD, FHD, 5MP (2592×1944), etc.
- **Autofocus (5MP/OV5640 only):** the library exposes a single-shot AF; trigger
  it and wait before capturing. (3MP is fixed-focus — no-op.)

Because you can't test on hardware here, implement against this protocol, keep all
magic numbers as named `#define`s in `camera_arducam_mega.c` with a `VERIFY`
comment citing the library, and make the driver fail loudly (return an error that
becomes `CLE_CAMERA`) rather than hang if a status poll times out.

---

## 4. Feature / UX spec (calculator app)

Add a **"Take photo"** entry to the main menu. Flow:

1. User selects **Take photo**.
2. App sends `CLT_CAM_CAPTURE` to the Pico and shows "Capturing…".
3. Pico captures, (optionally autofocuses first), holds a **JPEG** for sending,
   and streams back a small **RGB565 preview** (see §7). App assembles it and
   displays it full-screen.
4. App shows "**EXE = accept   Back/Retry = retake**". 
   - Retry → go to step 2.
   - Accept → set an in-app flag `g_photo_attached = true` and return to menu.
5. Next time the user runs **Ask Claude**, if `g_photo_attached`, the app sets
   `attach_image = 1` in the `ClaudeLinkApiRequest`. The Pico attaches the
   **held JPEG** to that one request (then clears it / clears on a new capture).
   Show an indicator ("[photo attached]") in the prompt screen, and clear the flag
   after the request is sent.

Everything in this app section compiles only when `CAMERA` is defined (otherwise
the menu item and its code are `#ifdef`-ed out).

---

## 5. Protocol additions (`shared/claude_link.h`)

Add message types (keep the existing numeric spaces; these are suggestions):

```c
/* --- Camera (calculator -> Pico) --- */
CLT_CAM_CAPTURE   = 0x23,  /* payload: optional ClaudeLinkCamReq, else none  */
CLT_CAM_DISCARD   = 0x24,  /* payload: none; drop any held image             */

/* --- Camera (Pico -> calculator) --- */
CLT_CAM_PREVIEW_INFO = 0x44, /* payload: ClaudeLinkCamPreview (w,h,format,bytes) */
CLT_CAM_PREVIEW_DATA = 0x45, /* payload: raw preview bytes, in order, <=512/frame */
/* capture success/failure reuse CLT_RESULT / CLT_ERR (terminal) */
```

Structs (packed, little-endian, like the others):

```c
typedef struct CLT_PACKED {
  uint8_t  want_autofocus;   /* 1 => AF before capture (5MP only) */
  uint8_t  reserved[3];
} ClaudeLinkCamReq;

typedef struct CLT_PACKED {
  uint16_t width;            /* preview width  (e.g. 160) */
  uint16_t height;           /* preview height (e.g. 120) */
  uint8_t  format;           /* 0 = RGB565 */
  uint8_t  reserved;
  uint32_t total_bytes;      /* width*height*2 for RGB565 */
} ClaudeLinkCamPreview;
```

Add the attach flag to the existing request struct **without changing its size**
(reuse a reserved byte, so old/new builds stay layout-compatible):

```c
typedef struct CLT_PACKED {
  uint16_t prompt_len;
  uint16_t max_tokens;
  char     model[48];
  uint8_t  stream;
  uint8_t  attach_image;     /* was reserved[0]; 1 => attach held JPEG */
  uint8_t  reserved[2];
} ClaudeLinkApiRequest;
```

Add an error code: `CLE_CAMERA = 12` (capture/SPI failure, no image, etc.).

Bump `CLAUDE_LINK_VERSION` to `2` (both sides already exchange it in HELLO).

> The protocol struct changes are **not** behind `CAMERA` (the header stays common
> and compiles everywhere); only the *code paths* that use the new types are
> `#ifdef`-gated. `attach_image` simply stays 0 in non-camera builds.

---

## 6. The hard part: sending an image in the HTTPS body (Pico)

The Claude Messages API wants the image as a base64 block in an array `content`:

```json
{ "model":"...", "max_tokens":N, "stream":true,
  "messages":[{"role":"user","content":[
     {"type":"image","source":{"type":"base64","media_type":"image/jpeg","data":"<BASE64>"}},
     {"type":"text","text":"<escaped prompt>"}
  ]}]}
```

(When there is **no** image, keep today's string form: `"content":"<prompt>"`.)

A 2–3 MP JPEG is ~80–250 KB; base64 is +33%. That will not fit the current static
`body[1024]`/`req[1536]` buffers, and holding the whole base64 in RAM is wasteful.
**Rewrite the sender to stream the body**, computing `Content-Length` up front:

1. **Hold the JPEG**: `static uint8_t g_jpeg[CAM_JPEG_CAP]` (e.g. 224 KB) + length,
   filled by the capture handler. (This is why the camera build targets the **Pico
   2 W / RP2350, 520 KB SRAM** — on RP2040 the JPEG + TLS buffers won't fit; gate
   accordingly or document "camera build requires pico2_w".)
2. **Compute sizes** without building the whole body:
   - `b64_len = 4 * ((jpeg_len + 2) / 3)`
   - `esc_prompt_len` = length of the JSON-escaped prompt (run the existing
     `json_escape()` into a sized count, or escape into a small reusable buffer in
     chunks and sum).
   - `content_length = len(PREFIX) + b64_len + len(MID) + esc_prompt_len + len(SUFFIX)`,
     where PREFIX = `{"model":"…","max_tokens":N,"stream":…,"messages":[{"role":"user","content":[{"type":"image","source":{"type":"base64","media_type":"image/jpeg","data":"`,
     MID = `"}},{"type":"text","text":"`, SUFFIX = `"}]}]}`.
3. **Write headers** with that `Content-Length` (same header block as today: Host,
   `x-api-key`, `anthropic-version: 2023-06-01`, content-type, accept, connection:
   close).
4. **Stream the body** through a small writer that respects lwIP backpressure:
   - Write PREFIX.
   - Encode the JPEG to base64 **in chunks** (e.g. 3 KB JPEG → 4 KB base64 at a
     time) straight from `g_jpeg`, writing each chunk out. Use the new streaming
     `base64` encoder so you never hold the whole base64 at once.
   - Write MID, then the escaped prompt (chunked), then SUFFIX.
   - **Backpressure:** `altcp_write(pcb, buf, n, TCP_WRITE_FLAG_COPY)` can return
     `ERR_MEM` when the send buffer is full. Before each write, check
     `altcp_sndbuf(pcb)` and cap `n` to it; after writes call `altcp_output(pcb)`;
     if `ERR_MEM`, `sleep_ms(2)` and retry (the background worker drains it). Keep
     polling `should_cancel` and a timeout in that loop. Wrap lwIP calls in
     `cyw43_arch_lwip_begin()/end()` exactly as the existing code does.
5. The **receive/stream path is unchanged** — the SSE parser and `on_text`→
   `CLT_STREAM` forwarding already work; the reply to a vision request streams
   back as text like any other.

Keep the **non-image path on the existing one-shot buffered write** (don't
regress it); branch on `r->image_jpeg != NULL && r->image_len > 0`.

**base64 encoder (`pico/src/base64.{c,h}`):** standard alphabet
`A–Za–z0–9+/`, `=` padding, process input in multiples of 3 per chunk and carry
the remainder across chunks (a tiny streaming state), MISO/endianness-agnostic.
Add a **host unit test** (encode known vectors incl. 1- and 2-byte tails, and a
chunked-vs-whole equivalence test) in `pico/test/`.

**Sanity caps:** reject/trim images over the API limit; media type is
`image/jpeg`. The model must be vision-capable (all current Claude models are).

---

## 7. Preview transfer + display

Keep the preview **small** so it crosses the 115200-baud link quickly:

- Capture a **QQVGA 160×120 RGB565** frame on the Pico (second capture, separate
  from the JPEG — avoids needing a JPEG decoder on the Pico). 160×120×2 = **38,400
  bytes** ≈ **3.3 s** at 115200. (If you prefer the preview to be pixel-identical
  to what's sent, decode the held JPEG instead with a small decoder like ChaN
  **TJpgDec** scaled 1/n to 160×120 — but that adds a dependency; the two-capture
  approach is simpler and fine for a framing preview. Document whichever you pick.)
- Pico sends `CLT_CAM_PREVIEW_INFO{160,120,RGB565,38400}` then the pixels as a
  sequence of `CLT_CAM_PREVIEW_DATA` frames (≤512 payload each, in order), then a
  terminal `CLT_RESULT` (or `CLT_ERR`/`CLE_CAMERA`). **Flow control:** the calc is
  slow to drain; either (a) have the Pico pace sends (small `sleep_ms`) so the
  STM32 RX FIFO doesn't overflow, or (b) add a tiny per-row ACK. The STM32 USART RX
  has no large FIFO, and the app polls bytes in `link_pump`, so **pacing on the
  Pico is the simplest safe choice** — send a chunk, briefly yield.
- **App display:** assemble the 160×120 RGB565 into a buffer, then upscale ×2 to
  fill 320×240 using a **strip** approach to keep RAM low: for each source row,
  duplicate pixels horizontally into a `uint16_t line[320]`, and
  `eadk_display_push_rect` that line as a 320×1 (or ×2) rect twice. Avoids a
  150 KB full-screen buffer. (A 160×120 buffer is 38 KB, which is fine in the
  app's userland heap; the ×2 upscale via strips avoids the big one.)

---

## 8. Build switches

**Pico (`pico/CMakeLists.txt`):**
```cmake
option(WITH_CAMERA "Build the ArduCAM Mega camera/vision path" OFF)
if (WITH_CAMERA)
  target_compile_definitions(claude_pico PRIVATE WITH_CAMERA=1)
  target_sources(claude_pico PRIVATE src/camera.c src/camera_arducam_mega.c src/base64.c)
  target_link_libraries(claude_pico hardware_spi)
endif()
```
Build camera variant: `cmake -DPICO_BOARD=pico2_w -DWITH_CAMERA=ON ..`
(Default board is already `pico2_w`; non-camera build is unchanged.)

**App (`numworks-app/Makefile`):** add e.g.
```make
ifeq ($(CAMERA),1)
CFLAGS += -DCAMERA=1
endif
```
Build camera variant: `make CAMERA=1`. Guard all new app code with `#ifdef CAMERA`
(menu item, take-photo screen, preview blit, `attach_image` set). Base64 lives on
the Pico only; the app never encodes.

Both variants of both sides must compile. The non-camera builds must be
byte-for-behaviour identical to today.

---

## 9. Memory / power / timing budget

- **RAM (Pico):** JPEG hold ~224 KB + mbedTLS (~32–40 KB) + lwIP + preview staging.
  Fits RP2350 (520 KB); **does not** fit RP2040 comfortably — the camera build is
  **Pico 2 W only** (enforce in CMake with a message, or document clearly).
- **Transfer time:** preview ≈3.3 s at 115200. The JPEG never crosses the UART (it
  goes Pico→Internet), so the big image doesn't pay the UART tax. If preview feels
  slow, the UART baud is configurable (`TGT_BAUD`) but raising it depends on the
  STM32 USART clock being right — out of scope here.
- **Power:** the sensor draws tens of mA only during the brief capture. The app
  already blanks the backlight during a request. Powering the Pico from the
  calculator battery (`VBAT`→Pico `VSYS`) is documented in `docs/wiring.md`; the
  camera doesn't change that story materially.

---

## 10. Focus & positioning (for `docs/` and the user)

- **3MP = fixed focus.** Near limit is marginal; a page at **15 cm may be soft**.
- **5MP = autofocus** → sharp at 15 cm; recommended if reading text is the point.
  (Trigger a single AF before the capture; expose `want_autofocus` in
  `ClaudeLinkCamReq`.)
- **Bare OV2640 alternative** has a **screw-thread lens** you can set to 15 cm —
  but needs the DVP/PIO path (not this backend).
- **Mounting behind a case hole ("pinhole look"):** fine, as long as the lens sits
  **right behind** the hole (minimal gap) and the hole is a touch wider than the
  lens front so it doesn't vignette. The lens does the focusing; the hole is just a
  window. A true lensless pinhole will **not** focus text — don't.
- Put this in a short `docs/camera.md` along with the wiring table and the build
  switch.

---

## 11. Test plan

Hardware can't be exercised in CI, so:
- **Host unit tests** (add to `pico/test/`, build with plain `cc`):
  - base64: known vectors, 1/2-byte tails, chunked == whole.
  - body builder: given a fake small "JPEG" and a prompt, assert the exact
    `Content-Length` equals the number of body bytes actually streamed, and that
    the JSON is well-formed (prefix/mid/suffix + escaping). Factor the length math
    and the chunked writer so they can run against a memory sink in the test.
- **Compile gates:** CI/build must prove all four combinations build:
  app `CAMERA` on/off, Pico `WITH_CAMERA` on/off (the latter for `pico2_w`).
- **Camera driver:** can't run headless; keep every register constant named and
  `VERIFY`-tagged, add a `camera_selftest()` that probes the sensor ID and returns
  a clear error, and log progress via `CLT_LOG`.
- **Manual bring-up checklist** (document in `docs/camera.md`): SPI probe → sensor
  ID OK → small JPEG capture, print length over console → RGB565 preview round-trips
  to the calc → attach to a request → Claude describes the image.

---

## 12. Gotchas / things to verify

1. **ArduCAM Mega register constants & read framing** — VERIFY against
   `github.com/ArduCAM/Arducam_Mega` (dummy-byte handling on reads, the burst-read
   command byte, the resolution/format enum values, the capture-done poll).
2. **RGB565 support at QQVGA** — if the Mega won't give 160×120 RGB565, fall back
   to QVGA RGB565 (bigger/slower) or decode the JPEG for the preview. VERIFY.
3. **lwIP send backpressure** — the streaming body MUST respect `altcp_sndbuf` and
   retry on `ERR_MEM`, or large writes silently drop / stall. This is the most
   likely bug.
4. **`g_in_request` reentrancy** — `dispatch()` only honours PING/CANCEL while a
   request runs. Capture must happen **outside** a request (it does — the user
   captures, then sends). Don't capture during an in-flight request.
5. **Decoder buffer clobber** — `handle_api_request()` already copies the header +
   prompt out of the shared decoder buffer before the request, because the cancel
   poll re-feeds the decoder. The **JPEG must live in its own `g_jpeg` buffer**, not
   in the frame decoder, for the same reason.
6. **Preview pacing** — don't blast 38 KB at the STM32 faster than the app drains
   it; pace on the Pico.
7. **Struct size / version** — keep `ClaudeLinkApiRequest` the same size (reuse a
   reserved byte) and bump `CLAUDE_LINK_VERSION`; the HELLO exchange should warn on
   mismatch but the structs stay compatible.
8. **Don't regress the text path** — branch the image logic; keep the existing
   buffered send for prompt-only requests.
9. **Secrets** — the API key handling is unchanged; never log it. TLS cert
   verification is already off (separate known TODO) — don't make it worse.

---

## 13. Acceptance criteria

- `make` (app) and `cmake -DPICO_BOARD=pico2_w ..` (Pico) still build **without**
  the feature; behaviour unchanged.
- `make CAMERA=1` and `cmake -DPICO_BOARD=pico2_w -DWITH_CAMERA=ON ..` build clean.
- Host tests for base64 and the body-length/JSON builder pass.
- With hardware: Take photo → preview on the calculator → accept → ask a question →
  Claude's reply clearly reflects the image content; retry re-captures; non-camera
  builds and the text-only path are unaffected.
- New/changed constants are `VERIFY`-tagged; `docs/camera.md` documents wiring,
  the build switch, focus guidance and the manual bring-up checklist.

---

## 14. Suggested order of work

1. Protocol: add types/structs/flag/error + version bump; rebuild both sides
   (no behaviour yet) to confirm the header still compiles everywhere.
2. `base64.{c,h}` + host test.
3. `claude_api` streaming body (image branch) + host length/JSON test, with a
   hand-provided fake JPEG (no camera yet).
4. `camera.{h}` abstraction + `camera_arducam_mega.c` (probe, capture JPEG, capture
   RGB565, autofocus), `camera_selftest()`, CMake `WITH_CAMERA`.
5. Pico `main.c`: handle `CLT_CAM_CAPTURE` (capture, hold JPEG, stream preview),
   read `attach_image` in `handle_api_request`, pass JPEG to `claude_api_request`.
6. App: menu item, take-photo screen (capture → receive preview → display →
   accept/retry), `attach_image` flag + indicator, `#ifdef CAMERA`.
7. `docs/camera.md` + wiring/focus/build notes. Verify all four build combos.
```
