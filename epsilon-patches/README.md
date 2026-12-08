# Epsilon 25.2.0 userland for N0120-Claude

A patch for NumWorks' Epsilon 25.2.0 **userland** (the open-source half of
the firmware; the kernel is closed and stays the official one). It changes
two things:

1. **Installed apps survive a reset.** Stock Epsilon deletes external apps
   whenever it boots after anything but a crash (reset pin, power loss, the
   bootloader). The patch removes that call from `rt0.cpp`. **Settings >
   Reset calculator** still deletes them, and exam mode still hides them.
   An unofficial userland can't start exam mode at all, so exams are not
   affected.
2. **Bigger text, in both sizes.** Small text goes from 7x14 to 12x23
   pixels and large text from 10x18 to 17x30, so large text is still clearly
   larger than small. Both use Epsilon's large typeface, rasterized at 19 pt
   and 25 pt. (16 pixels wide isn't possible with that typeface: it jumps
   from 15 to 17.) To make room:
   - title bars, button rows and small table cells grow to fit the taller
     small text;
   - the home screen has 2 columns of larger icons instead of 3, so app
     names such as "Distributions" fit under their icons;
   - a text area holds at most 1900 characters on a line (was 3000), so a
     full line still fits in Epsilon's 16-bit coordinates.
   External apps get the 12x23 font when they ask for small text; the Claude
   app measures the font and copes.

`epsilon-25.2.0-n0120-claude.patch` is the change, against `d49cc1d1f`
("build: version 25.2.0") on the `version-25` branch of
[numworks/epsilon](https://github.com/numworks/epsilon). Epsilon is NumWorks'
code, so this directory has the patch and a build script, no binaries.

## Build

```bash
./build.sh
```

This clones Epsilon, applies the patch and builds `out/userland-A.dfu` and
`out/userland-B.dfu`, one for each external-flash slot. `BIG_TEXT=0
./build.sh` builds it with the stock fonts and layouts (only the apps fix). It needs git, make, gcc,
pkg-config, the freetype/png/jpeg development packages, arm-none-eabi-gcc
and python3; the Python packages go in a venv in `.venv/`.

The build's RAM layout (storage and external-app RAM) matches the official
25.2.0 userland, and with the bigger fonts so does the external-apps area:
`0x90180000` in slot A, `0x90580000` in slot B. (The first version of this
patch, with one 12x23 font, put it 64 KiB earlier.)

## Flash

Each file only writes its own slot's userland and that slot's settings
sector; the kernel and bootloader are left alone. Both slots hold Epsilon
25.2.0 after `tools/flash_epsilon.sh`, so flash both. In LibreCalc's normal
DFU mode (external flash):

```bash
dfu-util -a 0 -D out/userland-A.dfu
```

```bash
dfu-util -a 0 -D out/userland-B.dfu
```

Then restart and **reinstall the apps** (`make run` in `numworks-app/`).
Apps installed by a build with a different external-apps address are not
found. Some settings may go back to their defaults.

## If it doesn't boot

This hasn't been tried on hardware yet. NumWorks' own way to run a custom
userland is to start it from the running official firmware, which then
returns to the official one at the next reset. Here LibreCalc starts the
slot directly, and it isn't known whether the official kernel accepts an
unsigned userland when started that way.

If the calculator doesn't come up, hold **6** while it restarts (open the
**Reboot** app, or disconnect power) to get LibreCalc's recovery DFU, or use
its normal DFU, and write the official external flash back:

```bash
python3 tools/prepare_flash.py /path/to/n0120-25-2-0-316-43f67db.dfu flash/
```

```bash
dfu-util -a 0 -D flash/epsilon25_external.dfu
```
