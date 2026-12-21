/* xkcd.c — xkcd.h on the Stamp-S3Bat.
 *
 * https://xkcd.com/<n>/info.0.json gives the title, alt text, date and image
 * URL (https://xkcd.com/info.0.json is the latest). The image, nearly always
 * a PNG (a few early ones are JPEG), is downloaded into PSRAM and decoded to
 * 8-bit pixels: 1 byte a pixel when the comic is black and white, which most
 * are, else B,G,R. Very large comics are shrunk to fit the PSRAM left. Views
 * are cut out and scaled from those pixels and encoded as a greyscale or
 * colour JPEG for the calculator. */
#include "../../pico/src/xkcd.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_rom_caps.h"
#include "esp_timer.h"
#include "img_converters.h"
#include "miniz.h"
#include "png_decode.h"
#include "rom/tjpgd.h"

#define JSON_MAX     (32u * 1024u)
#define IMAGE_MAX    (4u * 1024u * 1024u)
#define MAX_PIXELS   (1500u * 1000u)
#define PSRAM_SPARE  (1024u * 1024u)   /* leave this much for everything else */
#define VIEW_Q       80u
#define OUT_MAX_W    320u
#define OUT_MAX_H    240u
#define LATEST_TTL_US (30LL * 60 * 1000000)

static char     g_err[96] = "no comic loaded";
static uint8_t *g_px;                /* the comic, g_w x g_h x g_bpp */
static unsigned g_w, g_h, g_bpp;
static uint32_t g_num;
static uint32_t g_latest;
static int64_t  g_latest_at;

static uint8_t *g_out;               /* last render, from fmt2jpg */
static size_t   g_out_len;
static uint32_t g_out_key[8];

static int fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_err, sizeof(g_err), fmt, ap);
  va_end(ap);
  return -1;
}

const char *xkcd_error(void) { return g_err; }

static void *ps_alloc(size_t n) { return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM); }
static void ps_free(void *p) { heap_caps_free(p); }

/* ---- HTTP GET into a PSRAM buffer ---- */

typedef struct {
  uint8_t *buf;
  size_t len, cap, max;
  bool too_big;
} dl;

static esp_err_t on_http(esp_http_client_event_t *ev) {
  dl *d = ev->user_data;
  if (ev->event_id != HTTP_EVENT_ON_DATA || d->too_big) return ESP_OK;
  /* The client reads a redirect's body too, before following it: skip it. */
  int st = esp_http_client_get_status_code(ev->client);
  if (st >= 300 && st < 400) return ESP_OK;
  size_t need = d->len + (size_t)ev->data_len;
  if (need > d->max) { d->too_big = true; return ESP_OK; }
  if (need > d->cap) {
    size_t cap = d->cap ? d->cap : 16384;
    while (cap < need) cap *= 2;
    if (cap > d->max) cap = d->max;
    uint8_t *nb = heap_caps_realloc(d->buf, cap, MALLOC_CAP_SPIRAM);
    if (!nb) { d->too_big = true; return ESP_OK; }
    d->buf = nb;
    d->cap = cap;
  }
  memcpy(d->buf + d->len, ev->data, (size_t)ev->data_len);
  d->len = need;
  return ESP_OK;
}

/* 0, or the HTTP status, or -1 for a network failure. */
static int http_get(const char *url, size_t max, uint8_t **out, size_t *len) {
  dl d = { .max = max };
  esp_http_client_config_t cfg = {
    .url = url,
    .method = HTTP_METHOD_GET,
    .crt_bundle_attach = esp_crt_bundle_attach,
    .timeout_ms = 20000,
    .buffer_size = 4096,
    .event_handler = on_http,
    .user_data = &d,
    .max_redirection_count = 5,
    .user_agent = "N0120-xkcd/1.0",
  };
  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  if (!h) return -1;
  esp_err_t e = esp_http_client_perform(h);
  int status = esp_http_client_get_status_code(h);
  esp_http_client_cleanup(h);
  if (e != ESP_OK) { ps_free(d.buf); return -1; }
  if (status != 200) { ps_free(d.buf); return status ? status : -1; }
  if (d.too_big) { ps_free(d.buf); return 413; }
  *out = d.buf;
  *len = d.len;
  return 0;
}

/* ---- metadata ---- */

static void copy_str(char *dst, size_t cap, const cJSON *o, const char *key) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  snprintf(dst, cap, "%s", cJSON_IsString(v) && v->valuestring ? v->valuestring : "");
}

