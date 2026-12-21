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
#include "esp_attr.h"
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
static bool               g_hinted;     /* trying the remembered access point */

/* The saved networks, in the order to try them. While g_auto is set, one that
 * can't be joined is followed by the next. */
static struct { char ssid[33], psk[65]; } g_nets[STORE_NETWORKS];
static int           g_net_count, g_net, g_tried;
static bool          g_auto;
static volatile bool g_promote;         /* joined another than the first */

static void remember_ap(void);
static void forget_hint(void);
static bool try_next_network(void);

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
    if (g_hinted) {                                 /* it moved: look everywhere */
      forget_hint();
      g_phase = CLW_CONNECTING;
      esp_wifi_connect();
      return;
    }
    /* Transient: keep trying, but not long where there is another to try. */
    if (!auth && g_retries++ < (g_auto && g_net_count > 1 ? 1 : 5)) {
      g_phase = CLW_CONNECTING;
      esp_wifi_connect();
      return;
    }
    if (try_next_network()) return;
    g_phase = CLW_FAILED;
    xEventGroupSetBits(g_ev, BIT_FAILED);
  } else if (base == IP_EVENT && (id == IP_EVENT_STA_GOT_IP || id == IP_EVENT_ETH_GOT_IP)) {
    const ip_event_got_ip_t *e = data;
    uint32_t a = e->ip_info.ip.addr;               /* network order in memory */
    memcpy(g_ip, &a, 4);
    g_retries = 0;
    g_tried = 0;
    if (g_auto && g_net > 0) g_promote = true;
#if CONFIG_BRIDGE_QEMU
    esp_netif_dns_info_t dns = { .ip.type = ESP_IPADDR_TYPE_V4 };
    dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(10, 0, 2, 2);   /* tools/qemu_test.py */
    esp_netif_set_dns_info(e->esp_netif, ESP_NETIF_DNS_MAIN, &dns);
#endif
    g_phase = CLW_CONNECTED;
    remember_ap();
    xEventGroupSetBits(g_ev, BIT_UP);
  }
}

/* Where the network was last found. Kept through deep sleep, so a wake goes
 * straight to that access point and channel instead of scanning them all. */
static RTC_DATA_ATTR struct {
  char    ssid[33];
  uint8_t bssid[6];
  uint8_t channel;               /* 0: nothing remembered */
} s_last_ap;

static int start_connect_hint(const char *ssid, const char *psk, bool hint) {
  wifi_config_t wc;
  memset(&wc, 0, sizeof(wc));
  strncpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid) - 1);
  if (psk) strncpy((char *)wc.sta.password, psk, sizeof(wc.sta.password) - 1);
  wc.sta.threshold.authmode = (psk && psk[0]) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
  wc.sta.pmf_cfg.capable = true;

  g_hinted = hint && s_last_ap.channel && strcmp(s_last_ap.ssid, ssid) == 0;
  if (g_hinted) {
    memcpy(wc.sta.bssid, s_last_ap.bssid, sizeof(wc.sta.bssid));
    wc.sta.bssid_set = true;
    wc.sta.channel = s_last_ap.channel;
    wc.sta.scan_method = WIFI_FAST_SCAN;
  }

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

static int start_connect(const char *ssid, const char *psk) {
  return start_connect_hint(ssid, psk, false);
}

static void load_networks(void) {
  g_net_count = 0;
  for (int i = 0; i < STORE_NETWORKS; i++)
    if (store_get_wifi(i, g_nets[g_net_count].ssid, sizeof(g_nets[0].ssid),
                       g_nets[g_net_count].psk, sizeof(g_nets[0].psk))) g_net_count++;
}

/* Join the first saved network, or whichever of the others answers. */
static void rejoin(void) {
  g_auto = false;                      /* the handler keeps out meanwhile */
  load_networks();
  g_net = g_tried = 0;
  /* After a sleep the calculator is most likely where it was. */
  for (int i = 0; i < g_net_count; i++)
    if (s_last_ap.channel && strcmp(s_last_ap.ssid, g_nets[i].ssid) == 0) g_net = i;
  if (g_net_count == 0) return;
  ESP_LOGI(TAG, "joining saved network \"%s\" (%d saved)", g_nets[g_net].ssid, g_net_count);
  g_auto = true;
  start_connect_hint(g_nets[g_net].ssid, g_nets[g_net].psk, true);
}

/* From the event handler, when the current network can't be joined. */
static bool try_next_network(void) {
  if (!g_auto || ++g_tried >= g_net_count) { g_tried = 0; return false; }
  g_net = (g_net + 1) % g_net_count;
  ESP_LOGI(TAG, "trying saved network \"%s\"", g_nets[g_net].ssid);
  start_connect(g_nets[g_net].ssid, g_nets[g_net].psk);
  return true;
}

