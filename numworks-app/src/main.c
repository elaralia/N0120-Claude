/* main.c — "Claude over Pico" external app for the NumWorks N0120.
 *
 * Talks to a Raspberry Pi Pico W over the calculator's UART. The Pico brings
 * the USART up over SWD (it is wired to the debug port too), joins Wi-Fi, and
 * proxies requests to the Claude API. This app is the on-calculator front end:
 * Wi-Fi setup, API-key entry, and a prompt/response console.
 *
 * Build: see Makefile (mirrors numworks/epsilon-sample-app-c).
 */

#include <eadk.h>
#include <string.h>
#include <stdio.h>

#include "claude_link.h"
#include "ui.h"
#include "uart.h"
#include "link.h"

/* Required EADK app metadata. */
const char eadk_app_name[]      __attribute__((section(".rodata.eadk_app_name"))) = "Claude";
const uint32_t eadk_api_level   __attribute__((section(".rodata.eadk_api_level"))) = 0;

/* ---- persistent-ish app state (RAM only; the Pico stores credentials) ---- */
static char g_model[48] = "claude-opus-4-8";
static char g_console_store[8192];

/* ============================ helpers ============================ */

static void splash(const char *l1, const char *l2, eadk_color_t c) {
  ui_clear();
  ui_title("Claude  -  Pico W bridge");
  ui_text(1, 4, l1, c, UI_BG);
  if (l2) ui_text(1, 6, l2, UI_DIM, UI_BG);
}

/* Wait for the link to the Pico, with a visible retry loop. */
static bool connect_pico(void) {
  /* Reading USART1 regs faults if the ESP32 hasn't done SWD bringup (the MPU
   * window won't be open). Gate on user confirmation so a misconfigured setup
   * doesn't silently crash the app. */
  ui_clear();
  ui_title("Connect bridge");
  ui_text(1, 3, "Before connecting, confirm:", UI_FG, UI_BG);
  ui_text(1, 5, "1. ESP32 bridge is powered on", UI_FG, UI_BG);
  ui_text(1, 6, "2. ESP32 firmware is flashed", UI_FG, UI_BG);
  ui_text(1, 7, "3. SWD + UART wires attached", UI_FG, UI_BG);
  ui_text(1, 9, "If the bridge hasn't run SWD bringup,", UI_ACCENT, UI_BG);
  ui_text(1, 10, "the app WILL crash. This is normal.", UI_ACCENT, UI_BG);
  ui_text(1, 12, "EXE: continue    Back: cancel", UI_DIM, UI_BG);
  for (;;) {
    int32_t t = 60000;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return false;
    if (e == eadk_event_exe || e == eadk_event_ok) break;
    if (t <= 0) return false;
  }

  for (int attempt = 0; attempt < 20; attempt++) {
    splash("Connecting to Pico over UART...", "Back to cancel", UI_FG);
    char line[UI_COLS + 1];
    snprintf(line, sizeof(line), "attempt %d / 20", attempt + 1);
    ui_text(1, 8, line, UI_DIM, UI_BG);

    /* Allow the user to bail. */
    int32_t t = 1;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return false;

    if (!uart_present()) {
      ui_text(1, 10, "USART not up yet. Is the Pico attached and", UI_ACCENT, UI_BG);
      ui_text(1, 11, "has it run SWD bring-up? (see docs)", UI_ACCENT, UI_BG);
      eadk_timing_msleep(600);
      continue;
    }
    if (link_handshake(1500)) {
      uint8_t pv = link_peer_version();
      if (pv != 0 && pv != CLAUDE_LINK_VERSION) {
        char l2[UI_COLS + 1];
        snprintf(l2, sizeof(l2), "Pico protocol v%u, app v%u: update both", pv,
                 (unsigned)CLAUDE_LINK_VERSION);
        splash("Warning: version mismatch", l2, UI_ACCENT);
        int32_t wt = 3000; eadk_event_get(&wt);
      }
      return true;
    }
    eadk_timing_msleep(400);
  }
  return false;
}

