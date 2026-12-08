# Epsilon 25.2.0 userland for N0120-Claude

A patch for NumWorks' Epsilon 25.2.0 **userland** (the open-source half of
the firmware; the kernel is closed and stays the official one). It changes
six things:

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
3. **Distributions: intervals with one bound fixed.** In
   P(a ≤ X ≤ b) = p, typing p used to always give an interval centred on the
   mean. Now, if you typed a or b first, that bound stays where it is and
   the other one is solved: type a = 10, then p = 0.9, and b is the value
   with P(10 ≤ X ≤ b) = 0.9. The bound you typed last is the one kept. With
   no bound typed, p gives the central interval as before (equal tails;
   this now also works for non-symmetric distributions such as χ², F and
   exponential). Picking the interval type again from the menu on the left
   goes back to the central interval. If p is more than the fixed bound
   allows, the other bound becomes ∞ and p shows the most it can be.
4. **Results from the Claude app.** In the Claude app's Calculator mode,
   Claude lists the calculations it used as `C` lines and any graphs as `G`
   lines. The app keeps them in a block in its RAM
   (`shared/n0120_handoff.h`); when you leave the app, with Back or Home,
   the userland copies the block out before that RAM is reused
   (`apps/n0120_handoff.cpp`, called from `switchToExternalApp` and, for
   Home, from Poincare's pool rollback). Graphs are added to Grapher at once
   and calculations are run in Calculation the next time it opens, exactly
   as if they had been typed; lines Epsilon can't parse or plot are
   skipped. Other apps can use the same block.
5. **Home screen order for A-level Maths and Further Maths.** Calculation,
   Claude, Grapher, Equations, Distributions, Statistics, Inference,
   Regression, Sequences, Photos, xkcd, Python, Finance, Elements, Reboot,
   then Settings last. External apps are placed by name
   (`apps/home/controller.cpp`); an app that isn't installed is left out,
   and any other app goes after the listed ones, before Settings. The **0**
   key still jumps to the last icon (Settings).
6. **No language and country screens.** The calculator starts straight on
   the home screen, set to English and United Kingdom
   (`apps_container_launch_on_boarding.cpp`). Both can still be changed in
   Settings, but go back to English / United Kingdom at every restart.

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
./build.sh` builds it with the stock fonts and layouts (everything else is kept). It needs git, make, gcc,
pkg-config, the freetype/png/jpeg development packages, arm-none-eabi-gcc
and python3; the Python packages go in a venv in `.venv/`.

The external-apps flash area matches the official 25.2.0 userland:
`0x90180000` in slot A, `0x90580000` in slot B. (The first version of this
patch, with one 12x23 font, put it 64 KiB earlier.) External apps get 3 KB
less RAM than on the official userland (147 KB), because the userland holds
the handed-over results; `nwlink` reads the range from the calculator when
it installs an app.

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
