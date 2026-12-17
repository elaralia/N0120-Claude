/* claude_api.h — HTTPS client for POST https://api.anthropic.com/v1/messages,
 * streaming the reply back as decoded text.
 *
 * Uses lwIP altcp + pico_mbedtls for TLS. The response is parsed by sse_parse.c
 * and decoded text fragments are delivered through the on_text callback as they
 * arrive, so the caller can forward them as CLT_STREAM frames immediately.
 */

#ifndef PICO_CLAUDE_API_H
#define PICO_CLAUDE_API_H

#include <stdint.h>
#include <stddef.h>

/* Store / clear the Anthropic API key (kept in RAM only). */
void   claude_api_set_key(const char *key, size_t len);
int    claude_api_have_key(void);
void   claude_api_clear_key(void);

#define CLAUDE_API_MAX_TOKENS_CEIL 8192u   /* clamp ceiling for max_tokens */

typedef struct {
  /* --- request inputs --- */
  const char *model;          /* NUL-terminated model id */
  const char *prompt;         /* prompt bytes (not NUL-terminated) */
  size_t      prompt_len;
  uint16_t    max_tokens;     /* clamped to CLAUDE_API_MAX_TOKENS_CEIL */
  uint8_t     stream;         /* 1 => request SSE and stream chunks */
  const char *system;         /* NUL-terminated system prompt, or NULL */
  uint8_t     code_execution; /* 1 => add the server-side code execution tool */

  /* --- optional image (WITH_CAMERA builds only; ignored otherwise) ---
   * When set, the JPEG is sent as a base64 image block ahead of the prompt and
   * the body is streamed (see claude_body.h). The buffer must stay valid and
   * unchanged for the whole call. */
  const uint8_t *image_jpeg;
  size_t         image_len;
  /* optional: upload progress for the image body (bytes of body sent/total) */
  void (*on_upload)(size_t sent, size_t total, void *user);

  /* --- callbacks (user context in `user`) --- */
  void (*on_text)(const char *text, size_t len, void *user);
  int  (*should_cancel)(void *user);   /* polled during the request; !=0 aborts */
  void  *user;

  /* --- results --- */
  uint32_t total_text_bytes;  /* bytes passed to on_text */
  uint16_t http_status;       /* HTTP status line code, 0 if never received */
  int      error;             /* 0 == success, else a ClaudeLinkError (CLE_*) */
} claude_request;

/* Perform the request. Returns 0 on success; on failure r->error holds the
 * CLE_* code and the function returns <0. */
int claude_api_request(claude_request *r);

#endif /* PICO_CLAUDE_API_H */
