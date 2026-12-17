/* claude_body.c — see claude_body.h. */
#include "claude_body.h"
#include "base64.h"

#include <stdio.h>
#include <string.h>

/* ---- JSON string escaping, one byte at a time ---- */

/* Writes the escape for `ch` into out (>= 6 bytes) and returns its length. */
static size_t esc_byte(unsigned char ch, char *out) {
  static const char HEX[] = "0123456789abcdef";
  switch (ch) {
    case '"':  out[0] = '\\'; out[1] = '"';  return 2;
    case '\\': out[0] = '\\'; out[1] = '\\'; return 2;
    case '\n': out[0] = '\\'; out[1] = 'n';  return 2;
    case '\r': out[0] = '\\'; out[1] = 'r';  return 2;
    case '\t': out[0] = '\\'; out[1] = 't';  return 2;
    case '\b': out[0] = '\\'; out[1] = 'b';  return 2;
    case '\f': out[0] = '\\'; out[1] = 'f';  return 2;
    default:
      if (ch < 0x20) {
        out[0] = '\\'; out[1] = 'u'; out[2] = '0'; out[3] = '0';
        out[4] = HEX[ch >> 4]; out[5] = HEX[ch & 15];
        return 6;
      }
      out[0] = (char)ch;   /* UTF-8 passes through unchanged */
      return 1;
  }
}

size_t json_escaped_len(const char *src, size_t len) {
  char tmp[6];
  size_t n = 0;
  for (size_t i = 0; i < len; i++) n += esc_byte((unsigned char)src[i], tmp);
  return n;
}

/* ---- buffered emitter: coalesces small pieces into <= CHUNK writes ---- */
typedef struct {
  claude_body_write_fn w;
  void   *ctx;
  int     err;
  size_t  n;
  uint8_t buf[CLAUDE_BODY_CHUNK];
} emitter;

static void em_flush(emitter *e) {
  if (e->err || e->n == 0) return;
  e->err = e->w(e->ctx, e->buf, e->n);
  e->n = 0;
}

static void em_put(emitter *e, const void *data, size_t len) {
  const uint8_t *d = (const uint8_t *)data;
  while (len && !e->err) {
    size_t room = sizeof(e->buf) - e->n;
    size_t k = len < room ? len : room;
    memcpy(e->buf + e->n, d, k);
    e->n += k; d += k; len -= k;
    if (e->n == sizeof(e->buf)) em_flush(e);
  }
}

static void em_str(emitter *e, const char *s) { em_put(e, s, strlen(s)); }

static void em_escaped(emitter *e, const char *src, size_t len) {
  char tmp[6];
  for (size_t i = 0; i < len && !e->err; i++)
    em_put(e, tmp, esc_byte((unsigned char)src[i], tmp));
}

/* ---- fixed fragments ---- */
static const char *model_of(const claude_body_params *p) {
  return p->model ? p->model : "claude-sonnet-5-5";
}
static const char *media_of(const claude_body_params *p) {
  return p->media_type ? p->media_type : "image/jpeg";
}

#define F_MODEL   "{\"model\":\""
#define F_TOKENS  "\",\"max_tokens\":"
#define F_STREAM  ",\"stream\":"
#define F_SYSTEM  ",\"system\":\""
#define F_SYSEND  "\""
/* Anthropic's server-side Python sandbox (no beta header needed). */
#define F_TOOLS   ",\"tools\":[{\"type\":\"code_execution_20260521\"," \
                  "\"name\":\"code_execution\"}]"
#define F_MSGS    ",\"messages\":[{\"role\":\"user\",\"content\":[" \
                  "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\""
#define F_DATA    "\",\"data\":\""
#define F_MID     "\"}},{\"type\":\"text\",\"text\":\""
#define F_SUFFIX  "\"}]}]}"
/* text-only form */
#define F_TMSGS   ",\"messages\":[{\"role\":\"user\",\"content\":\""
#define F_TSUFFIX "\"}]}"

