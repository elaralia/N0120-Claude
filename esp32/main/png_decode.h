/* png_decode.h — a small PNG decoder for the xkcd viewer (xkcd.c).
 *
 * Decodes a whole PNG held in memory into 8-bit pixels, shrunk by a whole
 * factor (area average) when it has more than `max_pixels`. Transparency is
 * flattened onto white. The result is greyscale (1 byte a pixel) when every
 * pixel is grey, else B,G,R (3 bytes a pixel, the order fmt2jpg wants).
 *
 * Handles every colour type and bit depth; not interlaced (Adam7) images.
 * Inflate is supplied by the caller (the ROM's tinfl on the Stamp, zlib in
 * the host test), so this file is plain C. */
#ifndef PNG_DECODE_H
#define PNG_DECODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Inflate the zlib stream `in`, handing the output to `sink` in pieces.
 * Return 0, or non-zero on a corrupt stream or when sink returned non-zero. */
typedef int (*png_sink_fn)(void *ctx, const uint8_t *data, size_t n);
typedef int (*png_inflate_fn)(const uint8_t *in, size_t in_len, png_sink_fn sink, void *ctx);

typedef struct {
  uint8_t *pixels;        /* w*h*bpp bytes, from alloc(); free with dealloc() */
  unsigned w, h;          /* after shrinking */
  unsigned src_w, src_h;  /* the PNG's own size */
  unsigned bpp;           /* 1 = grey, 3 = B,G,R */
} png_image;

typedef struct {
  png_inflate_fn inflate;
  void *(*alloc)(size_t);        /* big buffers (PSRAM on the Stamp) */
  void (*dealloc)(void *);
  size_t max_pixels;             /* shrink until w*h <= this */
} png_env;

/* 0 on success, else -1 with a short reason in err. The image data chunks
 * are gathered in place, so `png` is overwritten (it is never larger). */
int png_decode(uint8_t *png, size_t len, const png_env *env, png_image *out,
               char *err, size_t errlen);

#endif /* PNG_DECODE_H */
