/* Host unit test for pico/src/claude_body.c — no SDK needed.
 *   cc -std=c11 -Wall -Wextra -Isrc test/test_body.c src/claude_body.c src/base64.c -o /tmp/test_body && /tmp/test_body
 *
 * Streams bodies into a memory sink and checks that:
 *   - the byte count equals claude_body_length() (i.e. Content-Length is exact),
 *   - every write is 1..CLAUDE_BODY_CHUNK bytes,
 *   - the result is well-formed JSON with the expected structure,
 *   - the base64 "data" decodes back to the original image bytes,
 *   - prompt escaping round-trips, and a writer error aborts the stream.
 */
#include "claude_body.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static int failures = 0;
#define FAIL(...) do { printf("FAIL " __VA_ARGS__); printf("\n"); failures++; } while (0)

/* ---- memory sink ---- */
static char   g_sink[400000];
static size_t g_sink_len, g_writes, g_bad_write, g_fail_after;
static int sink(void *ctx, const uint8_t *d, size_t n) {
  (void)ctx;
  if (n == 0 || n > CLAUDE_BODY_CHUNK) g_bad_write = 1;
  if (g_fail_after && g_writes >= g_fail_after) return 42;
  memcpy(g_sink + g_sink_len, d, n);
  g_sink_len += n; g_writes++;
  return 0;
}
static void sink_reset(void) { g_sink_len = g_writes = g_bad_write = g_fail_after = 0; }

/* ---- minimal strict JSON validator (enough for this body) ---- */
static const char *J;
static void ws(void) { while (*J == ' ' || *J == '\n' || *J == '\r' || *J == '\t') J++; }
static int value(void);
static int string(void) {
  if (*J++ != '"') return 0;
  while (*J && *J != '"') {
    if ((unsigned char)*J < 0x20) return 0;
    if (*J == '\\') {
      J++;
      if (strchr("\"\\/bfnrt", *J)) J++;
      else if (*J == 'u') { J++; for (int i = 0; i < 4; i++, J++) if (!isxdigit((unsigned char)*J)) return 0; }
      else return 0;
    } else J++;
  }
  return *J++ == '"';
}
static int value(void) {
  ws();
  if (*J == '"') return string();
  if (*J == '{') {
    J++; ws(); if (*J == '}') { J++; return 1; }
    for (;;) {
      ws(); if (!string()) return 0;
      ws(); if (*J++ != ':') return 0;
      if (!value()) return 0;
      ws(); if (*J == ',') { J++; continue; }
      return *J++ == '}';
    }
  }
  if (*J == '[') {
    J++; ws(); if (*J == ']') { J++; return 1; }
    for (;;) { if (!value()) return 0; ws(); if (*J == ',') { J++; continue; } return *J++ == ']'; }
  }
  if (!strncmp(J, "true", 4)) { J += 4; return 1; }
  if (!strncmp(J, "false", 5)) { J += 5; return 1; }
  if (isdigit((unsigned char)*J) || *J == '-') { J++; while (isdigit((unsigned char)*J)) J++; return 1; }
  return 0;
}
static int json_valid(const char *s) { J = s; if (!value()) return 0; ws(); return *J == 0; }

/* ---- base64 decode (test-side reference) ---- */
static int b64v(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  return c == '+' ? 62 : c == '/' ? 63 : -1;
}
static size_t b64_decode(const char *s, size_t n, uint8_t *out) {
  size_t o = 0;
  for (size_t i = 0; i + 4 <= n; i += 4) {
    int a = b64v(s[i]), b = b64v(s[i+1]), c = s[i+2] == '=' ? 0 : b64v(s[i+2]), d = s[i+3] == '=' ? 0 : b64v(s[i+3]);
    uint32_t v = (uint32_t)a << 18 | (uint32_t)b << 12 | (uint32_t)c << 6 | (uint32_t)d;
    out[o++] = (uint8_t)(v >> 16);
    if (s[i+2] != '=') out[o++] = (uint8_t)(v >> 8);
    if (s[i+3] != '=') out[o++] = (uint8_t)v;
  }
  return o;
}

