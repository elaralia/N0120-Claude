# Photos

A NumWorks N0120 app that takes photos with the camera on the Claude bridge
(Stamp-S3Bat + Cam3660), with a live preview, and browses the photos saved
there. Those from **Take photo** in the Claude app are kept too. They are in a
4.1 MB area of the Stamp's flash: about 45 photos at 2048×1536. When it's
full, the oldest photos make room for new ones.

*The live preview is tested against the real Stamp firmware in an emulator
and in the Epsilon simulator, not yet on the hardware.*

## Use

**Gallery:** 6 tiles a page: the camera, then the photos, newest first.

| Key | Does |
|---|---|
| Arrows | move the selection (pages turn on their own) |
| OK / EXE | open the photo, or the camera |
| Backspace | delete the photo (asks first) |
| Back | quit |

**Camera:** shows what the camera sees. The bar at the bottom, with the
number of pictures a second, goes away after 5 seconds; any key brings it
back.

| Key | Does |
|---|---|
| OK / EXE | take a photo; it is shown when saved |
| then OK | take another |
| then Backspace | delete it (asks first) |
| Back | return to the gallery |

The live picture needs Stamp firmware build 25 (Claude app → **Stamp
firmware**). With older firmware the camera works without one. It goes off
after two minutes without a key.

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

For the live preview the sensor makes 320×240 JPEGs of about 5 KB. The app
asks for one, draws it, and asks for the next, at the faster link speed when
the wire is up to it. When it isn't, the Stamp sends 160×120 and the app
draws that at twice the size.

The messages are `CLT_CAM_LIVE`, `CLT_CAM_CAPTURE`, `CLT_GAL_LIST`, `CLT_GAL_VIEW` and `CLT_GAL_DELETE` in
[shared/claude_link.h](../shared/claude_link.h). The Stamp side is
[esp32/main/gallery.c](../esp32/main/gallery.c). The Pico bridge has no
gallery and answers with an error.

## Build and install

```bash
make build
```

Then install all the apps together from `numworks-app/`, since `nwlink`
replaces every installed app:

```bash
cd ../numworks-app && make run
```

`make SINGLE_WIRE=1 build` matches the single-wire bootloader, as for the
Claude app. The link, UART and UI code is shared with
[numworks-app/src](../numworks-app/src).

The Stamp needs the gallery firmware and its new partition table; see
[docs/esp32-stamp.md](../docs/esp32-stamp.md#photos-gallery).
