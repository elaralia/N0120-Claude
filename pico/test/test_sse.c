/* Host unit test for pico/src/sse_parse.c — no SDK needed. */
#include "sse_parse.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

static char g_out[8192];
static size_t g_out_len;
static void collect(const char *t, size_t n, void *u) {
  (void)u;
  memcpy(g_out + g_out_len, t, n);
  g_out_len += n;
  g_out[g_out_len] = 0;
}

static void reset(void) { g_out_len = 0; g_out[0] = 0; }

/* Build a chunked body from a plain string (one chunk). */
static size_t make_chunk(const char *body, char *out) {
  size_t bl = strlen(body);
  int n = sprintf(out, "%zx\r\n", bl);
  memcpy(out + n, body, bl);
  n += (int)bl;
  n += sprintf(out + n, "\r\n0\r\n\r\n");
  return (size_t)n;
}

int main(void) {
  int failures = 0;

  /* 1. direct json decode with escapes + \u + surrogate pair */
  {
    const char *j = "{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\","
                    "\"text\":\"a\\nb\\t\\\"c\\\\d \\u0041 \\uD83D\\uDE00\"}}";
    char out[256];
    size_t m = json_find_and_decode_text(j, strlen(j), out, sizeof(out));
    const char *want = "a\nb\t\"c\\d A \xF0\x9F\x98\x80"; /* U+1F600 emoji */
    if (m == (size_t)-1 || strcmp(out, want) != 0) {
      printf("FAIL decode: got <%s>\n", out); failures++;
    } else printf("ok decode escapes+surrogate\n");
  }

  /* 2. streamed, non-chunked SSE with two text deltas and message_stop */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    const char *s =
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"Hello\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\", world\"}}\n\n"
      "event: message_stop\n"
      "data: {\"type\":\"message_stop\"}\n\n";
    claude_stream_parser_feed(&p, (const uint8_t*)s, strlen(s));
    if (strcmp(g_out, "Hello, world") != 0 || !p.stopped) {
      printf("FAIL stream: got <%s> stopped=%d\n", g_out, p.stopped); failures++;
    } else printf("ok non-chunked stream + stop\n");
  }

  /* 3. chunked body, fed one byte at a time (fragmentation stress) */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 1, collect, NULL);
    const char *body =
      "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"chunk-\"}}\r\n\r\n"
      "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"ed!\"}}\r\n\r\n"
      "data: {\"type\":\"message_stop\"}\r\n\r\n";
    static char enc[4096];
    size_t el = make_chunk(body, enc);
    for (size_t i = 0; i < el; i++)
      claude_stream_parser_feed(&p, (const uint8_t*)&enc[i], 1);
    if (strcmp(g_out, "chunk-ed!") != 0 || !p.stopped) {
      printf("FAIL chunked: got <%s> stopped=%d\n", g_out, p.stopped); failures++;
    } else printf("ok chunked byte-at-a-time + stop\n");
  }

  /* 4. error event detected, no text emitted */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    const char *s = "data: {\"type\":\"error\",\"error\":{\"message\":\"overloaded\"}}\n\n";
    claude_stream_parser_feed(&p, (const uint8_t*)s, strlen(s));
    if (!p.saw_error || g_out_len != 0) {
      printf("FAIL error: saw_error=%d out=<%s>\n", p.saw_error, g_out); failures++;
    } else printf("ok error event\n");
  }

  /* 5. input_json_delta must NOT be treated as text */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    const char *s = "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"a\\\":1}\"}}\n\n";
    claude_stream_parser_feed(&p, (const uint8_t*)s, strlen(s));
    if (g_out_len != 0) { printf("FAIL input_json leaked: <%s>\n", g_out); failures++; }
    else printf("ok input_json_delta ignored\n");
  }

  printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
  return failures ? 1 : 0;
}
