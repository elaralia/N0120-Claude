/* net.c — see net.h. */
#include "net.h"
#include "link.h"

#include <eadk.h>
#include <stdio.h>
#include <string.h>

bool net_available(void) { return (link_features() & CLF_WEB) != 0; }

typedef struct {
  net_reply  *r;
  bool        done;
  bool        need;          /* the bridge asks for part of the request again */
  uint32_t    need_from;
  net_data_fn fn;
  void       *ctx;
  char       *out;           /* CLT_WEB_BODY goes here, by offset ... */
  size_t      cap, end;      /* ... up to cap; end: end of the last byte */
  uint32_t    base;          /* offset of out[0] */
} call_ctx;

static bool call_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  call_ctx *c = cx;
  net_reply *r = c->r;
  switch (ty) {
    case CLT_STREAM:
      if (c->fn) c->fn((const char *)p, len, c->ctx);
      return true;
    case CLT_WEB_HEAD: {
      ClaudeLinkWebHead h;
      if (len < sizeof(h)) return true;
      memcpy(&h, p, sizeof(h));
      r->status = h.status;
      memcpy(r->type, h.type, sizeof(r->type));
      r->type[sizeof(r->type) - 1] = 0;
      return true;
    }
    case CLT_WEB_BODY: {
      uint32_t off;
      if (len < sizeof(off)) return true;
      memcpy(&off, p, sizeof(off));
      size_t n = len - sizeof(off);
      if (c->fn) c->fn((const char *)p + sizeof(off), n, c->ctx);
      if (!c->out || off < c->base || off - c->base >= c->cap) return true;
      off -= c->base;
      if (n > c->cap - off) n = c->cap - off;
      memcpy(c->out + off, p + sizeof(uint32_t), n);
      if (off + n > c->end) c->end = off + n;
      return true;
    }
    case CLT_WEB_NEED:
      if (len >= 4) memcpy(&c->need_from, p, 4);
      c->need = c->done = true;
      return false;
    case CLT_RESULT: {
      ClaudeLinkResult s;
      memset(&s, 0, sizeof(s));
      memcpy(&s, p, len < sizeof(s) ? len : sizeof(s));
      r->total = s.total_text_bytes;
      if (s.http_status) r->status = s.http_status;
      r->stop = s.reserved;
      r->ok = c->done = true;
      return false;
    }
    case CLT_ERR: {
      ClaudeLinkErr e;
      memset(&e, 0, sizeof(e));
      memcpy(&e, p, len < sizeof(e) ? len : sizeof(e));
      e.msg[sizeof(e.msg) - 1] = 0;
      r->err = e.code;
      if (e.code == CLE_HTTP) r->status = e.detail;
      memcpy(r->errmsg, e.msg, sizeof(r->errmsg));
      c->done = true;
      return false;
    }
    default:
      return true;
  }
}

static void wait_answer(call_ctx *c, uint32_t timeout_ms) {
  link_pump(call_cb, c, timeout_ms);
  if (c->done) return;
  c->r->err = CLE_TIMEOUT;
  snprintf(c->r->errmsg, sizeof(c->r->errmsg), "no answer from the bridge");
}

bool net_call(uint8_t type, const void *payload, uint16_t len, uint32_t timeout_ms, net_reply *r) {
  net_reply mine;
  if (!r) r = &mine;
  memset(r, 0, sizeof(*r));
  call_ctx c = { .r = r };
  link_send(type, payload, len);
  wait_answer(&c, timeout_ms);
  return r->ok;
}

size_t net_text(uint8_t type, const void *payload, uint16_t len, char *out, size_t cap, net_reply *r) {
  net_reply mine;
  if (!r) r = &mine;
  memset(r, 0, sizeof(*r));
  memset(out, 0, cap);
  call_ctx c = { .r = r, .out = out, .cap = cap - 1 };
  link_send(type, payload, len);
  wait_answer(&c, 5000);
  return c.end;
}

/* Back held down while waiting: tell the bridge to stop. Its CLT_ERR
 * ("cancelled") then ends the request. */
static bool g_cancelled;
static bool watch_back(void) {
  if (!g_cancelled && eadk_keyboard_key_down(eadk_keyboard_scan(), eadk_key_back)) {
    g_cancelled = true;
    link_send(CLT_API_CANCEL, NULL, 0);
  }
  return true;
}

/* The request is one block to the bridge, but three pieces here. */
typedef struct { const char *p[3]; uint32_t n[3], total; } block;

