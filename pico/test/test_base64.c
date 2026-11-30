/* Host unit test for pico/src/base64.c — no SDK needed.
 *   cc -std=c11 -Wall -Wextra -Isrc test/test_base64.c src/base64.c -o /tmp/test_base64 && /tmp/test_base64
 */
#include "base64.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;

static void encode_whole(const uint8_t *in, size_t n, char *out) {
  b64_stream s; b64_init(&s);
  size_t o = b64_update(&s, in, n, out);
  o += b64_final(&s, out + o);
  out[o] = 0;
}

/* Encode feeding pieces of `piece` bytes (cycling through sizes if piece==0). */
static void encode_chunked(const uint8_t *in, size_t n, size_t piece, char *out) {
  b64_stream s; b64_init(&s);
  size_t o = 0, i = 0, k = 1;
  while (i < n) {
    size_t take = piece ? piece : k;
    if (take > n - i) take = n - i;
    o += b64_update(&s, in + i, take, out + o);
    i += take;
    k = k % 7 + 1;           /* 1,2,...,7,1,... exercises every carry state */
  }
  o += b64_final(&s, out + o);
  out[o] = 0;
}

static void check(const char *name, const char *got, const char *want) {
  if (strcmp(got, want) != 0) { printf("FAIL %s: got <%s> want <%s>\n", name, got, want); failures++; }
  else printf("ok %s\n", name);
}

int main(void) {
  /* RFC 4648 section 10 vectors: covers 0, 1 and 2 byte tails. */
  static const char *vin[]  = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
  static const char *vout[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
  char out[64];
  for (int i = 0; i < 7; i++) {
    encode_whole((const uint8_t *)vin[i], strlen(vin[i]), out);
    char name[32]; snprintf(name, sizeof(name), "rfc4648 \"%s\"", vin[i]);
    check(name, out, vout[i]);
    if (strlen(out) != b64_encoded_len(strlen(vin[i]))) { printf("FAIL len %s\n", vin[i]); failures++; }
  }

  /* High bits / '+' and '/' alphabet characters. */
  { const uint8_t b[] = { 0xFB, 0xFF, 0xBF, 0x00, 0x10 };
    encode_whole(b, sizeof(b), out); check("binary +/ alphabet", out, "+/+/ABA="); }

  /* Chunked == whole, over many sizes and piece patterns. */
  {
    enum { N = 5000 };
    static uint8_t data[N];
    static char whole[8000], parts[8000];
    srand(1234);
    for (int i = 0; i < N; i++) data[i] = (uint8_t)rand();
    int bad = 0;
    for (size_t n = 0; n <= 40 && !bad; n++)
      for (size_t piece = 0; piece <= 5 && !bad; piece++) {
        encode_whole(data, n, whole); encode_chunked(data, n, piece, parts);
        if (strcmp(whole, parts) != 0) { printf("FAIL chunked n=%zu piece=%zu\n", n, piece); bad = 1; }
      }
    encode_whole(data, N, whole);
    encode_chunked(data, N, 0, parts);
    if (strcmp(whole, parts) != 0) bad = 1;
    encode_chunked(data, N, 768, parts);
    if (strcmp(whole, parts) != 0) bad = 1;
    if (strlen(whole) != b64_encoded_len(N)) bad = 1;
    if (bad) { printf("FAIL chunked == whole\n"); failures++; }
    else printf("ok chunked == whole (n 0..40 x pieces, 5000B x varied)\n");
  }

  printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
  return failures ? 1 : 0;
}
