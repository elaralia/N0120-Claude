# LibreCalc 1.0 in slot A, Epsilon in slot B

LibreCalc 1.0 is a whole operating system for the N0120, not only a
bootloader. Its bootloader shows a menu at every start (**Boot slot A**,
**Boot slot B**, **DFU**, **Power off**, **Info**), so the calculator can
keep LibreCalc in slot A and our Epsilon in slot B and start either one.

*Both slots and the bootloader run on a real N0120, except for the updates
without keys (below), which are new.* Back up first (see the end).

## Files

| File | What it is | Where it writes |
|---|---|---|
| `flash/librecalc-1.0/librecalc-bootloader-1wire.dfu` | LibreCalc 1.0.1 bootloader with the N0120-Claude patch, single-wire build | internal flash `0x08000000`, call table `0x0807FC00` |
| `flash/librecalc-1.0/librecalc-bootloader.dfu` | the same, two-wire build | the same |
| `flash/librecalc-1.0/librecalc-firmware.dfu` | LibreCalc 1.0.1 (kernel, UI, built-in apps), with the patch that makes it recognise Epsilon 25 | slot A only, `0x90000000`–`0x9017DB7C` |
| `flash/epsilon/epsilon-userland-B.dfu` | our Epsilon userland for slot B | `0x90420000`… and slot B's settings sector |

LibreCalc is built from its `v1.0.1` tag (`6ff7f7f`, 21 December 2026). Use
our firmware image rather than LibreCalc's own: stock LibreCalc doesn't
recognise Epsilon 25 (it looks for a newer header), so it lists slot B as
free space and would install its apps over Epsilon. With the patch it says
"Slot B: erases Epsilon" there. The patch is `bootloader-patches/librecalc-1.0.patch`
(see [CHANGES.md](../bootloader-patches/CHANGES.md#librecalc-10)).

Slot B keeps the **official Epsilon 25.2.0 kernel** at `0x90400000`, which
`tools/flash_epsilon.sh` put there; our userland runs on top of it. Nothing
here writes slot B's kernel.

## Install

From the repository folder, with the calculator on USB:

1. **Bootloader.** Charge the calculator first. Hold **6** while resetting it
   (Epsilon's **Settings → Power options → Restart**, the reset button on the
   back, or **Back** in the DFU screen):
   that is recovery DFU. The screen stays blank. The LED turns blue only if
   the bootloader is already LibreCalc 1.0; older ones leave it as it was,
   often red. `lsusb -v -d 0483:a291` says "LibreCalc Recovery". Don't try to
   read the flash back (`dfu-util -U`): older versions hang on it until the
   power is cut.
   For the single-wire Stamp wiring:
   ```bash
   dfu-util -a 0 -D flash/librecalc-1.0/librecalc-bootloader-1wire.dfu
   ```
   (two-wire wiring: `flash/librecalc-1.0/librecalc-bootloader.dfu`)
2. Reset. The new menu appears. Choose **DFU** with the arrows and OK.
3. **LibreCalc into slot A:**
   ```bash
   dfu-util -a 0 -D flash/librecalc-1.0/librecalc-firmware.dfu
   ```
4. **Epsilon into slot B** (skip if slot B already has the latest build):
   ```bash
   dfu-util -a 0 -D flash/epsilon/epsilon-userland-B.dfu
   ```
5. Reset, choose **Boot slot B**, and install the apps into Epsilon as
   usual (`make -C numworks-app SINGLE_WIRE=1 run` after building the others).

**Boot slot A** starts LibreCalc. Its own apps install with
`python3 tools/lcnwa.py install app.nwa` from a LibreCalc checkout, into
slot A's free space; let it put them in slot A, because slot B holds
Epsilon.

## What changes

- The calculator no longer starts Epsilon straight away: pick the slot in
  the menu each time it starts. Epsilon in exam mode is still started
  automatically.
- The Stamp only works in Epsilon (slot B). The bootloader opens the UART
  and MPU windows only when it starts an Epsilon slot.
- Slot A's Epsilon and the apps installed there are replaced by LibreCalc.
  Epsilon's apps in slot B are kept, also when Epsilon is updated.

## Updating

1. Get the newest version:
   ```bash
   git pull origin claude/nice-tesla-4q9eqt
   ```
2. Restart the calculator to the LibreCalc menu, choose **DFU**, and flash
   slot B. This clears graphs, lists and scripts, as every restart does.
   ```bash
   dfu-util -a 0 -D flash/epsilon/epsilon-userland-B.dfu
   ```
3. Press **Back** and choose **Boot slot B**. Installed apps are still there.
4. Only when the apps changed too: with Epsilon open, install all of them.
   ```bash
   make -C numworks-app SINGLE_WIRE=1 run
   ```

To replace the bootloader, use a well-charged battery. In the menu choose
**DFU**, then hold **6** and press **Back**, and keep holding for a few
seconds. A **blue** LED means recovery DFU; then flash
`flash/librecalc-1.0/librecalc-bootloader-1wire.dfu` the same way. A **red**
LED with a black screen is the chip's own ROM loader: press the reset button
at the back. Bootloaders from before 26 December 2026 may do that, so keep the
back open the first time. This one also takes requests from Epsilon
(`bootloader/src/request.rs` in the patch), so that **Settings → Power options
→ Update mode** can go straight to DFU, and **Back** leaves recovery DFU while
nothing is erased.

## Going back

- Official Epsilon in both slots: make `flash/epsilon25_external.dfu` with
  `tools/prepare_flash.py` from NumWorks' 25.2.0 `.dfu` and flash it in DFU,
  as in [epsilon-patches/README.md](../epsilon-patches/README.md#if-it-doesnt-boot).
- The old bootloader: `flash/librecalc-bootloader.dfu` (or your own
  single-wire build) in recovery DFU (hold **6**).
