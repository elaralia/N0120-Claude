/* gallery.c — gallery.h on the Stamp-S3Bat: photos in a flash partition.
 *
 * Storage: the "photos" partition (partitions.csv, 4.1 MB) is a ring of entries,
 * each starting on a 4 KB sector:
 *
 *   entry_hdr (32 bytes) | thumbnail JPEG | photo JPEG | padding to a sector
 *
 * New entries go right after the newest one; at the end of the partition the
 * ring wraps to the start, erasing the oldest entries in the way. The header
 * is written last, so an entry cut short by a power loss is never seen.
 * Deleting clears the header's `live` word (flash bits can go 1 -> 0 without
 * an erase); the space is reused when the ring comes round. At boot every
 * sector is checked for a header (magic + CRC), which rebuilds the index.
 *
 * Rendering: TJpgDec in ROM decodes the stored JPEG at 1/1, 1/2, 1/4 or 1/8
 * scale, keeping only the requested rectangle; that is resampled (area
 * average) to the requested size and encoded again as a JPEG for the
 * calculator, which decodes it itself. */
#include "../../pico/src/gallery.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_rom_caps.h"
#include "esp_rom_crc.h"
#include "img_converters.h"
#if !defined(ESP_ROM_HAS_JPEG_DECODE)
#error "gallery.c uses the ROM JPEG decoder"
#endif
#include "rom/tjpgd.h"

#define SECTOR        4096u
#define HDR_MAGIC     0x3148504Eu          /* "NPH1" */
#define MAX_ENTRIES   768u                 /* 8 KB each: more than will fit */
#define JPEG_MAX      (1024u * 1024u)      /* same cap as the camera's hold buffer */
#define THUMB_W       96u
#define THUMB_H       72u
#define THUMB_Q       60u
#define VIEW_Q        70u
#define OUT_MAX_W     320u
#define OUT_MAX_H     240u

typedef struct {
  uint32_t magic;
  uint32_t id;
  uint32_t jpeg_len;
  uint32_t thumb_len;
  uint16_t w, h;
  uint32_t crc;          /* CRC-32 of the 20 bytes above */
  uint32_t live;         /* 0xFFFFFFFF; 0 once deleted */
  uint32_t reserved;
} entry_hdr;
_Static_assert(sizeof(entry_hdr) == 32, "header layout");

typedef struct {
  uint32_t id, off, size;          /* size: bytes on flash, whole sectors */
  uint32_t jpeg_len, thumb_len;
  uint16_t w, h;
} entry;

static const esp_partition_t *g_part;
static entry   *g_e;               /* live entries, ascending id (PSRAM) */
static unsigned g_n;
static uint32_t g_next_id = 1;
static uint32_t g_wp;              /* where the next entry goes */
static char     g_err[64] = "gallery not initialised";

static uint8_t *g_jpeg;            /* PSRAM: a stored photo, read back */
static uint32_t g_jpeg_id;         /* id held in g_jpeg, 0 = none */
static size_t   g_jpeg_len;

static uint8_t *g_out;             /* last render (malloc'd by fmt2jpg) */
static size_t   g_out_len;
static uint32_t g_out_key[8];      /* the request it answers */
static uint8_t  g_thumb[16 * 1024];/* a stored thumbnail, read back */

static int fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_err, sizeof(g_err), fmt, ap);
  va_end(ap);
  return -1;
}
const char *gallery_error(void) { return g_err; }
bool gallery_ready(void) { return g_part != NULL; }

static uint32_t hdr_crc(const entry_hdr *h) {
  return esp_rom_crc32_le(0, (const uint8_t *)h, offsetof(entry_hdr, crc));
}

static uint32_t round_sectors(uint32_t n) { return (n + SECTOR - 1u) & ~(SECTOR - 1u); }

