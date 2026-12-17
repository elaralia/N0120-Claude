/* claude_api.c — HTTPS/TLS client for the Claude Messages API. See claude_api.h.
 *
 * Flow (all driven cooperatively from the single main thread):
 *   1. preflight: Wi-Fi up? key set?
 *   2. build the JSON body and the raw HTTP request
 *   3. DNS-resolve api.anthropic.com
 *   4. open a TLS connection (altcp_tls + mbedTLS), set SNI
 *   5. write the request
 *   6. receive: feed the body to the SSE parser, which pushes decoded text into
 *      a FIFO; the driving loop drains the FIFO and forwards it via on_text
 *   7. finish on message_stop / connection close / error / timeout
 *
 * Concurrency note (pico_cyw43_arch_lwip_threadsafe_background):
 *   lwIP callbacks (recv/connected/err) run in the arch background worker. They
 *   only touch the parser and push bytes into a lock-protected FIFO; the heavy
 *   work (sending UART frames via on_text) happens in the main-thread driving
 *   loop, so the target UART is never written from two contexts at once.
 */

#include "claude_api.h"
#include "sse_parse.h"

#include "claude_link.h"   /* CLE_* */
#if WITH_CAMERA
#include "claude_body.h"
#endif

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

#include "lwip/dns.h"
#include "lwip/altcp.h"
#include "lwip/altcp_tls.h"
#include "lwip/ip_addr.h"

#include <string.h>
#include <stdio.h>

#define API_HOST     "api.anthropic.com"
#define API_PORT     443
#define API_PATH     "/v1/messages"
#define API_VERSION  "2023-06-01"

/* ---- API key (RAM only) ---------------------------------------------------
 * Optionally persistable to the Pico's last flash sector; left in RAM here as
 * the safe default (a flash copy would survive power loss but also persist the
 * secret — guard well before enabling). TODO: optional flash persistence. */
static char   g_api_key[200];
static size_t g_api_key_len = 0;

void claude_api_set_key(const char *key, size_t len) {
  if (len >= sizeof(g_api_key)) len = sizeof(g_api_key) - 1;
  memcpy(g_api_key, key, len);
  g_api_key[len] = '\0';
  g_api_key_len = len;
}
int  claude_api_have_key(void) { return g_api_key_len > 0; }
void claude_api_clear_key(void) { memset(g_api_key, 0, sizeof(g_api_key)); g_api_key_len = 0; }

/* ---- text FIFO (background producer -> main-thread consumer) ---- */
#define FIFO_CAP 8192
typedef struct {
  uint8_t buf[FIFO_CAP];
  volatile size_t head, tail;   /* head=write, tail=read */
} text_fifo;

static void fifo_reset(text_fifo *f) { f->head = f->tail = 0; }

/* Push from the lwIP callback context (already under the arch lock). Drops on
 * overflow — the UI only displays text, so a dropped fragment is cosmetic. */
static void fifo_push(text_fifo *f, const char *d, size_t n) {
  for (size_t i = 0; i < n; i++) {
    size_t nh = (f->head + 1) % FIFO_CAP;
    if (nh == f->tail) break;      /* full */
    f->buf[f->head] = (uint8_t)d[i];
    f->head = nh;
  }
}

/* Pop from the main thread (wrapped in arch begin/end by the caller). */
static size_t fifo_pop(text_fifo *f, uint8_t *out, size_t cap) {
  size_t n = 0;
  while (n < cap && f->tail != f->head) {
    out[n++] = f->buf[f->tail];
    f->tail = (f->tail + 1) % FIFO_CAP;
  }
  return n;
}

/* ---- connection context ---- */
typedef struct {
  struct altcp_pcb     *pcb;
  claude_stream_parser  parser;
  text_fifo             fifo;

  volatile int connected;
  volatile int closed;        /* remote closed or error */
  volatile int tcp_err;       /* lwIP err_t on error */
  int          headers_done;  /* parsed past the response header block */
  int          chunked;       /* response body is chunked */

  /* small header accumulator */
  char   hdr[1024];
  size_t hdr_len;
  uint16_t http_status;
} api_conn;

