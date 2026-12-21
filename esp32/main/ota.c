/* ota.c — firmware updates over Wi-Fi (CLT_OTA_*, claude_link.h).
 *
 * The calculator names a manifest, a small JSON file next to the images:
 *   { "project": "claude_esp32", "build": 21,
 *     "s3-1wire": { "file": "claude_esp32_1wire.bin", "size": N, "sha256": "..." },
 *     "s3-2wire": { ... } }
 * The entry for this board's wiring is downloaded into the spare app slot,
 * checked against its SHA-256 and booted on trial. The first valid frame from
 * the calculator keeps it. If none arrives (or it crashes, or a sleep comes
 * first), the bootloader goes back to the previous firmware by itself. */
#include "ext.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mbedtls/sha256.h"
#include "sdkconfig.h"

#include "bridge_build.h"
#include "pm1.h"
#include "claude_link.h"
#include "../../pico/src/bridge.h"
#include "../../pico/src/link.h"
#include "../../pico/src/wifi.h"
#include "pico/stdlib.h"

#define PROJECT      "claude_esp32"
#define MANIFEST_MAX 4096u
#define MIN_MV       3500u       /* don't write a megabyte on a flat battery */
#define QUIET_MS     20000

static char     g_url[384];      /* the image; empty: nothing to install */
static uint8_t  g_sha[32];
static uint32_t g_size, g_build;

static void send_info(uint32_t done) {
  ClaudeLinkOtaInfo i = { BRIDGE_BUILD, g_build, g_size, done };
  link_send(CLT_OTA_INFO, &i, sizeof(i));
}

static bool hex32(const char *s, uint8_t *out) {
  if (!s || strlen(s) != 64) return false;
  for (int i = 0; i < 32; i++) {
    unsigned v;
    char b[3] = { s[2 * i], s[2 * i + 1], 0 };
    if (sscanf(b, "%2x", &v) != 1) return false;
    out[i] = (uint8_t)v;
  }
  return true;
}

void ota_check(const uint8_t *p, uint16_t len) {
  char url[256];
  g_url[0] = 0;
  if (len == 0 || len >= sizeof(url)) { bridge_send_err(CLE_BAD_REQUEST, 0, "bad update address"); return; }
  memcpy(url, p, len);
  url[len] = 0;
  if (strncmp(url, "https://", 8) != 0) { bridge_send_err(CLE_BAD_REQUEST, 0, "updates need https"); return; }
  if (!wifi_is_up()) { bridge_send_err(CLE_WIFI_DOWN, 0, "wifi not connected"); return; }

  uint8_t *body = NULL;
  size_t n = 0;
  int st = web_get_small(url, MANIFEST_MAX, &body, &n);
  if (st < 0) { bridge_send_err(CLE_TLS, 0, "could not reach the update server"); return; }
  if (st) { bridge_send_err(CLE_HTTP, (uint16_t)st, "no update information there"); return; }
  cJSON *o = cJSON_ParseWithLength((const char *)body, n);
  heap_caps_free(body);
  const cJSON *proj = cJSON_GetObjectItemCaseSensitive(o, "project");
  const cJSON *build = cJSON_GetObjectItemCaseSensitive(o, "build");
  const cJSON *me = cJSON_GetObjectItemCaseSensitive(o, BRIDGE_VARIANT);
  const cJSON *file = cJSON_GetObjectItemCaseSensitive(me, "file");
  const cJSON *size = cJSON_GetObjectItemCaseSensitive(me, "size");
  const cJSON *sha = cJSON_GetObjectItemCaseSensitive(me, "sha256");
  bool ok = cJSON_IsString(proj) && strcmp(proj->valuestring, PROJECT) == 0 &&
            cJSON_IsNumber(build) && cJSON_IsString(file) && cJSON_IsNumber(size) &&
            cJSON_IsString(sha) && hex32(sha->valuestring, g_sha) && size->valuedouble > 0;
  if (ok) {
    g_build = (uint32_t)build->valuedouble;
    g_size = (uint32_t)size->valuedouble;
    /* The image sits next to the manifest. ?b= keeps caches from serving an
     * older image under the same name. */
    size_t dir = (size_t)(strrchr(url, '/') + 1 - url);
    int k = snprintf(g_url, sizeof(g_url), "%.*s%s?b=%lu", (int)dir, url, file->valuestring,
                     (unsigned long)g_build);
    ok = k > 0 && (size_t)k < sizeof(g_url) && !strchr(file->valuestring, '/');
    if (!ok) g_url[0] = 0;
  }
  cJSON_Delete(o);
  if (!ok) { bridge_send_err(CLE_BAD_REQUEST, 0, "that is not an update for this bridge"); return; }
  send_info(0);
}

