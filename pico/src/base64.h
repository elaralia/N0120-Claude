/* base64.h — Streaming base64 encoder (RFC 4648, standard alphabet, '=' pad).
 *
 * Pure C, no SDK dependency (host-tested in test/test_base64.c). Feed input in
 * arbitrary-sized pieces; up to two leftover bytes are carried between calls so
 * the concatenated output is identical to encoding the whole input at once.
 */
#ifndef PICO_BASE64_H
#define PICO_BASE64_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint8_t carry[2];
  uint8_t ncarry;     /* 0..2 bytes waiting for a full 3-byte group */
} b64_stream;

/* Exact encoded length of n input bytes, padding included. */
static inline size_t b64_encoded_len(size_t n) { return 4u * ((n + 2u) / 3u); }

/* Worst-case output of one b64_update() call for n input bytes. */
static inline size_t b64_update_max(size_t n) { return 4u * ((n + 2u) / 3u); }

void   b64_init(b64_stream *s);

/* Encode `n` bytes; writes only whole 4-char groups to `out` (which must hold
 * b64_update_max(n) bytes) and returns the number of chars written. */
size_t b64_update(b64_stream *s, const uint8_t *in, size_t n, char *out);

/* Flush the 0..2 carried bytes as a final padded group (0 or 4 chars). */
size_t b64_final(b64_stream *s, char *out);

#endif /* PICO_BASE64_H */