/* From the main loop: the network that worked is tried first next time. */
static void promote(void) {
  if (!g_promote) return;
  g_promote = false;
  const int i = g_net;
  char ssid[33], psk[65];
  strcpy(ssid, g_nets[i].ssid);
  strcpy(psk, g_nets[i].psk);
  store_set_wifi(ssid, psk);
  load_networks();
  g_net = 0;
}

#if CONFIG_BRIDGE_QEMU
#include "esp_eth.h"
#include "esp_eth_mac_openeth.h"

/* The emulator has no radio: an Ethernet port stands in, always "joined". */
static int qemu_net(void) {
  esp_netif_config_t nc = ESP_NETIF_DEFAULT_ETH();
  esp_netif_t *nif = esp_netif_new(&nc);
  eth_mac_config_t mc = ETH_MAC_DEFAULT_CONFIG();
  eth_phy_config_t pc = ETH_PHY_DEFAULT_CONFIG();
  pc.autonego_timeout_ms = 100;
  esp_eth_handle_t eth = NULL;
  esp_eth_config_t ec = ETH_DEFAULT_CONFIG(esp_eth_mac_new_openeth(&mc), esp_eth_phy_new_dp83848(&pc));
  if (esp_eth_driver_install(&ec, &eth) != ESP_OK) return -1;
  esp_netif_attach(nif, esp_eth_new_netif_glue(eth));
  esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_event, NULL);
  g_phase = CLW_CONNECTING;
  return esp_eth_start(eth) == ESP_OK ? 0 : -1;
}
#endif

int wifi_init(void) {
  g_ev = xEventGroupCreate();
  if (esp_netif_init() != ESP_OK) return -1;
  esp_err_t e = esp_event_loop_create_default();
  if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -1;
#if CONFIG_BRIDGE_QEMU
  return qemu_net();
#endif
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

  rejoin();
  return 0;
}

static void remember_ap(void) {
  if (!g_ready) return;
  wifi_ap_record_t ap;
  if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
  strncpy(s_last_ap.ssid, g_ssid, sizeof(s_last_ap.ssid) - 1);
  memcpy(s_last_ap.bssid, ap.bssid, sizeof(s_last_ap.bssid));
  s_last_ap.channel = ap.primary;
}

static void forget_hint(void) {
  wifi_config_t wc;
  g_hinted = false;
  s_last_ap.channel = 0;
  if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK) return;
  wc.sta.bssid_set = false;
  wc.sta.channel = 0;
  wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  esp_wifi_set_config(WIFI_IF_STA, &wc);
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
  g_auto = false;                      /* this one or none */
  int rc = start_connect(ssid, psk);
  if (rc) return rc;
  EventBits_t b = xEventGroupWaitBits(g_ev, BIT_UP | BIT_FAILED, pdFALSE, pdFALSE,
                                      pdMS_TO_TICKS(timeout_ms));
  if (b & BIT_UP) {
    store_set_wifi(ssid, psk ? psk : "");
    load_networks();
    g_net = g_tried = 0;
    g_auto = true;                     /* if it goes away, try the others */
    return 0;
  }
  return (b & BIT_FAILED) ? CLE_WIFI_AUTH : CLE_TIMEOUT;
}

void wifi_save(const char *ssid, const char *psk) {
  store_set_wifi(ssid, psk);
  if (!g_ready) return;                /* the emulator */
  s_last_ap.channel = 0;               /* start with the new one */
  rejoin();
}

bool wifi_forget_one(const char *ssid) {
  if (!store_forget_wifi(ssid)) return false;
  if (!g_ready) return true;
  if (strcmp(g_ssid, ssid) == 0) {
    g_auto = false;
    g_phase = CLW_IDLE;
    esp_wifi_disconnect();
    g_ssid[0] = '\0';
    memset(g_ip, 0, sizeof(g_ip));
    rejoin();                          /* another saved one, if any */
    return true;
  }
  load_networks();
  for (int i = 0; i < g_net_count; i++) if (strcmp(g_nets[i].ssid, g_ssid) == 0) g_net = i;
  return true;
}

void wifi_forget(void) {
  g_auto = false;
  g_net_count = 0;
  g_phase = CLW_IDLE;
  esp_wifi_disconnect();
  g_ssid[0] = '\0';
  memset(g_ip, 0, sizeof(g_ip));
  store_clear_wifi();
}

void wifi_status(wifi_status_t *out) {
  promote();
  out->phase = g_phase;
  memcpy(out->ssid, g_ssid, sizeof(out->ssid));
  memcpy(out->ip, g_ip, sizeof(out->ip));
}

bool wifi_is_up(void) { return g_phase == CLW_CONNECTED; }
