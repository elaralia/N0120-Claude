/* bridge.c — The calculator-facing message dispatcher, shared by every bridge
 * board: the Pico 2 W firmware (this directory) and the ESP32-S3 firmware
 * (../../esp32), which compiles this file unchanged.
 *
 * It only talks to portable interfaces, each implemented once per board:
 *   link.h        framed UART to the calculator
 *   wifi.h        scan / connect / status
 *   claude_api.h  HTTPS request to the Messages API, streamed reply
 *   camera.h      (WITH_CAMERA) take/hold/discard a photo + preview
 *   gallery.h     (WITH_GALLERY) saved photos for the Photos app
 * plus sleep_ms() from "pico/stdlib.h" (a shim on the ESP32).
 *
 * Every request is answered by zero or more streamed frames and exactly one
 * terminal CLT_RESULT / CLT_ERR, as ../../shared/claude_link.h prescribes.
 */

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"   /* sleep_ms */

#include "bridge.h"
#include "claude_link.h"
#include "link.h"
#include "wifi.h"
#include "claude_api.h"
#include "claude_prompts.h"
#if WITH_CAMERA
#include "camera.h"
#endif
#if WITH_GALLERY
#include "gallery.h"
#endif
#if WITH_XKCD
#include "xkcd.h"
#endif

/* ---- shared state for in-flight request / cancellation ---- */
static volatile bool g_cancel     = false;
static volatile bool g_in_request = false;
#if WITH_GALLERY
static uint32_t g_held_photo_id;   /* gallery copy of the held photo, 0 = none */
#endif

/* ---- logging: mirror to the console and to the link as CLT_LOG ---- */
void bridge_log(const char *line) {
  printf(BRIDGE_LOG_PREFIX " %s\n", line);
  link_log(line);
}

/* ---- small response helpers ---- */
static void send_hello(void) {
  ClaudeLinkHello h = {
    .version = CLAUDE_LINK_VERSION,
    .role = 1,                         /* Pico */
    .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
  };
#if WITH_EXT
  uint8_t ext[64];
  link_send(CLT_HELLO, ext, bridge_ext_hello(h, ext, sizeof(ext)));
#else
  link_send(CLT_HELLO, &h, sizeof(h));
#endif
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

#if WITH_EXT
void bridge_send_err(uint8_t code, uint16_t detail, const char *msg) { send_err(code, detail, msg); }
void bridge_send_result(uint32_t total, uint16_t status, uint16_t extra) {
  ClaudeLinkResult res = { .total_text_bytes = total, .http_status = status, .reserved = extra };
  link_send(CLT_RESULT, &res, sizeof(res));
}
void bridge_begin_request(void) { g_cancel = false; g_in_request = true; }
void bridge_end_request(void) { g_in_request = false; }
bool bridge_poll_cancel(void) { link_poll(bridge_dispatch, NULL); return g_cancel; }
#endif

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
  link_poll(bridge_dispatch, NULL);
  return g_cancel ? 1 : 0;
}

#if WITH_CAMERA
/* ---- image upload progress -> CLT_LOG (also keeps the calc's idle timer fed) ---- */
static void upload_cb(size_t sent, size_t total, void *user) {
  (void)user;
  char msg[48];
  snprintf(msg, sizeof(msg), "uploading image %u%%",
           (unsigned)(total ? (sent * 100u) / total : 100u));
  bridge_log(msg);
}

/* Gap after each preview frame. The calculator's USART runs without its RX
 * FIFO and draws each chunk as it arrives, so it needs a quiet line while it
 * draws; ~3 ms of this is still the Pico's 32-byte TX FIFO draining. Raise it
 * if the preview shows torn stripes. */
#ifndef CAM_PREVIEW_PACE_MS
#if WITH_EXT
#define CAM_PREVIEW_PACE_MS bridge_pace_ms()
#else
#define CAM_PREVIEW_PACE_MS 12u
#endif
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