static void put_from(const block *b, uint32_t from) {
  uint8_t f[4 + CLAUDE_WEB_CHUNK];
  while (from < b->total) {
    uint32_t want = b->total - from < CLAUDE_WEB_CHUNK ? b->total - from : CLAUDE_WEB_CHUNK;
    uint32_t got = 0, start = 0;
    memcpy(f, &from, 4);
    for (int i = 0; i < 3; start += b->n[i++]) {
      while (got < want && from + got >= start && from + got < start + b->n[i]) {
        uint32_t at = from + got - start, k = b->n[i] - at;
        if (k > want - got) k = want - got;
        memcpy(f + 4 + got, b->p[i] + at, k);
        got += k;
      }
    }
    link_send(CLT_WEB_PUT, f, (uint16_t)(4 + want));
    from += want;
  }
}

bool net_send(const net_request *q, net_data_fn fn, void *ctx, net_reply *r) {
  const char *headers = q->headers ? q->headers : "";
  block b = { { q->url, headers, q->body },
              { (uint32_t)strlen(q->url), (uint32_t)strlen(headers), q->body ? q->body_len : 0 }, 0 };
  b.total = b.n[0] + b.n[1] + b.n[2];

  ClaudeLinkWebOpen o;
  memset(&o, 0, sizeof(o));
  strncpy(o.method, q->method ? q->method : b.n[2] ? "POST" : "GET", sizeof(o.method) - 1);
  o.sink = q->sink;
  o.flags = q->flags;
  o.timeout_s = q->timeout_s;
  o.url_len = (uint16_t)b.n[0];
  o.headers_len = (uint16_t)b.n[1];
  o.body_len = b.n[2];
  o.max_reply = q->max_reply;
  if (!net_call(CLT_WEB_OPEN, &o, sizeof(o), 3000, r)) return false;

  uint32_t from = 0;
  g_cancelled = false;
  for (int attempt = 0; attempt < 8; attempt++) {
    memset(r, 0, sizeof(*r));
    call_ctx c = { .r = r, .fn = fn, .ctx = ctx };
    put_from(&b, from);
    link_send(CLT_WEB_SEND, NULL, 0);
    /* While the server is slow the bridge says so every 5 s. */
    link_set_idle(watch_back);
    wait_answer(&c, 20000);
    link_set_idle(NULL);
    if (!c.need) {
      /* The key press that cancelled must not also close the next screen. */
      if (g_cancelled) { int32_t t = 50; while (eadk_event_get(&t) == eadk_event_back) t = 50; }
      return r->ok;
    }
    from = c.need_from;
  }
  snprintf(r->errmsg, sizeof(r->errmsg), "the request did not get through");
  r->err = CLE_TIMEOUT;
  return false;
}

size_t net_read(uint32_t offset, void *out, size_t len) {
  net_reply r;
  memset(&r, 0, sizeof(r));
  ClaudeLinkWebRead q = { .offset = offset, .len = (uint32_t)len };
  call_ctx c = { .r = &r, .out = out, .cap = len, .base = offset };
  link_send(CLT_WEB_READ, &q, sizeof(q));
  wait_answer(&c, 5000);
  return r.ok ? c.end : 0;
}

int net_json(const char *paths, char *out, size_t cap) {
  net_reply r;
  size_t n = net_text(CLT_WEB_JSON, paths, (uint16_t)strlen(paths), out, cap, &r);
  if (!r.ok) return 0;
  int values = 1;
  for (size_t i = 0; i < n; i++)
    if ((uint8_t)out[i] == CLAUDE_WEB_JSON_SEP) { out[i] = 0; values++; }
  return values;
}

/* ---- settings ---- */
typedef struct { ClaudeLinkCfg cfg; bool got; } cfg_ctx;

static bool cfg_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  cfg_ctx *c = cx;
  if (ty == CLT_CFG_SET && len >= sizeof(c->cfg)) {
    memcpy(&c->cfg, p, sizeof(c->cfg));
    c->got = true;
    return false;
  }
  return ty != CLT_ERR;
}

bool net_cfg_get(const char *key, int32_t *value) {
  if (!(link_features() & CLF_CONFIG)) return false;
  cfg_ctx c;
  memset(&c, 0, sizeof(c));
  strncpy(c.cfg.key, key, sizeof(c.cfg.key) - 1);
  link_send(CLT_CFG_GET, &c.cfg, sizeof(c.cfg));
  link_pump(cfg_cb, &c, 1500);
  if (c.got) *value = c.cfg.value;
  return c.got;
}

bool net_cfg_set(const char *key, int32_t value) {
  ClaudeLinkCfg c;
  memset(&c, 0, sizeof(c));
  strncpy(c.key, key, sizeof(c.key) - 1);
  c.value = value;
  return net_call(CLT_CFG_SET, &c, sizeof(c), 2000, NULL);
}
