/* main.c — "Claude" external app for the NumWorks N0120.
 *
 * Talks to a bridge board over the calculator's UART: by default an M5Stack
 * Stamp-S3Bat (esp32/), or a Raspberry Pi Pico W (pico/). The USART and the
 * MPU window that lets this unprivileged app use it are set up before the app
 * runs, either by the modified LibreCalc bootloader or by the bridge over SWD.
 * The bridge joins Wi-Fi and proxies requests to the Claude API; this app is
 * the on-calculator front end: Wi-Fi setup, API-key entry, camera, and a
 * prompt/response console.
 *
 * Build: see Makefile (mirrors numworks/epsilon-sample-app-c).
 */

#include <eadk.h>
#include <ctype.h>
#include <string.h>
#include <stdio.h>

#include "claude_link.h"
#include "n0120_handoff.h"
#include "ui.h"
#include "uart.h"
#include "link.h"
#include "net.h"
#include "claude_msg.h"
#include "setup.h"
#include "target_n0120.h"

/* Required EADK app metadata. */
const char eadk_app_name[]      __attribute__((section(".rodata.eadk_app_name"))) = "Claude";
const uint32_t eadk_api_level   __attribute__((section(".rodata.eadk_api_level"))) = 0;

/* ---- persistent-ish app state (RAM only; the bridge stores credentials) ---- */
static char g_model[48] = "claude-sonnet-5-6";
static uint8_t g_mode = CLM_SOLVE;   /* ClaudeLinkMode */
static char g_console_store[8192];

/* ============================ helpers ============================ */

/* Title and one or two wrapped messages; returns the first free row after
 * them (plus a blank one). */
static int splash(const char *l1, const char *l2, eadk_color_t c) {
  ui_clear();
  ui_title(ui_scale() == 1 ? "Claude  -  Stamp-S3 bridge" : "Claude");
  int row = ui_para(ui_scale() == 1 ? 4 : 2, l1, c) + 1;
  if (l2) row = ui_para(row, l2, UI_DIM) + 1;
  return row;
}

/* Screens with too much on them for 2x text draw at 1x. */
typedef struct { int scale; } small_text;
static small_text small_text_begin(void) {
  small_text t = { ui_scale() };
  ui_set_scale(1);
  return t;
}
static void small_text_end(small_text t) { ui_set_scale(t.scale); }

