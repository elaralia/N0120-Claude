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
  return uart_send_frame(frame, n);
}

static bool (*g_idle)(void);
void link_set_idle(bool (*fn)(void)) { g_idle = fn; }

int link_pump(link_frame_cb cb, void *ctx, uint32_t timeout_ms) {
  if (!g_dec_init) { claude_frame_reset(&g_dec); g_dec_init = true; }

  int delivered = 0;
  uint64_t last = eadk_timing_millis(), idle = last;

  for (;;) {
    uint8_t b;
    bool progressed = false;
    /* Drain whatever is in the RX FIFO this iteration. */
    while (uart_read_byte(&b)) {
      progressed = true;
      uint8_t type;
      uint16_t len = 0;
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
    } else if (g_idle && now - last >= 100u && now - idle >= 100u) {
      idle = now;
      if (!g_idle()) return delivered;
    }
    /* No sleep here: a 1 ms nap fills most of the 16-byte RX FIFO at 115200. */
  }
}

/* --- handshake --- */
typedef struct { bool ok; } hs_ctx;
static uint8_t g_peer_version = 0;
static ClaudeLinkHelloExt g_peer;

uint32_t link_features(void) { return g_peer.features; }
uint32_t link_build(void) { return g_peer.build; }
const char *link_variant(void) { return g_peer.variant; }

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
    memset(&g_peer, 0, sizeof(g_peer));
    if (len >= sizeof(g_peer)) memcpy(&g_peer, payload, sizeof(g_peer));
    g_peer.variant[sizeof(g_peer.variant) - 1] = 0;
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

/* --- faster line for pictures --- */
static const uint8_t k_times[] = { 4, 2 };     /* x 115200 baud */
static unsigned g_try;                 /* first of k_times still worth trying */

typedef struct { uint8_t want; bool ok; } answer_ctx;
static bool answer_cb(uint8_t type, const uint8_t *payload, uint16_t len, void *ctxp) {
  (void)payload; (void)len;
  answer_ctx *c = ctxp;
  if (type == c->want) { c->ok = true; return false; }
  return type != CLT_ERR;
}

static bool ask_speed(uint32_t baud, uint16_t pace_ms) {
  ClaudeLinkSpeed s = { .baud = baud, .pace_ms = pace_ms, .reserved = 0 };
  answer_ctx c = { CLT_RESULT, false };
  link_send(CLT_LINK_SPEED, &s, sizeof(s));
  link_pump(answer_cb, &c, 300);
  return c.ok;
}

/* Three pings in a row must come back. */
static bool line_good(void) {
  for (int i = 0; i < 3; i++) {
    answer_ctx c = { CLT_PONG, false };
    link_send(CLT_PING, NULL, 0);
    link_pump(answer_cb, &c, 80);
    if (!c.ok) return false;
  }
  return true;
}

static void set_times(unsigned times) {
  uart_set_speed(times);
  uart_flush_rx();
  claude_frame_reset(&g_dec);
  g_dec_init = true;
}

/* The bridge returns to the normal speed a second after a switch that nothing
 * followed, or three after the last frame it understood. */
static void wait_normal(void) {
  for (int i = 0; i < 12 && !line_good(); i++) eadk_timing_msleep(100);
}

void link_fast_begin(uint16_t pace_ms) {
  if (!(g_peer.features & CLF_SPEED) || uart_speed() != 1) return;
  while (g_try < sizeof(k_times)) {
    const unsigned t = k_times[g_try];
    if (!ask_speed(CLAUDE_LINK_BASE_BAUD * t, pace_ms)) {
      wait_normal();                   /* asleep, or only its answer was lost */
      return;
    }
    set_times(t);
    eadk_timing_msleep(5);             /* the bridge switches after its answer */
    if (line_good()) return;
    g_try++;                           /* not on this wire */
    set_times(1);
    wait_normal();
  }
}

void link_fast_end(void) {
  if (uart_speed() == 1) return;
  bool ok = ask_speed(CLAUDE_LINK_BASE_BAUD, 0xFFFFu);
  set_times(1);
  if (ok) eadk_timing_msleep(5); else wait_normal();
}

void link_fast_lossy(void) {
  if (uart_speed() != 1 && g_try < sizeof(k_times)) g_try++;
}

void link_bye(void) {
  if (!(g_peer.features & CLF_SLEEP)) return;
  uint16_t s = 8;                      /* time to open the next app */
  answer_ctx c = { CLT_RESULT, false };
  link_send(CLT_SLEEP_SOON, &s, sizeof(s));
  link_pump(answer_cb, &c, 300);
}