static int get_int(const cJSON *o, const char *key) {
  const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
  if (cJSON_IsNumber(v)) return v->valueint;
  if (cJSON_IsString(v) && v->valuestring) return atoi(v->valuestring);
  return 0;
}

/* Fetch and parse info.0.json; img gets the image URL. */
static int get_meta(uint32_t num, xkcd_meta *m, char *img, size_t img_cap) {
  char url[64];
  if (num) snprintf(url, sizeof(url), "https://xkcd.com/%lu/info.0.json", (unsigned long)num);
  else snprintf(url, sizeof(url), "https://xkcd.com/info.0.json");
  uint8_t *body = NULL;
  size_t len = 0;
  int st = http_get(url, JSON_MAX, &body, &len);
  if (st == 404) return num == 404 ? fail("There is no comic 404. (That's the joke.)")
                                   : fail("There is no comic %lu.", (unsigned long)num);
  if (st < 0) return fail("Could not reach xkcd.com.");
  if (st) return fail("xkcd.com answered %d.", st);
  cJSON *o = cJSON_ParseWithLength((const char *)body, len);
  ps_free(body);
  if (!o) return fail("xkcd.com sent something unexpected.");
  m->num = (uint32_t)get_int(o, "num");
  m->year = (uint16_t)get_int(o, "year");
  m->month = (uint8_t)get_int(o, "month");
  m->day = (uint8_t)get_int(o, "day");
  copy_str(m->title, sizeof(m->title), o, "safe_title");
  if (!m->title[0]) copy_str(m->title, sizeof(m->title), o, "title");
  copy_str(m->alt, sizeof(m->alt), o, "alt");
  copy_str(img, img_cap, o, "img");
  cJSON_Delete(o);
  if (!m->num) return fail("xkcd.com sent something unexpected.");
  return 0;
}

/* ---- decoding ---- */

