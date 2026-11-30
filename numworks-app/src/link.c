#include "link.h"
#include "uart.h"
#include "claude_link_frame.h"
#include <eadk.h>
#include <string.h>

static ClaudeFrameDecoder g_dec;
static bool g_dec_init = false;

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
    } else {
      eadk_timing_msleep(1);   /* yield; keeps the OS responsive */
    }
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
     * warns on a mismatch. Refusing here made an old Pico look unreachable. */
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