/* ---------------- Wi-Fi status ---------------- */
typedef struct { bool got; ClaudeLinkWifiState st; } wifi_state_ctx;
static bool wifi_state_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  wifi_state_ctx *c = cx;
  if (ty == CLT_WIFI_STATE && len >= sizeof(ClaudeLinkWifiState)) {
    memcpy(&c->st, p, sizeof(c->st)); c->got = true; return false;
  }
  return true;
}
static bool wifi_query(ClaudeLinkWifiState *out, uint32_t timeout_ms) {
  link_send(CLT_WIFI_STATUS, NULL, 0);
  wifi_state_ctx c = { false, {0} };
  link_pump(wifi_state_cb, &c, timeout_ms);
  if (c.got) *out = c.st;
  return c.got;
}

static void show_status(void) {
  splash("Querying status...", NULL, UI_FG);
  ClaudeLinkWifiState st;
  ui_clear();
  ui_title("Status");
  if (wifi_query(&st, 3000)) {
    const char *phase =
      st.phase == CLW_CONNECTED ? "connected" :
      st.phase == CLW_CONNECTING ? "connecting" :
      st.phase == CLW_FAILED ? "failed" : "idle";
    char line[UI_COLS + 1];
    snprintf(line, sizeof(line), "Wi-Fi: %s", phase); ui_text(1, 3, line, UI_FG, UI_BG);
    snprintf(line, sizeof(line), "SSID : %s", st.ssid[0] ? st.ssid : "(none)");
    ui_text(1, 4, line, UI_FG, UI_BG);
    snprintf(line, sizeof(line), "IP   : %u.%u.%u.%u",
             st.ip[0], st.ip[1], st.ip[2], st.ip[3]);
    ui_text(1, 5, line, UI_FG, UI_BG);
  } else {
    ui_text(1, 3, "No answer from Pico.", UI_ACCENT, UI_BG);
  }
  snprintf(g_console_store, sizeof(g_console_store), "Model: %s", g_model);
  ui_text(1, 7, g_console_store, UI_DIM, UI_BG);
  ui_text(0, UI_ROWS - 1, "Any key to return", UI_DIM, UI_BG);
  int32_t t = 30000; eadk_event_get(&t);
}

/* ---------------- Wi-Fi scan + connect ---------------- */
#define MAX_APS 16
typedef struct {
  ClaudeLinkWifiAp aps[MAX_APS];
  int count;
  bool done;
} scan_ctx;

static bool scan_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  scan_ctx *c = cx;
  if (ty == CLT_WIFI_AP && len >= sizeof(ClaudeLinkWifiAp)) {
    if (c->count < MAX_APS) memcpy(&c->aps[c->count++], p, sizeof(ClaudeLinkWifiAp));
    return true;
  }
  if (ty == CLT_RESULT || ty == CLT_ERR) { c->done = true; return false; }
  return true;
}

static void wifi_setup(void) {
  splash("Scanning for networks...", "This can take a few seconds", UI_FG);
  link_send(CLT_WIFI_SCAN, NULL, 0);
  static scan_ctx sc;
  sc.count = 0; sc.done = false;
  link_pump(scan_cb, &sc, 8000);

  if (sc.count == 0) {
    splash("No networks found.", "Check the Pico and try again.", UI_ACCENT);
    int32_t t = 4000; eadk_event_get(&t);
    return;
  }

  /* Build menu of SSIDs. */
  static char labels[MAX_APS][40];
  const char *items[MAX_APS];
  for (int i = 0; i < sc.count; i++) {
    snprintf(labels[i], sizeof(labels[i]), "%-20s %ddBm%s",
             sc.aps[i].ssid, sc.aps[i].rssi, sc.aps[i].auth ? " *" : "");
    items[i] = labels[i];
  }
  int sel = ui_menu("Select Wi-Fi network", items, sc.count);
  if (sel < 0) return;

  ClaudeLinkWifiConnect cc;
  memset(&cc, 0, sizeof(cc));
  strncpy(cc.ssid, sc.aps[sel].ssid, sizeof(cc.ssid) - 1);
  if (sc.aps[sel].auth) {
    char pw[64] = {0};
    if (!ui_input_line("Wi-Fi password", pw, sizeof(pw), true)) return;
    strncpy(cc.psk, pw, sizeof(cc.psk) - 1);
  }

  splash("Connecting...", cc.ssid, UI_FG);
  link_send(CLT_WIFI_CONNECT, &cc, sizeof(cc));

  /* Poll status until connected/failed or timeout. */
  for (int i = 0; i < 20; i++) {
    ClaudeLinkWifiState st;
    if (wifi_query(&st, 1500)) {
      if (st.phase == CLW_CONNECTED) {
        char line[UI_COLS + 1];
        snprintf(line, sizeof(line), "Connected: %u.%u.%u.%u",
                 st.ip[0], st.ip[1], st.ip[2], st.ip[3]);
        splash("Wi-Fi connected!", line, UI_FG);
        int32_t t = 2500; eadk_event_get(&t);
        return;
      }
      if (st.phase == CLW_FAILED) {
        splash("Wi-Fi failed.", "Wrong password or out of range.", UI_ACCENT);
        int32_t t = 3000; eadk_event_get(&t);
        return;
      }
    }
    eadk_timing_msleep(500);
  }
  splash("Still connecting...", "Check Status later.", UI_DIM);
  int32_t t = 2500; eadk_event_get(&t);
}

