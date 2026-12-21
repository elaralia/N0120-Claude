/* api_client.c — claude_api.h on ESP-IDF's esp_http_client.
 *
 * Unlike the Pico build:
 *   - TLS verifies api.anthropic.com against ESP-IDF's CA bundle.
 *   - Every body (text-only or with an image) is streamed through the shared
 *     claude_body.c, with the exact Content-Length computed up front.
 *   - esp_http_client removes the chunked transfer framing itself, so the shared
 *     SSE parser is fed the plain event stream (chunked = 0).
 * The reply is parsed by the shared sse_parse.c and handed to r->on_text in this
 * task, which is the one that owns the calculator UART.
 */
#include "../../pico/src/claude_api.h"
#include "../../pico/src/claude_body.h"
#include "../../pico/src/sse_parse.h"
#include "claude_link.h"   /* CLE_* */
#include "store.h"
#include "api_client.h"

#include <string.h>
#include "esp_http_client.h"
#include "certs.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "api";

#define API_URL     "https://api.anthropic.com/v1/messages"
#define API_VERSION "2023-06-01"

#define IO_TIMEOUT_MS      1000    /* per read while waiting, so cancel stays responsive */
/* Upload socket timeout. esp_http_client_write() reports a timeout as 0 and
 * drops the count of any bytes it had already sent in that call, so a timeout
 * during the upload can't be retried safely: it is a failure, and this must be
 * long enough never to trip on a slow-but-working link. */
#define UPLOAD_TIMEOUT_MS  20000
#define HEADERS_TIMEOUT_MS 60000   /* model thinking time before the first byte */
#define IDLE_TIMEOUT_MS    60000   /* no reply bytes for this long => timeout */
/* With the code execution tool, Python runs between bursts of the stream;
 * Claude Fable can think for minutes before writing. */
#define CODE_TIMEOUT_MS    180000

/* ---- API key ---- */
static char   g_api_key[200];
static size_t g_api_key_len = 0;

void claude_api_set_key(const char *key, size_t len) {
  if (len >= sizeof(g_api_key)) len = sizeof(g_api_key) - 1;
  memcpy(g_api_key, key, len);
  g_api_key[len] = '\0';
  g_api_key_len = len;
  store_set_api_key(g_api_key);
}
int  claude_api_have_key(void) { return g_api_key_len > 0; }
const char *claude_api_key(void) { return g_api_key; }
void claude_api_clear_key(void) {
  memset(g_api_key, 0, sizeof(g_api_key));
  g_api_key_len = 0;
  store_set_api_key(NULL);
}

/* Called once at boot from main.c. */
void claude_api_load_saved_key(void) {
  if (store_get_api_key(g_api_key, sizeof(g_api_key))) g_api_key_len = strlen(g_api_key);
}

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---- body writer: claude_body.c -> esp_http_client ---- */
typedef struct {
  esp_http_client_handle_t h;
  claude_request *r;
  size_t sent, total;
  unsigned last_quarter;
} body_writer;

static int body_write(void *ctx, const uint8_t *data, size_t len) {
  body_writer *bw = ctx;
  if (bw->r->should_cancel && bw->r->should_cancel(bw->r->user)) return CLE_CANCELLED;
  /* esp_http_client_write() loops internally until all `len` bytes are sent. */
  int n = esp_http_client_write(bw->h, (const char *)data, (int)len);
  if (n == 0) return CLE_TIMEOUT;
  if (n < 0 || (size_t)n != len) return CLE_TLS;
  bw->sent += len;
  if (bw->r->on_upload && bw->r->image_len) {
    unsigned q = (unsigned)((bw->sent * 4u) / (bw->total ? bw->total : 1u));
    if (q != bw->last_quarter) bw->r->on_upload(bw->sent, bw->total, bw->r->user);
    bw->last_quarter = q;
  }
  return 0;
}

/* ---- parser callback: forward text straight to the caller ---- */
static void on_text_fwd(const char *text, size_t len, void *user) {
  claude_request *r = user;
  if (r->on_text) r->on_text(text, len, r->user);
  r->total_text_bytes += (uint32_t)len;
}

static bool starts_with(const char *s, const char *prefix) {
  return s && strncmp(s, prefix, strlen(prefix)) == 0;
}

/* Models that take the server-side refusal fallback ("fallbacks":"default"):
 * a request a safety classifier declines is retried on another model. */
static bool takes_fallbacks(const char *model) {
  return starts_with(model, "claude-fable-5") ||
         starts_with(model, "claude-opus-5") ||
         starts_with(model, "claude-sonnet-5-5") ||
         starts_with(model, "claude-sonnet-5-6");
}

/* Claude Fable always thinks first and can take minutes on a hard question. */
static bool slow_model(const char *model) {
  return starts_with(model, "claude-fable-") || starts_with(model, "claude-mythos-");
}

static int request_once(claude_request *r, bool fallbacks);

int claude_api_request(claude_request *r) {
  if (!claude_api_have_key()) { r->error = CLE_NO_API_KEY; return -1; }
  if (!r->prompt || r->prompt_len == 0) { r->error = CLE_BAD_REQUEST; return -1; }
  const char *model = r->model ? r->model : "claude-sonnet-5-6";
  bool fallbacks = takes_fallbacks(model);
  int rc = request_once(r, fallbacks);
  /* Refused outright (400) before any text: try once more without the
   * fallback option, in case this account or model doesn't accept it. */
  if (rc != 0 && fallbacks && r->http_status == 400 && r->total_text_bytes == 0 &&
      r->error == CLE_HTTP) {
    ESP_LOGW(TAG, "400 with fallbacks; retrying without");
    rc = request_once(r, false);
  }
  return rc;
}

