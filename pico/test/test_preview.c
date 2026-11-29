/* Host unit test for pico/src/cam_preview.c + the shared wire-pixel decoder.
 *   cc -std=c11 -Wall -Wextra -Isrc -I../shared test/test_preview.c src/cam_preview.c -o /tmp/test_preview && /tmp/test_preview
 */
#include "cam_preview.h"
#include "claude_link.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL " __VA_ARGS__); printf("\n"); failures++; } } while (0)

static void put_be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

int main(void) {
  uint8_t src[320 * 2], dst[320 * 2];

  /* RGB565 BE -> RGB565 LE, step 1: exact passthrough, decodes to same value. */
  for (int x = 0; x < 160; x++) put_be(src + 2 * x, (uint16_t)(x * 409u));
  size_t n = cam_preview_convert_row(src, 160, 1, 1, CLAUDE_CAM_FMT_RGB565, dst);
  CHECK(n == 320, "rgb565 len %zu", n);
  int bad = 0;
  for (int x = 0; x < 160; x++)
    if (claude_cam_px_to_rgb565(CLAUDE_CAM_FMT_RGB565, dst + 2 * x) != (uint16_t)(x * 409u)) bad = 1;
  CHECK(!bad, "rgb565 round-trip");

  /* step 2 halves the row and picks even pixels (QVGA -> QQVGA). */
  for (int x = 0; x < 320; x++) put_be(src + 2 * x, (uint16_t)x);
  n = cam_preview_convert_row(src, 320, 2, 1, CLAUDE_CAM_FMT_RGB565, dst);
  CHECK(n == 320, "step2 len %zu", n);
  CHECK(claude_cam_px_to_rgb565(0, dst + 2 * 5) == 10, "step2 picks even pixels");

  /* little-endian source flag */
  src[0] = 0x34; src[1] = 0x12;
  cam_preview_convert_row(src, 1, 1, 0, CLAUDE_CAM_FMT_RGB565, dst);
  CHECK(claude_cam_px_to_rgb565(0, dst) == 0x1234, "LE source");

  /* GRAY8: white, black, pure primaries */
  const uint16_t px[] = { 0xFFFF, 0x0000, 0xF800, 0x07E0, 0x001F };
  const uint8_t  want[] = { 255, 0, 76, 149, 28 };
  for (int i = 0; i < 5; i++) put_be(src + 2 * i, px[i]);
  n = cam_preview_convert_row(src, 5, 1, 1, CLAUDE_CAM_FMT_GRAY8, dst);
  CHECK(n == 5, "gray len");
  for (int i = 0; i < 5; i++) CHECK(dst[i] == want[i], "gray[%d]=%u want %u", i, dst[i], want[i]);
  CHECK(claude_cam_px_to_rgb565(CLAUDE_CAM_FMT_GRAY8, &dst[0]) == 0xFFFF, "gray white decodes to white");
  CHECK(claude_cam_px_to_rgb565(CLAUDE_CAM_FMT_GRAY8, &dst[1]) == 0x0000, "gray black decodes to black");

  /* RGB332: primaries and white survive the round trip exactly at the extremes. */
  n = cam_preview_convert_row(src, 5, 1, 1, CLAUDE_CAM_FMT_RGB332, dst);
  CHECK(n == 5, "rgb332 len");
  const uint8_t w332[] = { 0xFF, 0x00, 0xE0, 0x1C, 0x03 };
  for (int i = 0; i < 5; i++) {
    CHECK(dst[i] == w332[i], "rgb332[%d]=0x%02x", i, dst[i]);
    CHECK(claude_cam_px_to_rgb565(CLAUDE_CAM_FMT_RGB332, &dst[i]) == px[i], "rgb332 decode[%d]", i);
  }

  CHECK(CLAUDE_CAM_PREVIEW_CHUNK % 4 == 0 && CLAUDE_CAM_PREVIEW_CHUNK + 4 <= CLAUDE_LINK_MAX_PAYLOAD,
        "chunk size %u", (unsigned)CLAUDE_CAM_PREVIEW_CHUNK);

  printf(failures ? "\n%d FAILURES\n" : "ALL PASS\n", failures);
  return failures ? 1 : 0;
}
