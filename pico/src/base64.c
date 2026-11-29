/* base64.c — see base64.h. */
#include "base64.h"

static const char B64[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void enc3(const uint8_t a, const uint8_t b, const uint8_t c, char *o) {
  uint32_t v = ((uint32_t)a << 16) | ((uint32_t)b << 8) | c;
  o[0] = B64[(v >> 18) & 63u];
  o[1] = B64[(v >> 12) & 63u];
  o[2] = B64[(v >> 6) & 63u];
  o[3] = B64[v & 63u];
}

void b64_init(b64_stream *s) { s->ncarry = 0; }

size_t b64_update(b64_stream *s, const uint8_t *in, size_t n, char *out) {
  size_t o = 0, i = 0;

  /* Complete a group started by the previous call. */
  while (s->ncarry && s->ncarry < 3 && i < n) {
    if (s->ncarry == 1) {
      s->carry[1] = in[i++];
      s->ncarry = 2;
    } else {
      enc3(s->carry[0], s->carry[1], in[i++], out + o);
      o += 4;
      s->ncarry = 0;
    }
  }

  for (; i + 3 <= n; i += 3, o += 4) enc3(in[i], in[i + 1], in[i + 2], out + o);

  while (i < n) s->carry[s->ncarry++] = in[i++];   /* 0..2 left over */
  return o;
}

size_t b64_final(b64_stream *s, char *out) {
  if (s->ncarry == 0) return 0;
  uint8_t b = s->ncarry == 2 ? s->carry[1] : 0;
  enc3(s->carry[0], b, 0, out);
  out[3] = '=';
  if (s->ncarry == 1) out[2] = '=';
  s->ncarry = 0;
  return 4;
}
