/* setup.c — see setup.h.
 *
 * stamp-setup.txt becomes stamp_setup.h (tools/stamp_setup.py, run by make),
 * so installing this app over the calculator's own USB port carries Wi-Fi
 * passwords and certificates to the Stamp without touching its USB port. */
#include "setup.h"
#include "link.h"
#include "net.h"
#include "ui.h"

#include <eadk.h>
#include <stdio.h>
#include <string.h>

#if __has_include("defaults.h")
#include "defaults.h"
#endif

typedef struct { const char *ssid, *psk; } setup_network;
typedef struct { const unsigned char *der; unsigned len; } setup_cert;
#if __has_include("stamp_setup.h")
#include "stamp_setup.h"
#else
#define SETUP_NETWORKS 0
#define SETUP_CERTS 0
static const setup_network k_networks[1];
static const setup_cert k_certs[1];
#endif

#if defined(SETUP_API_KEY)
static const char k_key[] = SETUP_API_KEY;
#elif defined(DEFAULT_API_KEY)
static const char k_key[] = DEFAULT_API_KEY;
#else
static const char k_key[] = "";
#endif
#ifndef DEFAULT_WIFI_SSID
#define DEFAULT_WIFI_SSID ""
#define DEFAULT_WIFI_PSK ""
#endif

static void say(const char *l1, const char *l2, eadk_color_t c, int32_t ms) {
  ui_clear();
  ui_title("Settings");
  int row = ui_para(2, l1, c) + 1;
  if (l2) ui_para(row, l2, UI_DIM);
  if (ms) eadk_event_get(&ms);
}

/* Variables, so that a count of 0 is not a warning. */
static const unsigned k_nets = SETUP_NETWORKS, k_ncerts = SETUP_CERTS;

/* ---- which settings these are ---- */

static uint32_t mix(uint32_t h, const void *p, size_t n) {   /* FNV-1a */
  const uint8_t *b = p;
  while (n--) h = (h ^ *b++) * 16777619u;
  return h;
}
static uint32_t mix_str(uint32_t h, const char *s) { return mix(h, s, strlen(s) + 1); }

static int32_t setup_id(void) {
  uint32_t h = mix_str(2166136261u, k_key);
  h = mix_str(mix_str(h, DEFAULT_WIFI_SSID), DEFAULT_WIFI_PSK);
  for (unsigned i = 0; i < k_nets; i++)
    h = mix_str(mix_str(h, k_networks[i].ssid), k_networks[i].psk);
  for (unsigned i = 0; i < k_ncerts; i++) h = mix(h, k_certs[i].der, k_certs[i].len);
  return h ? (int32_t)h : 1;             /* 0: a bridge that has had none */
}

/* ---- sending them ---- */

static void fill(ClaudeLinkWifiConnect *c, const char *ssid, const char *psk) {
  memset(c, 0, sizeof(*c));
  strncpy(c->ssid, ssid, sizeof(c->ssid) - 1);
  strncpy(c->psk, psk, sizeof(c->psk) - 1);
}

static bool send_network(const char *ssid, const char *psk, net_reply *r) {
  ClaudeLinkWifiConnect c;
  if (!ssid[0]) return true;
  fill(&c, ssid, psk);
  return net_call(CLT_WIFI_SAVE, &c, sizeof(c), 4000, r);
}

static bool send_cert(const setup_cert *k, net_reply *r) {
  static uint8_t f[CLAUDE_LINK_MAX_PAYLOAD];
  const unsigned step = sizeof(f) - sizeof(ClaudeLinkCertPut);
  for (unsigned off = 0; off < k->len; off += step) {
    ClaudeLinkCertPut h = { .offset = (uint16_t)off, .total = (uint16_t)k->len };
    unsigned n = k->len - off < step ? k->len - off : step;
    memcpy(f, &h, sizeof(h));
    memcpy(f + sizeof(h), k->der + off, n);
    /* A piece sent twice is fine, so a lost answer costs only a retry. */
    bool ok = false;
    for (int i = 0; i < 3 && !ok; i++) {
      ok = net_call(CLT_CERT_PUT, f, (uint16_t)(sizeof(h) + n), 3000, r);
      if (!ok && r->err != CLE_TIMEOUT) return false;
    }
    if (!ok) return false;
  }
  return true;
}

static bool send_all(net_reply *r) {
  if (k_key[0] && !net_call(CLT_API_KEY_SET, k_key, (uint16_t)strlen(k_key), 3000, r)) return false;
  /* Certificates: exactly those of the file, if there is one. */
#ifdef HAVE_STAMP_SETUP
  const uint8_t all = 0xFF;
  if (!net_call(CLT_CERT_DELETE, &all, 1, 4000, r)) return false;
#endif
  for (unsigned i = 0; i < k_ncerts; i++) if (!send_cert(&k_certs[i], r)) return false;
  /* Networks: each one goes in front, so the first of the file goes last. */
  if (!send_network(DEFAULT_WIFI_SSID, DEFAULT_WIFI_PSK, r)) return false;
  for (unsigned i = k_nets; i-- > 0;)
    if (!send_network(k_networks[i].ssid, k_networks[i].psk, r)) return false;
  return true;
}

/* A bridge from before CLF_SETUP: the key each time, and one network. */
static bool g_up;
static bool state_cb(uint8_t ty, const uint8_t *p, uint16_t len, void *cx) {
  (void)cx;
  if (ty != CLT_WIFI_STATE || len < 1) return true;
  g_up = p[0] == CLW_CONNECTED;
  return false;
}

static void push_old(void) {
  if (k_key[0]) net_call(CLT_API_KEY_SET, k_key, (uint16_t)strlen(k_key), 2500, NULL);
  const char *ssid = SETUP_NETWORKS ? k_networks[0].ssid : DEFAULT_WIFI_SSID;
  const char *psk = SETUP_NETWORKS ? k_networks[0].psk : DEFAULT_WIFI_PSK;
  if (!ssid[0]) return;
  g_up = false;
  link_send(CLT_WIFI_STATUS, NULL, 0);
  link_pump(state_cb, NULL, 1500);
  if (g_up) return;
  ClaudeLinkWifiConnect c;
  fill(&c, ssid, psk);
  link_send(CLT_WIFI_CONNECT, &c, sizeof(c));
}

void setup_push(void) {
  if (!k_key[0] && !DEFAULT_WIFI_SSID[0] && SETUP_NETWORKS == 0 && SETUP_CERTS == 0) return;
  if (!(link_features() & CLF_SETUP)) { push_old(); return; }
  const int32_t id = setup_id();
  int32_t have;
  if (net_cfg_get("setup_id", &have) && have == id) return;
  say("Sending your settings to the Stamp...", NULL, UI_FG, 0);
  net_reply r;
  memset(&r, 0, sizeof(r));
  if (send_all(&r) && net_cfg_set("setup_id", id)) {
    char l[64];
    snprintf(l, sizeof(l), "Networks: %u  Certificates: %u",
             (unsigned)(SETUP_NETWORKS + (DEFAULT_WIFI_SSID[0] != 0)), (unsigned)SETUP_CERTS);
    say("Settings stored on the Stamp.", l, UI_FG, 1500);
  } else {
    say("The Stamp did not take all settings.", r.errmsg[0] ? r.errmsg : NULL, UI_ACCENT, 5000);
  }
}
