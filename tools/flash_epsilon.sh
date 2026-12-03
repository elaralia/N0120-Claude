#!/usr/bin/env bash
# flash_epsilon.sh — Flash Epsilon 25.2.0 onto a NumWorks N0120 calculator.
#
# Prerequisites:
#   - dfu-util installed (sudo apt install dfu-util)
#   - Calculator in ST ROM DFU mode (hold RESET + 6 key, release RESET)
#   - Run: python3 tools/prepare_flash.py <epsilon.dfu> flash/
#     to create flash/epsilon25_internal.dfu and flash/epsilon25_external.dfu
#
# Usage:
#   ./tools/flash_epsilon.sh flash/
#
# This script flashes both internal and external flash in sequence.

set -euo pipefail

FLASH_DIR="${1:?Usage: $0 <flash-dir>}"
INTERNAL="$FLASH_DIR/epsilon25_internal.dfu"
EXTERNAL="$FLASH_DIR/epsilon25_external.dfu"

if [ ! -f "$INTERNAL" ]; then
    echo "ERROR: $INTERNAL not found. Run prepare_flash.py first." >&2
    exit 1
fi
if [ ! -f "$EXTERNAL" ]; then
    echo "ERROR: $EXTERNAL not found. Run prepare_flash.py first." >&2
    exit 1
fi

echo "=== Step 1: Flash internal flash (bootloader + kernel) ==="
echo "Put the calculator in ST ROM DFU mode:"
echo "  Hold RESET + press 6 → release RESET → release 6"
echo "  You should see device 0483:df11 in lsusb"
echo ""
read -rp "Press Enter when ready (or Ctrl-C to abort)..."

echo ""
echo "Flashing internal flash (0x08000000)..."
sudo dfu-util -a 0 -D "$INTERNAL"
echo ""
echo "Internal flash done. Reset the calculator now."
echo ""

echo "=== Step 2: Flash external flash (userland) ==="
echo "After reset, the Epsilon bootloader should be running."
echo "Enter NumWorks bootloader DFU:"
echo "  Hold RESET + press 6 → release RESET → release 6"
echo "  You should see device 0483:a291 in lsusb"
echo ""
read -rp "Press Enter when ready..."

echo ""
echo "Flashing external flash (0x90000000)..."
sudo dfu-util -a 0 -D "$EXTERNAL"
echo ""
echo "External flash done. Reset the calculator."
echo ""
echo "=== Done ==="
echo "Epsilon 25.2.0 should now be running on the calculator."
echo "To install the Claude EADK app, run:"
echo "  cd numworks-app && make CAMERA=1 run"
