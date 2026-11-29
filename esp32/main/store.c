/* store.c — see store.h. */
#include "store.h"

#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "store";
#define NS "bridge"

void store_init(void) {
  esp_err_t e = nvs_flash_init();   /* Wi-Fi needs NVS even when secrets are RAM-only */
  if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    e = nvs_flash_init();
  }
  if (e != ESP_OK) ESP_LOGE(TAG, "nvs init: %s", esp_err_to_name(e));
}

#if CONFIG_BRIDGE_PERSIST_SECRETS
static bool get_str(const char *key, char *out, size_t cap) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
  size_t n = cap;
  esp_err_t e = nvs_get_str(h, key, out, &n);
  nvs_close(h);
  if (e != ESP_OK) { if (cap) out[0] = '\0'; return false; }
  return out[0] != '\0';
}

static void set_str(const char *key, const char *val) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
  if (val) nvs_set_str(h, key, val); else nvs_erase_key(h, key);
  nvs_commit(h);
  nvs_close(h);
}

bool store_get_api_key(char *out, size_t cap) { return get_str("api_key", out, cap); }
void store_set_api_key(const char *key) { set_str("api_key", (key && key[0]) ? key : NULL); }

bool store_get_wifi(char *ssid, size_t sc, char *psk, size_t pc) {
  if (!get_str("ssid", ssid, sc)) return false;
  if (!get_str("psk", psk, pc) && pc) psk[0] = '\0';   /* open network */
  return true;
}
void store_set_wifi(const char *ssid, const char *psk) { set_str("ssid", ssid); set_str("psk", psk); }
void store_clear_wifi(void) { set_str("ssid", NULL); set_str("psk", NULL); }

#else
bool store_get_api_key(char *out, size_t cap) { if (cap) out[0] = '\0'; return false; }
void store_set_api_key(const char *key) { (void)key; }
bool store_get_wifi(char *s, size_t sc, char *p, size_t pc) { (void)s; (void)sc; (void)p; (void)pc; return false; }
void store_set_wifi(const char *s, const char *p) { (void)s; (void)p; }
void store_clear_wifi(void) {}
#endif