static int request_once(claude_request *r, bool fallbacks) {
  r->error = CLE_NONE;
  r->http_status = 0;
  r->total_text_bytes = 0;

  uint16_t maxtok = r->max_tokens;
  if (maxtok == 0) maxtok = 256;
  if (maxtok > CLAUDE_API_MAX_TOKENS_CEIL) maxtok = CLAUDE_API_MAX_TOKENS_CEIL;

  claude_body_params bp = {
    .model = r->model ? r->model : "claude-sonnet-5-6",
    .max_tokens = maxtok,
    .stream = r->stream,
    .system = r->system,
    .code_execution = r->code_execution,
    .fallbacks = fallbacks,
    .prompt = r->prompt,
    .prompt_len = r->prompt_len,
    .image = r->image_jpeg,
    .image_len = r->image_jpeg ? r->image_len : 0,
    .media_type = "image/jpeg",
  };
  const size_t body_len = claude_body_length(&bp);

  esp_http_client_config_t cfg = {
    .url = API_URL,
    .method = HTTP_METHOD_POST,
    .crt_bundle_attach = certs_attach,
    .timeout_ms = UPLOAD_TIMEOUT_MS,
    .buffer_size = 2048,
    .buffer_size_tx = 2048,
    .keep_alive_enable = false,
  };
  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  if (!h) { r->error = CLE_OOM; return -1; }
  esp_http_client_set_header(h, "x-api-key", g_api_key);
  esp_http_client_set_header(h, "anthropic-version", API_VERSION);
  esp_http_client_set_header(h, "content-type", "application/json");
  if (fallbacks) esp_http_client_set_header(h, "anthropic-beta", "server-side-fallback-2026-07-01");
  esp_http_client_set_header(h, "accept", r->stream ? "text/event-stream" : "application/json");

  static claude_stream_parser parser;
  claude_stream_parser_init(&parser, 0, on_text_fwd, r);

  /* Connect (DNS + TCP + TLS with certificate check) and send the headers. */
  esp_err_t oe = esp_http_client_open(h, (int)body_len);
  if (oe != ESP_OK) {
    ESP_LOGE(TAG, "open: %s", esp_err_to_name(oe));
    r->error = CLE_TLS;
    goto out;
  }

  body_writer bw = { h, r, 0, body_len, 0 };
  int be = claude_body_stream(&bp, body_write, &bw);
  if (be != 0) { r->error = be; goto out; }

  esp_http_client_set_timeout_ms(h, IO_TIMEOUT_MS);   /* reads: short, to poll cancel */

  /* Wait for the response headers, polling for cancel between socket timeouts. */
  const bool slow = r->code_execution || slow_model(bp.model);
  const int64_t idle_ms = slow ? CODE_TIMEOUT_MS : IDLE_TIMEOUT_MS;
  int64_t deadline = now_ms() + (slow ? CODE_TIMEOUT_MS : HEADERS_TIMEOUT_MS);
  for (;;) {
    int64_t hl = esp_http_client_fetch_headers(h);
    if (hl >= 0) break;
    if (hl != -ESP_ERR_HTTP_EAGAIN) { r->error = CLE_TLS; goto out; }
    if (r->should_cancel && r->should_cancel(r->user)) { r->error = CLE_CANCELLED; goto out; }
    if (now_ms() > deadline) { r->error = CLE_TIMEOUT; goto out; }
  }
  r->http_status = (uint16_t)esp_http_client_get_status_code(h);

  /* Body: SSE events (or a JSON error object on non-2xx). */
  static char buf[1024];
  deadline = now_ms() + idle_ms;
  while (!parser.stopped) {
    int n = esp_http_client_read(h, buf, sizeof(buf));
    if (n > 0) {
      claude_stream_parser_feed(&parser, (const uint8_t *)buf, (size_t)n);
      deadline = now_ms() + idle_ms;
      continue;
    }
    if (n != -ESP_ERR_HTTP_EAGAIN) break;            /* 0: done; other <0: closed/error */
    if (r->should_cancel && r->should_cancel(r->user)) { r->error = CLE_CANCELLED; goto out; }
    if (now_ms() > deadline) { r->error = CLE_TIMEOUT; goto out; }
  }

  if (parser.saw_error || r->http_status < 200 || r->http_status >= 300) {
    r->error = CLE_HTTP;
  } else if (parser.paused) {
    /* Server tools stopped after their limit of rounds; continuing would
     * mean sending the whole reply back, which this bridge doesn't keep. */
    static const char note[] = "\n[Stopped early: the computation took too many "
                               "steps. Try a smaller question.]\n";
    on_text_fwd(note, sizeof(note) - 1, r);
  } else if (parser.refused) {
    static const char note[] = "\n[Claude declined this request.]\n";
    on_text_fwd(note, sizeof(note) - 1, r);
  } else if (parser.truncated) {
    static const char note[] = "\n[Reply cut off at the length limit.]\n";
    on_text_fwd(note, sizeof(note) - 1, r);
  }

out:
  esp_http_client_close(h);
  esp_http_client_cleanup(h);
  return r->error == CLE_NONE ? 0 : -1;
}
