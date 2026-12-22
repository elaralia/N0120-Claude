/* gallery.h — Photos kept on the bridge, for the calculator's Photos app.
 *
 * Every photo the camera takes is saved here as well as held for the next
 * Claude request. Only the Stamp-S3Bat build has one (esp32/main/gallery.c,
 * WITH_GALLERY=1): it uses a 4.1 MB flash partition, newest photos first, and
 * reuses the oldest photos' space when it is full.
 *
 * Ids increase with every photo saved, so a larger id is a newer photo. */
#ifndef PICO_GALLERY_H
#define PICO_GALLERY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Find the partition and index the photos in it. 0 on success. */
int gallery_init(void);
bool gallery_ready(void);

/* Number of photos, and the space they use / could use, in KB. */
unsigned gallery_count(void);
void gallery_space(uint32_t *free_kb, uint32_t *total_kb);

/* Fill ids[] with up to `max` ids, newest first, starting at list index
 * `first`. Returns how many were written. */
unsigned gallery_list(unsigned first, uint32_t *ids, unsigned max);

/* Position of `id` in the newest-first list, or -1. */
int gallery_index_of(uint32_t id);

/* Save a JPEG (and make a thumbnail for it). The id is written to *id_out.
 * 0 on success. Takes about a second: flash erase + write. */
int gallery_add(const uint8_t *jpeg, size_t len, uint32_t *id_out);

/* Delete one photo. 0 on success. */
int gallery_delete(uint32_t id);

/* Render the rectangle (sx, sy, sw, sh) of photo `id` (sw == 0: the whole
 * photo), scaled to out_w x out_h, as a JPEG. The result stays valid until
 * the next call; a repeat of the same request returns it without rendering
 * again. *photo_w / *photo_h get the stored photo's size. 0 on success. */
int gallery_render(uint32_t id, unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                   unsigned out_w, unsigned out_h, unsigned quality,
                   const uint8_t **jpeg, size_t *len,
                   uint16_t *photo_w, uint16_t *photo_h);

/* Any JPEG scaled to out_w x out_h, encoded again. Valid until the next call
 * of this or gallery_render(). 0 on success. */
int gallery_resize(const uint8_t *src, size_t src_len, unsigned out_w, unsigned out_h,
                   unsigned quality, const uint8_t **jpeg, size_t *len);

/* Read a whole stored JPEG into a buffer owned by the gallery (valid until the
 * next gallery call). 0 on success. */
int gallery_read(uint32_t id, const uint8_t **jpeg, size_t *len);

const char *gallery_error(void);

#endif /* PICO_GALLERY_H */