/* ---------------- API key ---------------- */
typedef struct { bool ok; bool done; } terminal_ctx;

static bool terminal_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  (void)p; (void)len;
  terminal_ctx *kc = cx;
  if (ty == CLT_RESULT) { kc->ok = true;  kc->done = true; return false; }
  if (ty == CLT_ERR)    { kc->ok = false; kc->done = true; return false; }
  return true;   /* ignore LOG and anything else */
}

static void set_api_key(void) {
  char key[160] = {0};
  if (!ui_input_line("Paste Anthropic API key", key, sizeof(key), true)) return;
  size_t n = strlen(key);
  if (n == 0) return;
  if (n > CLAUDE_LINK_MAX_PAYLOAD) n = CLAUDE_LINK_MAX_PAYLOAD;
  link_send(CLT_API_KEY_SET, key, (uint16_t)n);

  splash("Storing key on Pico...", NULL, UI_FG);
  terminal_ctx kc = { false, false };
  link_pump(terminal_cb, &kc, 2500);
  splash(kc.ok ? "API key stored." : "No confirmation from Pico.",
         NULL, kc.ok ? UI_FG : UI_ACCENT);
  int32_t t = 1500; eadk_event_get(&t);
}

/* ---------------- Ask Claude ---------------- */
static UiConsole g_con;

typedef struct {
  UiConsole *con;
  bool done;
  bool error;
  uint8_t errcode;
  char errmsg[96];
} ask_ctx;

static bool ask_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  ask_ctx *a = cx;
  if (ty == CLT_STREAM) {
    ui_console_append(a->con, (const char *)p, len);
    ui_console_render(a->con, "Claude");
    return true;
  }
  if (ty == CLT_LOG) {
    return true; /* ignore on-screen; could log */
  }
  if (ty == CLT_RESULT) { a->done = true; return false; }
  if (ty == CLT_ERR) {
    a->error = true; a->done = true;
    if (len >= 4) {
      ClaudeLinkErr er; memset(&er, 0, sizeof(er));
      memcpy(&er, p, sizeof(er) < len ? sizeof(er) : len);
      a->errcode = er.code;
      strncpy(a->errmsg, er.msg, sizeof(a->errmsg) - 1);
    }
    return false;
  }
  return true;
}

#ifdef CAMERA
/* ---------------- Camera ---------------- */
/* The JPEG itself lives on the Pico; the app only tracks that one is attached
 * to the next "Ask Claude" request. */
static bool g_photo_attached = false;

/* Preview is drawn straight to the screen as chunks arrive, scaled up to fill
 * as much of 320x240 as an integer factor allows (x2 for 160x120). No frame
 * buffer: each chunk becomes a few row runs pushed as scale-high rects. */
#define CAM_MAX_SCALE 4
typedef struct {
  bool got_info, done, error;
  ClaudeLinkCamPreview info;
  uint16_t scale, x0, y0;
  char errmsg[96];
} cam_ctx;

