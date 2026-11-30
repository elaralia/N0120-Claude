/* net_wifi.c — wifi.h on ESP-IDF (STA mode).
 *
 * Same contract as the Pico's wifi.c: wifi_connect() blocks up to timeout_ms
 * and the calculator polls wifi_status() for the outcome. Differences: the
 * driver keeps nothing in its own flash storage (WIFI_STORAGE_RAM); instead a
 * successful network is remembered through store.c, and wifi_init() rejoins
 * it automatically after the board wakes from an M5PM1 power-down. */
#include "../../pico/src/wifi.h"
#include "store.h"

#include <string.h>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char *TAG = "wifi";

#define BIT_UP     BIT0
#define BIT_FAILED BIT1

static EventGroupHandle_t g_ev;
static volatile uint8_t   g_phase = CLW_IDLE;
static char               g_ssid[33];
static uint8_t            g_ip[4];
static int                g_retries;
static bool               g_ready;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  (void)arg;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    const wifi_event_sta_disconnected_t *d = data;
    memset(g_ip, 0, sizeof(g_ip));
    xEventGroupClearBits(g_ev, BIT_UP);
    const bool auth = d->reason == WIFI_REASON_AUTH_FAIL ||
                      d->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                      d->reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
                      d->reason == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY;
    if (g_phase == CLW_IDLE) return;                /* we asked to disconnect */
    if (!auth && g_retries++ < 5) {                 /* transient: keep trying */
      g_phase = CLW_CONNECTING;
      esp_wifi_connect();
      return;
    }
    g_phase = CLW_FAILED;
    xEventGroupSetBits(g_ev, BIT_FAILED);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    const ip_event_got_ip_t *e = data;
    uint32_t a = e->ip_info.ip.addr;               /* network order in memory */
    memcpy(g_ip, &a, 4);
    g_retries = 0;
    g_phase = CLW_CONNECTED;
    xEventGroupSetBits(g_ev, BIT_UP);
  }
}

static int start_connect(const char *ssid, const char *psk) {
  wifi_config_t wc;
  memset(&wc, 0, sizeof(wc));
  strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
  if (psk) strncpy((char *)wc.sta.password, psk, sizeof(wc.sta.password) - 1);
  wc.sta.threshold.authmode = (psk && psk[0]) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
  wc.sta.pmf_cfg.capable = true;

  g_phase = CLW_IDLE;                 /* silence the disconnect we're about to cause */
  esp_wifi_disconnect();
  xEventGroupClearBits(g_ev, BIT_UP | BIT_FAILED);
  strncpy(g_ssid, ssid, sizeof(g_ssid) - 1);
  g_ssid[sizeof(g_ssid) - 1] = '\0';
  g_retries = 0;
  g_phase = CLW_CONNECTING;
  if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) { g_phase = CLW_FAILED; return CLE_BAD_REQUEST; }
  esp_wifi_connect();
  return 0;
}

int wifi_init(void) {
  g_ev = xEventGroupCreate();
  if (esp_netif_init() != ESP_OK) return -1;
  esp_err_t e = esp_event_loop_create_default();
  if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -1;
  esp_netif_create_default_wifi_sta();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  if (esp_wifi_init(&cfg) != ESP_OK) return -1;
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
  esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
  esp_wifi_set_mode(WIFI_MODE_STA);
  if (esp_wifi_start() != ESP_OK) return -1;
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);   /* modem sleep between beacons */
  g_ready = true;

  char ssid[33], psk[65];
  if (store_get_wifi(ssid, sizeof(ssid), psk, sizeof(psk))) {
    ESP_LOGI(TAG, "rejoining saved network \"%s\"", ssid);
    start_connect(ssid, psk);
  }
  return 0;
}

int wifi_scan(wifi_ap_cb cb, void *user, uint32_t timeout_ms) {
  (void)timeout_ms;   /* a blocking active scan takes ~2-4 s on 2.4 GHz */
  if (!g_ready) return -1;
  if (esp_wifi_scan_start(NULL, true) != ESP_OK) return -1;
  uint16_t n = 16;
  static wifi_ap_record_t recs[16];
  if (esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) return -1;
  for (uint16_t i = 0; i < n; i++) {
    cb((const char *)recs[i].ssid, recs[i].rssi,
       recs[i].authmode != WIFI_AUTH_OPEN, recs[i].primary, user);
  }
  return n;
}

int wifi_connect(const char *ssid, const char *psk, uint32_t timeout_ms) {
  if (!g_ready) return CLE_WIFI_DOWN;
  if (!ssid || ssid[0] == '\0') return CLE_BAD_REQUEST;
  int rc = start_connect(ssid, psk);
  if (rc) return rc;
  EventBits_t b = xEventGroupWaitBits(g_ev, BIT_UP | BIT_FAILED, pdFALSE, pdFALSE,
                                      pdMS_TO_TICKS(timeout_ms));
  if (b & BIT_UP) {
    store_set_wifi(ssid, psk ? psk : "");
    return 0;
  }
  return (b & BIT_FAILED) ? CLE_WIFI_AUTH : CLE_TIMEOUT;
}

void wifi_forget(void) {
  g_phase = CLW_IDLE;
  esp_wifi_disconnect();
  g_ssid[0] = '\0';
  memset(g_ip, 0, sizeof(g_ip));
  store_clear_wifi();
}

void wifi_status(wifi_status_t *out) {
  out->phase = g_phase;
  memcpy(out->ssid, g_ssid, sizeof(out->ssid));
  memcpy(out->ip, g_ip, sizeof(out->ip));
}

bool wifi_is_up(void) { return g_phase == CLW_CONNECTED; }
