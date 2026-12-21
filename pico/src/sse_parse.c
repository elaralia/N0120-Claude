/* sse_parse.c — see sse_parse.h. Pure C, no hardware/network dependencies. */

#include "sse_parse.h"
#include <string.h>

/* ---- bounded substring search ---- */
int sse_contains(const char *hay, size_t hlen, const char *needle) {
  size_t nlen = strlen(needle);
  if (nlen == 0) return 1;
  if (nlen > hlen) return 0;
  for (size_t i = 0; i + nlen <= hlen; i++) {
    if (memcmp(hay + i, needle, nlen) == 0) return 1;
  }
  return 0;
}

/* Find needle in [hay,hay+hlen); return index or -1. */
static long find_idx(const char *hay, size_t hlen, const char *needle) {
  size_t nlen = strlen(needle);
  if (nlen == 0 || nlen > hlen) return -1;
  for (size_t i = 0; i + nlen <= hlen; i++) {
    if (memcmp(hay + i, needle, nlen) == 0) return (long)i;
  }
  return -1;
}

/* ---- UTF-8 encode a Unicode code point ---- */
static size_t utf8_encode(uint32_t cp, char *out, size_t cap) {
  if (cp <= 0x7F) {
    if (cap < 1) return 0;
    out[0] = (char)cp; return 1;
  } else if (cp <= 0x7FF) {
    if (cap < 2) return 0;
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  } else if (cp <= 0xFFFF) {
    if (cap < 3) return 0;
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  } else {
    if (cap < 4) return 0;
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
  }
}

static int hex4(const char *s, uint32_t *out) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    char c = s[i];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
    else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
    else return 0;
  }
  *out = v;
  return 1;
}

/* Decode a JSON string body starting at *ps (just after the opening quote),
 * bounded by end, into out. Stops at the closing unescaped quote, or when out
 * is full; *ps is then where to go on, or NULL at the end of the string. */
static size_t decode_json_string(const char **ps, const char *end,
                                 char *out, size_t out_cap) {
  size_t o = 0;
  const char *s = *ps;
  int closed = 0;
  while (s < end && o + 4 < out_cap) {
    char c = *s++;
    if (c == '"') { closed = 1; break; }
    if (c != '\\') { out[o++] = c; continue; }
    if (s >= end) break;
    char e = *s++;
    switch (e) {
      case 'n': out[o++] = '\n'; break;
      case 't': out[o++] = '\t'; break;
      case 'r': out[o++] = '\r'; break;
      case 'b': out[o++] = '\b'; break;
      case 'f': out[o++] = '\f'; break;
      case '"': out[o++] = '"';  break;
      case '\\': out[o++] = '\\'; break;
      case '/': out[o++] = '/';  break;
      case 'u': {
        if (s + 4 > end) { s = end; break; }
        uint32_t cp;
        if (!hex4(s, &cp)) { s += 4; break; }
        s += 4;
        /* High surrogate: combine with a following \uXXXX low surrogate. */
        if (cp >= 0xD800 && cp <= 0xDBFF && s + 6 <= end &&
            s[0] == '\\' && s[1] == 'u') {
          uint32_t lo;
          if (hex4(s + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
            s += 6;
          }
        }
        o += utf8_encode(cp, out + o, out_cap - o);
        break;
      }
      default: out[o++] = e; break;      /* unknown escape: pass through */
    }
  }
  if (o < out_cap) out[o] = '\0';
  else if (out_cap) out[out_cap - 1] = '\0';
  *ps = closed || s >= end ? NULL : s;
  return o;
}

size_t json_find_and_decode_text(const char *json, size_t len,
                                 char *out, size_t out_cap) {
  long k = find_idx(json, len, "\"text\":\"");
  if (k < 0) return (size_t)-1;
  const char *s = json + k + 8;          /* past the opening quote */
  const char *end = json + len;
  return decode_json_string(&s, end, out, out_cap);
}

/* ---- SSE line processing ---- */

/* Drop the blanks between JSON tokens, so the searches below don't depend on
 * how the server lays its events out. */
static size_t compact_json(char *s, size_t n) {
  size_t o = 0;
  int in_str = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (in_str && c == '\\' && i + 1 < n) { s[o++] = c; s[o++] = s[++i]; continue; }
    if (c == '"') in_str = !in_str;
    if (!in_str && (c == ' ' || c == '\t')) continue;
    s[o++] = c;
  }
  return o;
}