static void cam_draw_chunk(cam_ctx *c, uint32_t off, const uint8_t *p, uint16_t n) {
  static eadk_color_t px[EADK_SCREEN_WIDTH * CAM_MAX_SCALE];
  const uint8_t bpp = claude_cam_fmt_bpp(c->info.format);
  const uint16_t w = c->info.width, s = c->scale;
  uint32_t idx = off / bpp, end = (off + n) / bpp;
  if (end > (uint32_t)w * c->info.height) end = (uint32_t)w * c->info.height;
  while (idx < end) {
    uint16_t row = (uint16_t)(idx / w), col = (uint16_t)(idx % w);
    uint16_t run = (uint16_t)(w - col);
    if (run > end - idx) run = (uint16_t)(end - idx);
    const uint8_t *src = p + (idx * bpp - off);
    uint16_t rw = (uint16_t)(run * s);
    for (uint16_t i = 0; i < run; i++) {
      eadk_color_t v = claude_cam_px_to_rgb565(c->info.format, src + (size_t)i * bpp);
      for (uint16_t k = 0; k < s; k++) px[i * s + k] = v;
    }
    for (uint16_t r = 1; r < s; r++) memcpy(px + (size_t)r * rw, px, (size_t)rw * sizeof(px[0]));
    eadk_rect_t rect = { (uint16_t)(c->x0 + col * s), (uint16_t)(c->y0 + row * s), rw, s };
    eadk_display_push_rect(rect, px);
    idx += run;
  }
}

static bool cam_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  cam_ctx *c = cx;
  switch (ty) {
    case CLT_LOG:
      /* Progress ("autofocus...", "JPEG 1280x1024") until pixels start. */
      if (!c->got_info) {
        char line[UI_COLS + 1];
        size_t k = len < UI_COLS ? len : UI_COLS;
        memset(line, ' ', UI_COLS); line[UI_COLS] = 0;
        memcpy(line, p, k);
        for (size_t i = 0; i < k; i++) if ((unsigned char)line[i] < 0x20) line[i] = ' ';
        ui_text(0, 8, line, UI_DIM, eadk_color_black);
      }
      return true;
    case CLT_CAM_PREVIEW_INFO: {
      if (len < sizeof(ClaudeLinkCamPreview)) return true;
      memcpy(&c->info, p, sizeof(c->info));
      const uint16_t w = c->info.width, h = c->info.height;
      if (w == 0 || h == 0 || w > EADK_SCREEN_WIDTH || h > EADK_SCREEN_HEIGHT ||
          c->info.total_bytes != (uint32_t)w * h * claude_cam_fmt_bpp(c->info.format)) {
        c->error = true; c->done = true;
        strncpy(c->errmsg, "bad preview header", sizeof(c->errmsg) - 1);
        return false;
      }
      uint16_t s = EADK_SCREEN_WIDTH / w;
      if (EADK_SCREEN_HEIGHT / h < s) s = EADK_SCREEN_HEIGHT / h;
      if (s > CAM_MAX_SCALE) s = CAM_MAX_SCALE;
      c->scale = s;
      c->x0 = (uint16_t)((EADK_SCREEN_WIDTH - w * s) / 2);
      c->y0 = (uint16_t)((EADK_SCREEN_HEIGHT - h * s) / 2);
      c->got_info = true;
      return true;
    }
    case CLT_CAM_PREVIEW_DATA: {
      if (!c->got_info || len < sizeof(ClaudeLinkCamPreviewData)) return true;
      ClaudeLinkCamPreviewData hd;
      memcpy(&hd, p, sizeof(hd));
      uint16_t n = (uint16_t)(len - sizeof(hd));
      if (hd.offset < c->info.total_bytes && n <= c->info.total_bytes - hd.offset)
        cam_draw_chunk(c, hd.offset, p + sizeof(hd), n);
      return true;
    }
    case CLT_RESULT:
      c->done = true;
      return false;
    case CLT_ERR:
      c->error = true; c->done = true;
      if (len >= 4) {
        ClaudeLinkErr er; memset(&er, 0, sizeof(er));
        memcpy(&er, p, sizeof(er) < len ? sizeof(er) : len);
        strncpy(c->errmsg, er.msg, sizeof(c->errmsg) - 1);
      }
      return false;
    default:
      return true;
  }
}