/* Wait for the link to the bridge, with a visible retry loop. */
static bool connect_bridge(bool confirm, int attempts) {
  /* Reading USART1 regs faults if the ESP32 hasn't done SWD bringup (the MPU
   * window won't be open). Gate on user confirmation so a misconfigured setup
   * doesn't silently crash the app. The automatic connect at startup skips
   * it: with the bridge bootloader the window is always open. */
  if (confirm) {
  ui_clear();
  ui_title("Connect bridge");
  if (ui_scale() == 1) {
    ui_text(1, 3, "Before connecting, confirm:", UI_FG, UI_BG);
    ui_text(1, 5, "1. ESP32 bridge is powered on", UI_FG, UI_BG);
    ui_text(1, 6, "2. ESP32 firmware is flashed", UI_FG, UI_BG);
    ui_text(1, 7, "3. SWD + UART wires attached", UI_FG, UI_BG);
    ui_text(1, 9, "If the bridge hasn't run SWD bringup,", UI_ACCENT, UI_BG);
    ui_text(1, 10, "the app WILL crash. This is normal.", UI_ACCENT, UI_BG);
    ui_text(1, 12, "EXE: continue    Back: cancel", UI_DIM, UI_BG);
  } else {
    int row = ui_para(2, "Bridge on and wired up?", UI_FG) + 1;
    ui_para(row, "EXE: connect  Back: cancel", UI_DIM);
  }
  for (;;) {
    int32_t t = 60000;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return false;
    if (e == eadk_event_exe || e == eadk_event_ok) break;
    if (t <= 0) return false;
  }
  }

  for (int attempt = 0; attempt < attempts; attempt++) {
    int row = splash("Connecting to bridge...", "Back to cancel", UI_FG);
    char line[UI_MAX_COLS + 1];
    snprintf(line, sizeof(line), "attempt %d / %d", attempt + 1, attempts);
    row = ui_para(row, line, UI_DIM) + 1;

    /* Allow the user to bail. */
    int32_t t = 1;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return false;

    if (!uart_present()) {
      ui_para(row, "USART not up yet. Is the bridge bootloader installed "
                   "(or SWD bring-up run)? See docs", UI_ACCENT);
      eadk_timing_msleep(600);
      continue;
    }
    if (link_handshake(1500)) {
      uint8_t pv = link_peer_version();
      if (pv != 0 && pv != CLAUDE_LINK_VERSION) {
        char l2[UI_MAX_COLS + 1];
        snprintf(l2, sizeof(l2), "Bridge protocol v%u, app v%u: update both", pv,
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

/* ---------------- waking the bridge ----------------
 * The Stamp deep-sleeps after a minute without a frame from us. The start bit
 * of our next frame wakes it, but that frame is lost while it boots (a second
 * or two), so ping it first and keep pinging until it answers. If noise had
 * woken it three times in a row it ignores the line for up to 30 s, so keep
 * trying for about 40 s.
 * False if it never did or the user gave up; *woke says it had to wait. */
static bool wake_bridge(bool *woke) {
  if (woke) *woke = false;
  if (link_handshake(300)) return true;
  if (woke) *woke = true;
  for (int attempt = 0; attempt < 48; attempt++) {
    splash("Waking the bridge...", "Back to cancel", UI_FG);
    int32_t t = 1;
    if (eadk_event_get(&t) == eadk_event_back) return false;
    if (link_handshake(800)) return true;
  }
  splash("Bridge not answering.", "Is it on and charged? Try Reconnect bridge.",
         UI_ACCENT);
  int32_t t = 2500; eadk_event_get(&t);
  return false;
}

/* After a wake the bridge rejoins its saved Wi-Fi network, which takes a few
 * seconds; a request sent before that fails. Wait while it is connecting.
 * False only if the user pressed Back. */
static bool wait_for_wifi(bool woke) {
  ClaudeLinkWifiState st;
  for (int i = 0; i < 40; i++) {
    if (!wifi_query(&st, 1000)) return true;      /* the request reports it */
    if (st.phase == CLW_CONNECTED) return true;
    if (st.phase != CLW_CONNECTING) {
      /* Nothing saved on the bridge (or it failed): send defaults.h's, if any. */
      if (woke) setup_push();
      return true;
    }
    splash("Bridge joining Wi-Fi...", "Back to cancel", UI_FG);
    int32_t t = 500;
    if (eadk_event_get(&t) == eadk_event_back) return false;
  }
  return true;
}

static void show_status(void) {
  if (!wake_bridge(NULL)) return;
  splash("Querying status...", NULL, UI_FG);
  ClaudeLinkWifiState st;
  ui_clear();
  ui_title("Status");
  int row = ui_scale() == 1 ? 3 : 1;
  if (wifi_query(&st, 3000)) {
    const char *phase =
      st.phase == CLW_CONNECTED ? "connected" :
      st.phase == CLW_CONNECTING ? "connecting" :
      st.phase == CLW_FAILED ? "failed" : "idle";
    char line[UI_MAX_COLS + 1];
    snprintf(line, sizeof(line), "Wi-Fi: %s", phase);
    row = ui_para(row, line, UI_FG);
    snprintf(line, sizeof(line), "SSID: %s", st.ssid[0] ? st.ssid : "(none)");
    row = ui_para(row, line, UI_FG);
    snprintf(line, sizeof(line), "IP: %u.%u.%u.%u",
             st.ip[0], st.ip[1], st.ip[2], st.ip[3]);
    row = ui_para(row, line, UI_FG);
  } else {
    row = ui_para(row, "No answer from bridge.", UI_ACCENT);
  }
  if (link_build()) {
    char line[UI_MAX_COLS + 1];
    snprintf(line, sizeof(line), "Stamp build %lu (%s)", (unsigned long)link_build(), link_variant());
    row = ui_para(row, line, UI_FG);
  }
  snprintf(g_console_store, sizeof(g_console_store), "Model: %s", g_model);
  ui_para(row + 1, g_console_store, UI_DIM);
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

static void wifi_join(void) {
  if (!wake_bridge(NULL)) return;
  splash("Scanning for networks...", "This can take a few seconds", UI_FG);
  link_send(CLT_WIFI_SCAN, NULL, 0);
  static scan_ctx sc;
  sc.count = 0; sc.done = false;
  link_pump(scan_cb, &sc, 8000);

  if (sc.count == 0) {
    splash("No networks found.", "Check the bridge and try again.", UI_ACCENT);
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
        char line[UI_MAX_COLS + 1];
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

/* ---------------- saved networks and certificates ---------------- */

/* A list kept on the bridge, one item a line; OK on one offers to remove it. */
static void saved_list(const char *title, const char *none, uint8_t list_msg,
                       uint8_t delete_msg, bool by_name) {
  static char text[1500];
  const char *items[16];
  for (;;) {
    net_reply r;
    net_text(list_msg, NULL, 0, text, sizeof(text), &r);
    int n = 0;
    /* Not strtok: it needs parts of the C library that an app can't link. */
    for (char *l = text; *l && n < 16;) {
      char *end = l + strcspn(l, "\n");
      const bool last = *end == 0;
      *end = 0;
      char *tab = strchr(l, '\t');
      if (tab) *tab = ' ';
      if (*l) items[n++] = l;
      l = last ? end : end + 1;
    }
    if (!r.ok || n == 0) {
      splash(r.ok ? none : "Could not read the list.", r.ok ? NULL : r.errmsg, UI_FG);
      int32_t t = 5000; eadk_event_get(&t);
      return;
    }
    int sel = ui_menu(title, items, n);
    if (sel < 0) return;
    static const char *const yes_no[] = { "Keep", "Remove" };
    if (ui_menu(items[sel], yes_no, 2) != 1) continue;
    uint8_t index = (uint8_t)sel;
    bool ok = by_name ? net_call(delete_msg, items[sel], (uint16_t)strlen(items[sel]), 4000, &r)
                      : net_call(delete_msg, &index, 1, 4000, &r);
    splash(ok ? "Removed." : "Could not remove it.", ok ? NULL : r.errmsg, ok ? UI_FG : UI_ACCENT);
    int32_t t = 1500; eadk_event_get(&t);
  }
}

static void wifi_setup(void) {
  if (!wake_bridge(NULL)) return;
  if (!(link_features() & CLF_SETUP)) { wifi_join(); return; }
  static const char *const items[] = { "Join a network", "Saved networks", "Certificates" };
  int sel = ui_menu("Wi-Fi", items, 3);
  if (sel < 0 || !wake_bridge(NULL)) return;
  if (sel == 0) wifi_join();
  else if (sel == 1) saved_list("Saved networks", "No saved networks.", CLT_WIFI_SAVED, CLT_WIFI_FORGET, true);
  else saved_list("Certificates",
                  "No added certificates. To add one, put it in stamp-setup.txt "
                  "and install this app again (see the README).",
                  CLT_CERT_LIST, CLT_CERT_DELETE, false);
}

/* ---------------- the Stamp's own firmware ---------------- */
#ifndef DEFAULT_UPDATE_URL
#define DEFAULT_UPDATE_URL "https://raw.githubusercontent.com/elaralia/N0120-Claude/" \
                           "claude/nice-tesla-4q9eqt/flash/stamp-s3/ota.json"
#endif

typedef struct { ClaudeLinkOtaInfo info; bool got, ok, done; char err[96]; } ota_ctx;

static bool ota_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  ota_ctx *c = cx;
  if (ty == CLT_OTA_INFO && len >= sizeof(c->info)) {
    memcpy(&c->info, p, sizeof(c->info));
    c->got = true;
    if (c->done) return false;           /* only checking */
    char line[32];
    snprintf(line, sizeof(line), "%lu%%   ",
             (unsigned long)(c->info.size ? 100u * (uint64_t)c->info.done / c->info.size : 0));
    ui_text(1, UI_ROWS - 2, line, UI_FG, UI_BG);
    return true;
  }
  if (ty == CLT_RESULT) { c->ok = true; return false; }
  if (ty == CLT_ERR) {
    ClaudeLinkErr er;
    memset(&er, 0, sizeof(er));
    memcpy(&er, p, len < sizeof(er) ? len : sizeof(er));
    snprintf(c->err, sizeof(c->err), "%.95s", er.msg);
    return false;
  }
  return true;
}

/* After a restart: a word from us is what confirms an update. */
static void wait_restart(const char *what) {
  splash(what, "The Stamp is restarting...", UI_FG);
  eadk_timing_msleep(2500);
  bool back = false;
  for (int i = 0; i < 25 && !back; i++) back = link_handshake(1000);
  char line[UI_MAX_COLS + 1];
  snprintf(line, sizeof(line), "Now running build %lu.", (unsigned long)link_build());
  splash(back ? line : "The Stamp has not come back yet.",
         back ? NULL : "An update that does not start is undone by itself; try "
                       "Reconnect bridge in five minutes.", back ? UI_FG : UI_ACCENT);
  int32_t t = 4000; eadk_event_get(&t);
}

static void stamp_firmware(void) {
  bool woke;
  if (!wake_bridge(&woke)) return;
  if (!(link_features() & CLF_OTA)) {
    splash("This Stamp firmware is too old.", "Flash the current one with a cable once; "
           "after that it updates over Wi-Fi.", UI_ACCENT);
    int32_t t = 6000; eadk_event_get(&t);
    return;
  }
  static const char *const items[] = { "Check for an update", "Previous version", "Restart" };
  char title[32];
  snprintf(title, sizeof(title), "Stamp build %lu", (unsigned long)link_build());
  int sel = ui_menu(title, items, 3);
  if (sel < 0 || !wake_bridge(&woke)) return;
  net_reply r;
  if (sel > 0) {
    uint8_t how = sel == 1 ? CLR_PREVIOUS : CLR_AGAIN;
    if (net_call(CLT_RESTART, &how, 1, 5000, &r)) { wait_restart(items[sel]); return; }
    splash("Not possible.", r.errmsg, UI_ACCENT);
    int32_t t = 4000; eadk_event_get(&t);
    return;
  }
  if (!wait_for_wifi(woke)) return;
  splash("Checking...", NULL, UI_FG);
  static ota_ctx c;
  memset(&c, 0, sizeof(c));
  c.done = true;
  link_send(CLT_OTA_CHECK, DEFAULT_UPDATE_URL, sizeof(DEFAULT_UPDATE_URL) - 1);
  link_pump(ota_cb, &c, 40000);
  char line[80];
  if (!c.got || c.info.available <= c.info.running) {
    snprintf(line, sizeof(line), "Build %lu is the newest.", (unsigned long)c.info.running);
    splash(c.got ? line : "Could not check.", c.got ? NULL : c.err, c.got ? UI_FG : UI_ACCENT);
    int32_t t = 4000; eadk_event_get(&t);
    return;
  }
  snprintf(line, sizeof(line), "Build %lu is available (%lu KB).",
           (unsigned long)c.info.available, (unsigned long)(c.info.size / 1024u));
  splash(line, "EXE: install  Back: not now", UI_FG);
  for (;;) {
    int32_t t = 60000;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_exe || e == eadk_event_ok) break;
    if (e == eadk_event_back || t <= 0) return;
  }
  if (!wake_bridge(&woke) || !wait_for_wifi(woke)) return;
  if (woke) {                            /* it forgot what it had found */
    link_send(CLT_OTA_CHECK, DEFAULT_UPDATE_URL, sizeof(DEFAULT_UPDATE_URL) - 1);
    link_pump(ota_cb, &c, 40000);
  }
  splash("Updating the Stamp...", "Keep this app open.", UI_FG);
  memset(&c, 0, sizeof(c));
  link_send(CLT_OTA_START, NULL, 0);
  link_pump(ota_cb, &c, 60000);
  if (c.ok) { wait_restart("Installed."); return; }
  splash("The update failed.", c.err[0] ? c.err : "No answer. The old version is still there.", UI_ACCENT);
  int32_t t = 6000; eadk_event_get(&t);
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
  if (!wake_bridge(NULL)) return;
  link_send(CLT_API_KEY_SET, key, (uint16_t)n);

  splash("Storing key on bridge...", NULL, UI_FG);
  terminal_ctx kc = { false, false };
  link_pump(terminal_cb, &kc, 2500);
  splash(kc.ok ? "API key stored." : "No confirmation from bridge.",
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
  /* Calculator mode: the reply is also split into lines, and "C ..." /
   * "G ..." lines are handed to Calculation and Grapher. */
  bool calc;
  char line[256];
  uint16_t line_len;
  bool line_long;
  uint8_t calcs, graphs, equations, dropped;
  bool text_dropped;
  bool seen_text;          /* a T line was already added */
  const char *question;    /* the prompt's first line, for the Q line */
  size_t question_len;
} ask_ctx;

/* ---------------- Calculator mode handoff ----------------
 * Kept in a static (zero-initialised) block; the patched Epsilon copies it
 * out when this app exits (shared/n0120_handoff.h). */
static N0120HandoffBlock g_handoff;

static bool handoff_add(char kind, const char *expr, size_t n) {
  if (g_handoff.len + 2 + n + 1 > N0120_HANDOFF_TEXT_MAX) return false;
  char *t = g_handoff.text + g_handoff.len;
  t[0] = kind; t[1] = ' ';
  memcpy(t + 2, expr, n);
  t[2 + n] = '\n';
  g_handoff.len += (uint32_t)(n + 3);
  g_handoff.hash = n0120_handoff_hash(g_handoff.text, g_handoff.len);
  g_handoff.magic1 = N0120_HANDOFF_MAGIC1;
  g_handoff.magic0 = N0120_HANDOFF_MAGIC0;
  return true;
}

/* A new question replaces the last one's Q/T lines (shown in Notes);
 * C/G/E lines not yet delivered stay. */
static void handoff_drop_answer(void) {
  uint32_t w = 0;
  for (uint32_t r = 0; r < g_handoff.len;) {
    uint32_t e = r;
    while (e < g_handoff.len && g_handoff.text[e] != '\n') e++;
    char k = g_handoff.text[r];
    if (k != 'Q' && k != 'T') {
      memmove(g_handoff.text + w, g_handoff.text + r, e + 1 - r);
      w += e + 1 - r;
    }
    r = e + 1;
  }
  g_handoff.len = w;
  g_handoff.hash = n0120_handoff_hash(g_handoff.text, g_handoff.len);
}

/* Does s match the question, ignoring case, spaces and punctuation? Claude
 * restates the question first, which the Q line already shows. */
static bool same_as_question(const ask_ctx *a, const char *s, size_t n) {
  const char *q = a->question;
  size_t qn = a->question_len, i = 0, j = 0;
  if (qn == 0) return false;
  for (;;) {
    while (i < n && !isalnum((unsigned char)s[i])) i++;
    while (j < qn && !isalnum((unsigned char)q[j])) j++;
    if (i == n || j == qn) return i == n && j == qn;
    if (tolower((unsigned char)s[i]) != tolower((unsigned char)q[j]))
      return false;
    i++; j++;
  }
}

/* One complete reply line: "C <expr>", "G <function>" or "E <equation>",
 * possibly indented or with a "- " bullet. Anything else is ordinary text,
 * kept as a "T" line for the Claude page of Notes (Shift then Ans). */
static void handoff_line(ask_ctx *a, const char *s, size_t n) {
  const char *raw = s;
  size_t raw_n = n;
  while (n && (*s == ' ' || *s == '-' || *s == '*')) { s++; n--; }
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\r')) n--;
  if (n < 3 || (s[0] != 'C' && s[0] != 'G' && s[0] != 'E') ||
      (s[1] != ' ' && s[1] != ':')) {
    while (raw_n && (raw[raw_n - 1] == ' ' || raw[raw_n - 1] == '\r')) raw_n--;
    bool first = !a->seen_text && raw_n > 0;
    if (raw_n > 0) a->seen_text = true;
    if (first && same_as_question(a, raw, raw_n)) return;
    if (!handoff_add('T', raw, raw_n)) a->text_dropped = true;
    return;
  }
  char kind = s[0];
  s += 2; n -= 2;
  while (n && *s == ' ') { s++; n--; }
  if (n == 0) return;
  if (kind == 'G') {
    /* Grapher names y= functions itself; "f(x)=" could clash with one the
     * user already has, so it becomes "y=". */
    const char *eq = memchr(s, '=', n);
    if (!eq) {
      char buf[256];
      if (n > sizeof(buf) - 3) n = sizeof(buf) - 3;
      buf[0] = 'y'; buf[1] = '=';
      memcpy(buf + 2, s, n);
      if (handoff_add('G', buf, n + 2)) a->graphs++; else a->dropped++;
      return;
    }
    if (eq - s >= 4 && eq[-1] == ')' && eq[-2] == 'x' && eq[-3] == '(') {
      char buf[256];
      size_t rest = n - (size_t)(eq + 1 - s);
      if (rest > sizeof(buf) - 3) rest = sizeof(buf) - 3;
      buf[0] = 'y'; buf[1] = '=';
      memcpy(buf + 2, eq + 1, rest);
      if (handoff_add('G', buf, rest + 2)) a->graphs++; else a->dropped++;
      return;
    }
  }
  if (handoff_add(kind, s, n)) {
    if (kind == 'C') a->calcs++;
    else if (kind == 'E') a->equations++;
    else a->graphs++;
  } else {
    a->dropped++;
  }
}

static void handoff_feed(ask_ctx *a, const char *p, size_t len) {
  for (size_t i = 0; i < len; i++) {
    char ch = p[i];
    if (ch == '\n') {
      if (!a->line_long) handoff_line(a, a->line, a->line_len);
      a->line_len = 0;
      a->line_long = false;
    } else if (a->line_len < sizeof(a->line)) {
      a->line[a->line_len++] = ch;
    } else if (!a->line_long && (a->line[0] == 'C' || a->line[0] == 'G' ||
                                 a->line[0] == 'E') && a->line[1] == ' ') {
      a->line_long = true;               /* an over-long expression: drop it */
    } else if (!a->line_long) {
      /* A long paragraph: pass on what we have as text and carry on. */
      if (!handoff_add('T', a->line, a->line_len)) a->text_dropped = true;
      a->seen_text = true;
      a->line_len = 0;
      a->line[a->line_len++] = ch;
    }
  }
}

static void ask_text(const char *p, size_t len, void *cx) {
  ask_ctx *a = cx;
  ui_console_append(a->con, p, len);
  if (a->calc) handoff_feed(a, p, len);
}

static bool ask_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  ask_ctx *a = cx;
  if (ty == CLT_STREAM) {
    /* No render here: a full redraw outlasts the 16-byte RX FIFO and drops
     * later frames (often the final RESULT). The backlight is off during the
     * request anyway; the whole reply is drawn once it completes. */
    ask_text((const char *)p, len, a);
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
/* The JPEG itself lives on the bridge; the app only tracks that one is attached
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
        char line[UI_MAX_COLS + 1];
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

static void take_photo_screen(void);
static void take_photo(void) {
  if (!wake_bridge(NULL)) return;
  small_text t = small_text_begin();   /* text drawn over the preview */
  take_photo_screen();
  small_text_end(t);
}

static void take_photo_screen(void) {
  for (;;) {
    /* Black background up front: the preview then paints over it with no
     * full-screen clear while pixels are arriving. */
    ui_fill(eadk_color_black);
    ui_text(1, 6, "Capturing... hold still", eadk_color_white, eadk_color_black);

    ClaudeLinkCamReq req;
    memset(&req, 0, sizeof(req));
    req.want_autofocus = 1;          /* ignored by fixed-focus sensors */
    g_photo_attached = false;        /* a new capture replaces the held image */
    link_fast_begin(12);             /* 12 ms: time to draw each piece */
    link_send(CLT_CAM_CAPTURE, &req, sizeof(req));

    static cam_ctx c;
    memset(&c, 0, sizeof(c));
    link_pump(cam_cb, &c, 15000);    /* idle timeout; every frame resets it */
    link_fast_end();

    if (!c.done || c.error || !c.got_info) {
      splash("Photo failed.", c.done ? c.errmsg : "No answer from bridge.", UI_ACCENT);
      ui_text(0, UI_ROWS - 1, "EXE: retry   Back: menu", UI_DIM, UI_BG);
      int32_t t = 60000;
      eadk_event_t e = eadk_event_get(&t);
      if (e == eadk_event_exe || e == eadk_event_ok) continue;
      return;
    }

    char line[UI_MAX_COLS + 1];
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

#endif /* CAMERA */

/* ---------------- modes ----------------
 * The bridge turns the mode into the system prompt (shared/claude_prompts.h),
 * which says how to answer; the text here is only what the user sees. */
static const char *mode_name(uint8_t m) {
  switch (m) {
    case CLM_CHAT:       return "Chat";
    case CLM_NEXT_STEP:  return "Next step";
    case CLM_CALCULATOR: return "Calculator";
    case CLM_CAS:        return "Online CAS";
    default:             return "Solve";
  }
}

#ifdef CAMERA
/* Sent when a photo is attached and the question is left empty. */
static const char *mode_photo_prompt(uint8_t m) {
  switch (m) {
    case CLM_CHAT:      return "Answer the question in this photo.";
    case CLM_NEXT_STEP: return "What is my next step?";
    default:            return "Solve this.";
  }
}
#endif

static void pick_mode(void) {
  static const char *const items[] = {
    "Solve: full working",
    "Next step only",
    "Calculator + graphs",
    "Online CAS (Python)",
    "Chat: short answers",
  };
  static const uint8_t modes[] = { CLM_SOLVE, CLM_NEXT_STEP, CLM_CALCULATOR,
                                   CLM_CAS, CLM_CHAT };
  int sel = ui_menu("Mode", items, 5);
  if (sel < 0) return;
  g_mode = modes[sel];
  if (g_mode == CLM_CALCULATOR) {
    splash("Calculator mode",
           "Claude also lists the calculations it used. When you leave this "
           "app they are added to the Calculation history, and any graphs to "
           "Grapher. Needs the N0120 Epsilon.", UI_FG);
    int32_t t = 8000; eadk_event_get(&t);
  } else if (g_mode == CLM_CAS) {
    splash("Online CAS",
           "Claude computes the answer by running Python (SymPy) on "
           "Anthropic's servers: exact algebra, calculus, number theory and "
           "more. Slower and costs more API credit than other modes. Results "
           "go to Calculation like Calculator mode.", UI_FG);
    int32_t t = 8000; eadk_event_get(&t);
  }
}

static void ask_claude(void) {
  static char prompt[1024] = {0};
  char title[48];
#ifdef CAMERA
  snprintf(title, sizeof(title), g_photo_attached ? "%s [photo]" : "%s",
           mode_name(g_mode));
  if (!ui_input_line(title, prompt, sizeof(prompt), false)) return;
  if (prompt[0] == 0 && g_photo_attached)
    strncpy(prompt, mode_photo_prompt(g_mode), sizeof(prompt) - 1);
#else
  snprintf(title, sizeof(title), "%s", mode_name(g_mode));
  if (!ui_input_line(title, prompt, sizeof(prompt), false)) return;
#endif
  size_t plen = strlen(prompt);
  if (plen == 0) return;

  /* Build request header + prompt payload. */
  ClaudeLinkApiRequest req;
  memset(&req, 0, sizeof(req));
  req.prompt_len = (uint16_t)plen;
  /* Claude Fable always thinks first, and its thinking counts against
   * max_tokens, so it gets the full allowance in every mode. */
  bool fable = strncmp(g_model, "claude-fable", 12) == 0;
  req.max_tokens = (g_mode == CLM_CAS || fable)
                       ? 8192
                       : (g_mode == CLM_CALCULATOR ? 2048 : 1024);
  req.stream = 1;
  req.mode = g_mode;
  strncpy(req.model, g_model, sizeof(req.model) - 1);
#ifdef CAMERA
  req.attach_image = g_photo_attached ? 1 : 0;
#endif

  bool woke;
  if (!wake_bridge(&woke)) return;
  if (!wait_for_wifi(woke)) return;

  /* A bridge that takes web requests gets the whole API request written here
   * (claude_msg.c); an older one builds it itself from this one frame, which
   * holds a shorter question. */
  const bool own = net_available();
  if (!own && plen > CLAUDE_LINK_MAX_PAYLOAD - sizeof(req))
    plen = CLAUDE_LINK_MAX_PAYLOAD - sizeof(req);
  uint8_t payload[CLAUDE_LINK_MAX_PAYLOAD];
  req.prompt_len = (uint16_t)plen;
  const uint16_t total = own ? 0 : (uint16_t)(sizeof(req) + plen);
  if (!own) {
    memcpy(payload, &req, sizeof(req));
    memcpy(payload + sizeof(req), prompt, plen);
  }

  ui_console_init(&g_con, g_console_store, sizeof(g_console_store));
#ifdef CAMERA
  if (req.attach_image) ui_console_append(&g_con, "[photo attached]\n", 17);
#endif
  ui_console_append(&g_con, "> ", 2);
  ui_console_append(&g_con, prompt, plen);
  ui_console_append(&g_con, "\n\n", 2);
  ui_console_render(&g_con, "Claude");

  if (!own && !link_send(CLT_API_REQUEST, payload, total)) {
    ui_console_append(&g_con, "[request too large]\n", 20);
    ui_console_render(&g_con, "Claude");
  } else {
    ask_ctx a; memset(&a, 0, sizeof(a)); a.con = &g_con;
    a.calc = (g_mode == CLM_CALCULATOR || g_mode == CLM_CAS);
    if (a.calc) {
      /* The question heads the Claude page of Notes. */
      handoff_drop_answer();
      size_t qn = 0;
      while (qn < plen && prompt[qn] != '\n') qn++;
      handoff_add('Q', prompt, qn);
      a.question = prompt; a.question_len = qn;
    }
    /* Dim the backlight for the duration of the request. The backlight is the
     * calculator's biggest current draw; when the bridge is powered from the
     * calculator's own battery, cutting it gives the Wi-Fi/TLS transmit bursts
     * (~200-300mA, short-lived) more headroom. Cut all the way to 0 during the
     * request: the reply is not read until it is restored, when the full
     * response is rendered. Restored right after the reply completes. */
    uint8_t saved_brightness = eadk_backlight_brightness();
    eadk_backlight_set_brightness(0);
    /* Idle budget, reset by each stream chunk inside link_pump; Python runs
     * between chunks in Online CAS mode. */
    if (own) {
      net_reply r;
      claude_ask(g_model, g_mode, prompt, plen, req.attach_image != 0, ask_text, &a, &r);
      a.done = true;
      a.error = !r.ok;
      a.errcode = r.err;
      memcpy(a.errmsg, r.errmsg, sizeof(a.errmsg));
      const char *why = claude_stop_note(r.stop);
      if (why) ui_console_append(&g_con, why, strlen(why));
    } else {
      link_pump(ask_cb, &a, (g_mode == CLM_CAS || fable) ? 200000 : 60000);
    }
    eadk_backlight_set_brightness(saved_brightness);
#ifdef CAMERA
    /* The photo went with this request (the bridge drops it on success), or the
     * bridge no longer has it; either way it is no longer attached. On other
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
    if (a.calc) {
      handoff_feed(&a, "\n", 1);   /* a last line without a newline */
      char note[256];
      int n;
      if (a.calcs || a.graphs || a.equations)
        n = snprintf(note, sizeof(note),
                     "[When you leave this app: %u calculation%s to Calculation, "
                     "%u graph%s to Grapher, %u equation%s to Equations%s. "
                     "After that, Shift then Ans shows this answer in any app.]\n",
                     a.calcs, a.calcs == 1 ? "" : "s",
                     a.graphs, a.graphs == 1 ? "" : "s",
                     a.equations, a.equations == 1 ? "" : "s",
                     a.dropped ? "; some did not fit" : "");
      else
        n = snprintf(note, sizeof(note),
                     "[no calculations to send. When you leave this app, Shift "
                     "then Ans shows this answer in any app.]\n");
      ui_console_append(&g_con, note, (size_t)n);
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
    "claude-sonnet-5-6",
    "claude-opus-5-6",
    "claude-fable-5-2",
    "claude-haiku-5-5",
    "custom...",
  };
  int sel = ui_menu("Choose model", models, 5);
  if (sel < 0) return;
  if (sel == 4) {
    char m[48] = {0};
    if (ui_input_line("Model id", m, sizeof(m), false) && m[0])
      strncpy(g_model, m, sizeof(g_model) - 1);
  } else {
    strncpy(g_model, models[sel], sizeof(g_model) - 1);
  }
}

/* ============================ web page ============================ */

/* HTML to readable text, in place: tags, scripts and styles go, common
 * entities become characters. */
static size_t html_text(char *s, size_t n) {
  static const struct { const char *name; char c; } ents[] = {
    { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&#39;", '\'' }, { "&nbsp;", ' ' },
  };
  size_t w = 0;
  for (size_t i = 0; i < n;) {
    if (s[i] == '<') {
      const char *end = strncmp(s + i, "<script", 7) == 0 ? "</script>"
                      : strncmp(s + i, "<style", 6) == 0 ? "</style>"
                      : strncmp(s + i, "<!--", 4) == 0 ? "-->" : ">";
      const char *e = strstr(s + i, end);
      const bool line = strncmp(s + i, "</p", 3) == 0 || strncmp(s + i, "<br", 3) == 0 ||
                        strncmp(s + i, "</h", 3) == 0 || strncmp(s + i, "</li", 4) == 0 ||
                        strncmp(s + i, "</div", 5) == 0 || strncmp(s + i, "</t", 3) == 0;
      if (!e) break;
      i = (size_t)(e - s) + strlen(end);
      if (line && w && s[w - 1] != '\n') s[w++] = '\n';
      continue;
    }
    char c = s[i];
    size_t used = 1;
    for (size_t k = 0; c == '&' && k < sizeof(ents) / sizeof(ents[0]); k++)
      if (strncmp(s + i, ents[k].name, strlen(ents[k].name)) == 0) { c = ents[k].c; used = strlen(ents[k].name); }
    i += used;
    if (isspace((unsigned char)c)) {
      if (w && !isspace((unsigned char)s[w - 1])) s[w++] = ' ';
    } else {
      s[w++] = c;
    }
  }
  s[w] = 0;
  return w;
}

static void web_page(void) {
  static char url[200] = "https://";
  static char page[16384];
  if (!ui_input_line("Web address", url, sizeof(url), false)) return;
  bool woke;
  if (!wake_bridge(&woke)) return;
  if (!net_available()) {
    splash("This Stamp firmware is too old.", "It can't open web addresses.", UI_ACCENT);
    int32_t t = 4000; eadk_event_get(&t);
    return;
  }
  if (!wait_for_wifi(woke)) return;
  splash("Loading...", "Hold Back to cancel", UI_FG);
  net_request q = { .url = url, .sink = CLW_SINK_HOLD, .timeout_s = 20 };
  net_reply r;
  ui_console_init(&g_con, g_console_store, sizeof(g_console_store));
  char head[120];
  if (!net_send(&q, NULL, NULL, &r)) {
    snprintf(head, sizeof(head), "[error] %s\n", r.errmsg);
    ui_console_append(&g_con, head, strlen(head));
  } else {
    size_t n = net_read(0, page, sizeof(page) - 1);
    page[n] = 0;
    if (strstr(r.type, "html")) n = html_text(page, n);
    if (r.status != 200) {
      snprintf(head, sizeof(head), "[status %u]\n", r.status);
      ui_console_append(&g_con, head, strlen(head));
    }
    if (n > sizeof(g_console_store) - 200) n = sizeof(g_console_store) - 200;
    ui_console_append(&g_con, page, n);
    if (n == 0 || r.total > sizeof(page) - 1) {
      snprintf(head, sizeof(head), "\n[%lu bytes, %s]\n", (unsigned long)r.total, r.type);
      ui_console_append(&g_con, head, strlen(head));
    }
  }
  g_con.follow = false;                  /* read from the top */
  g_con.top_line = 0;
  for (;;) {
    ui_console_render(&g_con, "Web");
    int32_t t = 60000;
    if (!ui_console_handle(&g_con, eadk_event_get(&t))) break;
  }
}

/* ============================ bridge log ============================ */
static bool log_only_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  (void)ty; (void)p; (void)len; (void)cx;
  return true;   /* link_pump stores CLT_LOG lines itself */
}

static void show_bridge_log_screen(void);
static void show_bridge_log(void) {
  small_text t = small_text_begin();   /* log lines are up to 45 columns */
  show_bridge_log_screen();
  small_text_end(t);
}

static void show_bridge_log_screen(void) {
  const int first_row = 1, rows = UI_ROWS - 2;
  unsigned shown = ~0u;
  uart_present();
  ui_clear();
  for (;;) {
    int32_t t = 1;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return;
    /* Returns once the line has been quiet for 40 ms, so drawing below never
     * overlaps incoming bytes for long. */
    link_pump(log_only_cb, NULL, 40);

    unsigned total = link_log_total();
    if (total == shown) continue;
    shown = total;
    ui_clear();
    ui_title("Bridge log (live)");
    unsigned start = total > (unsigned)rows ? total - (unsigned)rows : 0;
    for (unsigned i = start; i < total; i++)
      ui_text(0, first_row + (int)(i - start), link_log_line(i), UI_FG, UI_BG);
    if (total == 0)
      ui_text(1, 3, "No log lines yet. Power-cycle the Stamp", UI_DIM, UI_BG);
    ui_text(0, UI_ROWS - 1, "Back: menu", UI_DIM, UI_BG);
  }
}

/* ============================ UART diagnostics ============================ */
static inline uint32_t usart_reg(uint32_t off) {
  return *(volatile uint32_t *)(uintptr_t)(TGT_USART_BASE + off);
}

static void uart_diag_screen(void);
static void uart_diag(void) {
  small_text t = small_text_begin();   /* a full screen of registers */
  uart_diag_screen();
  small_text_end(t);
}

static void uart_diag_screen(void) {
  static const char hx[] = "0123456789ABCDEF";
  uint8_t last[16] = {0};
  int nlast = 0;
  unsigned long total = 0, pings = 0, fe = 0, ne = 0, ore = 0, pe = 0;
  uint64_t next_draw = 0;

  uart_present();   /* turns the RX FIFO on if the USART is up */
  ui_clear();
  ui_title("UART diagnostics");
  ui_text(1, UI_ROWS - 1, "OK: hello+ping  1: baud test  Back: exit", UI_DIM, UI_BG);

  for (;;) {
    int32_t t = 1;
    eadk_event_t e = eadk_event_get(&t);
    if (e == eadk_event_back) return;
    if (e == eadk_event_ok || e == eadk_event_exe) {
      ClaudeLinkHello hello = {
        .version = CLAUDE_LINK_VERSION, .role = 0, .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
      };
      link_send(CLT_HELLO, &hello, sizeof(hello));
      link_send(CLT_PING, NULL, 0);
      pings++;
    }
    if (e == eadk_event_one) {
      /* Time 2000 frames (10 bits each) on TX to measure the real baud. */
      const unsigned n = 2000;
      while (!(usart_reg(TGT_USART_ISR_OFF) & TGT_USART_ISR_TC)) {}
      uint64_t t0 = eadk_timing_millis();
      while (eadk_timing_millis() == t0) {}
      t0 = eadk_timing_millis();
      for (unsigned i = 0; i < n; i++) uart_write_byte(0x55);
      while (!(usart_reg(TGT_USART_ISR_OFF) & TGT_USART_ISR_TC)) {}
      uint64_t dt = eadk_timing_millis() - t0;
      char l[UI_MAX_COLS + 1];
      if (dt == 0) dt = 1;
      unsigned long baud = (unsigned long)((uint64_t)n * 10u * 1000u / dt);
      snprintf(l, sizeof(l), "baud test: %lu ms -> ~%lu baud     ", (unsigned long)dt, baud);
      ui_text(1, UI_ROWS - 2, l, UI_ACCENT, UI_BG);
      snprintf(l, sizeof(l), "(expect 174 ms / 115200; clk ~%lu MHz)  ",
               baud * 1172ul / 1000000ul);
      ui_text(1, 9, l, UI_DIM, UI_BG);
    }

    uint32_t isr = usart_reg(TGT_USART_ISR_OFF);
    if (isr & 0xFu) {
      if (isr & 1u) pe++;
      if (isr & 2u) fe++;
      if (isr & 4u) ne++;
      if (isr & 8u) ore++;
      *(volatile uint32_t *)(uintptr_t)TGT_USART_ICR = 0xFu;
    }
    uint8_t b;
    while (uart_read_byte(&b)) {
      total++;
      if (nlast < 16) last[nlast++] = b;
      else { memmove(last, last + 1, 15); last[15] = b; }
    }

    uint64_t now = eadk_timing_millis();
    if (now < next_draw) continue;
    next_draw = now + 150;

    uint32_t cr1 = usart_reg(TGT_USART_CR1_OFF);
    char l[UI_MAX_COLS + 1];
    snprintf(l, sizeof(l), "CR1 %08lX UE%d RE%d TE%d FIFO%d      ",
             (unsigned long)cr1, (int)(cr1 & 1u), (int)((cr1 >> 2) & 1u),
             (int)((cr1 >> 3) & 1u), (int)((cr1 >> 29) & 1u));
    ui_text(1, 2, l, UI_FG, UI_BG);
    snprintf(l, sizeof(l), "CR2 %08lX  CR3 %08lX      ",
             (unsigned long)usart_reg(TGT_USART_CR2_OFF),
             (unsigned long)usart_reg(TGT_USART_CR3_OFF));
    ui_text(1, 3, l, UI_FG, UI_BG);
    snprintf(l, sizeof(l), "BRR %lu  (bootloader sets 1172)      ",
             (unsigned long)usart_reg(TGT_USART_BRR_OFF));
    ui_text(1, 4, l, UI_FG, UI_BG);
    if (uart_single_wire())
      snprintf(l, sizeof(l), "1-wire echo %s coll %u restored %u    ",
               uart_echo_mode() == 1 ? "yes" : uart_echo_mode() == 0 ? "NO" : "?",
               uart_collisions(), uart_restores());
    else
      snprintf(l, sizeof(l), "two wires (TX PB6, RX PB7)  restored %u     ",
               uart_restores());
    ui_text(1, 6, l, UI_FG, UI_BG);
    snprintf(l, sizeof(l), "ISR %08lX      ", (unsigned long)isr);
    ui_text(1, 5, l, UI_FG, UI_BG);
    snprintf(l, sizeof(l), "errors  FE %lu  NE %lu  ORE %lu  PE %lu      ", fe, ne, ore, pe);
    ui_text(1, 7, l, (fe || ne) ? UI_ACCENT : UI_FG, UI_BG);
    snprintf(l, sizeof(l), "bytes in %lu   pings sent %lu      ", total, pings);
    ui_text(1, 8, l, UI_FG, UI_BG);

    char hexl[2][UI_MAX_COLS + 1], asc[UI_MAX_COLS + 1];
    for (int row = 0; row < 2; row++) {
      int p = 0;
      for (int i = row * 8; i < row * 8 + 8; i++) {
        if (i < nlast) { hexl[row][p++] = hx[last[i] >> 4]; hexl[row][p++] = hx[last[i] & 15]; }
        else { hexl[row][p++] = ' '; hexl[row][p++] = ' '; }
        hexl[row][p++] = ' ';
      }
      hexl[row][p] = 0;
    }
    int p = 0;
    for (int i = 0; i < 16; i++)
      asc[p++] = (i < nlast && last[i] >= 0x20 && last[i] < 0x7f) ? (char)last[i] : (i < nlast ? '.' : ' ');
    asc[p] = 0;
    ui_text(1, 10, "last bytes:", UI_DIM, UI_BG);
    ui_text(1, 11, hexl[0], UI_FG, UI_BG);
    ui_text(1, 12, hexl[1], UI_FG, UI_BG);
    ui_text(1, 13, asc, UI_FG, UI_BG);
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
    M_MODE, M_WIFI, M_KEY, M_MODEL, M_WEB, M_STAMP, M_STATUS, M_TEXT, M_LOG, M_DIAG, M_QUIT, M_COUNT
  };
  /* Connect straight away; the menu still offers Reconnect if this fails
   * or is cancelled with Back. */
  if (connect_bridge(false, 25)) {   /* ~40 s: covers a Stamp in timer sleep */
    g_connected = true;
    setup_push();
  } else {
    splash("Bridge not answering.", "Use Connect bridge to retry.", UI_ACCENT);
    int32_t t = 1500; eadk_event_get(&t);
  }
  for (;;) {
    const char *menu[M_COUNT];
    menu[M_CONNECT] = g_connected ? "Reconnect bridge" : "Connect bridge";
    menu[M_ASK]    = "Ask Claude";
#ifdef CAMERA
    menu[M_PHOTO]  = g_photo_attached ? "Retake photo  [attached]" : "Take photo";
#endif
    char mode_item[32];
    snprintf(mode_item, sizeof(mode_item), "Mode: %s", mode_name(g_mode));
    menu[M_MODE]   = mode_item;
    menu[M_WIFI]   = "Wi-Fi setup";
    menu[M_KEY]    = "Set API key";
    menu[M_MODEL]  = "Choose model";
    menu[M_WEB]    = "Open web address";
    menu[M_STAMP]  = "Stamp firmware";
    menu[M_STATUS] = "Status";
    menu[M_TEXT]   = ui_scale() == 2 ? "Text size: big" : "Text size: normal";
    menu[M_LOG]    = "Bridge log";
    menu[M_DIAG]   = "UART diagnostics";
    menu[M_QUIT]   = "Quit";
    int sel = ui_menu("Claude on NumWorks", menu, M_COUNT);
    if (!g_connected && sel != M_CONNECT && sel != M_MODEL && sel != M_DIAG &&
        sel != M_TEXT && sel != M_MODE &&
        sel != M_LOG && sel != M_QUIT && sel != -1) {
      splash("Bridge not connected.", "Connect the bridge first.", UI_ACCENT);
      int32_t t = 2000; eadk_event_get(&t);
      continue;
    }
    switch (sel) {
      case M_CONNECT:
        if (connect_bridge(!g_connected, 20)) {
          g_connected = true;
          splash("Bridge connected!", NULL, UI_FG);
          int32_t t = 1200; eadk_event_get(&t);
          setup_push();
        }
        break;
      case M_ASK:    ask_claude();  break;
#ifdef CAMERA
      case M_PHOTO:  take_photo();  break;
#endif
      case M_MODE:   pick_mode();   break;
      case M_WIFI:   wifi_setup();  break;
      case M_KEY:    set_api_key(); break;
      case M_MODEL:  pick_model();  break;
      case M_WEB:    web_page();    break;
      case M_STAMP:  stamp_firmware(); break;
      case M_STATUS: show_status(); break;
      case M_TEXT:   ui_set_scale(ui_scale() == 2 ? 1 : 2); break;
      case M_LOG:    show_bridge_log(); break;
      case M_DIAG:   uart_diag();   break;
      case M_QUIT: case -1:
        if (g_connected) link_bye();
        ui_clear();
        return 0;
    }
  }
}
