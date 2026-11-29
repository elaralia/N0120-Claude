/* wifi.c — CYW43 Wi-Fi scan/connect/status. See wifi.h. */

#include "wifi.h"

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"

#include "lwip/netif.h"
#include "lwip/ip4_addr.h"

#include <string.h>

/* Retained association state (RAM only; the task lets us optionally persist to
 * flash — see claude_api.c notes). */
static char    g_ssid[33] = {0};
static char    g_psk[64]  = {0};
static uint8_t g_phase    = CLW_IDLE;

int wifi_init(void) {
  if (cyw43_arch_init() != 0) {
    return -1;
  }
  cyw43_arch_enable_sta_mode();
  g_phase = CLW_IDLE;
  return 0;
}

/* ---- scan ---- */

#define WIFI_SCAN_MAX 32
typedef struct {
  wifi_ap_cb cb;
  void      *user;
  int        count;
  char       seen[WIFI_SCAN_MAX][33];   /* SSID dedup table */
} scan_state;

static int scan_result(void *env, const cyw43_ev_scan_result_t *r) {
  scan_state *s = (scan_state *)env;
  if (!r || r->ssid_len == 0) return 0;   /* skip hidden */

  char ssid[33];
  size_t n = r->ssid_len < 32 ? r->ssid_len : 32;
  memcpy(ssid, r->ssid, n);
  ssid[n] = '\0';

  /* Deduplicate by SSID. */
  for (int i = 0; i < s->count && i < WIFI_SCAN_MAX; i++) {
    if (strcmp(s->seen[i], ssid) == 0) return 0;
  }
  if (s->count < WIFI_SCAN_MAX) {
    strncpy(s->seen[s->count], ssid, sizeof(s->seen[0]) - 1);
    s->seen[s->count][sizeof(s->seen[0]) - 1] = '\0';
  }
  s->count++;

  /* auth_mode != 0 => secured. */
  uint8_t auth = (r->auth_mode != 0) ? 1u : 0u;
  if (s->cb) s->cb(ssid, (int8_t)r->rssi, auth, (uint8_t)r->channel, s->user);
  return 0;
}

int wifi_scan(wifi_ap_cb cb, void *user, uint32_t timeout_ms) {
  static scan_state s;   /* static: large dedup table off the stack */
  memset(&s, 0, sizeof(s));
  s.cb = cb;
  s.user = user;

  cyw43_wifi_scan_options_t opts;
  memset(&opts, 0, sizeof(opts));

  cyw43_arch_lwip_begin();
  int rc = cyw43_wifi_scan(&cyw43_state, &opts, &s, scan_result);
  cyw43_arch_lwip_end();
  if (rc != 0) return -1;

  absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
  while (cyw43_wifi_scan_active(&cyw43_state)) {
    if (absolute_time_diff_us(get_absolute_time(), deadline) < 0) break;
#if PICO_CYW43_ARCH_POLL
    cyw43_arch_poll();
#endif
    sleep_ms(20);
  }
  return s.count;
}

/* ---- connect ---- */

int wifi_connect(const char *ssid, const char *psk, uint32_t timeout_ms) {
  if (!ssid || ssid[0] == '\0') return CLE_BAD_REQUEST;

  strncpy(g_ssid, ssid, sizeof(g_ssid) - 1);
  g_ssid[sizeof(g_ssid) - 1] = '\0';
  if (psk) {
    strncpy(g_psk, psk, sizeof(g_psk) - 1);
    g_psk[sizeof(g_psk) - 1] = '\0';
  } else {
    g_psk[0] = '\0';
  }
  g_phase = CLW_CONNECTING;

  uint32_t auth = (g_psk[0] != '\0') ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;
  const char *pw = (g_psk[0] != '\0') ? g_psk : NULL;

  int rc = cyw43_arch_wifi_connect_timeout_ms(g_ssid, pw, auth, (uint32_t)timeout_ms);
  if (rc == 0) {
    g_phase = CLW_CONNECTED;
    return 0;
  }
  g_phase = CLW_FAILED;
  /* cyw43/pico returns PICO_ERROR_* or a negative link status. Map the common
   * cases; a bad PSK usually surfaces as a timeout or BADAUTH link status. */
  if (rc == PICO_ERROR_TIMEOUT) return CLE_TIMEOUT;
  if (rc == PICO_ERROR_BADAUTH) return CLE_WIFI_AUTH;
  return CLE_WIFI_DOWN;
}

void wifi_forget(void) {
  g_ssid[0] = '\0';
  g_psk[0]  = '\0';
  g_phase   = CLW_IDLE;
  /* Best-effort deauth; ignore errors. */
  cyw43_arch_lwip_begin();
  cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
  cyw43_arch_lwip_end();
}

/* ---- status ---- */

bool wifi_is_up(void) {
  int ls = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
  return ls == CYW43_LINK_UP;
}

void wifi_status(wifi_status_t *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));

  int ls = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
  if (ls == CYW43_LINK_UP) {
    g_phase = CLW_CONNECTED;
  } else if (ls == CYW43_LINK_JOIN || ls == CYW43_LINK_NOIP) {
    if (g_phase != CLW_FAILED) g_phase = CLW_CONNECTING;
  }
  out->phase = g_phase;
  strncpy(out->ssid, g_ssid, sizeof(out->ssid) - 1);

  if (g_phase == CLW_CONNECTED) {
    struct netif *nif = &cyw43_state.netif[CYW43_ITF_STA];
    const ip4_addr_t *ip = netif_ip4_addr(nif);
    if (ip) {
      uint32_t a = ip4_addr_get_u32(ip);   /* network byte order (LE on host) */
      out->ip[0] = (uint8_t)(a & 0xFF);
      out->ip[1] = (uint8_t)((a >> 8) & 0xFF);
      out->ip[2] = (uint8_t)((a >> 16) & 0xFF);
      out->ip[3] = (uint8_t)((a >> 24) & 0xFF);
    }
  }
}