static void process_line(claude_stream_parser *p) {
  char *line = p->line;
  size_t n = p->line_len;

  /* SSE data lines look like: data: {...}   (one JSON object per line). */
  if (n < 5 || memcmp(line, "data:", 5) != 0) return;
  const char *json = line + 5;
  size_t jn = compact_json(line + 5, n - 5);
  if (jn == 0) return;

  /* Terminal markers. */
  if (sse_contains(json, jn, "\"type\":\"message_stop\"")) { p->stopped = 1; return; }
  if (sse_contains(json, jn, "\"type\":\"error\""))        { p->saw_error = 1; return; }
  if (jn == 6 && memcmp(json, "[DONE]", 6) == 0)           { p->stopped = 1; return; }
  if (sse_contains(json, jn, "\"type\":\"message_delta\"")) {
    if (sse_contains(json, jn, "\"stop_reason\":\"pause_turn\"")) p->paused = 1;
    if (sse_contains(json, jn, "\"stop_reason\":\"max_tokens\"")) p->truncated = 1;
    if (sse_contains(json, jn, "\"stop_reason\":\"refusal\"")) p->refused = 1;
    return;
  }

  /* Only content_block_delta text_delta carries display text. */
  if (!sse_contains(json, jn, "text_delta")) return;

  long k = find_idx(json, jn, "\"text\":\"");
  if (k < 0) return;
  const char *s = json + k + 8;          /* past the opening quote */
  char decoded[1024];
  while (s) {                            /* a long piece goes out in several */
    size_t d = decode_json_string(&s, json + jn, decoded, sizeof(decoded));
    if (d > 0 && p->on_text) p->on_text(decoded, d, p->user);
  }
}

/* Feed one body byte through the line assembler. */
static void feed_body_byte(claude_stream_parser *p, char c) {
  if (c == '\n') {
    /* strip a trailing CR */
    if (p->line_len && p->line[p->line_len - 1] == '\r') p->line_len--;
    if (!p->line_overflow) {
      p->line[p->line_len] = '\0';
      process_line(p);
    }
    p->line_len = 0;
    p->line_overflow = 0;
    return;
  }
  if (p->line_len + 1 < sizeof(p->line)) {
    p->line[p->line_len++] = c;
  } else {
    p->line_overflow = 1;   /* line too long; drop until newline */
  }
}

void claude_stream_parser_init(claude_stream_parser *p, int chunked,
                               sse_text_fn on_text, void *user) {
  memset(p, 0, sizeof(*p));
  p->chunked = chunked;
  p->cstage = CH_SIZE;
  p->on_text = on_text;
  p->user = user;
}

void claude_stream_parser_feed(claude_stream_parser *p,
                               const uint8_t *data, size_t len) {
  if (!p->chunked) {
    for (size_t i = 0; i < len; i++) feed_body_byte(p, (char)data[i]);
    return;
  }

  /* Chunked transfer-encoding de-framing. */
  for (size_t i = 0; i < len; i++) {
    char c = (char)data[i];
    switch (p->cstage) {
      case CH_SIZE:
        if (c == '\r') { p->cstage = CH_SIZE_CR; break; }
        if (c == ';') break;                 /* ignore chunk extensions */
        {
          uint32_t d = 0; int ok = 1;
          if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
          else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
          else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
          else ok = 0;
          if (ok) { p->chunk_remaining = (p->chunk_remaining << 4) | d; p->size_digits++; }
        }
        break;
      case CH_SIZE_CR:
        /* c should be '\n' */
        if (p->chunk_remaining == 0 && p->size_digits > 0) {
          p->cstage = CH_DONE;   /* last chunk; ignore trailers */
        } else {
          p->cstage = CH_DATA;
        }
        p->size_digits = 0;
        break;
      case CH_DATA:
        feed_body_byte(p, c);
        if (--p->chunk_remaining == 0) p->cstage = CH_DATA_CR;
        break;
      case CH_DATA_CR:
        /* trailing CR after chunk data */
        p->cstage = CH_DATA_LF;
        break;
      case CH_DATA_LF:
        /* trailing LF after chunk data; next is a new size */
        p->cstage = CH_SIZE;
        break;
      case CH_DONE:
      default:
        break;   /* swallow trailers / end */
    }
  }
}
