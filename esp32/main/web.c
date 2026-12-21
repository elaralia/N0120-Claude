/* web.c — web requests written by the calculator (CLT_WEB_*, claude_link.h).
 *
 * The calculator uploads URL, headers and body; this file only opens the TLS
 * connection, sends them and hands the reply back in one of three ways:
 * streamed as it comes, held in PSRAM (to be read in parts, searched as JSON,
 * or decoded as a picture), or, for the Messages API, reduced to its text.
 * New features can therefore be written entirely in calculator apps.
 *
 * One HTTP client is kept between requests. Asking the same server again
 * resumes its TLS session, which skips the certificate check and a round
 * trip. */
#include "ext.h"
#include "api_client.h"
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "certs.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include "claude_link.h"
#include "../../pico/src/base64.h"
#include "../../pico/src/bridge.h"
#include "../../pico/src/camera.h"
#include "../../pico/src/claude_api.h"
#include "../../pico/src/gallery.h"
#include "../../pico/src/link.h"
#include "../../pico/src/sse_parse.h"
#include "../../pico/src/wifi.h"
#include "../../pico/src/xkcd.h"
#include "pico/stdlib.h"

static const char *TAG = "web";

#define USER_AGENT      "N0120-Claude/2"
#define KEY_HOST        "https://api.anthropic.com/"
#define CONNECT_MS      15000
#define UPLOAD_MS       20000
#define POLL_MS         1000
#define KEEPALIVE_MS    5000
#define DEFAULT_REPLY   (1024u * 1024u)
#define MAX_REPLY       (4u * 1024u * 1024u)
#define PSRAM_SPARE     (512u * 1024u)
#define MAX_REDIRECTS   5
#define ERROR_BODY_MAX  4096u

/* ---- the request being uploaded ---- */
static ClaudeLinkWebOpen g_open;
static uint8_t *g_req;                /* url | headers | body, PSRAM */
static uint32_t g_req_len, g_req_next;
static bool     g_have_open;

/* ---- the reply being held ---- */
static uint8_t *g_body;               /* PSRAM; one spare byte for a NUL */
static size_t   g_len, g_cap;
static char     g_type[64];
static int      g_status;
static bool     g_chunked;            /* esp_http_client says so for any reply
                                       * without a length; this is the header */

/* ---- the client kept for TLS session resumption ---- */
static esp_http_client_handle_t g_client;
static char g_client_host[128];       /* scheme://host[:port] it last used */

static void *ps(size_t n) { return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM); }

static void drop_body(void) {
  heap_caps_free(g_body);
  g_body = NULL;
  g_len = g_cap = 0;
  g_type[0] = 0;
  g_status = 0;
}

/* Grow the held reply. false: too big, or no memory. */
static bool hold(const uint8_t *d, size_t n, size_t max) {
  if (g_len + n > max) return false;
  if (g_len + n + 1 > g_cap) {
    size_t cap = g_cap ? g_cap : 8192;
    while (cap < g_len + n + 1) cap *= 2;
    if (cap > max + 1) cap = max + 1;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < cap - g_cap + PSRAM_SPARE) return false;
    uint8_t *nb = heap_caps_realloc(g_body, cap, MALLOC_CAP_SPIRAM);
    if (!nb) return false;
    g_body = nb;
    g_cap = cap;
  }
  memcpy(g_body + g_len, d, n);
  g_len += n;
  g_body[g_len] = 0;
  return true;
}

/* ---- upload from the calculator ---- */

