/* png_decode.c — see png_decode.h. */
#include "png_decode.h"

#include <stdio.h>
#include <string.h>

static uint32_t be32(const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

typedef struct {
  const png_env *env;
  /* header */
  unsigned w, h, depth, ctype, channels;
  size_t stride;               /* bytes of one row, without the filter byte */
  unsigned fbpp;               /* bytes per pixel for filtering, >= 1 */
  uint8_t pal[256][4];         /* R,G,B,A */
  unsigned npal;
  bool has_key;
  uint16_t key[3];             /* transparent colour (types 0 and 2) */
  /* rows */
  uint8_t *cur, *prev;         /* stride + 1 bytes each */
  size_t fill;
  unsigned y;
  /* output */
  unsigned s, ow, oh;          /* shrink factor and output size */
  uint32_t *sum;               /* ow * 3 sums for the output row being built */
  uint8_t *out;                /* ow * oh * 3, B,G,R */
  bool colour;                 /* some pixel is not grey */
  char *err;
  size_t errlen;
} dec;

static int fail(dec *d, const char *msg) {
  snprintf(d->err, d->errlen, "%s", msg);
  return -1;
}

static uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
  int p = (int)a + b - c;
  int pa = p > a ? p - a : a - p;
  int pb = p > b ? p - b : b - p;
  int pc = p > c ? p - c : c - p;
  if (pa <= pb && pa <= pc) return a;
  return pb <= pc ? b : c;
}

static int unfilter(dec *d) {
  uint8_t *r = d->cur + 1, *p = d->prev + 1;
  size_t n = d->stride, bpp = d->fbpp;
  switch (d->cur[0]) {
    case 0: break;
    case 1: for (size_t i = bpp; i < n; i++) r[i] = (uint8_t)(r[i] + r[i - bpp]); break;
    case 2: for (size_t i = 0; i < n; i++) r[i] = (uint8_t)(r[i] + p[i]); break;
    case 3:
      for (size_t i = 0; i < n; i++)
        r[i] = (uint8_t)(r[i] + (((i >= bpp ? r[i - bpp] : 0) + p[i]) >> 1));
      break;
    case 4:
      for (size_t i = 0; i < n; i++)
        r[i] = (uint8_t)(r[i] + paeth(i >= bpp ? r[i - bpp] : 0, p[i], i >= bpp ? p[i - bpp] : 0));
      break;
    default: return -1;
  }
  return 0;
}

/* Sample c of pixel x in the current (unfiltered) row, at the PNG's own
 * depth (0..2^depth-1). */
static unsigned sample(const dec *d, unsigned x, unsigned c) {
  const uint8_t *r = d->cur + 1;
  switch (d->depth) {
    case 16: return (unsigned)r[(x * d->channels + c) * 2] << 8 | r[(x * d->channels + c) * 2 + 1];
    case 8:  return r[x * d->channels + c];
    default: {
      unsigned bit = x * d->depth;   /* only types 0 and 3, one channel */
      return (r[bit >> 3] >> (8 - d->depth - (bit & 7))) & ((1u << d->depth) - 1u);
    }
  }
}

static uint8_t to8(const dec *d, unsigned v) {
  switch (d->depth) {
    case 16: return (uint8_t)(v >> 8);
    case 8:  return (uint8_t)v;
    default: return (uint8_t)(v * 255u / ((1u << d->depth) - 1u));
  }
}

static uint8_t over_white(uint8_t c, uint8_t a) {
  return (uint8_t)(((unsigned)c * a + 255u * (255u - a) + 127u) / 255u);
}

