# Photos

A NumWorks N0120 app for browsing the photos saved on the Claude bridge
(Stamp-S3Bat + Cam3660). Every photo taken with **Take photo** in the Claude
app is kept on the Stamp, in a 4.1 MB area of its flash: about 45 photos at
2048×1536. When it's full, the oldest photos make room for new ones.

*Tested in the Epsilon simulator against the Stamp's gallery and rendering
code built for the host. Not yet tested on the hardware.*

## Use

**Gallery:** 6 thumbnails a page, newest first.

| Key | Does |
|---|---|
| Arrows | move the selection (pages turn on their own) |
| OK / EXE | open the photo |
| Backspace | delete the photo (asks first) |
| Back | quit |

**Photo:** fills the screen.

| Key | Does |
|---|---|
| + / OK / EXE | zoom in: fit → 2x → 5x (5x shows the photo's own pixels) |
| − / Back | zoom out; Back at fit returns to the gallery |
| Left / Right | previous / next photo; when zoomed, pan |
| Up / Down | pan when zoomed |
| Backspace | delete the photo (asks first) |

Each screen takes a second or two to arrive, with a progress line along the
bottom. If the Stamp has gone to sleep, the app shows "Waking the bridge..."
first.

## How it works

The calculator can't hold a 2048×1536 photo, and raw pixels are slow on the
link (a full screen is 150 KB, about 13 s at 115200 baud). So the Stamp does
the work:

- When a photo is saved, the Stamp also makes a 96×72 thumbnail.
- For each screen, the Stamp decodes the part of the photo in view, scales it
  to 320×240 and sends it as a small JPEG (about 10–20 KB).
- The app decodes it with [TJpgDec](src/tjpgd/README.md) straight onto the
  display.
- Frames lost to a CRC error are asked for again from where the gap starts.

The messages are `CLT_GAL_LIST`, `CLT_GAL_VIEW` and `CLT_GAL_DELETE` in
[shared/claude_link.h](../shared/claude_link.h). The Stamp side is
[esp32/main/gallery.c](../esp32/main/gallery.c). The Pico bridge has no
gallery and answers with an error.

## Build and install

```bash
make build
```

Then install all three apps together from `numworks-app/`, since `nwlink`
replaces every installed app:

```bash
cd ../numworks-app && make run
```

`make SINGLE_WIRE=1 build` matches the single-wire bootloader, as for the
Claude app. The link, UART and UI code is shared with
[numworks-app/src](../numworks-app/src).

The Stamp needs the gallery firmware and its new partition table; see
[docs/esp32-stamp.md](../docs/esp32-stamp.md#photos-gallery).
