# xkcd

A NumWorks N0120 app for reading [xkcd](https://xkcd.com) comics, through
the Claude bridge (Stamp-S3Bat). It opens on the latest comic.

*Tested in the Epsilon simulator against the Stamp's xkcd code built for the
host, with saved copies of xkcd's files in place of the network. Not yet
tested on the hardware.*

## Use

| Key | Does |
|---|---|
| Left / Right | previous / next comic |
| Up | the latest comic |
| Down | a random comic |
| 0–9 | go to a comic by number (type it, then EXE) |
| + / − | zoom in / out |
| Arrows, when zoomed | move around the comic |
| OK / EXE | title, date and the alt text (the mouse-over joke) |
| Back | zoom out, then quit |

The zoom steps are: the whole comic, then the comic filling the screen's
width (or height, for a wide one), then about 1.5× a step up to the comic's
own pixels. Zooming in starts at the top left, where a comic starts.

A few comics are animated GIFs (such as 961 "Eternal Flame") and can't be
shown; Left and Right step over them, and over the missing comic 404.
Interactive comics show their still picture.

Each screen takes a second or two to arrive, with a progress line under the
title bar. Loading a new comic takes a few seconds more: the Stamp downloads
and decodes it first. If the Stamp has gone to sleep, the app wakes it first
and loads the comic again.

## How it works

- The Stamp fetches `https://xkcd.com/<n>/info.0.json` for the title, date,
  alt text and image address, then downloads the image (PNG or JPEG).
- It decodes the image into its PSRAM. Black-and-white comics are kept at
  one byte a pixel. Very large comics (more than about 1.5 million pixels)
  are shrunk to fit; the longest ones, like 1732 "Earth Temperature
  Timeline", lose detail.
- For each screen, the Stamp crops and scales the part in view and sends it
  as a small JPEG (about 10–20 KB), the same way the Photos app gets photos.
  The app decodes it with Photos' [TJpgDec](../photos-app/src/tjpgd/README.md)
  straight onto the display.

The messages are `CLT_XKCD_GET` and `CLT_XKCD_INFO`, then `CLT_GAL_VIEW`
with the id `CLAUDE_XKCD_VIEW_ID`, in
[shared/claude_link.h](../shared/claude_link.h). The Stamp side is
[esp32/main/xkcd.c](../esp32/main/xkcd.c) and
[esp32/main/png_decode.c](../esp32/main/png_decode.c). The Pico bridge has no
xkcd support and answers with an error.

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

The Stamp needs the firmware with xkcd support (any build from this
version on) and Wi-Fi set up in the Claude app.