static void index_insert(const entry *e) {
  if (g_n == MAX_ENTRIES) {          /* cannot happen with 4.1 MB; drop the oldest */
    memmove(&g_e[0], &g_e[1], (g_n - 1) * sizeof(entry));
    g_n--;
  }
  unsigned i = g_n;
  while (i > 0 && g_e[i - 1].id > e->id) { g_e[i] = g_e[i - 1]; i--; }
  g_e[i] = *e;
  g_n++;
}

static void index_remove_at(unsigned i) {
  memmove(&g_e[i], &g_e[i + 1], (g_n - i - 1) * sizeof(entry));
  g_n--;
}

static const entry *find(uint32_t id) {
  for (unsigned i = 0; i < g_n; i++) if (g_e[i].id == id) return &g_e[i];
  return NULL;
}

int gallery_init(void) {
  g_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "photos");
  if (!g_part) return fail("no photos partition (flash the full image)");
  if (!g_e) g_e = heap_caps_malloc(MAX_ENTRIES * sizeof(entry), MALLOC_CAP_SPIRAM);
  if (!g_jpeg) g_jpeg = heap_caps_malloc(JPEG_MAX, MALLOC_CAP_SPIRAM);
  if (!g_e || !g_jpeg) { g_part = NULL; return fail("out of PSRAM"); }

  g_n = 0;
  uint32_t newest_id = 0, newest_end = 0;
  for (uint32_t off = 0; off + sizeof(entry_hdr) <= g_part->size;) {
    entry_hdr h;
    if (esp_partition_read(g_part, off, &h, sizeof(h)) != ESP_OK) { off += SECTOR; continue; }
    uint32_t size = round_sectors(sizeof(h) + h.thumb_len + h.jpeg_len);
    bool ok = h.magic == HDR_MAGIC && h.crc == hdr_crc(&h) &&
              h.jpeg_len > 0 && h.jpeg_len <= JPEG_MAX && h.thumb_len <= sizeof(g_thumb) &&
              off + size <= g_part->size;
    if (!ok) { off += SECTOR; continue; }
    if (h.id >= newest_id) { newest_id = h.id; newest_end = off + size; }
    if (h.live == 0xFFFFFFFFu) {
      entry e = { h.id, off, size, h.jpeg_len, h.thumb_len, h.w, h.h };
      index_insert(&e);
    }
    off += size;
  }
  g_next_id = newest_id + 1;
  g_wp = newest_end >= g_part->size ? 0 : newest_end;
  return 0;
}

unsigned gallery_count(void) { return g_n; }

void gallery_space(uint32_t *free_kb, uint32_t *total_kb) {
  uint32_t total = g_part ? g_part->size : 0, used = 0;
  for (unsigned i = 0; i < g_n; i++) used += g_e[i].size;
  if (free_kb) *free_kb = (total - used) / 1024u;
  if (total_kb) *total_kb = total / 1024u;
}

unsigned gallery_list(unsigned first, uint32_t *ids, unsigned max) {
  unsigned k = 0;
  for (unsigned i = first; i < g_n && k < max; i++) ids[k++] = g_e[g_n - 1 - i].id;
  return k;
}

int gallery_index_of(uint32_t id) {
  for (unsigned i = 0; i < g_n; i++) if (g_e[i].id == id) return (int)(g_n - 1 - i);
  return -1;
}

/* Flash writes go through internal RAM: the source may be in PSRAM, which is
 * not readable while the flash is being written. */
static esp_err_t write_bounced(uint32_t off, const uint8_t *src, size_t len) {
  static uint8_t bounce[1024];
  while (len) {
    size_t k = len < sizeof(bounce) ? len : sizeof(bounce);
    memcpy(bounce, src, k);
    esp_err_t e = esp_partition_write(g_part, off, bounce, k);
    if (e != ESP_OK) return e;
    off += k; src += k; len -= k;
  }
  return ESP_OK;
}

/* ---------------- rendering ---------------- */