/* Parser callback: runs in lwIP ctx; just buffer text. */
static void on_text_push(const char *text, size_t len, void *user) {
  api_conn *c = (api_conn *)user;
  fifo_push(&c->fifo, text, len);
}

/* ---- DNS ---- */
typedef struct { volatile int done; volatile int ok; ip_addr_t ip; } dns_wait;

static void dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
  (void)name;
  dns_wait *w = (dns_wait *)arg;
  if (ipaddr) { w->ip = *ipaddr; w->ok = 1; }
  w->done = 1;
}

static int resolve_host(ip_addr_t *out, uint32_t timeout_ms) {
  dns_wait w;
  memset(&w, 0, sizeof(w));

  cyw43_arch_lwip_begin();
  err_t e = dns_gethostbyname(API_HOST, &w.ip, dns_cb, &w);
  cyw43_arch_lwip_end();

  if (e == ERR_OK) { *out = w.ip; return 0; }     /* cached */
  if (e != ERR_INPROGRESS) return -1;

  absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
  while (!w.done) {
    if (absolute_time_diff_us(get_absolute_time(), deadline) < 0) return -1;
    sleep_ms(10);
  }
  if (!w.ok) return -1;
  *out = w.ip;
  return 0;
}

/* ---- header parsing on the receive side ---- */
/* Accumulate bytes until the CRLFCRLF boundary; parse status + chunked flag;
 * return the number of bytes consumed as header (the rest is body). */
static size_t ingest_headers(api_conn *c, const uint8_t *data, size_t len) {
  size_t i = 0;
  for (; i < len && c->hdr_len + 1 < sizeof(c->hdr); i++) {
    c->hdr[c->hdr_len++] = (char)data[i];
    if (c->hdr_len >= 4 &&
        c->hdr[c->hdr_len-4] == '\r' && c->hdr[c->hdr_len-3] == '\n' &&
        c->hdr[c->hdr_len-2] == '\r' && c->hdr[c->hdr_len-1] == '\n') {
      c->hdr[c->hdr_len] = '\0';
      /* status: "HTTP/1.1 200 OK" */
      int code = 0;
      const char *sp = strchr(c->hdr, ' ');
      if (sp) code = atoi(sp + 1);
      c->http_status = (uint16_t)code;
      /* chunked? (case-insensitive scan) */
      c->chunked = 0;
      for (const char *q = c->hdr; *q; q++) {
        if ((q[0]=='c'||q[0]=='C') && strncasecmp(q, "chunked", 7) == 0) { c->chunked = 1; break; }
      }
      c->headers_done = 1;
      i++;   /* consume the final '\n' */
      return i;
    }
  }
  return i;   /* all consumed as (incomplete) header */
}

/* ---- altcp callbacks ---- */
static err_t recv_cb(void *arg, struct altcp_pcb *pcb, struct pbuf *p, err_t err) {
  api_conn *c = (api_conn *)arg;
  if (p == NULL) { c->closed = 1; return ERR_OK; }     /* remote closed */
  if (err != ERR_OK) { c->tcp_err = err; c->closed = 1; if (p) pbuf_free(p); return ERR_OK; }

  for (struct pbuf *q = p; q != NULL; q = q->next) {
    const uint8_t *d = (const uint8_t *)q->payload;
    size_t n = q->len;
    size_t off = 0;
    if (!c->headers_done) {
      off = ingest_headers(c, d, n);
      if (!c->headers_done) continue;
      /* headers just finished: the parser needs to know chunked-ness now */
      claude_stream_parser_init(&c->parser, c->chunked, on_text_push, c);
    }
    if (off < n) claude_stream_parser_feed(&c->parser, d + off, n - off);
  }

  altcp_recved(pcb, p->tot_len);
  pbuf_free(p);
  if (c->parser.stopped) c->closed = 1;
  return ERR_OK;
}

static err_t sent_cb(void *arg, struct altcp_pcb *pcb, u16_t len) {
  (void)arg; (void)pcb; (void)len; return ERR_OK;
}

static void err_cb(void *arg, err_t err) {
  api_conn *c = (api_conn *)arg;
  c->tcp_err = err;
  c->closed = 1;
  c->pcb = NULL;   /* lwIP has already freed the pcb on an err callback */
}

