/* cam_preview.h — Camera RGB565 row -> link preview format (downscale + pack).
 *
 * Pure C, no SDK dependency (host-tested in test/test_preview.c). The camera
 * delivers RGB565 rows; the preview that crosses the 115200-baud UART is
 * subsampled and, by default, packed to 1 byte/pixel to halve transfer time.
 */
#ifndef PICO_CAM_PREVIEW_H
#define PICO_CAM_PREVIEW_H

#include <stddef.h>
#include <stdint.h>

/* Convert one source row of `src_w` RGB565 pixels (2 bytes each, big-endian
 * if src_big_endian) taking every `step`-th pixel, writing src_w/step pixels in
 * ClaudeCamFormat `fmt` to dst. Returns bytes written. */
size_t cam_preview_convert_row(const uint8_t *src, uint16_t src_w, uint8_t step,
                               int src_big_endian, uint8_t fmt, uint8_t *dst);

#endif /* PICO_CAM_PREVIEW_H */