static void pixel(const dec *d, unsigned x, uint8_t rgb[3]) {
  unsigned a = 255;
  switch (d->ctype) {
    case 0: {
      unsigned v = sample(d, x, 0);
      rgb[0] = rgb[1] = rgb[2] = to8(d, v);
      if (d->has_key && v == d->key[0]) a = 0;
      break;
    }
    case 2: {
      unsigned r = sample(d, x, 0), g = sample(d, x, 1), b = sample(d, x, 2);
      rgb[0] = to8(d, r); rgb[1] = to8(d, g); rgb[2] = to8(d, b);
      if (d->has_key && r == d->key[0] && g == d->key[1] && b == d->key[2]) a = 0;
      break;
    }
    case 3: {
      unsigned i = sample(d, x, 0);
      if (i >= d->npal) i = 0;
      rgb[0] = d->pal[i][0]; rgb[1] = d->pal[i][1]; rgb[2] = d->pal[i][2];
      a = d->pal[i][3];
      break;
    }
    case 4:
      rgb[0] = rgb[1] = rgb[2] = to8(d, sample(d, x, 0));
      a = to8(d, sample(d, x, 1));
      break;
    default: /* 6 */
      rgb[0] = to8(d, sample(d, x, 0)); rgb[1] = to8(d, sample(d, x, 1));
      rgb[2] = to8(d, sample(d, x, 2));
      a = to8(d, sample(d, x, 3));
      break;
  }
  if (a != 255) {
    rgb[0] = over_white(rgb[0], (uint8_t)a);
    rgb[1] = over_white(rgb[1], (uint8_t)a);
    rgb[2] = over_white(rgb[2], (uint8_t)a);
  }
}

static void emit_row(dec *d) {
  unsigned s = d->s;
  for (unsigned x = 0; x < d->w; x++) {
    uint8_t rgb[3];
    pixel(d, x, rgb);
    if (rgb[0] != rgb[1] || rgb[1] != rgb[2]) d->colour = true;
    uint32_t *q = d->sum + (x / s) * 3u;
    q[0] += rgb[2]; q[1] += rgb[1]; q[2] += rgb[0];   /* B,G,R */
  }
  unsigned oy = d->y / s;
  if ((d->y + 1) % s == 0 || d->y + 1 == d->h) {
    unsigned rows = d->y - oy * s + 1;
    uint8_t *o = d->out + (size_t)oy * d->ow * 3u;
    for (unsigned ox = 0; ox < d->ow; ox++) {
      unsigned cols = d->w - ox * s < s ? d->w - ox * s : s;
      unsigned n = rows * cols;
      for (unsigned c = 0; c < 3; c++) {
        o[ox * 3u + c] = (uint8_t)((d->sum[ox * 3u + c] + n / 2) / n);
        d->sum[ox * 3u + c] = 0;
      }
    }
  }
}

static int sink(void *ctx, const uint8_t *data, size_t n) {
  dec *d = ctx;
  while (n) {
    if (d->y >= d->h) return 0;               /* trailing bytes: ignore */
    size_t k = d->stride + 1 - d->fill;
    if (k > n) k = n;
    memcpy(d->cur + d->fill, data, k);
    d->fill += k; data += k; n -= k;
    if (d->fill == d->stride + 1) {
      if (unfilter(d) != 0) return fail(d, "bad PNG filter");
      emit_row(d);
      uint8_t *t = d->prev; d->prev = d->cur; d->cur = t;
      d->fill = 0;
      d->y++;
    }
  }
  return 0;
}