static int fmt_tokens(const claude_body_params *p, char *out, size_t cap) {
  return snprintf(out, cap, "%u", (unsigned)p->max_tokens);
}

#define F_FALLBACKS ",\"fallbacks\":\"default\""

static size_t system_len(const claude_body_params *p) {
  size_t tools = (p->code_execution ? strlen(F_TOOLS) : 0) +
                 (p->fallbacks ? strlen(F_FALLBACKS) : 0);
  if (!p->system || !p->system[0]) return tools;
  return strlen(F_SYSTEM) + json_escaped_len(p->system, strlen(p->system)) +
         strlen(F_SYSEND) + tools;
}

size_t claude_body_length(const claude_body_params *p) {
  char tok[8];
  const char *m = model_of(p), *mt = media_of(p);
  if (p->image_len == 0) {
    return strlen(F_MODEL) + json_escaped_len(m, strlen(m)) +
           strlen(F_TOKENS) + (size_t)fmt_tokens(p, tok, sizeof(tok)) +
           strlen(F_STREAM) + (p->stream ? 4u : 5u) + system_len(p) +
           strlen(F_TMSGS) + json_escaped_len(p->prompt, p->prompt_len) +
           strlen(F_TSUFFIX);
  }
  return strlen(F_MODEL) + json_escaped_len(m, strlen(m)) +
         strlen(F_TOKENS) + (size_t)fmt_tokens(p, tok, sizeof(tok)) +
         strlen(F_STREAM) + (p->stream ? 4u : 5u) + system_len(p) +
         strlen(F_MSGS) + json_escaped_len(mt, strlen(mt)) +
         strlen(F_DATA) + b64_encoded_len(p->image_len) +
         strlen(F_MID) + json_escaped_len(p->prompt, p->prompt_len) +
         strlen(F_SUFFIX);
}

int claude_body_stream(const claude_body_params *p, claude_body_write_fn w, void *ctx) {
  static emitter e;   /* 1 KB: keep it off the (small) main stack */
  memset(&e, 0, sizeof(e));
  e.w = w; e.ctx = ctx;

  char tok[8];
  const char *m = model_of(p), *mt = media_of(p);
  fmt_tokens(p, tok, sizeof(tok));

  em_str(&e, F_MODEL);  em_escaped(&e, m, strlen(m));
  em_str(&e, F_TOKENS); em_str(&e, tok);
  em_str(&e, F_STREAM); em_str(&e, p->stream ? "true" : "false");
  if (p->system && p->system[0]) {
    em_str(&e, F_SYSTEM); em_escaped(&e, p->system, strlen(p->system));
    em_str(&e, F_SYSEND);
  }
  if (p->code_execution) em_str(&e, F_TOOLS);
  if (p->fallbacks) em_str(&e, F_FALLBACKS);

  if (p->image_len == 0) {
    em_str(&e, F_TMSGS); em_escaped(&e, p->prompt, p->prompt_len);
    em_str(&e, F_TSUFFIX);
    em_flush(&e);
    return e.err;
  }

  em_str(&e, F_MSGS);   em_escaped(&e, mt, strlen(mt));
  em_str(&e, F_DATA);

  /* base64 the image in 768-byte slices -> 1024 chars, straight from the
   * caller's JPEG buffer; the full base64 never exists in RAM. */
  b64_stream bs;
  b64_init(&bs);
  char out[1024 + 4];
  for (size_t off = 0; off < p->image_len && !e.err; off += 768) {
    size_t k = p->image_len - off < 768 ? p->image_len - off : 768;
    em_put(&e, out, b64_update(&bs, p->image + off, k, out));
  }
  em_put(&e, out, b64_final(&bs, out));

  em_str(&e, F_MID);    em_escaped(&e, p->prompt, p->prompt_len);
  em_str(&e, F_SUFFIX);
  em_flush(&e);
  return e.err;
}
