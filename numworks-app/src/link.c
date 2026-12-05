#include "link.h"
#include "uart.h"
#include "claude_link_frame.h"
#include <eadk.h>
#include <string.h>

static ClaudeFrameDecoder g_dec;
static bool g_dec_init = false;

/* Ring of the bridge's CLT_LOG lines, wrapped to LINK_LOG_W columns. */
static char g_log[LINK_LOG_LINES][LINK_LOG_W + 1];
static unsigned g_log_total;

static void log_push(const char *s, size_t n) {
  char *line = g_log[g_log_total % LINK_LOG_LINES];
  if (n > LINK_LOG_W) n = LINK_LOG_W;
  for (size_t i = 0; i < n; i++) line[i] = ((unsigned char)s[i] < 0x20) ? ' ' : s[i];
  line[n] = 0;
  g_log_total++;
}

static void log_store(const uint8_t *p, uint16_t len) {
  const char *s = (const char *)p;
  size_t n = len;
  if (n == 0) { log_push("", 0); return; }
  for (size_t off = 0; off < n; off += LINK_LOG_W)
    log_push(s + off, n - off);
}

unsigned link_log_total(void) { return g_log_total; }

const char *link_log_line(unsigned i) {
  return g_log[i % LINK_LOG_LINES];
}

bool link_send(uint8_t type, const void *payload, uint16_t len) {
  uint8_t frame[CLAUDE_LINK_MAX_FRAME];
  size_t n = claude_frame_encode(type, payload, len, frame);
  if (n == 0) return false;
  uart_write(frame, n);
  return true;
}

int link_pump(link_frame_cb cb, void *ctx, uint32_t timeout_ms) {
  if (!g_dec_init) { claude_frame_reset(&g_dec); g_dec_init = true; }

  int delivered = 0;
  uint64_t last = eadk_timing_millis();

  for (;;) {
    uint8_t b;
    bool progressed = false;
    /* Drain whatever is in the RX FIFO this iteration. */
    while (uart_read_byte(&b)) {
      progressed = true;
      uint8_t type;
      uint16_t len;
      if (claude_frame_feed(&g_dec, b, &type, &len)) {
        delivered++;
        if (type == CLT_LOG) log_store(g_dec.payload, len);
        last = eadk_timing_millis();
        if (!cb(type, g_dec.payload, len, ctx)) {
          return delivered;
        }
      }
    }

    uint64_t now = eadk_timing_millis();
    if (progressed) {
      last = now;
    } else if (now - last >= timeout_ms) {
      return delivered;   /* idle for too long */
    }
    /* No sleep here: a 1 ms nap fills most of the 16-byte RX FIFO at 115200. */
  }
}

/* --- handshake --- */
typedef struct { bool ok; } hs_ctx;
static uint8_t g_peer_version = 0;

uint8_t link_peer_version(void) { return g_peer_version; }

static bool hs_cb(uint8_t type, const uint8_t *payload, uint16_t len,
                  void *ctxp) {
  hs_ctx *c = (hs_ctx *)ctxp;
  if (type == CLT_HELLO && len >= sizeof(ClaudeLinkHello)) {
    ClaudeLinkHello h;
    memcpy(&h, payload, sizeof(h));
    /* Accept any version: v1 and v2 share every struct layout, and the caller
     * warns on a mismatch. Refusing here made an old bridge look unreachable. */
    g_peer_version = h.version;
    c->ok = true;
    return false;   /* done */
  }
  if (type == CLT_PONG) { c->ok = true; return false; }
  return true;      /* ignore logs etc., keep waiting */
}

bool link_handshake(uint32_t timeout_ms) {
  uart_flush_rx();
  g_peer_version = 0;
  ClaudeLinkHello hello = {
    .version = CLAUDE_LINK_VERSION,
    .role = 0,                       /* calculator */
    .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
  };
  link_send(CLT_HELLO, &hello, sizeof(hello));
  link_send(CLT_PING, NULL, 0);
  hs_ctx c = { false };
  link_pump(hs_cb, &c, timeout_ms);
  return c.ok;
}
