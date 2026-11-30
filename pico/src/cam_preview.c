/* cam_preview.c — see cam_preview.h. */
#include "cam_preview.h"
#include "claude_link.h"   /* ClaudeCamFormat */

size_t cam_preview_convert_row(const uint8_t *src, uint16_t src_w, uint8_t step,
                               int src_big_endian, uint8_t fmt, uint8_t *dst) {
  if (step == 0) step = 1;
  size_t o = 0;
  for (uint16_t x = 0; x + step <= src_w; x = (uint16_t)(x + step)) {
    const uint8_t *p = src + 2u * x;
    uint16_t v = src_big_endian ? (uint16_t)((p[0] << 8) | p[1])
                                : (uint16_t)(p[0] | (p[1] << 8));
    uint8_t r5 = (uint8_t)(v >> 11), g6 = (uint8_t)((v >> 5) & 63u), b5 = (uint8_t)(v & 31u);
    switch (fmt) {
      case CLAUDE_CAM_FMT_RGB565:
        dst[o++] = (uint8_t)(v & 0xFFu);
        dst[o++] = (uint8_t)(v >> 8);
        break;
      case CLAUDE_CAM_FMT_RGB332:
        dst[o++] = (uint8_t)(((r5 >> 2) << 5) | ((g6 >> 3) << 2) | (b5 >> 3));
        break;
      default: {   /* CLAUDE_CAM_FMT_GRAY8: BT.601 luma on 8-bit channels */
        uint32_t r = (uint32_t)((r5 << 3) | (r5 >> 2));
        uint32_t g = (uint32_t)((g6 << 2) | (g6 >> 4));
        uint32_t b = (uint32_t)((b5 << 3) | (b5 >> 2));
        dst[o++] = (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
        break;
      }
    }
  }
  return o;
}