typedef struct {
  const uint8_t *src;
  size_t len, pos;
  unsigned cx, cy, cw, ch;   /* crop, in decoded (scaled) pixels */
  uint8_t *crop;             /* cw*ch pixels, B,G,R */
} dec_ctx;

static UINT in_cb(JDEC *jd, BYTE *buf, UINT n) {
  dec_ctx *d = jd->device;
  if (d->pos + n > d->len) n = (UINT)(d->len - d->pos);
  if (buf) memcpy(buf, d->src + d->pos, n);
  d->pos += n;
  return n;
}

static UINT out_cb(JDEC *jd, void *bitmap, JRECT *r) {
  dec_ctx *d = jd->device;
  if (r->top >= d->cy + d->ch) return 0;          /* past the crop: stop */
  const uint8_t *in = bitmap;                       /* R,G,B per pixel */
  unsigned bw = r->right - r->left + 1u;
  for (unsigned y = r->top; y <= r->bottom; y++) {
    if (y < d->cy || y >= d->cy + d->ch) continue;
    for (unsigned x = r->left; x <= r->right; x++) {
      if (x < d->cx || x >= d->cx + d->cw) continue;
      const uint8_t *p = in + ((y - r->top) * bw + (x - r->left)) * 3u;
      uint8_t *q = d->crop + ((size_t)(y - d->cy) * d->cw + (x - d->cx)) * 3u;
      q[0] = p[2]; q[1] = p[1]; q[2] = p[0];
    }
  }
  return 1;
}

/* Decode the rectangle of `src`, scale it to out_w x out_h, encode it into a
 * freshly allocated JPEG. */
static int render_mem(const uint8_t *src, size_t len, unsigned sx, unsigned sy,
                      unsigned sw, unsigned sh, unsigned out_w, unsigned out_h,
                      unsigned quality, uint8_t **jpeg, size_t *jpeg_len,
                      uint16_t *img_w, uint16_t *img_h) {
  static uint8_t pool[4096];
  dec_ctx d = { .src = src, .len = len, .pos = 0 };
  JDEC jd;
  JRESULT r = jd_prepare(&jd, in_cb, pool, sizeof(pool), &d);
  if (r != JDR_OK) return fail("photo unreadable (%d)", (int)r);
  if (img_w) *img_w = (uint16_t)jd.width;
  if (img_h) *img_h = (uint16_t)jd.height;

  if (sw == 0 || sh == 0) { sx = 0; sy = 0; sw = jd.width; sh = jd.height; }
  if (sx >= jd.width || sy >= jd.height) return fail("outside the photo");
  if (sx + sw > jd.width) sw = jd.width - sx;
  if (sy + sh > jd.height) sh = jd.height - sy;

  /* The smallest decode that still has at least the output's resolution. */
  unsigned s = 3;
  while (s > 0 && ((sw >> s) < out_w || (sh >> s) < out_h)) s--;
  d.cx = sx >> s; d.cy = sy >> s;
  d.cw = sw >> s; d.ch = sh >> s;
  if (d.cw == 0) d.cw = 1;
  if (d.ch == 0) d.ch = 1;
  d.crop = heap_caps_calloc(1, (size_t)d.cw * d.ch * 3u, MALLOC_CAP_SPIRAM);
  uint8_t *out = heap_caps_malloc((size_t)out_w * out_h * 3u, MALLOC_CAP_SPIRAM);
  if (!d.crop || !out) { free(d.crop); free(out); return fail("out of PSRAM"); }

  r = jd_decomp(&jd, out_cb, (BYTE)s);
  if (r != JDR_OK && r != JDR_INTR) {
    free(d.crop); free(out);
    return fail("decode failed (%d)", (int)r);
  }

  /* Area-average (or repeat, when enlarging) into out_w x out_h. */
  for (unsigned oy = 0; oy < out_h; oy++) {
    unsigned y0 = oy * d.ch / out_h, y1 = (oy + 1) * d.ch / out_h;
    if (y1 <= y0) y1 = y0 + 1;
    for (unsigned ox = 0; ox < out_w; ox++) {
      unsigned x0 = ox * d.cw / out_w, x1 = (ox + 1) * d.cw / out_w;
      if (x1 <= x0) x1 = x0 + 1;
      unsigned acc[3] = { 0, 0, 0 }, n = 0;
      for (unsigned y = y0; y < y1; y++) {
        const uint8_t *p = d.crop + ((size_t)y * d.cw + x0) * 3u;
        for (unsigned x = x0; x < x1; x++, p += 3) { acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; n++; }
      }
      uint8_t *q = out + ((size_t)oy * out_w + ox) * 3u;
      q[0] = (uint8_t)(acc[0] / n); q[1] = (uint8_t)(acc[1] / n); q[2] = (uint8_t)(acc[2] / n);
    }
  }
  free(d.crop);

  *jpeg = NULL; *jpeg_len = 0;
  bool ok = fmt2jpg(out, (size_t)out_w * out_h * 3u, (uint16_t)out_w, (uint16_t)out_h,
                    PIXFORMAT_RGB888, (uint8_t)quality, jpeg, jpeg_len);
  free(out);
  if (!ok || !*jpeg) return fail("JPEG encode failed");
  return 0;
}

