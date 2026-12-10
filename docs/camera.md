# Camera (vision)

Photograph something, check the preview on the calculator, and attach it to
your next question so Claude can see it.

> **Default: the Stamp-S3Bat's Cam3660.** It's always built into the Stamp
> firmware. The app includes the camera screen by default (`make CAMERA=0`
> removes it). Photos are 1600×1200 JPEG, and the camera has fixed focus, so
> hold the page 20–30 cm away. Details, including how the pixel clock is
> taken from XCLK, are in
> [esp32-stamp.md](esp32-stamp.md#the-camera). The rest of this page
> describes the **Pico + ArduCAM Mega** option. The flow on the calculator
> and the errors are the same for both.

On the Pico, the camera is wired to the **Pico**, not the calculator. The full-size JPEG
never crosses the UART: it goes Pico → Wi-Fi → Claude API. Only a small preview
travels to the calculator.

The feature is a **compile-time option on both sides**. Without it, both builds
behave exactly as before.

---

## Hardware

> Using the **M5Stack Stamp-S3Bat** instead of a Pico? Its Cam3660 add-on is
> covered in [esp32-stamp.md](esp32-stamp.md#using-the-camera). This page is
> the Pico + ArduCAM Mega path.

**Module:** ArduCAM **Mega** (SPI), 3MP (fixed focus) or 5MP (autofocus). The
driver reads the sensor ID at boot and adapts. It runs autofocus only on 5MP
modules whose firmware supports it.

| | 3MP | 5MP AF |
|---|---|---|
| Focus | fixed; a page at 15 cm may be soft | single-shot AF before every capture |
| Best for | general scenes at arm's length | reading text close up (**recommended**) |

### Wiring (SPI0)

| Camera | Pico 2 W | Pin # |
|--------|----------|-------|
| SCK    | GP18 | 24 |
| MOSI   | GP19 | 25 |
| MISO   | GP16 | 21 |
| CS     | GP17 | 22 |
| VCC    | 3V3(OUT) | 36 |
| GND    | GND | 23 (any GND) |

These pins are all free (SWD uses GP2/3, the calculator UART uses GP4/5, the
debug UART uses GP0/1). To move them, edit `BOARD_CAM_*` in
`pico/src/board_config.h`. The bus runs SPI mode 0 at 8 MHz
(`BOARD_CAM_SPI_BAUD`). Drop it to 4 MHz on long or flimsy wires.

The sensor draws tens of mA, and only during the brief capture. Powering the
Pico from the calculator battery (see [wiring.md](wiring.md)) works the same
with the camera attached.

### Board

The camera build is **Pico 2 W (RP2350) only**. It holds a JPEG of up to 224 KB
in RAM alongside the TLS and lwIP buffers, which does not fit the original
Pico W's 264 KB. CMake refuses `-DWITH_CAMERA=ON` with `PICO_BOARD=pico_w`.

---

## Build

```sh
# Pico firmware
cd pico && mkdir -p build && cd build
cmake -DPICO_BOARD=pico2_w -DWITH_CAMERA=ON .. && make -j4    # -> claude_pico.uf2

# Calculator app
cd numworks-app
make CAMERA=1 build                                            # -> output/app.nwa
```

Build both sides with the camera, or neither. Mixed builds are safe but
limited:

| Pico \ App | `CAMERA=1` | default |
|---|---|---|
| `WITH_CAMERA=ON`  | full feature | no "Take photo" item; text works |
| `WITH_CAMERA=OFF` | "Take photo" → *firmware built without camera* | today's behaviour |

`tools/check-builds.sh` builds all four combinations and runs the host tests.
CI runs it on every push.

Tunables (pass as `-D...` on the Pico side, via `target_compile_definitions` or
`CMAKE_C_FLAGS`):

| Define | Default | Meaning |
|---|---|---|
| `CAM_PREVIEW_FORMAT` | `2` (GRAY8) | preview on the wire: `0` RGB565 (≈3.3 s), `1` RGB332, `2` greyscale (≈1.7 s) |
| `CAM_PREVIEW_PACE_MS` | `12` | gap after each preview frame so the calculator can draw (raise if the preview tears) |
| `CAM_RGB565_BIG_ENDIAN` | `1` | flip to `0` if a colour preview shows wrong colours |
| `CAM_AF_ON_NEW_5MP` | `0` | also attempt AF on sensor id `0x85` |

---

## Using it

1. Main menu → **Take photo**. The calculator shows *Capturing... hold still*,
   then progress lines from the Pico (autofocus, resolution).
2. The preview appears full-screen. It fills in line by line over about 2 s.
3. **EXE/OK** = use the photo, **DEL** = retake, **Back** = discard.
4. The menu item now reads *Retake photo [attached]*. Choose **Ask Claude**:
   the prompt title shows the mode and **[photo]**. Type your question, or
   leave it empty: Claude then solves it, or in **Next step** mode gives your
   next step. How it answers (numbered steps, one mark each, answer at the
   bottom, plain text with `^2` for powers) comes from the mode's system
   prompt in `shared/claude_prompts.h`.
5. The photo goes with that one request. On success it is dropped on both
   sides. If the request fails (say, Wi-Fi was down), it stays attached, so
   just ask again.

**The preview is greyscale and low-res on purpose.** It is only for framing.
Claude gets the full-colour JPEG.

On the Stamp, every photo is also saved for the **Photos** app, which shows
it full-screen in colour with zoom. See [photos-app/](../photos-app/README.md).

---

## What gets sent

- **JPEG for Claude:** 1280×1024 (~1.3 MP). The API downsizes anything above
  ~1.15 MP / 1568 px on the long edge, so more pixels would only slow the
  upload. Modules with older Mega firmware lack that mode and use 1600×1200. If
  a JPEG is over 224 KB, the Pico retries at the next smaller resolution
  (1024×768, 800×600, 640×480).
- **Preview:** a second, separate 160×120 RGB565 capture taken right after the
  JPEG. It is not decoded from the JPEG, which keeps a JPEG decoder off the
  Pico. Framing matches closely, but not pixel for pixel. Older firmware
  without 160×120 gives 320×240, subsampled ×2. The Pico converts it to 8-bit
  greyscale (19.2 KB, ≈1.7 s at 115200 baud) and sends it in 508-byte chunks,
  each tagged with its offset. The calculator scales it ×2 to 320×240 as it
  arrives, without a frame buffer.
- **Request body:** the Pico streams the Messages API body with an image block
  ahead of the text block, base64-encoding the JPEG in 1 KB pieces. It computes
  `Content-Length` up front, never holds the full base64 in RAM, and respects
  TLS send-buffer backpressure. Text-only requests use the unchanged one-shot
  path.

Protocol details (`CLT_CAM_*`, `ClaudeLinkCamPreview`, `attach_image`,
`CLE_CAMERA`, protocol version 2) are in `shared/claude_link.h`.

---

## Focus and mounting

- **3MP is fixed focus.** Its near limit is marginal, and text at 15 cm may be
  soft. Hold the page a little further away and crop with your question
  ("the second question from the top").
- **5MP AF** focuses before each shot, so text at 15 cm is sharp. If focus is
  not confirmed within 2.5 s, the Pico logs it and captures anyway.
- A bare OV2640 has a screw-thread lens you can set to 15 cm. It needs a DVP/PIO
  capture driver, though, which this backend is not. `pico/src/camera.h` is
  where such a backend would slot in.
- **Mounting behind a case hole** works if the lens sits right behind the hole
  with minimal gap, and the hole is slightly wider than the lens front (or it
  vignettes). The lens does the focusing; the hole is only a window. A true
  lensless pinhole will **not** focus text.

---

## Bring-up checklist

None of this has run on hardware yet. Every register constant in
`pico/src/camera_arducam_mega.c` is tagged `VERIFY` and cites the official
library (<https://github.com/ArduCAM/Arducam_Mega>). Work through these in
order, watching the Pico's USB console (`[pico] ...` lines; the same text goes
to the calculator as `CLT_LOG`).

1. **SPI probe.** At boot, look for
   `camera: ArduCAM Mega 5MP (id 0x8x), autofocus` and
   `camera selftest OK`.
   - `no camera on SPI0 (no idle after reset)` or `unknown sensor id 0x00/0xff`
     means a wiring or power problem: check MISO/MOSI aren't swapped and CS is
     GP17. Then try `BOARD_CAM_SPI_BAUD` = 4 MHz.
2. **JPEG capture.** Take photo → console shows `camera: JPEG 1280x1024` then
   `camera: JPEG NNNNN bytes` (expect ~60–200 KB).
   - `not a JPEG (starts xx xx)`: the burst-read dummy-byte handling
     (`mega_read`) or the burst command `0x3C` is off for your firmware.
   - `capture timed out`: check `MEGA_CAP_DONE_MASK` / `MEGA_REG_SENSOR_STATE`.
3. **Preview round-trip.** The preview should paint the whole screen.
   - All noise: RGB565 at 160×120 is not supported (brief gotcha #2). Make
     `mega_supports()` refuse QQVGA so the driver falls back to 320×240.
   - Torn or missing stripes: raise `CAM_PREVIEW_PACE_MS`.
   - Wrong brightness: build with `CAM_PREVIEW_FORMAT=0` and check colours. If
     they're wrong, flip `CAM_RGB565_BIG_ENDIAN`.
4. **Autofocus (5MP).** Point at text at 15 cm. Look for no
   `focus not confirmed` line, and a sharp JPEG. If AF never confirms, check
   `MEGA_AF_TRIGGER` and the OV5640 status value `0x10`.
5. **Attach to a request.** Ask *"What does this say?"*. The console shows
   `attaching photo (N bytes)` and `uploading image 25% … 100%`, then the
   streamed reply.
   - `api http error` with detail 400: the API rejected the request body. The
     host test `test_body` pins the JSON shape and length; also check the model
     id accepts images.
6. **Claude describes the image.** Done. Retake, discard, and a text-only
   question afterwards should all still work.

## Errors

All camera failures arrive as `CLE_CAMERA` (12) with a message:

| Message | Meaning |
|---|---|
| `firmware built without camera` | Pico flashed without `-DWITH_CAMERA=ON` |
| `no photo held - take one first` | Pico rebooted or the photo was used; take a new one |
| `no camera on SPI0 ...` / `unknown sensor id ...` | probe failed (see step 1) |
| `camera busy ...` / `capture timed out` | the Mega stopped answering mid-sequence |
| `JPEG too large at every resolution` | even 640×480 was over 224 KB (shouldn't happen) |

On the Stamp-S3Bat (Cam3660), a failed capture is retried before an error
is shown: once more after powering the sensor off and on, then at an 8 MHz
clock, then at 800×600. The error names the first failure, the last one and
the battery voltage:

| Message | Meaning |
|---|---|
| `camera init failed ... check the BTB connector` | no sensor answered: reseat the camera |
| `no frame N` | the sensor answers but sends no complete frames: VSYNC, HREF or data lines not arriving (connector), or a sagging supply |
| `JPEG cut short` / `preview decode failed` | frames arrive but are corrupted: the same causes, less severe |

Intermittent corruption that gets worse, ending in `no frame 0`, is a
hardware fault: reseat the BTB connector and charge the battery. If it still
fails, run [tools/camtest](../tools/camtest/README.md) to see which sizes
and clocks still work.
