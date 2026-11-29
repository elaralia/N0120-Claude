/* main.c — Pico W firmware entry point for the "Claude over Pico" bridge.
 *
 * Boot sequence:
 *   1. stdio + console UART (uart0 / USB) for debug.
 *   2. target UART link (uart1) up, so we can emit CLT_LOG early.
 *   3. SWD bring-up of the STM32H7 USART (best effort; failure is non-fatal —
 *      the user may have brought the USART up another way).
 *   4. CYW43 Wi-Fi init.
 *   5. cooperative main loop: decode link frames and dispatch them.
 *
 * The calculator is the initiator; this firmware is a pure responder. Each
 * request is answered by zero or more streamed frames and one terminal
 * CLT_RESULT / CLT_ERR, exactly as ../shared/claude_link.h prescribes.
 */

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"

#include "claude_link.h"
#include "board_config.h"
#include "link.h"
#include "swd.h"
#include "swd_bringup.h"
#include "wifi.h"
#include "claude_api.h"
#if WITH_CAMERA
#include "camera.h"
#endif

/* ---- shared state for in-flight request / cancellation ---- */
static volatile bool g_cancel     = false;
static volatile bool g_in_request = false;

/* Forward decl: the dispatcher re-enters via the cancel poll. */
static void dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user);

/* ---- logging: mirror to uart0/USB and to the link as CLT_LOG ---- */
static void log_line(const char *line) {
  printf("[pico] %s\n", line);
  link_log(line);
}

/* ---- small response helpers ---- */
static void send_hello(void) {
  ClaudeLinkHello h = {
    .version = CLAUDE_LINK_VERSION,
    .role = 1,                         /* Pico */
    .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
  };
  link_send(CLT_HELLO, &h, sizeof(h));
}

static void send_result(uint32_t total_text, uint16_t http_status) {
  ClaudeLinkResult res = {
    .total_text_bytes = total_text,
    .http_status = http_status,
    .reserved = 0,
  };
  link_send(CLT_RESULT, &res, sizeof(res));
}

static void send_err(uint8_t code, uint16_t detail, const char *msg) {
  ClaudeLinkErr e;
  memset(&e, 0, sizeof(e));
  e.code = code;
  e.detail = detail;
  if (msg) strncpy(e.msg, msg, sizeof(e.msg) - 1);
  link_send(CLT_ERR, &e, sizeof(e));
}

static const char *err_text(int cle) {
  switch (cle) {
    case CLE_WIFI_DOWN: return "wifi not connected";
    case CLE_WIFI_AUTH: return "wifi auth failed";
    case CLE_DNS:       return "dns lookup failed";
    case CLE_TLS:       return "tls/handshake failed";
    case CLE_HTTP:      return "api http error";
    case CLE_NO_API_KEY:return "no api key set";
    case CLE_TIMEOUT:   return "timed out";
    case CLE_OOM:       return "out of memory";
    case CLE_CANCELLED: return "cancelled";
    case CLE_BAD_REQUEST:return "bad request";
    case CLE_CAMERA:    return "camera error";
    default:            return "internal error";
  }
}

/* ---- Wi-Fi scan: one CLT_WIFI_AP per network ---- */
static void ap_cb(const char *ssid, int8_t rssi, uint8_t auth, uint8_t channel, void *user) {
  (void)user;
  ClaudeLinkWifiAp ap;
  memset(&ap, 0, sizeof(ap));
  strncpy(ap.ssid, ssid, sizeof(ap.ssid) - 1);
  ap.rssi = rssi;
  ap.auth = auth;
  ap.channel = channel;
  link_send(CLT_WIFI_AP, &ap, sizeof(ap));
}

/* ---- streamed reply text -> CLT_STREAM frames (split to max payload) ---- */
static void stream_cb(const char *text, size_t len, void *user) {
  (void)user;
  size_t off = 0;
  while (off < len) {
    size_t chunk = len - off;
    if (chunk > CLAUDE_LINK_MAX_PAYLOAD) chunk = CLAUDE_LINK_MAX_PAYLOAD;
    link_send(CLT_STREAM, text + off, (uint16_t)chunk);
    off += chunk;
  }
}

/* ---- cancellation poll: service the link so a CLT_API_CANCEL can arrive ---- */
static int cancel_cb(void *user) {
  (void)user;
  link_poll(dispatch, NULL);
  return g_cancel ? 1 : 0;
}

#if WITH_CAMERA
/* ---- image upload progress -> CLT_LOG (also keeps the calc's idle timer fed) ---- */
static void upload_cb(size_t sent, size_t total, void *user) {
  (void)user;
  char msg[48];
  snprintf(msg, sizeof(msg), "uploading image %u%%",
           (unsigned)(total ? (sent * 100u) / total : 100u));
  log_line(msg);
}

/* Gap after each preview frame. The calculator's USART runs without its RX
 * FIFO and draws each chunk as it arrives, so it needs a quiet line while it
 * draws; ~3 ms of this is still the Pico's 32-byte TX FIFO draining. Raise it
 * if the preview shows torn stripes. */