int gallery_read(uint32_t id, const uint8_t **jpeg, size_t *len) {
  const entry *e = find(id);
  if (!e) return fail("no such photo");
  if (g_jpeg_id != id) {
    g_jpeg_id = 0;
    if (esp_partition_read(g_part, e->off + sizeof(entry_hdr) + e->thumb_len, g_jpeg,
                           e->jpeg_len) != ESP_OK)
      return fail("flash read failed");
    g_jpeg_id = id;
    g_jpeg_len = e->jpeg_len;
  }
  *jpeg = g_jpeg;
  *len = g_jpeg_len;
  return 0;
}

int gallery_render(uint32_t id, unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                   unsigned out_w, unsigned out_h, unsigned quality,
                   const uint8_t **jpeg, size_t *len,
                   uint16_t *photo_w, uint16_t *photo_h) {
  if (!g_part) return fail("%s", g_err);
  const entry *e = find(id);
  if (!e) return fail("no such photo");
  if (out_w == 0 || out_h == 0 || out_w > OUT_MAX_W || out_h > OUT_MAX_H)
    return fail("bad output size");
  if (quality == 0 || quality > 100) quality = VIEW_Q;
  if (sw == 0 || sh == 0) { sx = sy = sw = sh = 0; }
  *photo_w = e->w;
  *photo_h = e->h;

  /* The thumbnail made when the photo was saved. */
  if (sw == 0 && out_w == THUMB_W && out_h == THUMB_H && e->thumb_len) {
    if (esp_partition_read(g_part, e->off + sizeof(entry_hdr), g_thumb, e->thumb_len) != ESP_OK)
      return fail("flash read failed");
    *jpeg = g_thumb;
    *len = e->thumb_len;
    return 0;
  }

  uint32_t key[8] = { id, sx, sy, sw, sh, out_w, out_h, quality };
  if (g_out && memcmp(key, g_out_key, sizeof(key)) == 0) {
    *jpeg = g_out; *len = g_out_len;
    return 0;
  }
  free(g_out); g_out = NULL; g_out_len = 0;

  const uint8_t *src; size_t src_len;
  if (gallery_read(id, &src, &src_len) != 0) return -1;
  if (render_mem(src, src_len, sx, sy, sw, sh, out_w, out_h, quality,
                 &g_out, &g_out_len, NULL, NULL) != 0)
    return -1;
  memcpy(g_out_key, key, sizeof(key));
  *jpeg = g_out; *len = g_out_len;
  return 0;
}