/* NULL when installed, else what went wrong. */
static const char *install(void) {
  const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
  if (!slot) return "no spare slot: flash the full set once by cable";
  if (g_size > slot->size) return "the update is too large";

  const char *why = NULL;
  esp_ota_handle_t w = 0;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  uint8_t *buf = malloc(4096);
  esp_http_client_config_t cfg = {
    .url = g_url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000,
    .buffer_size = 4096, .user_agent = "N0120-Claude/2",
  };
  esp_http_client_handle_t h = esp_http_client_init(&cfg);
  uint32_t done = 0, shown = 0;
  if (!buf || !h) { why = "out of memory"; goto out; }
  if (esp_http_client_open(h, 0) != ESP_OK) { why = "could not reach the update server"; goto out; }
  int64_t cl = esp_http_client_fetch_headers(h);
  int st = esp_http_client_get_status_code(h);
  if (st != 200) { why = "the update file is missing"; goto out; }
  if (cl > 0 && cl != g_size) { why = "the update is still being published; try in 5 minutes"; goto out; }
  if (esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &w) != ESP_OK) { why = "could not open the spare slot"; goto out; }

  int64_t last = esp_timer_get_time() / 1000;
  while (done < g_size) {
    int n = esp_http_client_read(h, (char *)buf, 4096);
    int64_t t = esp_timer_get_time() / 1000;
    if (bridge_poll_cancel()) { why = "cancelled"; goto out; }
    if (n < 0 && n != -ESP_ERR_HTTP_EAGAIN) { why = "the download broke off"; goto out; }
    if (n <= 0) {
      if (n == 0 || t - last > QUIET_MS) { why = "the download broke off"; goto out; }
      continue;
    }
    last = t;
    if (done + (uint32_t)n > g_size) { why = "the update has the wrong size"; goto out; }
    mbedtls_sha256_update(&sha, buf, (size_t)n);
    if (esp_ota_write(w, buf, (size_t)n) != ESP_OK) { why = "could not write the update"; goto out; }
    done += (uint32_t)n;
    if (done - shown >= 32768u || done == g_size) { shown = done; send_info(done); }
  }
  uint8_t got[32];
  mbedtls_sha256_finish(&sha, got);
  if (memcmp(got, g_sha, sizeof(got)) != 0) { why = "the update arrived damaged; try again"; goto out; }
  esp_err_t e = esp_ota_end(w);
  w = 0;
  if (e != ESP_OK) { why = "the update is not valid"; goto out; }
  esp_app_desc_t d;
  if (esp_ota_get_partition_description(slot, &d) != ESP_OK ||
      strncmp(d.project_name, PROJECT, sizeof(d.project_name)) != 0) {
    why = "that is not firmware for this bridge";
    goto out;
  }
  if (esp_ota_set_boot_partition(slot) != ESP_OK) why = "could not switch to the update";

out:
  if (w) esp_ota_abort(w);
  /* Never leave half an image, or one that failed the check, to be started
   * by hand or by the crash handling. */
  if (why && done) esp_partition_erase_range(slot, 0, 4096);
  if (h) esp_http_client_cleanup(h);
  mbedtls_sha256_free(&sha);
  free(buf);
  return why;
}

void ota_start(void) {
  if (!g_url[0]) { bridge_send_err(CLE_BAD_REQUEST, 0, "check for an update first"); return; }
  if (!wifi_is_up()) { bridge_send_err(CLE_WIFI_DOWN, 0, "wifi not connected"); return; }
  uint16_t mv = pm1_vbat_mv();
  if (mv && mv < MIN_MV && !pm1_on_external_power()) {
    bridge_send_err(CLE_BAD_REQUEST, 0, "battery too low to update: charge it first");
    return;
  }
  /* A new image can't be tried while this one is itself on trial. */
  ota_confirm();
  bridge_begin_request();
  esp_wifi_set_ps(WIFI_PS_NONE);
  const char *why = install();
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  bridge_end_request();
  if (why) { bridge_send_err(CLE_INTERNAL, 0, why); return; }
  bridge_send_result(g_size, 200, 0);
  bridge_log("update installed; restarting into it");
  sleep_ms(200);
  esp_restart();
}

const char *ota_use_previous(void) {
  const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
  esp_app_desc_t d;
  if (!slot || esp_ota_get_partition_description(slot, &d) != ESP_OK ||
      strncmp(d.project_name, PROJECT, sizeof(d.project_name)) != 0)
    return "there is no previous firmware";
  ota_confirm();
  /* Checks the whole image before switching. */
  if (esp_ota_set_boot_partition(slot) != ESP_OK) return "the previous firmware is damaged";
  return NULL;
}

/* ---- trial run ---- */

static int g_trial = -1;

bool ota_on_trial(void) {
  if (g_trial < 0) {
    esp_ota_img_states_t s;
    g_trial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &s) == ESP_OK &&
              s == ESP_OTA_IMG_PENDING_VERIFY;
  }
  return g_trial == 1;
}

void ota_confirm(void) {
  if (!ota_on_trial()) return;
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
    g_trial = 0;
    char line[64];
    snprintf(line, sizeof(line), "update to build %u confirmed", (unsigned)BRIDGE_BUILD);
    bridge_log(line);
  }
}

void ota_roll_back(void) {
  printf(BRIDGE_LOG_PREFIX " no word from the calculator: back to the previous firmware\n");
  esp_ota_mark_app_invalid_rollback_and_reboot();
  esp_restart();                       /* nothing to go back to */
}
