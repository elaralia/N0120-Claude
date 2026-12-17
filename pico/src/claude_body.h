/* claude_body.h — Streaming JSON body for a Messages API request that carries
 * an image (camera build).
 *
 * A camera JPEG is ~80-250 KB, ~110-330 KB as base64, far too big to build in
 * RAM next to the TLS buffers. Instead:
 *   1. claude_body_length() computes the exact byte count up front (for the
 *      Content-Length header) without building anything;
 *   2. claude_body_stream() emits the same bytes in pieces of at most
 *      CLAUDE_BODY_CHUNK through a caller-supplied writer, base64-encoding the
 *      JPEG and JSON-escaping the prompt on the fly.
 *
 * Body shape (image block first, as the API docs recommend):
 *   {"model":"M","max_tokens":N,"stream":true,["system":"S",]"messages":[{"role":"user",
 *    "content":[{"type":"image","source":{"type":"base64",
 *    "media_type":"image/jpeg","data":"<B64>"}},{"type":"text","text":"<P>"}]}]}
 *
 * With image_len == 0 it emits the plain text form instead:
 *   {"model":"M","max_tokens":N,"stream":true,"messages":[{"role":"user",
 *    "content":"<P>"}]}
 *
 * Pure C, no SDK dependency: host-tested in test/test_body.c.
 */
#ifndef PICO_CLAUDE_BODY_H
#define PICO_CLAUDE_BODY_H

#include <stddef.h>
#include <stdint.h>

/* Largest single write handed to the writer. Must stay well below
 * MBEDTLS_SSL_OUT_CONTENT_LEN (4096): lwIP's altcp_tls write treats a partial
 * mbedtls_ssl_write as failure, so one write must always fit one TLS record. */
#define CLAUDE_BODY_CHUNK 1024u

typedef struct {
  const char    *model;        /* NUL-terminated; JSON-escaped on output */
  uint16_t       max_tokens;   /* already clamped by the caller */
  uint8_t        stream;
  const char    *prompt;       /* not NUL-terminated */
  size_t         prompt_len;
  const uint8_t *image;        /* JPEG bytes */
  size_t         image_len;
  const char    *media_type;   /* e.g. "image/jpeg" */
  const char    *system;       /* NUL-terminated system prompt, or NULL */
  uint8_t        code_execution; /* 1 => "tools": the code execution tool */
  uint8_t        fallbacks;    /* 1 => "fallbacks":"default" (server-side
                                * refusal fallback; needs the beta header
                                * server-side-fallback-2026-07-01) */
} claude_body_params;

/* Writer: send `len` bytes (1..CLAUDE_BODY_CHUNK). Return 0 on success or a
 * non-zero error code, which aborts the stream and is returned to the caller. */
typedef int (*claude_body_write_fn)(void *ctx, const uint8_t *data, size_t len);

/* Bytes JSON-escaping `src` produces (no surrounding quotes). */
size_t json_escaped_len(const char *src, size_t len);

/* Exact body length that claude_body_stream() will emit. */
size_t claude_body_length(const claude_body_params *p);

/* Emit the body. Returns 0, or the writer's first non-zero return. */
int claude_body_stream(const claude_body_params *p, claude_body_write_fn w, void *ctx);

#endif /* PICO_CLAUDE_BODY_H */