int png_decode(uint8_t *png, size_t len, const png_env *env, png_image *out,
               char *err, size_t errlen) {
  static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
  static dec d;
  memset(&d, 0, sizeof(d));
  d.env = env; d.err = err; d.errlen = errlen;
  if (errlen) err[0] = 0;
  memset(out, 0, sizeof(*out));
  if (len < 8 + 25 || memcmp(png, sig, 8) != 0) return fail(&d, "not a PNG");

  /* Pass 1: header, palette, transparency, and the total IDAT size. */
  size_t idat_total = 0;
  bool have_hdr = false;
  for (size_t p = 8; p + 12 <= len;) {
    uint32_t n = be32(png + p);
    const uint8_t *type = png + p + 4, *data = png + p + 8;
    if (n > len - p - 12) return fail(&d, "PNG cut short");
    if (!memcmp(type, "IHDR", 4) && n >= 13) {
      d.w = be32(data); d.h = be32(data + 4);
      d.depth = data[8]; d.ctype = data[9];
      if (data[12] != 0) return fail(&d, "interlaced PNG not supported");
      have_hdr = true;
    } else if (!memcmp(type, "PLTE", 4)) {
      d.npal = n / 3 > 256 ? 256 : n / 3;
      for (unsigned i = 0; i < d.npal; i++) {
        d.pal[i][0] = data[3 * i]; d.pal[i][1] = data[3 * i + 1];
        d.pal[i][2] = data[3 * i + 2]; d.pal[i][3] = 255;
      }
    } else if (!memcmp(type, "tRNS", 4)) {
      if (d.ctype == 3) {
        for (unsigned i = 0; i < n && i < 256; i++) d.pal[i][3] = data[i];
      } else if (d.ctype == 0 && n >= 2) {
        d.has_key = true; d.key[0] = (uint16_t)(data[0] << 8 | data[1]);
      } else if (d.ctype == 2 && n >= 6) {
        d.has_key = true;
        for (int c = 0; c < 3; c++) d.key[c] = (uint16_t)(data[2 * c] << 8 | data[2 * c + 1]);
      }
    } else if (!memcmp(type, "IDAT", 4)) {
      idat_total += n;
    } else if (!memcmp(type, "IEND", 4)) {
      break;
    }
    p += 12u + n;
  }
  if (!have_hdr || d.w == 0 || d.h == 0 || d.w > 30000 || d.h > 30000)
    return fail(&d, "bad PNG header");
  switch (d.ctype) {
    case 0: d.channels = 1; break;
    case 2: d.channels = 3; break;
    case 3: d.channels = 1; break;
    case 4: d.channels = 2; break;
    case 6: d.channels = 4; break;
    default: return fail(&d, "bad PNG colour type");
  }
  bool depth_ok = d.depth == 8 || d.depth == 16 ||
                  ((d.ctype == 0 || d.ctype == 3) && (d.depth == 1 || d.depth == 2 || d.depth == 4));
  if (!depth_ok || (d.ctype == 3 && d.depth == 16)) return fail(&d, "bad PNG bit depth");
  if (d.ctype == 3 && d.npal == 0) return fail(&d, "PNG has no palette");
  if (idat_total == 0) return fail(&d, "PNG has no image data");

  d.stride = ((size_t)d.w * d.channels * d.depth + 7u) / 8u;
  d.fbpp = (d.channels * d.depth + 7u) / 8u;
  d.s = 1;
  while ((size_t)((d.w + d.s - 1) / d.s) * ((d.h + d.s - 1) / d.s) > env->max_pixels) d.s++;
  d.ow = (d.w + d.s - 1) / d.s;
  d.oh = (d.h + d.s - 1) / d.s;

  d.cur = env->alloc(d.stride + 1);
  d.prev = env->alloc(d.stride + 1);
  d.sum = env->alloc((size_t)d.ow * 3u * sizeof(uint32_t));
  d.out = env->alloc((size_t)d.ow * d.oh * 3u);
  int rc = -1;
  if (!d.cur || !d.prev || !d.sum || !d.out) { fail(&d, "out of memory"); goto done; }
  memset(d.prev, 0, d.stride + 1);
  memset(d.sum, 0, (size_t)d.ow * 3u * sizeof(uint32_t));
  /* Pass 2: move the IDAT payloads together at the start of the buffer, one
   * zlib stream. The write position never passes the read position, and each
   * chunk's header is read before anything is written over it. */
  uint8_t *z = png;
  size_t zl = 0;
  for (size_t p = 8; p + 12 <= len;) {
    uint32_t n = be32(png + p);
    bool idat = !memcmp(png + p + 4, "IDAT", 4);
    bool iend = !memcmp(png + p + 4, "IEND", 4);
    if (idat) { memmove(z + zl, png + p + 8, n); zl += n; }
    if (iend) break;
    p += 12u + n;
  }

  /* Inflate straight into the row assembler. */
  if (env->inflate(z, zl, sink, &d) != 0) {
    if (!err[0]) fail(&d, "PNG data corrupt");
    goto done;
  }
  if (d.y < d.h) { fail(&d, "PNG data cut short"); goto done; }

  out->w = d.ow; out->h = d.oh;
  out->src_w = d.w; out->src_h = d.h;
  if (!d.colour) {                            /* all grey: 1 byte a pixel */
    size_t n = (size_t)d.ow * d.oh;
    for (size_t i = 0; i < n; i++) d.out[i] = d.out[3 * i];
    out->bpp = 1;
  } else {
    out->bpp = 3;
  }
  out->pixels = d.out;
  d.out = NULL;
  rc = 0;
done:
  env->dealloc(d.cur); env->dealloc(d.prev);
  env->dealloc(d.sum); env->dealloc(d.out);
  return rc;
}