int gallery_resize(const uint8_t *src, size_t src_len, unsigned out_w, unsigned out_h,
                   unsigned quality, const uint8_t **jpeg, size_t *len) {
  if (out_w == 0 || out_h == 0 || out_w > OUT_MAX_W || out_h > OUT_MAX_H)
    return fail("bad output size");
  if (quality == 0 || quality > 100) quality = VIEW_Q;
  free(g_out); g_out = NULL; g_out_len = 0;
  memset(g_out_key, 0, sizeof(g_out_key));       /* not a stored photo's render */
  if (render_mem(src, src_len, 0, 0, 0, 0, out_w, out_h, quality, &g_out, &g_out_len,
                 NULL, NULL) != 0)
    return -1;
  *jpeg = g_out; *len = g_out_len;
  return 0;
}

int gallery_add(const uint8_t *jpeg, size_t len, uint32_t *id_out) {
  if (!g_part) return fail("%s", g_err);
  if (len == 0 || len > JPEG_MAX) return fail("photo too large");

  uint8_t *thumb = NULL; size_t thumb_len = 0;
  uint16_t w = 0, h = 0;
  if (render_mem(jpeg, len, 0, 0, 0, 0, THUMB_W, THUMB_H, THUMB_Q, &thumb, &thumb_len, &w, &h) != 0)
    return -1;
  if (thumb_len > sizeof(g_thumb)) { free(thumb); thumb = NULL; thumb_len = 0; }

  uint32_t size = round_sectors(sizeof(entry_hdr) + thumb_len + len);
  if (size > g_part->size) { free(thumb); return fail("photo too large"); }
  if (g_wp + size > g_part->size) g_wp = 0;          /* wrap round */
  const uint32_t off = g_wp;

  /* Forget every entry in the way, then erase. */
  for (unsigned i = 0; i < g_n;) {
    if (g_e[i].off < off + size && off < g_e[i].off + g_e[i].size) index_remove_at(i);
    else i++;
  }
  if (g_jpeg_id && !find(g_jpeg_id)) g_jpeg_id = 0;
  if (esp_partition_erase_range(g_part, off, size) != ESP_OK) { free(thumb); return fail("flash erase failed"); }

  esp_err_t err = ESP_OK;
  if (thumb_len) err = write_bounced(off + sizeof(entry_hdr), thumb, thumb_len);
  if (err == ESP_OK) err = write_bounced(off + sizeof(entry_hdr) + thumb_len, jpeg, len);
  free(thumb);
  if (err != ESP_OK) return fail("flash write failed");

  entry_hdr hd = {
    .magic = HDR_MAGIC, .id = g_next_id, .jpeg_len = (uint32_t)len,
    .thumb_len = (uint32_t)thumb_len, .w = w, .h = h,
    .live = 0xFFFFFFFFu, .reserved = 0xFFFFFFFFu,
  };
  hd.crc = hdr_crc(&hd);
  if (esp_partition_write(g_part, off, &hd, sizeof(hd)) != ESP_OK) return fail("flash write failed");

  entry e = { hd.id, off, size, hd.jpeg_len, hd.thumb_len, w, h };
  index_insert(&e);
  g_wp = off + size;
  if (id_out) *id_out = g_next_id;
  g_next_id++;
  return 0;
}

int gallery_delete(uint32_t id) {
  if (!g_part) return fail("%s", g_err);
  for (unsigned i = 0; i < g_n; i++) {
    if (g_e[i].id != id) continue;
    uint32_t zero = 0;
    if (esp_partition_write(g_part, g_e[i].off + offsetof(entry_hdr, live), &zero, sizeof(zero)) != ESP_OK)
      return fail("flash write failed");
    index_remove_at(i);
    if (g_jpeg_id == id) g_jpeg_id = 0;
    if (g_out && g_out_key[0] == id) { free(g_out); g_out = NULL; g_out_len = 0; }
    return 0;
  }
  return fail("no such photo");
}