#if WITH_GALLERY
  if (req.flags & CLC_SAVE_ONLY) {
    size_t n = 0;
    const uint8_t *j = camera_held_jpeg(&n);
    uint32_t id = 0;
    const bool saved = j && gallery_ready() && gallery_add(j, n, &id) == 0;
    camera_discard();
    g_held_photo_id = 0;
    if (saved) send_result(id, 0);
    else send_err(CLE_CAMERA, 0, gallery_error());
    return;
  }
#endif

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

#if WITH_GALLERY
  /* Keep a copy for the Photos app. After the reply, so the calculator is not
   * kept waiting for the flash write (about a second). */
  g_held_photo_id = 0;
  size_t jl = 0;
  const uint8_t *j = camera_held_jpeg(&jl);
  if (j && gallery_ready()) {
    uint32_t id = 0;
    char line[64];
    if (gallery_add(j, jl, &id) == 0) {
      g_held_photo_id = id;
      snprintf(line, sizeof(line), "saved to Photos (%u stored)", gallery_count());
    } else {
      snprintf(line, sizeof(line), "not saved to Photos: %s", gallery_error());
    }
    bridge_log(line);
  }
#endif
}
#endif /* WITH_CAMERA */

#if WITH_GALLERY
void bridge_restore_held_photo(uint32_t id) {
  const uint8_t *j;
  size_t jl;
  if (id && gallery_read(id, &j, &jl) == 0 && camera_hold_jpeg(j, jl) == 0) {
    g_held_photo_id = id;
    bridge_log("photo for the next question restored from Photos");
  }
}

uint32_t bridge_held_photo_id(void) {
  size_t jl = 0;
  return camera_held_jpeg(&jl) ? g_held_photo_id : 0;
}

/* ---- CLT_GAL_LIST: ids, newest first ---- */
static void handle_gal_list(const uint8_t *payload, uint16_t len) {
  ClaudeLinkGalListReq rq = { 0, CLAUDE_GAL_MAX_IDS };
  if (len >= sizeof(rq)) memcpy(&rq, payload, sizeof(rq));
  if (!gallery_ready()) { send_err(CLE_CAMERA, 0, gallery_error()); return; }
  unsigned max = (rq.max && rq.max < CLAUDE_GAL_MAX_IDS) ? rq.max : CLAUDE_GAL_MAX_IDS;
  static uint8_t buf[CLAUDE_LINK_MAX_PAYLOAD];
  uint32_t ids[CLAUDE_GAL_MAX_IDS];
  ClaudeLinkGalInfo gi;
  memset(&gi, 0, sizeof(gi));
  gi.n = (uint16_t)gallery_list(rq.first, ids, max);
  gi.count = (uint16_t)gallery_count();
  gi.first = rq.first;
  uint32_t free_kb = 0, total_kb = 0;
  gallery_space(&free_kb, &total_kb);
  gi.free_kb = free_kb;
  gi.total_kb = total_kb;
  memcpy(buf, &gi, sizeof(gi));
  memcpy(buf + sizeof(gi), ids, gi.n * 4u);
  link_send(CLT_GAL_INFO, buf, (uint16_t)(sizeof(gi) + gi.n * 4u));
}

/* A JPEG, as CLT_GAL_IMG_INFO, CLT_GAL_IMG_DATA from byte `from` on, CLT_RESULT. */
static void stream_jpeg(const ClaudeLinkGalImg *info, const uint8_t *jpeg, uint32_t from) {
  const uint32_t jl = info->jpeg_bytes;
  link_send(CLT_GAL_IMG_INFO, info, sizeof(*info));
  sleep_ms(CAM_PREVIEW_PACE_MS);

  static uint8_t frame[CLAUDE_LINK_MAX_PAYLOAD];
  for (uint32_t off = from; off < jl; off += CLAUDE_CAM_PREVIEW_CHUNK) {
    uint32_t k = jl - off;
    if (k > CLAUDE_CAM_PREVIEW_CHUNK) k = CLAUDE_CAM_PREVIEW_CHUNK;
    ClaudeLinkCamPreviewData hdr = { .offset = off };
    memcpy(frame, &hdr, sizeof(hdr));
    memcpy(frame + sizeof(hdr), jpeg + off, k);
    link_send(CLT_GAL_IMG_DATA, frame, (uint16_t)(sizeof(hdr) + k));
    sleep_ms(CAM_PREVIEW_PACE_MS);
  }
  send_result(jl, 0);
}