static void run_case(const char *name, const char *model, uint16_t mt, uint8_t stream,
                     const char *prompt, size_t img_len) {
  static uint8_t img[200000], back[200000];
  for (size_t i = 0; i < img_len; i++) img[i] = (uint8_t)(i * 131u + 7u);
  claude_body_params p = { model, mt, stream, prompt, strlen(prompt), img, img_len, "image/jpeg", NULL };

  sink_reset();
  size_t want = claude_body_length(&p);
  int rc = claude_body_stream(&p, sink, NULL);
  g_sink[g_sink_len] = 0;
  int ok = 1;
  if (rc != 0) { FAIL("%s: rc=%d", name, rc); ok = 0; }
  if (g_sink_len != want) { FAIL("%s: streamed %zu bytes, Content-Length %zu", name, g_sink_len, want); ok = 0; }
  if (g_bad_write) { FAIL("%s: a write was 0 or > CLAUDE_BODY_CHUNK bytes", name); ok = 0; }
  if (!json_valid(g_sink)) { FAIL("%s: invalid JSON: %.200s", name, g_sink); ok = 0; }

  const char *d = strstr(g_sink, "\"data\":\"");
  if (!d) { FAIL("%s: no data field", name); return; }
  d += 8;
  const char *e = strchr(d, '"');
  size_t bl = b64_decode(d, (size_t)(e - d), back);
  if (bl != img_len || memcmp(back, img, img_len) != 0) { FAIL("%s: image did not round-trip", name); ok = 0; }
  if (!strstr(g_sink, "\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/jpeg\"")) {
    FAIL("%s: image block shape", name); ok = 0; }
  if (ok) printf("ok %s (%zu bytes, %zu writes)\n", name, g_sink_len, g_writes);
}