static err_t connected_cb(void *arg, struct altcp_pcb *pcb, err_t err) {
  api_conn *c = (api_conn *)arg;
  if (err != ERR_OK) { c->tcp_err = err; c->closed = 1; return err; }
  c->connected = 1;
  (void)pcb;
  return ERR_OK;
}

/* ---- JSON body + HTTP request builders ---- */

/* Append an escaped JSON string body (without surrounding quotes) of src. */
static size_t json_escape(const char *src, size_t slen, char *out, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; i < slen && o + 7 < cap; i++) {
    unsigned char ch = (unsigned char)src[i];
    switch (ch) {
      case '"':  out[o++]='\\'; out[o++]='"';  break;
      case '\\': out[o++]='\\'; out[o++]='\\'; break;
      case '\n': out[o++]='\\'; out[o++]='n';  break;
      case '\r': out[o++]='\\'; out[o++]='r';  break;
      case '\t': out[o++]='\\'; out[o++]='t';  break;
      case '\b': out[o++]='\\'; out[o++]='b';  break;
      case '\f': out[o++]='\\'; out[o++]='f';  break;
      default:
        if (ch < 0x20) { o += (size_t)snprintf(out+o, cap-o, "\\u%04x", ch); }
        else out[o++] = (char)ch;
    }
  }
  if (o < cap) out[o] = '\0';
  return o;
}

static size_t build_body(const claude_request *r, char *body, size_t cap) {
  uint16_t maxtok = r->max_tokens;
  if (maxtok == 0) maxtok = 256;
  if (maxtok > CLAUDE_API_MAX_TOKENS_CEIL) maxtok = CLAUDE_API_MAX_TOKENS_CEIL;

  size_t o = 0;
  o += (size_t)snprintf(body + o, cap - o,
      "{\"model\":\"%s\",\"max_tokens\":%u,\"stream\":%s,",
      r->model ? r->model : "claude-sonnet-5-5",
      (unsigned)maxtok,
      r->stream ? "true" : "false");
  if (r->system && r->system[0]) {
    o += (size_t)snprintf(body + o, cap - o, "\"system\":\"");
    o += json_escape(r->system, strlen(r->system), body + o, cap - o);
    o += (size_t)snprintf(body + o, cap - o, "\",");
  }
  o += (size_t)snprintf(body + o, cap - o,
      "\"messages\":[{\"role\":\"user\",\"content\":\"");
  o += json_escape(r->prompt, r->prompt_len, body + o, cap - o);
  o += (size_t)snprintf(body + o, cap - o, "\"}]}");
  return o;
}

#if WITH_CAMERA
/* ---- streamed body writer (image requests) ----
 * Each call hands one <= CLAUDE_BODY_CHUNK piece to TLS, waiting for send
 * buffer space first. altcp_sndbuf() on a TLS pcb already subtracts the record
 * overhead. ERR_MEM from altcp_write means "nothing consumed" (lwIP flushes a
 * pending record first and refuses new data until it has gone), so retrying
 * the same piece is safe; pending records are also flushed from the ACK path. */
#define BODY_SEND_STALL_MS 20000   /* no send progress for this long => timeout */
#define BODY_PEER_CLOSED   (-1)    /* server closed early: go read its answer */

typedef struct {
  api_conn       *c;
  claude_request *r;
  size_t          sent, total;
  unsigned        last_pct;
} body_writer;

static int tls_body_write(void *ctx, const uint8_t *data, size_t len) {
  body_writer *bw = (body_writer *)ctx;
  absolute_time_t stall = make_timeout_time_ms(BODY_SEND_STALL_MS);
  for (;;) {
    if (bw->c->closed) return BODY_PEER_CLOSED;
    if (bw->r->should_cancel && bw->r->should_cancel(bw->r->user)) return CLE_CANCELLED;

    err_t e = ERR_MEM;
    cyw43_arch_lwip_begin();
    if (bw->c->pcb && altcp_sndbuf(bw->c->pcb) >= len) {
      e = altcp_write(bw->c->pcb, data, (u16_t)len, TCP_WRITE_FLAG_COPY);
      if (e == ERR_OK) altcp_output(bw->c->pcb);
    }
    cyw43_arch_lwip_end();

    if (e == ERR_OK) break;
    if (e != ERR_MEM) return CLE_TLS;
    if (absolute_time_diff_us(get_absolute_time(), stall) < 0) return CLE_TIMEOUT;
    sleep_ms(2);   /* background worker drains the send queue meanwhile */
  }
  bw->sent += len;
  unsigned pct = (unsigned)((bw->sent * 100u) / (bw->total ? bw->total : 1u));
  if (bw->r->on_upload && (pct / 25u != bw->last_pct / 25u || bw->sent == bw->total)) {
    bw->r->on_upload(bw->sent, bw->total, bw->r->user);
  }
  bw->last_pct = pct;
  return 0;
}
#endif /* WITH_CAMERA */