static void take_photo(void) {
  for (;;) {
    /* Black background up front: the preview then paints over it with no
     * full-screen clear while pixels are arriving. */
    ui_fill(eadk_color_black);
    ui_text(1, 6, "Capturing... hold still", eadk_color_white, eadk_color_black);

    ClaudeLinkCamReq req;
    memset(&req, 0, sizeof(req));
    req.want_autofocus = 1;          /* ignored by fixed-focus sensors */
    g_photo_attached = false;        /* a new capture replaces the held image */
    link_send(CLT_CAM_CAPTURE, &req, sizeof(req));

    static cam_ctx c;
    memset(&c, 0, sizeof(c));
    link_pump(cam_cb, &c, 15000);    /* idle timeout; every frame resets it */

    if (!c.done || c.error || !c.got_info) {
      splash("Photo failed.", c.done ? c.errmsg : "No answer from Pico.", UI_ACCENT);
      ui_text(0, UI_ROWS - 1, "EXE: retry   Back: menu", UI_DIM, UI_BG);
      int32_t t = 60000;
      eadk_event_t e = eadk_event_get(&t);
      if (e == eadk_event_exe || e == eadk_event_ok) continue;
      return;
    }

    char line[UI_COLS + 1];
    snprintf(line, sizeof(line), " %ux%u JPEG, %lu KB ",
             c.info.jpeg_width, c.info.jpeg_height,
             (unsigned long)((c.info.jpeg_bytes + 1023u) / 1024u));
    ui_text(0, 0, line, eadk_color_white, eadk_color_black);
    ui_text(0, UI_ROWS - 1, " EXE: use photo  DEL: retake  Back: cancel ",
            eadk_color_white, eadk_color_black);

    for (;;) {
      int32_t t = 120000;
      eadk_event_t e = eadk_event_get(&t);
      if (e == eadk_event_exe || e == eadk_event_ok) {
        g_photo_attached = true;
        return;
      }
      if (e == eadk_event_backspace) break;          /* retake */
      if (e == eadk_event_back || t <= 0) {          /* cancel, or idle 2 min */
        link_send(CLT_CAM_DISCARD, NULL, 0);
        terminal_ctx kc = { false, false };
        link_pump(terminal_cb, &kc, 1000);
        return;
      }
    }
  }
}

/* Used when a photo is attached and the prompt is left empty. */
#define CAM_DEFAULT_PROMPT "Describe this image. If it shows a question or problem, solve it."
#endif /* CAMERA */

static void ask_claude(void) {
  static char prompt[512] = {0};
#ifdef CAMERA
  const char *title = g_photo_attached ? "Ask Claude [photo attached]" : "Ask Claude";
  if (!ui_input_line(title, prompt, sizeof(prompt), false)) return;
  if (prompt[0] == 0 && g_photo_attached)
    strncpy(prompt, CAM_DEFAULT_PROMPT, sizeof(prompt) - 1);
#else
  if (!ui_input_line("Ask Claude", prompt, sizeof(prompt), false)) return;
#endif
  size_t plen = strlen(prompt);
  if (plen == 0) return;

  /* Build request header + prompt payload. */
  ClaudeLinkApiRequest req;
  memset(&req, 0, sizeof(req));
  req.prompt_len = (uint16_t)plen;
  req.max_tokens = 1024;
  req.stream = 1;
  strncpy(req.model, g_model, sizeof(req.model) - 1);
#ifdef CAMERA
  req.attach_image = g_photo_attached ? 1 : 0;
#endif

  uint8_t payload[sizeof(req) + 512];
  memcpy(payload, &req, sizeof(req));
  memcpy(payload + sizeof(req), prompt, plen);
  uint16_t total = (uint16_t)(sizeof(req) + plen);
  if (total > CLAUDE_LINK_MAX_PAYLOAD) {
    /* Trim the prompt to fit one frame. A production build would chunk it. */
    plen = CLAUDE_LINK_MAX_PAYLOAD - sizeof(req);
    req.prompt_len = (uint16_t)plen;
    memcpy(payload, &req, sizeof(req));
    total = (uint16_t)(sizeof(req) + plen);
  }

  ui_console_init(&g_con, g_console_store, sizeof(g_console_store));
#ifdef CAMERA
  if (req.attach_image) ui_console_append(&g_con, "[photo attached]\n", 17);
#endif
  ui_console_append(&g_con, "> ", 2);
  ui_console_append(&g_con, prompt, plen);
  ui_console_append(&g_con, "\n\n", 2);
  ui_console_render(&g_con, "Claude");

  if (!link_send(CLT_API_REQUEST, payload, total)) {
    ui_console_append(&g_con, "[request too large]\n", 20);
    ui_console_render(&g_con, "Claude");
  } else {
    ask_ctx a; memset(&a, 0, sizeof(a)); a.con = &g_con;
    /* Dim the backlight for the duration of the request. The backlight is the
     * calculator's biggest current draw; when the Pico is powered from the
     * calculator's own battery, cutting it gives the Wi-Fi/TLS transmit bursts
     * (~200-300mA, short-lived) more headroom. Cut all the way to 0 during the
     * request: the reply is not read until it is restored, when the full
     * response is rendered. Restored right after the reply completes. */
    uint8_t saved_brightness = eadk_backlight_brightness();
    eadk_backlight_set_brightness(0);
    /* 60s idle budget; each stream chunk resets it inside link_pump. */
    link_pump(ask_cb, &a, 60000);
    eadk_backlight_set_brightness(saved_brightness);
#ifdef CAMERA
    /* The photo went with this request (the Pico drops it on success), or the
     * Pico no longer has it; either way it is no longer attached. On other
     * errors keep it, so the question can simply be asked again. */
    if (req.attach_image && ((a.done && !a.error) || (a.error && a.errcode == CLE_CAMERA)))
      g_photo_attached = false;
#endif
    if (a.error) {
      ui_console_append(&g_con, "\n[error] ", 9);
      ui_console_append(&g_con, a.errmsg, strlen(a.errmsg));
      ui_console_append(&g_con, "\n", 1);
    } else if (!a.done) {
      ui_console_append(&g_con, "\n[timed out waiting for reply]\n", 31);
    } else {
      ui_console_append(&g_con, "\n\n[done]\n", 9);
    }
    ui_console_render(&g_con, "Claude");
  }

  /* Let the user scroll the reply. */
  for (;;) {
    int32_t t = 60000;
    eadk_event_t e = eadk_event_get(&t);
    if (!ui_console_handle(&g_con, e)) break;
    ui_console_render(&g_con, "Claude");
  }
}