#ifndef CAM_PREVIEW_PACE_MS
#define CAM_PREVIEW_PACE_MS 12u
#endif

/* ---- CLT_CAM_CAPTURE: capture, hold the JPEG, stream the preview ---- */
static void handle_cam_capture(const uint8_t *payload, uint16_t len) {
  ClaudeLinkCamReq req = { .want_autofocus = 1 };
  if (len >= sizeof(req)) memcpy(&req, payload, sizeof(req));

  camera_photo ph;
  if (camera_take_photo(req.want_autofocus != 0, &ph) != 0) {
    send_err(CLE_CAMERA, 0, camera_error());
    return;
  }

  ClaudeLinkCamPreview info = {
    .width = CAM_PREVIEW_W,
    .height = CAM_PREVIEW_H,
    .format = ph.preview_format,
    .reserved = 0,
    .total_bytes = ph.preview_bytes,
    .jpeg_bytes = (uint32_t)ph.jpeg_len,
    .jpeg_width = ph.jpeg_w,
    .jpeg_height = ph.jpeg_h,
  };
  link_send(CLT_CAM_PREVIEW_INFO, &info, sizeof(info));
  sleep_ms(CAM_PREVIEW_PACE_MS);

  static uint8_t frame[CLAUDE_LINK_MAX_PAYLOAD];
  for (uint32_t off = 0; off < ph.preview_bytes; off += CLAUDE_CAM_PREVIEW_CHUNK) {
    uint32_t k = ph.preview_bytes - off;
    if (k > CLAUDE_CAM_PREVIEW_CHUNK) k = CLAUDE_CAM_PREVIEW_CHUNK;
    ClaudeLinkCamPreviewData hdr = { .offset = off };
    memcpy(frame, &hdr, sizeof(hdr));
    memcpy(frame + sizeof(hdr), ph.preview + off, k);
    link_send(CLT_CAM_PREVIEW_DATA, frame, (uint16_t)(sizeof(hdr) + k));
    sleep_ms(CAM_PREVIEW_PACE_MS);
  }

  send_result((uint32_t)ph.jpeg_len, 0);   /* total_text_bytes = JPEG bytes held */
}
#endif /* WITH_CAMERA */

/* ---- CLT_API_REQUEST handler ---- */
static void handle_api_request(const uint8_t *payload, uint16_t len) {
  if (len < sizeof(ClaudeLinkApiRequest)) {
    send_err(CLE_BAD_REQUEST, 0, "short api request");
    return;
  }
  /* Copy the header and prompt out of the decoder buffer FIRST: the cancel poll
   * re-feeds the same decoder during the request, which would otherwise clobber
   * these bytes mid-flight. */
  ClaudeLinkApiRequest hdr;
  memcpy(&hdr, payload, sizeof(hdr));
  hdr.model[sizeof(hdr.model) - 1] = '\0';

  uint16_t plen = hdr.prompt_len;
  uint16_t avail = (uint16_t)(len - sizeof(hdr));
  if (plen > avail) plen = avail;

  static char promptbuf[CLAUDE_LINK_MAX_PAYLOAD];
  if (plen > sizeof(promptbuf)) plen = sizeof(promptbuf);
  memcpy(promptbuf, payload + sizeof(hdr), plen);

  /* Photo attach: refuse rather than silently answer without the image. */
  const uint8_t *jpeg = NULL;
  size_t jpeg_len = 0;
  if (hdr.attach_image) {
#if WITH_CAMERA
    jpeg = camera_held_jpeg(&jpeg_len);
    if (!jpeg) { send_err(CLE_CAMERA, 0, "no photo held - take one first"); return; }
#else
    send_err(CLE_CAMERA, 0, "firmware built without camera");
    return;
#endif
  }

  if (!wifi_is_up()) {
    send_err(CLE_WIFI_DOWN, 0, err_text(CLE_WIFI_DOWN));
    return;
  }

  g_in_request = true;
  g_cancel = false;

  claude_request r;
  memset(&r, 0, sizeof(r));
  r.model = hdr.model;
  r.prompt = promptbuf;
  r.prompt_len = plen;
  r.max_tokens = hdr.max_tokens;
  r.stream = hdr.stream;
  r.on_text = stream_cb;
  r.should_cancel = cancel_cb;
  r.user = NULL;
  r.image_jpeg = jpeg;
  r.image_len = jpeg_len;
#if WITH_CAMERA
  if (jpeg) {
    char msg[48];
    snprintf(msg, sizeof(msg), "attaching photo (%u bytes)", (unsigned)jpeg_len);
    log_line(msg);
    r.on_upload = upload_cb;
  }
#endif

  claude_api_request(&r);

  g_in_request = false;

  if (r.error == CLE_NONE) {
#if WITH_CAMERA
    if (jpeg) camera_discard();   /* one photo, one request; kept on failure for a retry */
#endif
    send_result(r.total_text_bytes, r.http_status);
  } else {
    uint16_t detail = (r.error == CLE_HTTP) ? r.http_status : 0;
    send_err((uint8_t)r.error, detail, err_text(r.error));
  }
}

