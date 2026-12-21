/* sse_parse.h — Pure (no-lwIP, no-SDK) parsing of the Claude streaming response.
 *
 * Splits the HTTP response body into Server-Sent-Events lines, de-framing an
 * optional "Transfer-Encoding: chunked" body on the way, and for each
 * content_block_delta text_delta it decodes the JSON "text" field (handling \n,
 * \t, \", \\, \/, \r, \b, \f and \uXXXX, including surrogate pairs) and hands
 * the UTF-8 bytes to a callback. Detects the terminal message_stop and error
 * events.
 *
 * Everything here is deliberately free of hardware/network dependencies so it
 * can be unit-tested on a host (see pico/test/test_sse.c).
 */

#ifndef PICO_SSE_PARSE_H
#define PICO_SSE_PARSE_H

#include <stdint.h>
#include <stddef.h>

/* Called with decoded UTF-8 text fragments as they arrive. */
typedef void (*sse_text_fn)(const char *text, size_t len, void *user);

typedef enum { CH_SIZE = 0, CH_SIZE_CR, CH_DATA, CH_DATA_CR, CH_DATA_LF, CH_DONE } chunk_stage;

typedef struct {
  int          chunked;            /* 1 if body is chunked transfer-encoding */
  chunk_stage  cstage;
  uint32_t     chunk_remaining;    /* bytes left in current chunk */
  int          size_digits;        /* hex digits seen for the current size */

  char         line[8192];         /* current SSE line assembly buffer; the
                                    * parser is too big for a stack */
  size_t       line_len;
  int          line_overflow;

  sse_text_fn  on_text;
  void        *user;

  int          stopped;            /* saw message_stop */
  int          saw_error;          /* saw an error event */
  int          paused;             /* stop_reason pause_turn (server tools) */
  int          truncated;          /* stop_reason max_tokens */
  int          refused;            /* stop_reason refusal */
} claude_stream_parser;

void claude_stream_parser_init(claude_stream_parser *p, int chunked,
                               sse_text_fn on_text, void *user);

/* Feed raw response-body bytes (post-headers). Safe to call repeatedly with
 * arbitrary fragmentation. */
void claude_stream_parser_feed(claude_stream_parser *p,
                               const uint8_t *data, size_t len);

/* ---- lower-level helpers, exposed for testing ---- */

/* Decode the first JSON string value that follows a `"text":"` key within
 * [json, json+len). Writes up to out_cap-1 bytes + NUL into out. Returns the
 * number of bytes written (excluding NUL), or (size_t)-1 if no "text" key is
 * present. */
size_t json_find_and_decode_text(const char *json, size_t len,
                                 char *out, size_t out_cap);

/* Substring search within a bounded (non-NUL-terminated) buffer. */
int sse_contains(const char *hay, size_t hlen, const char *needle);

#endif /* PICO_SSE_PARSE_H */