#if WITH_LIVE
/* ---- CLT_CAM_LIVE: one frame of the live view ---- */
static void handle_cam_live(const uint8_t *payload, uint16_t len) {
  ClaudeLinkCamLive q;
  if (len < sizeof(q)) { send_err(CLE_BAD_REQUEST, 0, "short live request"); return; }
  memcpy(&q, payload, sizeof(q));
  if (q.out_w == 0 || q.out_h == 0) { camera_live_stop(); send_result(0, 0); return; }
  const uint8_t *jpeg = NULL;
  size_t jl = 0;
  unsigned w = 0, h = 0;
  if (camera_live_frame(&jpeg, &jl, &w, &h) != 0) { send_err(CLE_CAMERA, 0, camera_error()); return; }
  if (w != q.out_w || h != q.out_h) {
    if (gallery_resize(jpeg, jl, q.out_w, q.out_h, q.quality, &jpeg, &jl) != 0) {
      send_err(CLE_CAMERA, 0, gallery_error());
      return;
    }
  }
  ClaudeLinkGalImg info = {
    .id = 0, .photo_w = (uint16_t)w, .photo_h = (uint16_t)h, .out_w = q.out_w, .out_h = q.out_h,
    .jpeg_bytes = (uint32_t)jl, .index = 0, .count = (uint16_t)gallery_count(),
  };
  stream_jpeg(&info, jpeg, 0);
}
#endif

/* ---- CLT_GAL_VIEW: render part of a photo as a JPEG and stream it ---- */
static void handle_gal_view(const uint8_t *payload, uint16_t len) {
  if (len < sizeof(ClaudeLinkGalView)) { send_err(CLE_BAD_REQUEST, 0, "short view request"); return; }
  ClaudeLinkGalView v;
  memcpy(&v, payload, sizeof(v));
  const uint8_t *jpeg = NULL;
  size_t jl = 0;
  uint16_t pw = 0, ph = 0;
  int idx = 0;
  unsigned count = 0;
  if (v.id == CLAUDE_XKCD_VIEW_ID) {
#if WITH_XKCD
    if (xkcd_render(v.src_x, v.src_y, v.src_w, v.src_h, v.out_w, v.out_h, v.quality,
                    &jpeg, &jl, &pw, &ph) != 0) {
      send_err(CLE_CAMERA, 0, xkcd_error());
      return;
    }
#else
    send_err(CLE_CAMERA, 0, "this bridge has no xkcd viewer");
    return;
#endif
  } else {
    if (gallery_render(v.id, v.src_x, v.src_y, v.src_w, v.src_h, v.out_w, v.out_h, v.quality,
                       &jpeg, &jl, &pw, &ph) != 0) {
      send_err(CLE_CAMERA, 0, gallery_error());
      return;
    }
    idx = gallery_index_of(v.id);
    count = gallery_count();
  }
  ClaudeLinkGalImg info = {
    .id = v.id, .photo_w = pw, .photo_h = ph, .out_w = v.out_w, .out_h = v.out_h,
    .jpeg_bytes = (uint32_t)jl, .index = (uint16_t)(idx < 0 ? 0 : idx),
    .count = (uint16_t)count,
  };
  stream_jpeg(&info, jpeg, v.resume_offset);
}