/* ---- the dispatcher ---- */
static void dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user) {
  (void)user;

  /* While a request is in flight (we are re-entered from the cancel poll), only
   * honour liveness and cancellation; defer everything else. */
  if (g_in_request) {
    switch (type) {
      case CLT_API_CANCEL: g_cancel = true; break;
      case CLT_PING:       link_send(CLT_PONG, NULL, 0); break;
      default: break;
    }
    return;
  }

  switch (type) {
    case CLT_HELLO:
      send_hello();
      link_send(CLT_PONG, NULL, 0);
      break;

    case CLT_PING:
      link_send(CLT_PONG, NULL, 0);
      break;

    case CLT_WIFI_SCAN: {
      int n = wifi_scan(ap_cb, NULL, 8000);
      if (n < 0) send_err(CLE_WIFI_DOWN, 0, "scan failed");
      else       send_result(0, 200);
      break;
    }

    case CLT_WIFI_CONNECT: {
      if (len < sizeof(ClaudeLinkWifiConnect)) { send_err(CLE_BAD_REQUEST, 0, "short connect"); break; }
      ClaudeLinkWifiConnect cc;
      memcpy(&cc, payload, sizeof(cc));
      cc.ssid[sizeof(cc.ssid) - 1] = '\0';
      cc.psk[sizeof(cc.psk) - 1] = '\0';
      /* Associate (blocking up to 15 s). The calc polls CLT_WIFI_STATUS for the
       * outcome, so we don't send a terminal frame here. */
      wifi_connect(cc.ssid, cc.psk, 15000);
      break;
    }

    case CLT_WIFI_STATUS: {
      wifi_status_t st;
      wifi_status(&st);
      ClaudeLinkWifiState ws;
      memset(&ws, 0, sizeof(ws));
      ws.phase = st.phase;
      memcpy(ws.ssid, st.ssid, sizeof(ws.ssid));
      memcpy(ws.ip, st.ip, sizeof(ws.ip));
      link_send(CLT_WIFI_STATE, &ws, sizeof(ws));
      break;
    }

    case CLT_WIFI_FORGET:
      wifi_forget();
      break;

    case CLT_API_KEY_SET:
      claude_api_set_key((const char *)payload, len);
      send_result(0, 0);           /* terminal OK; calc only checks the type */
      break;

    case CLT_API_REQUEST:
      handle_api_request(payload, len);
      break;

    case CLT_API_CANCEL:
      /* No request running; nothing to cancel. */
      break;

    case CLT_CAM_CAPTURE:
#if WITH_CAMERA
      handle_cam_capture(payload, len);
#else
      send_err(CLE_CAMERA, 0, "firmware built without camera");
#endif
      break;

    case CLT_CAM_DISCARD:
#if WITH_CAMERA
      camera_discard();
      send_result(0, 0);
#else
      send_err(CLE_CAMERA, 0, "firmware built without camera");
#endif
      break;

    default:
      /* CLT_PONG and unknown types: ignore. */
      break;
  }
}

/* ---- console UART (optional host debug log) ---- */
static void console_init(void) {
  uart_init(BOARD_CONSOLE_UART, BOARD_CONSOLE_UART_BAUD);
  gpio_set_function(BOARD_CONSOLE_UART_TX_PIN, GPIO_FUNC_UART);
  gpio_set_function(BOARD_CONSOLE_UART_RX_PIN, GPIO_FUNC_UART);
}

int main(void) {
  stdio_init_all();            /* USB-CDC (and uart0 if configured for stdio) */
  console_init();
  sleep_ms(200);               /* let USB enumerate before the first prints */

  printf("\n[pico] Claude-over-Pico bridge starting\n");

  /* Bring up the target UART link first so bring-up progress can be logged out
   * over CLT_LOG as well as the console. */
  link_init();

  /* SWD bring-up of the STM32H7 USART. Best effort: on failure we log and keep
   * running, since the USART may already be up by other means. */
  swd_bringup_set_log(log_line);
  uint32_t idcode = 0;
  int bg = swd_bringup_run(&idcode);
  if (bg == BRINGUP_DONE) {
    char msg[64];
    snprintf(msg, sizeof(msg), "SWD bring-up OK (DPIDR=0x%08lx)", (unsigned long)idcode);
    log_line(msg);
  } else {
    char msg[64];
    snprintf(msg, sizeof(msg), "SWD bring-up FAILED at step %d; continuing", -bg);
    log_line(msg);
  }

  /* Wi-Fi radio up (STA mode). */
  if (wifi_init() != 0) {
    log_line("CYW43 init failed: no Wi-Fi");
  } else {
    log_line("Wi-Fi radio ready");
  }

#if WITH_CAMERA
  /* Probe the camera (non-fatal: capture retries the probe). */
  camera_set_log(log_line);
  camera_selftest();
#endif

  log_line("ready; waiting for calculator");

  /* Cooperative main loop. */
  for (;;) {
    link_poll(dispatch, NULL);
#if PICO_CYW43_ARCH_POLL
    cyw43_arch_poll();
#endif
    sleep_ms(1);
  }
  /* not reached */
}
