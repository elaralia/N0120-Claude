/* xkcd.h — the xkcd viewer's bridge side (WITH_XKCD firmware: the Stamp).
 *
 * xkcd_load() downloads a comic's metadata and image from xkcd.com and
 * decodes the image into PSRAM; xkcd_render() then returns any part of it,
 * scaled, as a JPEG for the calculator (like gallery_render()). One comic is
 * held at a time. */
#ifndef BRIDGE_XKCD_H
#define BRIDGE_XKCD_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t num, latest;
  uint16_t w, h;               /* the decoded image (shrunk if very large) */
  uint16_t year;
  uint8_t  month, day;
  char     title[64];
  char     alt[1024];
} xkcd_meta;

/* num 0 = the latest comic. progress(), if set, gets short status lines.
 * 0 on success, else -1 (xkcd_error()). Needs Wi-Fi. */
int xkcd_load(uint32_t num, void (*progress)(const char *line), xkcd_meta *meta);

/* Show a PNG or JPEG file instead of a comic. `file` must come from
 * heap_caps_malloc() and is freed here either way. w, h: its size as held. */
int xkcd_hold_image(uint8_t *file, size_t len, uint16_t *w, uint16_t *h);

/* As gallery_render(), for the picture xkcd_load() or xkcd_hold_image() holds. */
int xkcd_render(unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                unsigned out_w, unsigned out_h, unsigned quality,
                const uint8_t **jpeg, size_t *len, uint16_t *img_w, uint16_t *img_h);

const char *xkcd_error(void);

#endif /* BRIDGE_XKCD_H */
