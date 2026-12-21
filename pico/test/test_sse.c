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

  /* N. Online CAS: a stream with the code execution tool's blocks. Only the
   * text deltas are shown; Claude's code, the tool result (longer than the
   * line buffer, and quoting "type":"error" in its output) and thinking are
   * skipped without being taken for an error. */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    static char s[8192];
    static char longout[3000];
    size_t k = 0;
    for (; k < 2000; k++) longout[k] = (char)('a' + k % 26);
    longout[k] = 0;
    snprintf(s, sizeof(s),
      "event: message_start\n"
      "data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\",\"type\":\"message\",\"role\":\"assistant\",\"content\":[]}}\n\n"
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"\"}}\n\n"
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"server_tool_use\",\"id\":\"srvtoolu_1\",\"name\":\"bash_code_execution\",\"input\":{}}}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"command\\\": \\\"python3 -c 'import sympy as s; print(s.solve(\\\\\\\"x**2-4\\\\\\\"))'\\\"}\"}}\n\n"
      "event: content_block_stop\n"
      "data: {\"type\":\"content_block_stop\",\"index\":1}\n\n"
      "event: content_block_start\n"
      "data: {\"type\":\"content_block_start\",\"index\":2,\"content_block\":{\"type\":\"bash_code_execution_tool_result\",\"tool_use_id\":\"srvtoolu_1\",\"content\":{\"type\":\"bash_code_execution_result\",\"stdout\":\"[-2, 2] {\\\"type\\\":\\\"error\\\"} %s\\n\",\"stderr\":\"\",\"return_code\":0}}}\n\n"
      "event: content_block_stop\n"
      "data: {\"type\":\"content_block_stop\",\"index\":2}\n\n"
      "event: content_block_delta\n"
      "data: {\"type\":\"content_block_delta\",\"index\":3,\"delta\":{\"type\":\"text_delta\",\"text\":\"x = -2 or x = 2\"}}\n\n"
      "event: message_delta\n"
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\n"
      "event: message_stop\n"
      "data: {\"type\":\"message_stop\"}\n\n", longout);
    /* Feed in awkward fragments. */
    size_t len = strlen(s);
    for (size_t i = 0; i < len; i += 37) {
      size_t n = len - i < 37 ? len - i : 37;
      claude_stream_parser_feed(&p, (const uint8_t *)s + i, n);
    }
    if (strcmp(g_out, "x = -2 or x = 2") != 0 || !p.stopped || p.saw_error ||
        p.paused || p.truncated) {
      printf("FAIL code execution stream: got <%s> stopped=%d error=%d\n", g_out,
             p.stopped, p.saw_error);
      failures++;
    } else printf("ok code execution stream\n");

    claude_stream_parser_init(&p, 0, collect, NULL);
    const char *paused =
      "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"pause_turn\"}}\n\n"
      "data: {\"type\":\"message_stop\"}\n\n";
    claude_stream_parser_feed(&p, (const uint8_t *)paused, strlen(paused));
    if (!p.paused || !p.stopped) {
      printf("FAIL pause_turn not seen\n");
      failures++;
    } else printf("ok pause_turn\n");
  }

  /* Blanks between tokens change nothing, and those inside text stay. */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    const char *sp =
      "data: {\"type\": \"content_block_delta\", \"delta\": {\"type\": \"text_delta\", \"text\": \"a, b: \\\"c  d\\\" \"}}\n\n"
      "data: {\"type\": \"message_delta\", \"delta\": {\"stop_reason\": \"max_tokens\"}}\n\n"
      "data: {\"type\": \"message_stop\"}\n\n";
    claude_stream_parser_feed(&p, (const uint8_t *)sp, strlen(sp));
    if (strcmp(g_out, "a, b: \"c  d\" ") != 0 || !p.stopped || !p.truncated) {
      printf("FAIL spaced json: got <%s>\n", g_out); failures++;
    } else printf("ok spaced json\n");
  }

  /* One delta much longer than the decode buffer arrives whole. */
  {
    reset();
    claude_stream_parser p;
    claude_stream_parser_init(&p, 0, collect, NULL);
    static char line[8000], want[4000];
    size_t k = (size_t)sprintf(line, "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"");
    size_t w = 0;
    for (int i = 0; i < 300; i++) {
      k += (size_t)sprintf(line + k, "%03d\\u221a\\n", i);
      w += (size_t)sprintf(want + w, "%03d\xE2\x88\x9A\n", i);
    }
    strcpy(line + k, "\"}}\n\n");
    claude_stream_parser_feed(&p, (const uint8_t *)line, strlen(line));
    if (strcmp(g_out, want) != 0) { printf("FAIL long delta: %u of %u bytes\n", (unsigned)g_out_len, (unsigned)w); failures++; }
    else printf("ok long delta\n");
  }

  printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
  return failures ? 1 : 0;
}