int main(void) {
  /* 1. exact bytes for a tiny case */
  {
    const uint8_t img[] = { 0xFF, 0xD8, 0xFF, 0xD9 };
    claude_body_params p = { "claude-opus-5-5", 1024, 1, "Hi \"x\"\n", 7, img, 4, "image/jpeg", NULL };
    sink_reset();
    claude_body_stream(&p, sink, NULL);
    g_sink[g_sink_len] = 0;
    const char *want =
      "{\"model\":\"claude-opus-5-5\",\"max_tokens\":1024,\"stream\":true,"
      "\"messages\":[{\"role\":\"user\",\"content\":["
      "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/jpeg\",\"data\":\"/9j/2Q==\"}},"
      "{\"type\":\"text\",\"text\":\"Hi \\\"x\\\"\\n\"}]}]}";
    if (strcmp(g_sink, want) != 0) FAIL("exact tiny body:\n got  %s\n want %s", g_sink, want);
    else if (claude_body_length(&p) != strlen(want)) FAIL("exact tiny length");
    else printf("ok exact tiny body\n");
  }

  /* 1b. text-only form (no image): exact bytes */
  {
    claude_body_params p = { "claude-opus-5-5", 256, 1, "2+2?", 4, NULL, 0, NULL, NULL };
    sink_reset();
    claude_body_stream(&p, sink, NULL);
    g_sink[g_sink_len] = 0;
    const char *want =
      "{\"model\":\"claude-opus-5-5\",\"max_tokens\":256,\"stream\":true,"
      "\"messages\":[{\"role\":\"user\",\"content\":\"2+2?\"}]}";
    if (strcmp(g_sink, want) != 0) FAIL("text-only body:\n got  %s\n want %s", g_sink, want);
    else if (claude_body_length(&p) != strlen(want)) FAIL("text-only length");
    else if (!json_valid(g_sink)) FAIL("text-only JSON");
    else printf("ok text-only body\n");
  }

  /* 1c. system prompt, text-only and with an image */
  {
    claude_body_params p = { "m", 256, 1, "2+2?", 4, NULL, 0, NULL, "Be \"brief\".\nPlain text." };
    sink_reset();
    claude_body_stream(&p, sink, NULL);
    g_sink[g_sink_len] = 0;
    const char *want =
      "{\"model\":\"m\",\"max_tokens\":256,\"stream\":true,"
      "\"system\":\"Be \\\"brief\\\".\\nPlain text.\","
      "\"messages\":[{\"role\":\"user\",\"content\":\"2+2?\"}]}";
    if (strcmp(g_sink, want) != 0) FAIL("system body:\n got  %s\n want %s", g_sink, want);
    else if (claude_body_length(&p) != strlen(want)) FAIL("system length");
    else if (!json_valid(g_sink)) FAIL("system JSON");
    else printf("ok system prompt body\n");

    static uint8_t img[3000];
    claude_body_params q = { "m", 256, 1, "p", 1, img, sizeof(img), "image/jpeg", "sys \xc2\xb0" };
    sink_reset();
    claude_body_stream(&q, sink, NULL);
    g_sink[g_sink_len] = 0;
    if (g_sink_len != claude_body_length(&q) || !json_valid(g_sink) ||
        !strstr(g_sink, "\"stream\":true,\"system\":\"sys \xc2\xb0\",\"messages\""))
      FAIL("system + image body: %.200s", g_sink);
    else printf("ok system prompt + image body\n");
  }

  /* 2. lengths across base64 tails, chunk boundaries and escaping */
  run_case("1-byte image", "m", 1, 0, "p", 1);
  run_case("2-byte image", "m", 9, 1, "p", 2);
  run_case("chunk-boundary image", "claude-sonnet-5-5", 256, 1, "What is this?", 768);
  run_case("escapes in prompt+model", "we\"ird\\model", 2048, 1,
           "tab\there \"quoted\" back\\slash \x01\x1f ctrl\r\n caf\xc3\xa9", 1000);
  run_case("150 KB image", "claude-opus-5-5", 1024, 1, "Solve question 3.", 150000);

  /* 3. json_escaped_len matches what is emitted */
  {
    const char *s = "a\"b\\c\nd\x02\xc3\xa9";
    if (json_escaped_len(s, strlen(s)) != 1+2+1+2+1+2+1+6+2) FAIL("json_escaped_len");
    else printf("ok json_escaped_len\n");
  }

  /* 4. writer error aborts and is propagated */
  {
    static uint8_t img[10000];
    claude_body_params p = { "m", 1, 1, "p", 1, img, sizeof(img), "image/jpeg", NULL };
    sink_reset(); g_fail_after = 3;
    int rc = claude_body_stream(&p, sink, NULL);
    if (rc != 42 || g_writes != 3) FAIL("writer error: rc=%d writes=%zu", rc, g_writes);
    else printf("ok writer error propagates\n");
  }

  /* Online CAS: the code execution tool follows the system prompt. */
  {
    claude_body_params p = { "m", 8192, 1, "factor x^4-1", 12, NULL, 0, NULL, "CAS.", 1 };
    sink_reset();
    claude_body_stream(&p, sink, NULL);
    g_sink[g_sink_len] = 0;
    const char *want =
      "{\"model\":\"m\",\"max_tokens\":8192,\"stream\":true,"
      "\"system\":\"CAS.\","
      "\"tools\":[{\"type\":\"code_execution_20260521\",\"name\":\"code_execution\"}],"
      "\"messages\":[{\"role\":\"user\",\"content\":\"factor x^4-1\"}]}";
    if (strcmp(g_sink, want) != 0) FAIL("tools body:\n got  %s\n want %s", g_sink, want);
    else if (claude_body_length(&p) != strlen(want)) FAIL("tools length");
    else if (!json_valid(g_sink)) FAIL("tools JSON");
    else printf("ok code execution tool body\n");

    claude_body_params f = { "m", 64, 1, "hi", 2, NULL, 0, NULL, NULL, 0, 1 };
    sink_reset();
    claude_body_stream(&f, sink, NULL);
    g_sink[g_sink_len] = 0;
    const char *wantf =
      "{\"model\":\"m\",\"max_tokens\":64,\"stream\":true,"
      "\"fallbacks\":\"default\","
      "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    if (strcmp(g_sink, wantf) != 0) FAIL("fallbacks body:\n got  %s\n want %s", g_sink, wantf);
    else if (claude_body_length(&f) != strlen(wantf)) FAIL("fallbacks length");
    else printf("ok fallbacks body\n");

    static uint8_t img[2000];
    claude_body_params q = { "m", 8192, 1, "p", 1, img, sizeof(img), "image/jpeg", NULL, 1 };
    sink_reset();
    claude_body_stream(&q, sink, NULL);
    g_sink[g_sink_len] = 0;
    if (claude_body_length(&q) != g_sink_len) FAIL("tools + image length");
    else if (!json_valid(g_sink)) FAIL("tools + image JSON");
    else printf("ok code execution tool with an image\n");
  }

  printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
  return failures ? 1 : 0;
}