/* ---------------- model picker ---------------- */
static void pick_model(void) {
  static const char *const models[] = {
    "claude-opus-4-8",
    "claude-sonnet-4-5",
    "claude-haiku-4-5",
    "custom...",
  };
  int sel = ui_menu("Choose model", models, 4);
  if (sel < 0) return;
  if (sel == 3) {
    char m[48] = {0};
    if (ui_input_line("Model id", m, sizeof(m), false) && m[0])
      strncpy(g_model, m, sizeof(g_model) - 1);
  } else {
    strncpy(g_model, models[sel], sizeof(g_model) - 1);
  }
}

/* ============================ main ============================ */
static bool g_connected = false;

int main(int argc, char *argv[]) {
  (void)argc; (void)argv;
  eadk_backlight_set_brightness(220);

  enum {
    M_CONNECT,
    M_ASK,
#ifdef CAMERA
    M_PHOTO,
#endif
    M_WIFI, M_KEY, M_MODEL, M_STATUS, M_QUIT, M_COUNT
  };
  for (;;) {
    const char *menu[M_COUNT];
    menu[M_CONNECT] = g_connected ? "Reconnect bridge" : "Connect bridge";
    menu[M_ASK]    = "Ask Claude";
#ifdef CAMERA
    menu[M_PHOTO]  = g_photo_attached ? "Retake photo  [attached]" : "Take photo";
#endif
    menu[M_WIFI]   = "Wi-Fi setup";
    menu[M_KEY]    = "Set API key";
    menu[M_MODEL]  = "Choose model";
    menu[M_STATUS] = "Status";
    menu[M_QUIT]   = "Quit";
    int sel = ui_menu("Claude on NumWorks", menu, M_COUNT);
    if (!g_connected && sel != M_CONNECT && sel != M_MODEL && sel != M_QUIT && sel != -1) {
      splash("Bridge not connected.", "Connect the bridge first.", UI_ACCENT);
      int32_t t = 2000; eadk_event_get(&t);
      continue;
    }
    switch (sel) {
      case M_CONNECT:
        if (connect_pico()) {
          g_connected = true;
          splash("Bridge connected!", NULL, UI_FG);
          int32_t t = 1200; eadk_event_get(&t);
        }
        break;
      case M_ASK:    ask_claude();  break;
#ifdef CAMERA
      case M_PHOTO:  take_photo();  break;
#endif
      case M_WIFI:   wifi_setup();  break;
      case M_KEY:    set_api_key(); break;
      case M_MODEL:  pick_model();  break;
      case M_STATUS: show_status(); break;
      case M_QUIT: case -1:
        ui_clear();
        return 0;
    }
  }
}
