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
    if (link_handshake(1500)) return true;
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
      ClaudeLinkErr er; memcpy(&er, p, sizeof(er) < len ? sizeof(er) : len);
      strncpy(a->errmsg, er.msg, sizeof(a->errmsg) - 1);
    }
    return false;
  }
  return true;
}

static void ask_claude(void) {
  static char prompt[512] = {0};
  if (!ui_input_line("Ask Claude", prompt, sizeof(prompt), false)) return;
  size_t plen = strlen(prompt);
  if (plen == 0) return;

  /* Build request header + prompt payload. */
  ClaudeLinkApiRequest req;
  memset(&req, 0, sizeof(req));
  req.prompt_len = (uint16_t)plen;
  req.max_tokens = 1024;
  req.stream = 1;
  strncpy(req.model, g_model, sizeof(req.model) - 1);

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
int main(int argc, char *argv[]) {
  (void)argc; (void)argv;
  eadk_backlight_set_brightness(220);

  if (!connect_pico()) {
    splash("Could not reach the Pico.", "See docs/troubleshooting.md", UI_ACCENT);
    int32_t t = 4000; eadk_event_get(&t);
    return 0;
  }

  for (;;) {
    static const char *const menu[] = {
      "Ask Claude",
      "Wi-Fi setup",
      "Set API key",
      "Choose model",
      "Status",
      "Quit",
    };
    int sel = ui_menu("Claude on NumWorks", menu, 6);
    switch (sel) {
      case 0: ask_claude();  break;
      case 1: wifi_setup();  break;
      case 2: set_api_key(); break;
      case 3: pick_model();  break;
      case 4: show_status(); break;
      case 5: case -1:
        ui_clear();
        return 0;
    }
  }
}
