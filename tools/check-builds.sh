#!/usr/bin/env bash
# check-builds.sh — build every variant and run the host tests.
#
#   Pico firmware : WITH_CAMERA=OFF and ON   (PICO_BOARD=pico2_w)
#   ESP32 firmware: Stamp-S3Bat, if IDF_PATH points at ESP-IDF >= 5.4
#   NumWorks app  : CAMERA=0 and CAMERA=1, plus the Photos and xkcd apps
#   Host tests    : SSE parser, base64, image body builder, preview converter,
#                   SWD USART bring-up (fake target)
#
# Needs: cc, cmake, arm-none-eabi-gcc (+ newlib), Node.js, and PICO_SDK_PATH
# pointing at a Pico SDK >= 2.0 with lib/{cyw43-driver,lwip,mbedtls,tinyusb}.
# Usage:  PICO_SDK_PATH=/path/to/pico-sdk tools/check-builds.sh [build-dir]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$ROOT/build-check}"
mkdir -p "$OUT"

step() { printf '\n==> %s\n' "$*"; }

step "host tests"
cd "$ROOT/pico"
cc -std=c11 -Wall -Wextra -Werror -Isrc test/test_sse.c src/sse_parse.c -o "$OUT/test_sse"
cc -std=c11 -Wall -Wextra -Werror -Isrc test/test_base64.c src/base64.c -o "$OUT/test_base64"
cc -std=c11 -Wall -Wextra -Werror -Wno-missing-field-initializers -Isrc test/test_body.c src/claude_body.c src/base64.c -o "$OUT/test_body"
cc -std=c11 -Wall -Wextra -Werror -Isrc -I../shared test/test_preview.c src/cam_preview.c -o "$OUT/test_preview"
cc -std=gnu11 -Wall -Wextra -Werror -Itest/shim -I../shared -Isrc test/test_bringup.c src/swd_bringup.c -o "$OUT/test_bringup"
for t in test_sse test_base64 test_body test_preview test_bringup; do "$OUT/$t" | tail -1; done

: "${PICO_SDK_PATH:?set PICO_SDK_PATH to build the Pico firmware}"
for cam in OFF ON; do
  step "pico firmware WITH_CAMERA=$cam"
  cmake -S "$ROOT/pico" -B "$OUT/pico-$cam" -DPICO_BOARD=pico2_w -DWITH_CAMERA=$cam >/dev/null
  cmake --build "$OUT/pico-$cam" -j"$(nproc)" --target claude_pico >/dev/null
  arm-none-eabi-size "$OUT/pico-$cam/claude_pico.elf" | tail -1
done

for cam in 0 1; do
  step "numworks app CAMERA=$cam"
  make -C "$ROOT/numworks-app" clean >/dev/null
  make -C "$ROOT/numworks-app" CAMERA=$cam build >/dev/null
  cp "$ROOT/numworks-app/output/app.nwa" "$OUT/app-camera$cam.nwa"
  ls -l "$OUT/app-camera$cam.nwa" | awk '{print $5 " bytes"}'
done

for app in photos-app xkcd-app; do
  step "numworks $app"
  make -C "$ROOT/$app" clean >/dev/null
  make -C "$ROOT/$app" build >/dev/null
  ls -l "$ROOT/$app/output/app.nwa" | awk '{print $5 " bytes"}'
done

if [ -n "${IDF_PATH:-}" ]; then
  step "esp32 firmware (Stamp-S3Bat)"
  idf.py -C "$ROOT/esp32" -B "$OUT/esp32" build >/dev/null
  ls -l "$OUT/esp32/claude_esp32.bin" | awk '{print $5 " bytes"}'
else
  step "esp32 firmware: skipped (IDF_PATH not set; CI builds it)"
fi

printf '\nall variants built, host tests passed\n'