void web_open(const uint8_t *p, uint16_t len) {
  g_have_open = false;
  if (len < sizeof(g_open)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short web request"); return; }
  memcpy(&g_open, p, sizeof(g_open));
  g_open.method[sizeof(g_open.method) - 1] = 0;
  uint64_t total = (uint64_t)g_open.url_len + g_open.headers_len + g_open.body_len;
  if (g_open.url_len < 8 || g_open.sink > CLW_SINK_CLAUDE) {
    bridge_send_err(CLE_BAD_REQUEST, 0, "bad web request");
    return;
  }
  if (total > CLAUDE_WEB_REQ_MAX) { bridge_send_err(CLE_BAD_REQUEST, 0, "web request too large"); return; }
  heap_caps_free(g_req);
  g_req = ps((size_t)total + 1);
  if (!g_req) { bridge_send_err(CLE_OOM, 0, "out of memory"); return; }
  g_req_len = (uint32_t)total;
  g_req_next = 0;
  g_have_open = true;
  bridge_send_result(0, 0, 0);
}

/* Only the next piece counts; after a gap, CLT_WEB_SEND asks for the rest. */
void web_put(const uint8_t *p, uint16_t len) {
  uint32_t off;
  if (!g_have_open || len < sizeof(off)) return;
  memcpy(&off, p, sizeof(off));
  uint32_t n = len - (uint32_t)sizeof(off);
  if (off != g_req_next || n > g_req_len - off) return;
  memcpy(g_req + off, p + sizeof(off), n);
  g_req_next += n;
}

/* ---- talking to the calculator while the server is slow ---- */

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static int64_t g_last_sign;

static void sign_of_life(void) {
  int64_t t = now_ms();
  if (t - g_last_sign < KEEPALIVE_MS) return;
  g_last_sign = t;
  link_send(CLT_PONG, NULL, 0);
}

static bool cancelled(void) {
  sign_of_life();
  return bridge_poll_cancel();
}

static void send_body(const uint8_t *d, size_t n, uint32_t offset) {
  static uint8_t frame[4 + CLAUDE_WEB_CHUNK];
  while (n) {
    size_t k = n < CLAUDE_WEB_CHUNK ? n : CLAUDE_WEB_CHUNK;
    memcpy(frame, &offset, 4);
    memcpy(frame + 4, d, k);
    link_send(CLT_WEB_BODY, frame, (uint16_t)(4 + k));
    sleep_ms(bridge_pace_ms());
    d += k; n -= k; offset += (uint32_t)k;
  }
}

static void send_head(uint32_t body_len, uint16_t w, uint16_t h) {
  ClaudeLinkWebHead hd;
  memset(&hd, 0, sizeof(hd));
  hd.status = (uint16_t)g_status;
  hd.w = w;
  hd.h = h;
  hd.body_len = body_len;
  snprintf(hd.type, sizeof(hd.type), "%s", g_type);
  link_send(CLT_WEB_HEAD, &hd, sizeof(hd));
}

/* ---- the request itself ---- */

/* "https://host:port" of a URL into out; false if it is not http(s). */
static bool host_of(const char *url, char *out, size_t cap) {
  size_t start = strncasecmp(url, "https://", 8) == 0 ? 8
               : strncasecmp(url, "http://", 7) == 0 ? 7 : 0;
  if (!start) return false;
  size_t n = start + strcspn(url + start, "/?#");
  /* No user:password@ part: it would make the host ambiguous. */
  if (n == start || n >= cap || memchr(url + start, '@', n - start)) return false;
  memcpy(out, url, n);
  out[n] = 0;
  return true;
}

static esp_err_t on_event(esp_http_client_event_t *ev) {
  if (ev->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(ev->header_key, "content-type") == 0)
    snprintf(g_type, sizeof(g_type), "%s", ev->header_value);
  if (ev->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(ev->header_key, "transfer-encoding") == 0)
    g_chunked = strcasecmp(ev->header_value, "chunked") == 0;
  return ESP_OK;
}

static bool method_of(const char *m, esp_http_client_method_t *out) {
  static const struct { const char *name; esp_http_client_method_t id; } k[] = {
    { "GET", HTTP_METHOD_GET },     { "POST", HTTP_METHOD_POST },
    { "PUT", HTTP_METHOD_PUT },     { "PATCH", HTTP_METHOD_PATCH },
    { "DELETE", HTTP_METHOD_DELETE }, { "HEAD", HTTP_METHOD_HEAD },
  };
  for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++)
    if (strcasecmp(m, k[i].name) == 0) { *out = k[i].id; return true; }
  return false;
}

