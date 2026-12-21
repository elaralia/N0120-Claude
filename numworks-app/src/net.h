/* net.h — web requests and bridge settings from the calculator.
 *
 * The calculator writes the whole request: address, headers and body. The
 * bridge only carries it (shared/claude_link.h, "Web requests"), so a new kind
 * of request needs a new app, never a new bridge firmware.
 *
 *   net_request q = { .url = "https://xkcd.com/info.0.json", .sink = CLW_SINK_HOLD };
 *   net_reply r;
 *   if (net_send(&q, NULL, NULL, &r) && r.status == 200)
 *     net_json("title\nnum", buf, sizeof(buf));
 *
 * Needs a bridge with CLF_WEB (net_available()). Hold Back to cancel. */
#ifndef NWAPP_NET_H
#define NWAPP_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "claude_link.h"

typedef struct {
  const char *method;        /* NULL: GET, or POST with a body */
  const char *url;
  const char *headers;       /* "Name: value\n" lines, or NULL */
  const char *body;
  uint32_t    body_len;
  uint8_t     sink;          /* ClaudeLinkWebSink */
  uint8_t     flags;         /* CLW_F_* */
  uint16_t    timeout_s;     /* longest silence from the server; 0 = 60 */
  uint32_t    max_reply;     /* 0 = 1 MB */
} net_request;

typedef struct {
  bool     ok;               /* a reply came, whatever its status */
  uint16_t status;           /* HTTP status; also after an API error */
  uint16_t stop;             /* CLW_STOP_*, for CLW_SINK_CLAUDE */
  uint32_t total;
  uint8_t  err;              /* CLE_* when !ok */
  char     errmsg[96];
  char     type[64];         /* Content-Type */
} net_reply;

/* Text of the reply as it arrives (CLW_SINK_STREAM and CLW_SINK_CLAUDE). */
typedef void (*net_data_fn)(const char *data, size_t len, void *ctx);

bool net_available(void);
bool net_send(const net_request *q, net_data_fn fn, void *ctx, net_reply *r);

/* From the reply held after CLW_SINK_HOLD. net_read returns the bytes read;
 * net_json fetches values by path ("a.b[0].c", one a line) as strings, each
 * ended with a NUL, and returns how many. */
size_t net_read(uint32_t offset, void *out, size_t len);
int net_json(const char *paths, char *out, size_t cap);

/* One message answered by RESULT or ERR; r may be NULL. */
bool net_call(uint8_t type, const void *payload, uint16_t len, uint32_t timeout_ms, net_reply *r);
/* The same, collecting CLT_WEB_BODY into out (NUL-terminated). */
size_t net_text(uint8_t type, const void *payload, uint16_t len, char *out, size_t cap, net_reply *r);

/* Settings kept on the bridge (keys in claude_link.h). */
bool net_cfg_get(const char *key, int32_t *value);
bool net_cfg_set(const char *key, int32_t value);

#endif /* NWAPP_NET_H */