/* ---- the request ---- */
int claude_api_request(claude_request *r) {
  r->error = CLE_NONE;
  r->http_status = 0;
  r->total_text_bytes = 0;

  if (!claude_api_have_key()) { r->error = CLE_NO_API_KEY; return -1; }
  if (!r->prompt || r->prompt_len == 0) { r->error = CLE_BAD_REQUEST; return -1; }

  /* System prompt (<= ~1.1 KB) + escaped prompt (<= 512 B, x6 worst case
   * for control bytes, ~600 B in practice) + JSON framing. */
  static char body[3072];
  size_t body_len;
#if WITH_CAMERA
  const int with_image = (r->image_jpeg != NULL && r->image_len > 0);
  claude_body_params bp;
  if (with_image) {
    /* Streamed body: only its length is computed here; `req` gets headers only. */
    uint16_t maxtok = r->max_tokens;
    if (maxtok == 0) maxtok = 256;
    if (maxtok > CLAUDE_API_MAX_TOKENS_CEIL) maxtok = CLAUDE_API_MAX_TOKENS_CEIL;
    bp.model = r->model ? r->model : "claude-sonnet-5-5";
    bp.max_tokens = maxtok;
    bp.stream = r->stream;
    bp.system = r->system;
    bp.code_execution = r->code_execution;
    bp.prompt = r->prompt;
    bp.prompt_len = r->prompt_len;
    bp.image = r->image_jpeg;
    bp.image_len = r->image_len;
    bp.media_type = "image/jpeg";
    body_len = claude_body_length(&bp);
  } else
#endif
  body_len = build_body(r, body, sizeof(body));

  static char req[1024 + 3072];
  int hn = snprintf(req, sizeof(req),
      "POST " API_PATH " HTTP/1.1\r\n"
      "Host: " API_HOST "\r\n"
      "x-api-key: %s\r\n"
      "anthropic-version: " API_VERSION "\r\n"
      "content-type: application/json\r\n"
      "%s"
      "connection: close\r\n"
      "content-length: %u\r\n"
      "\r\n",
      g_api_key,
      r->stream ? "accept: text/event-stream\r\n" : "accept: application/json\r\n",
      (unsigned)body_len);
  size_t req_len;
#if WITH_CAMERA
  if (with_image) {
    if (hn <= 0 || (size_t)hn >= sizeof(req)) { r->error = CLE_INTERNAL; return -1; }
    req_len = (size_t)hn;                     /* headers only; body streamed below */
  } else
#endif
  {
    if (hn <= 0 || (size_t)hn + body_len >= sizeof(req)) { r->error = CLE_INTERNAL; return -1; }
    memcpy(req + hn, body, body_len);
    req_len = (size_t)hn + body_len;
  }

  /* DNS. */
  ip_addr_t ip;
  if (resolve_host(&ip, 8000) != 0) { r->error = CLE_DNS; return -1; }

  /* TLS config. NULL CA => server certificate is NOT verified.
   * WARNING: insecure against MITM. Acceptable per the project brief for a
   * hobby bridge, but see README "TLS" to embed a CA for production. */
  struct altcp_tls_config *tls = altcp_tls_create_config_client(NULL, 0);
  if (!tls) { r->error = CLE_TLS; return -1; }

  static api_conn c;
  memset(&c, 0, sizeof(c));
  fifo_reset(&c.fifo);
  /* Parser is (re)initialised once headers are parsed; init a safe default now. */
  claude_stream_parser_init(&c.parser, 0, on_text_push, &c);

  cyw43_arch_lwip_begin();
  c.pcb = altcp_tls_new(tls, IPADDR_TYPE_V4);
  if (c.pcb) {
    altcp_arg(c.pcb, &c);
    altcp_recv(c.pcb, recv_cb);
    altcp_sent(c.pcb, sent_cb);
    altcp_err(c.pcb, err_cb);
    /* SNI: mbedTLS needs the server name for this vhost. */
    mbedtls_ssl_set_hostname(altcp_tls_context(c.pcb), API_HOST);
  }
  err_t ce = c.pcb ? altcp_connect(c.pcb, &ip, API_PORT, connected_cb) : ERR_MEM;
  cyw43_arch_lwip_end();

  if (!c.pcb || ce != ERR_OK) { r->error = CLE_TLS; goto cleanup; }

  /* Wait for the TLS handshake / connect. */
  absolute_time_t deadline = make_timeout_time_ms(15000);
  while (!c.connected && !c.closed) {
    if (absolute_time_diff_us(get_absolute_time(), deadline) < 0) { r->error = CLE_TIMEOUT; goto cleanup; }
    if (r->should_cancel && r->should_cancel(r->user)) { r->error = CLE_CANCELLED; goto cleanup; }
    sleep_ms(5);
  }
  if (c.closed && !c.connected) { r->error = CLE_TLS; goto cleanup; }

  /* Send the request. */
  cyw43_arch_lwip_begin();
  err_t we = altcp_write(c.pcb, req, (u16_t)req_len, TCP_WRITE_FLAG_COPY);
  if (we == ERR_OK) we = altcp_output(c.pcb);
  cyw43_arch_lwip_end();
  if (we != ERR_OK) { r->error = CLE_INTERNAL; goto cleanup; }

#if WITH_CAMERA
  if (with_image) {
    body_writer bw = { &c, r, 0, body_len, 0 };
    int be = claude_body_stream(&bp, tls_body_write, &bw);
    /* On an early close, fall through: the server may have sent a status
     * (e.g. 400/413) that the receive loop below turns into CLE_HTTP. */
    if (be != 0 && be != BODY_PEER_CLOSED) { r->error = be; goto cleanup; }
  }
#endif

  /* Receive + forward loop. */
  deadline = make_timeout_time_ms(60000);
  for (;;) {
    /* Drain decoded text and forward it (main-thread => safe to touch UART). */
    uint8_t tmp[512];
    size_t n;
    cyw43_arch_lwip_begin();
    n = fifo_pop(&c.fifo, tmp, sizeof(tmp));
    cyw43_arch_lwip_end();
    if (n) {
      if (r->on_text) r->on_text((const char *)tmp, n, r->user);
      r->total_text_bytes += (uint32_t)n;
      deadline = make_timeout_time_ms(60000);   /* progress: reset idle timer */
      continue;
    }

    if (c.closed && c.fifo.head == c.fifo.tail) break;   /* done + drained */
    if (r->should_cancel && r->should_cancel(r->user)) { r->error = CLE_CANCELLED; goto cleanup; }
    if (absolute_time_diff_us(get_absolute_time(), deadline) < 0) { r->error = CLE_TIMEOUT; goto cleanup; }
    sleep_ms(2);
  }

  r->http_status = c.http_status;
  if (c.tcp_err != ERR_OK && c.http_status == 0) { r->error = CLE_TLS; goto cleanup; }
  if (c.parser.saw_error) { r->error = CLE_HTTP; goto cleanup; }
  if (c.http_status < 200 || c.http_status >= 300) { r->error = CLE_HTTP; goto cleanup; }

  r->error = CLE_NONE;

cleanup:
  if (c.pcb) {
    cyw43_arch_lwip_begin();
    altcp_arg(c.pcb, NULL);
    altcp_recv(c.pcb, NULL);
    altcp_err(c.pcb, NULL);
    if (altcp_close(c.pcb) != ERR_OK) altcp_abort(c.pcb);
    cyw43_arch_lwip_end();
    c.pcb = NULL;
  }
  altcp_tls_free_config(tls);
  return r->error == CLE_NONE ? 0 : -1;
}