/* The kept client, or a new one when the server changes. */
static esp_http_client_handle_t client_for(const char *url, const char *host) {
  if (g_client && strcmp(host, g_client_host) == 0) {
    /* This drops the client's own headers as well: put them back. */
    esp_http_client_delete_all_headers(g_client);
    esp_http_client_set_header(g_client, "User-Agent", USER_AGENT);
    esp_http_client_set_header(g_client, "Host", strstr(host, "://") + 3);
    if (esp_http_client_set_url(g_client, url) == ESP_OK) return g_client;
  }
  if (g_client) { esp_http_client_cleanup(g_client); g_client = NULL; }
  esp_http_client_config_t cfg = {
    .url = url,
    .crt_bundle_attach = certs_attach,
    .timeout_ms = CONNECT_MS,
    .buffer_size = 4096,
    .buffer_size_tx = 4096,            /* URL and headers must fit */
    .event_handler = on_event,
    .disable_auto_redirect = true,
    .save_client_session = true,
    .user_agent = USER_AGENT,
  };
  g_client = esp_http_client_init(&cfg);
  snprintf(g_client_host, sizeof(g_client_host), "%s", g_client ? host : "");
  return g_client;
}

/* The next request starts from scratch, certificate check included. */
void web_forget(void) {
  if (g_client) esp_http_client_cleanup(g_client);
  g_client = NULL;
}

/* Apply the calculator's "Name: value" lines. After a redirect to another
 * server (`foreign`), credentials stay behind. */