static void handle_gal_delete(const uint8_t *payload, uint16_t len) {
  uint32_t id;
  if (len < sizeof(id)) { send_err(CLE_BAD_REQUEST, 0, "short delete request"); return; }
  memcpy(&id, payload, sizeof(id));
  if (gallery_delete(id) != 0) { send_err(CLE_CAMERA, 0, gallery_error()); return; }
  if (id == g_held_photo_id) g_held_photo_id = 0;
  send_result(0, 0);
}
#endif /* WITH_GALLERY */

#if WITH_XKCD
/* ---- CLT_XKCD_GET: download and decode a comic, answer with its details ---- */
static void handle_xkcd_get(const uint8_t *payload, uint16_t len) {
  uint32_t num = 0;
  if (len >= sizeof(num)) memcpy(&num, payload, sizeof(num));
  if (!wifi_is_up()) { send_err(CLE_WIFI_DOWN, 0, "Wi-Fi is not connected."); return; }
  static xkcd_meta m;
  if (xkcd_load(num, bridge_log, &m) != 0) { send_err(CLE_CAMERA, 0, xkcd_error()); return; }
  static uint8_t buf[CLAUDE_LINK_MAX_PAYLOAD];
  ClaudeLinkXkcdInfo info;
  memset(&info, 0, sizeof(info));
  info.num = m.num;
  info.latest = m.latest;
  info.w = m.w;
  info.h = m.h;
  info.year = m.year;
  info.month = m.month;
  info.day = m.day;
  strncpy(info.title, m.title, sizeof(info.title) - 1);
  size_t alt = strlen(m.alt);
  if (alt > sizeof(buf) - sizeof(info)) alt = sizeof(buf) - sizeof(info);
  info.alt_len = (uint16_t)alt;
  memcpy(buf, &info, sizeof(info));
  memcpy(buf + sizeof(info), m.alt, alt);
  link_send(CLT_XKCD_INFO, buf, (uint16_t)(sizeof(info) + alt));
  send_result(0, 200);
}
#endif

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
  r.system = claude_system_prompt(hdr.mode);
  r.code_execution = hdr.mode == CLM_CAS;
  r.on_text = stream_cb;
  r.should_cancel = cancel_cb;
  r.user = NULL;
  r.image_jpeg = jpeg;
  r.image_len = jpeg_len;
#if WITH_CAMERA
  if (jpeg) {
    char msg[48];
    snprintf(msg, sizeof(msg), "attaching photo (%u bytes)", (unsigned)jpeg_len);
    bridge_log(msg);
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
void bridge_dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user) {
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

#if WITH_LIVE
  /* The live view ends with the first request that isn't part of it. */
  if (type != CLT_CAM_LIVE && type != CLT_PING && type != CLT_HELLO && type != CLT_LINK_SPEED)
    camera_live_stop();
#endif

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
#if WITH_EXT
      if (len && bridge_ext_dispatch(type, payload, len)) break;   /* only one */
#endif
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

#if WITH_LIVE
    case CLT_CAM_LIVE:
      handle_cam_live(payload, len);
      break;
#endif

    case CLT_CAM_DISCARD:
#if WITH_CAMERA
      camera_discard();
      send_result(0, 0);
#else
      send_err(CLE_CAMERA, 0, "firmware built without camera");
#endif
      break;

    case CLT_GAL_LIST:
    case CLT_GAL_VIEW:
    case CLT_GAL_DELETE:
#if WITH_GALLERY
      if (type == CLT_GAL_LIST) handle_gal_list(payload, len);
      else if (type == CLT_GAL_VIEW) handle_gal_view(payload, len);
      else handle_gal_delete(payload, len);
#else
      send_err(CLE_CAMERA, 0, "this bridge has no photo gallery");
#endif
      break;

    case CLT_XKCD_GET:
#if WITH_XKCD
      handle_xkcd_get(payload, len);
#else
      send_err(CLE_CAMERA, 0, "this bridge has no xkcd viewer");
#endif
      break;

    default:
#if WITH_EXT
      if (bridge_ext_dispatch(type, payload, len)) break;
#endif
      /* CLT_PONG and unknown types: ignore. */
      break;
  }
}
