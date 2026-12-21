/* store.c — see store.h. */
#include "store.h"

#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "bridge_config.h"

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

/* ---- settings ---- */
#if CONFIG_BRIDGE_IDLE_SLEEP
#define DEF_IDLE_S  CONFIG_BRIDGE_IDLE_SLEEP_S
#define DEF_PHOTO_S CONFIG_BRIDGE_IDLE_SLEEP_PHOTO_S
#else
#define DEF_IDLE_S  60
#define DEF_PHOTO_S 600
#endif

static struct { const char *key; int32_t def, min, max, val; bool read, set; } g_cfg[] = {
  { .key = "idle_s",       .def = DEF_IDLE_S,  .min = 10, .max = 3600 },
  { .key = "photo_idle_s", .def = DEF_PHOTO_S, .min = 10, .max = 3600 },
  { .key = "pace_ms",      .def = 12,          .min = 0,  .max = 100 },
  { .key = "cam_mirror",   .def = BRIDGE_CAM_HMIRROR,       .min = 0, .max = 1 },
  { .key = "cam_flip",     .def = BRIDGE_CAM_VFLIP,         .min = 0, .max = 1 },
  { .key = "cam_full",     .def = 1,                        .min = 0, .max = 1 },
  { .key = "cam_quality",  .def = 10,                       .min = 4, .max = 40 },
  { .key = "cam_level",    .def = 0,                        .min = -5, .max = 5 },
  { .key = "cam_night",    .def = 0,                        .min = 0, .max = 1 },
  { .key = "cam_settle",   .def = 4,                        .min = 1, .max = 30 },
  { .key = "preview_be",   .def = BRIDGE_PREVIEW_RGB565_BE, .min = 0, .max = 1 },
};
#define N_CFG (sizeof(g_cfg) / sizeof(g_cfg[0]))
#define CFG_NS "cfg"

int32_t cfg_get(const char *key, bool *is_default) {
  if (is_default) *is_default = true;
  for (size_t i = 0; i < N_CFG; i++) {
    if (strcmp(key, g_cfg[i].key) != 0) continue;
    if (!g_cfg[i].read) {
      nvs_handle_t h;
      g_cfg[i].read = true;
      if (nvs_open(CFG_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v;
        if (nvs_get_i32(h, key, &v) == ESP_OK && v >= g_cfg[i].min && v <= g_cfg[i].max) {
          g_cfg[i].val = v;
          g_cfg[i].set = true;
        }
        nvs_close(h);
      }
    }
    if (is_default) *is_default = !g_cfg[i].set;
    return g_cfg[i].set ? g_cfg[i].val : g_cfg[i].def;
  }
  return 0;
}

bool cfg_set(const char *key, int32_t value) {
  for (size_t i = 0; i < N_CFG; i++) {
    if (strcmp(key, g_cfg[i].key) != 0) continue;
    if (value < g_cfg[i].min || value > g_cfg[i].max) return false;
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_i32(h, key, value) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok) { g_cfg[i].val = value; g_cfg[i].read = g_cfg[i].set = true; }
    return ok;
  }
  return false;
}