/* zlib stream -> sink, through the ROM's tinfl with a 32 KB window. */
static int rom_inflate(const uint8_t *in, size_t in_len, png_sink_fn sink, void *ctx) {
  tinfl_decompressor *inf = heap_caps_malloc(sizeof(*inf), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint8_t *dict = heap_caps_malloc(TINFL_LZ_DICT_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!dict) dict = ps_alloc(TINFL_LZ_DICT_SIZE);
  int rc = -1;
  if (!inf || !dict) goto out;
  tinfl_init(inf);
  size_t in_ofs = 0, dict_ofs = 0;
  for (;;) {
    size_t in_bytes = in_len - in_ofs;
    size_t out_bytes = TINFL_LZ_DICT_SIZE - dict_ofs;
    tinfl_status st = tinfl_decompress(inf, in + in_ofs, &in_bytes, dict, dict + dict_ofs,
                                       &out_bytes, TINFL_FLAG_PARSE_ZLIB_HEADER);
    in_ofs += in_bytes;
    if (out_bytes && sink(ctx, dict + dict_ofs, out_bytes) != 0) break;
    dict_ofs = (dict_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
    if (st == TINFL_STATUS_DONE) { rc = 0; break; }
    if (st != TINFL_STATUS_HAS_MORE_OUTPUT) break;   /* error, or input ran out */
  }
out:
  heap_caps_free(inf);
  heap_caps_free(dict);
  return rc;
}

typedef struct {
  const uint8_t *src;
  size_t len, pos;
  uint8_t *px;               /* w x h x 3, B,G,R */
  unsigned w;
  bool colour;
} jpg_ctx;

static UINT jpg_in(JDEC *jd, BYTE *buf, UINT n) {
  jpg_ctx *c = jd->device;
  if (c->pos + n > c->len) n = (UINT)(c->len - c->pos);
  if (buf) memcpy(buf, c->src + c->pos, n);
  c->pos += n;
  return n;
}

static UINT jpg_out(JDEC *jd, void *bitmap, JRECT *r) {
  jpg_ctx *c = jd->device;
  const uint8_t *in = bitmap;                       /* R,G,B */
  unsigned bw = r->right - r->left + 1u;
  for (unsigned y = r->top; y <= r->bottom; y++)
    for (unsigned x = r->left; x <= r->right; x++) {
      const uint8_t *p = in + ((y - r->top) * bw + (x - r->left)) * 3u;
      uint8_t *q = c->px + ((size_t)y * c->w + x) * 3u;
      q[0] = p[2]; q[1] = p[1]; q[2] = p[0];
      if (p[0] != p[1] || p[1] != p[2]) c->colour = true;
    }
  return 1;
}

static int decode_jpeg(const uint8_t *src, size_t len, size_t max_pixels) {
  static uint8_t pool[4096];
  jpg_ctx c = { .src = src, .len = len };
  JDEC jd;
  if (jd_prepare(&jd, jpg_in, pool, sizeof(pool), &c) != JDR_OK) return fail("Could not read the JPEG.");
  unsigned s = 0;
  while (s < 3 && (size_t)(jd.width >> s) * (jd.height >> s) > max_pixels) s++;
  /* TJpgDec rounds the scaled size up. */
  unsigned w = (jd.width + (1u << s) - 1u) >> s, h = (jd.height + (1u << s) - 1u) >> s;
  c.w = w;
  c.px = ps_alloc((size_t)w * h * 3u);
  if (!c.px) return fail("The picture is too large.");
  if (jd_decomp(&jd, jpg_out, (BYTE)s) != JDR_OK) { ps_free(c.px); return fail("Could not decode the picture."); }
  g_px = c.px; g_w = w; g_h = h; g_bpp = 3;
  if (!c.colour) {
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) g_px[i] = g_px[3 * i];
    g_bpp = 1;
  }
  return 0;
}

/* Decode a PNG or JPEG file into g_px, and free the file. */
static int decode_held(uint8_t *file, size_t len) {
  static const uint8_t k_png[4] = { 0x89, 'P', 'N', 'G' };
  bool png = len > 8 && memcmp(file, k_png, 4) == 0;
  bool jpg = len > 4 && file[0] == 0xFF && file[1] == 0xD8;
  if (!png && !jpg) { ps_free(file); return fail("The picture is not a PNG or JPEG."); }
  size_t room = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  size_t max_pixels = room > PSRAM_SPARE ? (room - PSRAM_SPARE) / 3u : 0;
  if (max_pixels > MAX_PIXELS) max_pixels = MAX_PIXELS;
  if (max_pixels < 64u * 1024u) { ps_free(file); return fail("Not enough memory for the picture."); }

  int rc;
  if (png) {
    png_env env = { rom_inflate, ps_alloc, ps_free, max_pixels };
    png_image im;
    char err[64];
    rc = png_decode(file, len, &env, &im, err, sizeof(err));
    if (rc == 0) { g_px = im.pixels; g_w = im.w; g_h = im.h; g_bpp = im.bpp; }
    else fail("Could not decode the picture: %s.", err);
  } else {
    rc = decode_jpeg(file, len, max_pixels);
  }
  ps_free(file);
  return rc;
}

static void drop_picture(void) {
  ps_free(g_px); g_px = NULL; g_num = 0;
  free(g_out); g_out = NULL; g_out_len = 0;
}

int xkcd_hold_image(uint8_t *file, size_t len, uint16_t *w, uint16_t *h) {
  /* Pictures count down from the top, so a cached view of one is never taken
   * for another's or for a comic's. */
  static uint32_t serial = 0xFFFFFFFFu;
  drop_picture();
  if (decode_held(file, len) != 0) return -1;
  g_num = serial--;
  *w = (uint16_t)g_w;
  *h = (uint16_t)g_h;
  return 0;
}

static bool ends_with(const char *s, const char *tail) {
  size_t a = strlen(s), b = strlen(tail);
  if (a < b) return false;
  for (size_t i = 0; i < b; i++) {
    char c = s[a - b + i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c != tail[i]) return false;
  }
  return true;
}

int xkcd_load(uint32_t num, void (*progress)(const char *line), xkcd_meta *m) {
  memset(m, 0, sizeof(*m));
  char img[160];

  /* The latest number, for "next" and random; refreshed every half hour. */
  int64_t now = esp_timer_get_time();
  if (num == 0 || g_latest == 0 || now - g_latest_at > LATEST_TTL_US) {
    if (progress) progress("Asking xkcd.com...");
    xkcd_meta latest;
    char latest_img[160];
    if (get_meta(0, &latest, latest_img, sizeof(latest_img)) != 0) return -1;
    g_latest = latest.num;
    g_latest_at = now;
    if (num == 0 || num == latest.num) { *m = latest; memcpy(img, latest_img, sizeof(img)); goto have_meta; }
  }
  if (num > g_latest) return fail("The newest comic is %lu.", (unsigned long)g_latest);
  if (progress) progress("Asking xkcd.com...");
  if (get_meta(num, m, img, sizeof(img)) != 0) return -1;
have_meta:
  m->latest = g_latest;

  if (!img[0]) return fail("Comic %lu has no picture.", (unsigned long)m->num);
  bool png = ends_with(img, ".png");
  bool jpg = ends_with(img, ".jpg") || ends_with(img, ".jpeg");
  if (!png && !jpg)
    return fail("Comic %lu is %s, which can't be shown here.", (unsigned long)m->num,
                ends_with(img, ".gif") ? "an animation" : "interactive");

  /* Drop the old comic first: its memory is needed for the new one. */
  drop_picture();

  if (progress) progress("Downloading the comic...");
  uint8_t *file = NULL;
  size_t len = 0;
  int st = http_get(img, IMAGE_MAX, &file, &len);
  if (st == 413) return fail("The comic's file is too large.");
  if (st) return fail("Could not download the comic (%d).", st);

  if (progress) progress("Decoding...");
  if (decode_held(file, len) != 0) return -1;
  g_num = m->num;
  m->w = (uint16_t)g_w;
  m->h = (uint16_t)g_h;
  return 0;
}

/* ---- views ---- */

int xkcd_render(unsigned sx, unsigned sy, unsigned sw, unsigned sh,
                unsigned out_w, unsigned out_h, unsigned quality,
                const uint8_t **jpeg, size_t *len, uint16_t *img_w, uint16_t *img_h) {
  if (!g_px) return fail("No comic loaded.");
  if (out_w == 0 || out_h == 0 || out_w > OUT_MAX_W || out_h > OUT_MAX_H)
    return fail("bad output size");
  if (quality == 0 || quality > 100) quality = VIEW_Q;
  if (sw == 0 || sh == 0) { sx = 0; sy = 0; sw = g_w; sh = g_h; }
  if (sx >= g_w || sy >= g_h) return fail("outside the comic");
  if (sx + sw > g_w) sw = g_w - sx;
  if (sy + sh > g_h) sh = g_h - sy;
  *img_w = (uint16_t)g_w;
  *img_h = (uint16_t)g_h;

  uint32_t key[8] = { g_num, sx, sy, sw, sh, out_w, out_h, quality };
  if (g_out && memcmp(key, g_out_key, sizeof(key)) == 0) {
    *jpeg = g_out; *len = g_out_len;
    return 0;
  }
  free(g_out); g_out = NULL; g_out_len = 0;

  size_t n = (size_t)out_w * out_h * g_bpp;
  uint8_t *out = ps_alloc(n);
  if (!out) return fail("out of PSRAM");
  /* Area average (or repeat, when enlarging). */
  for (unsigned oy = 0; oy < out_h; oy++) {
    unsigned y0 = sy + oy * sh / out_h, y1 = sy + (oy + 1) * sh / out_h;
    if (y1 <= y0) y1 = y0 + 1;
    for (unsigned ox = 0; ox < out_w; ox++) {
      unsigned x0 = sx + ox * sw / out_w, x1 = sx + (ox + 1) * sw / out_w;
      if (x1 <= x0) x1 = x0 + 1;
      unsigned acc[3] = { 0, 0, 0 }, cnt = 0;
      for (unsigned y = y0; y < y1; y++) {
        const uint8_t *p = g_px + ((size_t)y * g_w + x0) * g_bpp;
        for (unsigned x = x0; x < x1; x++, p += g_bpp) {
          for (unsigned c = 0; c < g_bpp; c++) acc[c] += p[c];
          cnt++;
        }
      }
      uint8_t *q = out + ((size_t)oy * out_w + ox) * g_bpp;
      for (unsigned c = 0; c < g_bpp; c++) q[c] = (uint8_t)((acc[c] + cnt / 2) / cnt);
    }
  }
  bool ok = fmt2jpg(out, n, (uint16_t)out_w, (uint16_t)out_h,
                    g_bpp == 1 ? PIXFORMAT_GRAYSCALE : PIXFORMAT_RGB888,
                    (uint8_t)quality, &g_out, &g_out_len);
  ps_free(out);
  if (!ok || !g_out) { g_out = NULL; return fail("JPEG encode failed"); }
  memcpy(g_out_key, key, sizeof(key));
  *jpeg = g_out;
  *len = g_out_len;
  return 0;
}