static void set_headers(esp_http_client_handle_t h, char *lines, bool foreign) {
  char *save = NULL;
  for (char *l = strtok_r(lines, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
    char *colon = strchr(l, ':');
    if (!colon) continue;
    *colon = 0;
    const char *v = colon + 1;
    while (*v == ' ') v++;
    /* The length and host follow from the request itself. */
    if (strcasecmp(l, "content-length") == 0 || strcasecmp(l, "host") == 0 ||
        strcasecmp(l, "transfer-encoding") == 0) continue;
    if (foreign && (strcasecmp(l, "authorization") == 0 || strcasecmp(l, "cookie") == 0 ||
                    strcasecmp(l, "x-api-key") == 0)) continue;
    esp_http_client_set_header(h, l, v);
  }
}

typedef struct {
  esp_http_client_handle_t h;
  size_t sent, total;
  unsigned quarter;
} upload;

/* 0 or a CLE_* code. */
static int put_bytes(upload *u, const uint8_t *d, size_t n) {
  while (n) {
    if (cancelled()) return CLE_CANCELLED;
    size_t k = n < 1024 ? n : 1024;    /* one write, one TLS record */
    int w = esp_http_client_write(u->h, (const char *)d, (int)k);
    if (w == 0) return CLE_TIMEOUT;
    if (w < 0 || (size_t)w != k) return CLE_TLS;
    d += k; n -= k; u->sent += k;
    unsigned q = (unsigned)(u->sent * 4u / (u->total ? u->total : 1u));
    if (u->total > 32768u && q != u->quarter) {
      char line[48];
      snprintf(line, sizeof(line), "uploading %u%%", q * 25u);
      bridge_log(line);
    }
    u->quarter = q;
  }
  return 0;
}

/* Send the body, with the held photo in place of the marker byte. */
static int put_body(upload *u, const uint8_t *body, size_t len,
                    const uint8_t *mark, const uint8_t *jpeg, size_t jpeg_len) {
  if (!mark) return put_bytes(u, body, len);
  int rc = put_bytes(u, body, (size_t)(mark - body));
  b64_stream bs;
  b64_init(&bs);
  char out[1024 + 4];
  for (size_t off = 0; off < jpeg_len && rc == 0; off += 768) {
    size_t k = jpeg_len - off < 768 ? jpeg_len - off : 768;
    rc = put_bytes(u, (const uint8_t *)out, b64_update(&bs, jpeg + off, k, out));
  }
  if (rc == 0) rc = put_bytes(u, (const uint8_t *)out, b64_final(&bs, out));
  if (rc == 0) rc = put_bytes(u, mark + 1, len - (size_t)(mark + 1 - body));
  return rc;
}

static void stream_text(const char *text, size_t len, void *user) {
  *(uint32_t *)user += (uint32_t)len;
  while (len) {
    size_t k = len < CLAUDE_LINK_MAX_PAYLOAD ? len : CLAUDE_LINK_MAX_PAYLOAD;
    link_send(CLT_STREAM, text, (uint16_t)k);
    text += k; len -= k;
  }
}

/* What the Messages API says went wrong, for the calculator's screen. */
static void api_error_text(char *out, size_t cap) {
  snprintf(out, cap, "api http error");
  cJSON *o = g_body ? cJSON_ParseWithLength((const char *)g_body, g_len) : NULL;
  const cJSON *e = cJSON_GetObjectItemCaseSensitive(o, "error");
  const cJSON *m = cJSON_GetObjectItemCaseSensitive(e, "message");
  if (cJSON_IsString(m) && m->valuestring) snprintf(out, cap, "%s", m->valuestring);
  cJSON_Delete(o);
}

static const char *fail_text(int e) {
  switch (e) {
    case CLE_CANCELLED: return "cancelled";
    case CLE_TIMEOUT:   return "timed out";
    case CLE_OOM:       return "out of memory";
    default:            return "could not reach the server";
  }
}

typedef struct {
  int      err;                        /* CLE_* */
  uint32_t total;                      /* bytes handed to the calculator */
  uint16_t stop;                       /* CLW_STOP_* */
} outcome;

static outcome run(const char *url0, const char *headers, const uint8_t *body, size_t body_len,
                   const uint8_t *mark, const uint8_t *jpeg, size_t jpeg_len) {
  outcome r = { 0, 0, 0 };
  char host[128], first_host[128];
  esp_http_client_method_t method;
  if (!host_of(url0, first_host, sizeof(first_host)) || !method_of(g_open.method, &method)) {
    r.err = CLE_BAD_REQUEST;
    return r;
  }
  const int64_t quiet_ms = (g_open.timeout_s ? g_open.timeout_s : 60) * 1000LL;
  const bool redirects = !(g_open.flags & (CLW_F_NO_REDIRECT | CLW_F_API_KEY));
  uint32_t max = g_open.max_reply ? g_open.max_reply : DEFAULT_REPLY;
  if (max > MAX_REPLY) max = MAX_REPLY;
  size_t send_len = body_len;
  if (mark) send_len += b64_encoded_len(jpeg_len) - 1;

  char *url = strdup(url0);
  esp_http_client_handle_t h = NULL;
  static claude_stream_parser parser;
  if (!url) { r.err = CLE_OOM; return r; }

  esp_wifi_set_ps(WIFI_PS_NONE);       /* full speed while connecting and sending */
  for (int hop = 0;; hop++) {
    if (!host_of(url, host, sizeof(host))) { r.err = CLE_BAD_REQUEST; goto out; }
    h = client_for(url, host);
    char *lines = strdup(headers);
    if (!h || !lines) { free(lines); r.err = CLE_OOM; goto out; }
    esp_http_client_set_method(h, method);
    esp_http_client_set_timeout_ms(h, CONNECT_MS);
    set_headers(h, lines, strcmp(host, first_host) != 0);
    free(lines);
    if (g_open.flags & CLW_F_API_KEY) esp_http_client_set_header(h, "x-api-key", claude_api_key());
    g_type[0] = 0;
    g_chunked = false;

    esp_err_t e = esp_http_client_open(h, (int)send_len);
    if (e != ESP_OK) {
      ESP_LOGW(TAG, "open: %s", esp_err_to_name(e));
      r.err = CLE_TLS;
      goto out;
    }
    if (send_len) {
      esp_http_client_set_timeout_ms(h, UPLOAD_MS);
      upload u = { h, 0, send_len, 0 };
      r.err = put_body(&u, body, body_len, mark, jpeg, jpeg_len);
      if (r.err) goto out;
    }
    /* Short read timeouts from here, to notice a cancel. */
    esp_http_client_set_timeout_ms(h, POLL_MS);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    int64_t deadline = now_ms() + quiet_ms;
    for (;;) {
      int64_t n = esp_http_client_fetch_headers(h);
      if (n >= 0) break;
      if (n != -ESP_ERR_HTTP_EAGAIN) {
        ESP_LOGW(TAG, "no reply headers (%lld, errno %d)", (long long)n, esp_http_client_get_errno(h));
        r.err = CLE_TLS;
        goto out;
      }
      if (cancelled()) { r.err = CLE_CANCELLED; goto out; }
      if (now_ms() > deadline) { r.err = CLE_TIMEOUT; goto out; }
    }
    g_status = esp_http_client_get_status_code(h);
    const bool moved = g_status == 301 || g_status == 302 || g_status == 303 ||
                       g_status == 307 || g_status == 308;
    if (!moved || !redirects || hop >= MAX_REDIRECTS ||
        esp_http_client_set_redirection(h) != ESP_OK) break;

    /* Follow it: read the new address back, and ask there afresh. */
    char *next = malloc(1024);
    if (!next || esp_http_client_get_url(h, next, 1024) != ESP_OK) { free(next); r.err = CLE_OOM; goto out; }
    esp_http_client_close(h);
    free(url);
    url = next;
    if (method == HTTP_METHOD_POST && g_status <= 303) {
      method = HTTP_METHOD_GET;
      send_len = body_len = 0;
      mark = NULL;
    }
    if (strncasecmp(first_host, "https", 5) == 0 && strncasecmp(url, "https", 5) != 0) {
      r.err = CLE_TLS;                 /* never step down from https */
      goto out;
    }
    esp_wifi_set_ps(WIFI_PS_NONE);
  }

  const bool ok2xx = g_status >= 200 && g_status < 300;
  const bool claude = g_open.sink == CLW_SINK_CLAUDE && ok2xx;
  const bool stream = g_open.sink == CLW_SINK_STREAM;
  if (g_open.sink == CLW_SINK_CLAUDE && !ok2xx) max = ERROR_BODY_MAX;
  if (claude) claude_stream_parser_init(&parser, 0, stream_text, &r.total);
  if (stream) {
    int64_t cl = esp_http_client_get_content_length(h);
    send_head(cl > 0 ? (uint32_t)cl : 0xFFFFFFFFu, 0, 0);
  }

  static char buf[4096];
  int64_t deadline = now_ms() + quiet_ms;
  const bool bodiless = method == HTTP_METHOD_HEAD || g_status == 204 || g_status == 304;
  while (!bodiless && !(claude && parser.stopped)) {
    int n = esp_http_client_read(h, buf, sizeof(buf));
    if (n == 0) {
      /* The end, or cut off: only a stated length or chunks can tell. */
      if (!claude && (g_chunked || esp_http_client_get_content_length(h) > 0) &&
          !esp_http_client_is_complete_data_received(h))
        { ESP_LOGW(TAG, "reply cut short"); r.err = CLE_TLS; }
      break;
    }
    if (n < 0 && n != -ESP_ERR_HTTP_EAGAIN) {
      ESP_LOGW(TAG, "reply broke off (%d, errno %d)", n, esp_http_client_get_errno(h));
      r.err = CLE_TLS;
      goto out;
    }
    if (cancelled()) { r.err = CLE_CANCELLED; goto out; }
    if (n < 0) {
      if (now_ms() > deadline) { r.err = CLE_TIMEOUT; goto out; }
      continue;
    }
    deadline = now_ms() + quiet_ms;
    if (claude) {
      claude_stream_parser_feed(&parser, (const uint8_t *)buf, (size_t)n);
    } else if (stream) {
      size_t k = r.total + (size_t)n > max ? max - r.total : (size_t)n;
      send_body((const uint8_t *)buf, k, r.total);
      r.total += (uint32_t)k;
      if (k < (size_t)n) break;
    } else if (!hold((const uint8_t *)buf, (size_t)n, max)) {
      if (g_open.sink == CLW_SINK_CLAUDE) break;            /* enough of the error */
      r.err = CLE_OOM;
      goto out;
    }
  }
  if (claude) {
    if (parser.saw_error) r.err = CLE_HTTP;
    if (parser.paused) r.stop |= CLW_STOP_PAUSED;
    if (parser.truncated) r.stop |= CLW_STOP_TRUNCATED;
    if (parser.refused) r.stop |= CLW_STOP_REFUSED;
  } else if (g_open.sink == CLW_SINK_CLAUDE) {
    r.err = CLE_HTTP;                  /* its message is in the held reply */
  }

out:
  if (h) esp_http_client_close(h);     /* keeps the TLS session for next time */
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  free(url);
  return r;
}

void web_send(void) {
  if (!g_have_open) { bridge_send_err(CLE_BAD_REQUEST, 0, "no web request open"); return; }
  if (g_req_next < g_req_len) { link_send(CLT_WEB_NEED, &g_req_next, sizeof(g_req_next)); return; }
  if (!wifi_is_up()) { bridge_send_err(CLE_WIFI_DOWN, 0, "wifi not connected"); return; }

  /* Split the upload. The body keeps its place; the text parts are copied so
   * they can be NUL-terminated. */
  char *url = malloc(g_open.url_len + 1u), *headers = malloc(g_open.headers_len + 1u);
  if (!url || !headers) { free(url); free(headers); bridge_send_err(CLE_OOM, 0, "out of memory"); return; }
  memcpy(url, g_req, g_open.url_len);
  url[g_open.url_len] = 0;
  memcpy(headers, g_req + g_open.url_len, g_open.headers_len);
  headers[g_open.headers_len] = 0;
  const uint8_t *body = g_req + g_open.url_len + g_open.headers_len;

  const uint8_t *mark = NULL, *jpeg = NULL;
  size_t jpeg_len = 0;
  const char *bad = NULL;
  uint8_t code = CLE_BAD_REQUEST;
  if (g_open.flags & CLW_F_API_KEY) {
    if (strncmp(url, KEY_HOST, strlen(KEY_HOST)) != 0) bad = "the API key only goes to api.anthropic.com";
    else if (!claude_api_have_key()) { bad = "no api key set"; code = CLE_NO_API_KEY; }
  }
  if (!bad && (g_open.flags & CLW_F_PHOTO)) {
    mark = memchr(body, CLAUDE_WEB_PHOTO_MARK, g_open.body_len);
    jpeg = camera_held_jpeg(&jpeg_len);
    if (!mark) bad = "no place for the photo";
    else if (!jpeg) { bad = "no photo held - take one first"; code = CLE_CAMERA; }
  }
  if (bad) {
    bridge_send_err(code, 0, bad);
  } else {
    drop_body();
    g_last_sign = now_ms();
    bridge_begin_request();
    outcome r = run(url, headers, body, g_open.body_len, mark, jpeg, jpeg_len);
    bridge_end_request();
    if (r.err == CLE_HTTP) {
      char msg[96];
      if (g_status >= 200 && g_status < 300) snprintf(msg, sizeof(msg), "the reply broke off with an error");
      else api_error_text(msg, sizeof(msg));
      bridge_send_err(CLE_HTTP, (uint16_t)g_status, msg);
    } else if (r.err) {
      bridge_send_err((uint8_t)r.err, 0, r.err == CLE_OOM && g_open.sink == CLW_SINK_HOLD
                                             ? "the reply is too large" : fail_text(r.err));
      if (g_open.sink == CLW_SINK_HOLD) drop_body();
    } else {
      if (mark && !(g_open.flags & CLW_F_KEEP_PHOTO)) camera_discard();
      if (g_open.sink == CLW_SINK_HOLD) { r.total = (uint32_t)g_len; send_head(r.total, 0, 0); }
      bridge_send_result(r.total, (uint16_t)g_status, r.stop);
    }
  }
  /* The upload stays: CLT_WEB_SEND alone repeats it. */
  free(url);
  free(headers);
}

/* ---- the held reply ---- */

void web_read(const uint8_t *p, uint16_t len) {
  ClaudeLinkWebRead q;
  if (len < sizeof(q)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short read request"); return; }
  memcpy(&q, p, sizeof(q));
  if (!g_body || q.offset > g_len) { bridge_send_err(CLE_BAD_REQUEST, 0, "nothing held there"); return; }
  size_t n = g_len - q.offset;
  if (q.len && q.len < n) n = q.len;
  send_body(g_body + q.offset, n, q.offset);
  bridge_send_result((uint32_t)n, (uint16_t)g_status, 0);
}

/* Follow a path such as "posts[0].title" or "items.#" (the count). */
static const cJSON *follow(const cJSON *o, const char *path, size_t n, int *count) {
  size_t i = 0;
  *count = -1;
  while (o && i < n) {
    if (path[i] == '.') { i++; continue; }
    if (path[i] == '#') { *count = cJSON_GetArraySize(o); return o; }
    if (path[i] == '[') {
      int idx = 0;
      for (i++; i < n && path[i] >= '0' && path[i] <= '9' && idx < 1000000; i++)
        idx = idx * 10 + (path[i] - '0');
      while (i < n && path[i] != ']') i++;
      i++;
      o = cJSON_GetArrayItem(o, idx);
      continue;
    }
    char key[64];
    size_t k = 0;
    while (i < n && path[i] != '.' && path[i] != '[') {
      if (k < sizeof(key) - 1) key[k++] = path[i];
      i++;
    }
    key[k] = 0;
    o = cJSON_GetObjectItemCaseSensitive(o, key);
  }
  return o;
}

void web_json(const uint8_t *p, uint16_t len) {
  static char paths[CLAUDE_LINK_MAX_PAYLOAD + 1];
  if (!g_body) { bridge_send_err(CLE_BAD_REQUEST, 0, "no reply held"); return; }
  memcpy(paths, p, len);
  paths[len] = 0;
  cJSON *root = cJSON_ParseWithLength((const char *)g_body, g_len);
  if (!root) { bridge_send_err(CLE_BAD_REQUEST, 0, "the reply is not JSON"); return; }

  uint8_t *out = NULL;
  size_t n = 0, cap = 0;
  bool ok = true;
  const char *s = paths;
  for (bool first = true; ok; first = false) {
    size_t l = strcspn(s, "\n");
    int count;
    const cJSON *v = follow(root, s, l, &count);
    char num[16];
    char *made = NULL;
    const char *text = "";
    if (count >= 0) { snprintf(num, sizeof(num), "%d", count); text = num; }
    else if (cJSON_IsString(v)) text = v->valuestring;
    else if (v && !cJSON_IsNull(v)) { made = cJSON_PrintUnformatted(v); text = made ? made : ""; }
    size_t tl = strlen(text), need = n + tl + 1;
    if (need > cap) {
      cap = need * 2 + 256;
      uint8_t *nb = heap_caps_realloc(out, cap, MALLOC_CAP_SPIRAM);
      if (!nb) ok = false; else out = nb;
    }
    if (ok) {
      if (!first) out[n++] = CLAUDE_WEB_JSON_SEP;
      memcpy(out + n, text, tl);
      n += tl;
    }
    cJSON_free(made);
    if (!s[l]) break;
    s += l + 1;
  }
  cJSON_Delete(root);
  if (ok) { send_body(out, n, 0); bridge_send_result((uint32_t)n, (uint16_t)g_status, 0); }
  else bridge_send_err(CLE_OOM, 0, "out of memory");
  heap_caps_free(out);
}

void web_image(void) {
  if (!g_body) { bridge_send_err(CLE_BAD_REQUEST, 0, "no reply held"); return; }
  uint16_t w = 0, h = 0;
  uint8_t *file = g_body;
  size_t len = g_len;
  g_body = NULL;                       /* the decoder takes it over and frees it */
  int status = g_status;
  drop_body();
  g_status = status;
  if (xkcd_hold_image(file, len, &w, &h) != 0) { bridge_send_err(CLE_BAD_REQUEST, 0, xkcd_error()); return; }
  send_head(0, w, h);
  bridge_send_result(0, (uint16_t)status, 0);
}

/* The original JPEG of a photo, for copying photos to a computer or an app
 * that wants every pixel. */
void web_file(const uint8_t *p, uint16_t len) {
  ClaudeLinkFileRead q;
  const uint8_t *jpeg = NULL;
  size_t n = 0;
  if (len < sizeof(q)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short read request"); return; }
  memcpy(&q, p, sizeof(q));
  if (q.id == 0) {
    jpeg = camera_held_jpeg(&n);
    if (!jpeg) { bridge_send_err(CLE_CAMERA, 0, "no photo held - take one first"); return; }
  } else if (gallery_read(q.id, &jpeg, &n) != 0) {
    bridge_send_err(CLE_BAD_REQUEST, 0, gallery_error());
    return;
  }
  if (q.offset > n) { bridge_send_err(CLE_BAD_REQUEST, 0, "past the end"); return; }
  size_t k = n - q.offset;
  if (q.len && q.len < k) k = q.len;
  send_body(jpeg + q.offset, k, q.offset);
  bridge_send_result((uint32_t)n, 0, 0);
}

/* ---- small files for the bridge's own use (update manifests) ---- */

typedef struct { uint8_t *buf; size_t len, max; bool too_big; } small;

static esp_err_t on_small(esp_http_client_event_t *ev) {
  small *d = ev->user_data;
  if (ev->event_id != HTTP_EVENT_ON_DATA || d->too_big) return ESP_OK;
  int st = esp_http_client_get_status_code(ev->client);
  if (st >= 300 && st < 400) return ESP_OK;
  if (d->len + (size_t)ev->data_len > d->max) { d->too_big = true; return ESP_OK; }
  memcpy(d->buf + d->len, ev->data, (size_t)ev->data_len);
  d->len += (size_t)ev->data_len;
  return ESP_OK;
}

/* For the update manifest: added certificates (certs.c) do not count. */
int web_get_small(const char *url, size_t max, uint8_t **out, size_t *len) {
  small d = { ps(max + 1), 0, max, false };
  if (!d.buf) return -1;
  esp_http_client_config_t cfg = {
    .url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = CONNECT_MS,
    .buffer_size = 2048, .event_handler = on_small, .user_data = &d,
    .max_redirection_count = 5, .user_agent = USER_AGENT,
  };
  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  esp_err_t e = h ? esp_http_client_perform(h) : ESP_FAIL;
  int status = h ? esp_http_client_get_status_code(h) : 0;
  if (h) esp_http_client_cleanup(h);
  int rc = e != ESP_OK ? -1 : status != 200 ? (status ? status : -1) : d.too_big ? 413 : 0;
  if (rc) { heap_caps_free(d.buf); return rc; }
  d.buf[d.len] = 0;
  *out = d.buf;
  *len = d.len;
  return 0;
}
