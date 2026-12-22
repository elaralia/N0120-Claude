/* ext.c — dispatch for the Stamp's own messages; see ext.h. */
#include "ext.h"

#include <string.h>

#include "bridge_build.h"
#include "certs.h"
#include "claude_link.h"
#include "esp_system.h"
#include "link_uart.h"
#include "pm1.h"
#include "pico/stdlib.h"
#include "probe_usb.h"
#include "store.h"
#include "../../pico/src/bridge.h"
#include "../../pico/src/link.h"
#include "../../pico/src/wifi.h"

void bridge_sleep_soon(uint16_t seconds);     /* main.c */

uint16_t bridge_ext_hello(ClaudeLinkHello base, uint8_t *out, size_t cap) {
  ClaudeLinkHelloExt h;
  if (cap < sizeof(h)) return 0;
  memset(&h, 0, sizeof(h));
  h.base = base;
  h.features = CLF_WEB | CLF_OTA | CLF_SPEED | CLF_CONFIG | CLF_SLEEP | CLF_RESTART |
               CLF_SETUP | CLF_LIVE;
  h.build = BRIDGE_BUILD;
  strncpy(h.variant, BRIDGE_VARIANT, sizeof(h.variant) - 1);
  memcpy(out, &h, sizeof(h));
  return (uint16_t)sizeof(h);
}

uint32_t bridge_pace_ms(void) {
  int32_t p = link_pace_ms();
  return (uint32_t)(p >= 0 ? p : cfg_get("pace_ms", NULL));
}

bool bridge_ext_dispatch(uint8_t type, const uint8_t *p, uint16_t len) {
  switch (type) {
    case CLT_WEB_OPEN:  web_open(p, len); return true;
    case CLT_WEB_PUT:   web_put(p, len); return true;
    case CLT_WEB_SEND:  web_send(); return true;
    case CLT_WEB_READ:  web_read(p, len); return true;
    case CLT_WEB_JSON:  web_json(p, len); return true;
    case CLT_WEB_IMAGE: web_image(); return true;
    case CLT_FILE_READ: web_file(p, len); return true;
    case CLT_OTA_CHECK: ota_check(p, len); return true;
    case CLT_OTA_START: ota_start(); return true;
    case CLT_CERT_PUT:    certs_put(p, len); return true;
    case CLT_CERT_LIST:   certs_list(); return true;
    case CLT_CERT_DELETE: certs_delete(p, len); return true;

    case CLT_WIFI_SAVED: {
      uint8_t out[4 + STORE_NETWORKS * 34] = {0};
      char ssid[33];
      unsigned n = 0;
      size_t k = 4;
      for (int i = 0; i < STORE_NETWORKS; i++) {
        if (!store_get_wifi(i, ssid, sizeof(ssid), NULL, 0)) continue;
        k += (size_t)snprintf((char *)out + k, sizeof(out) - k, "%s\n", ssid);
        n++;
      }
      if (n) link_send(CLT_WEB_BODY, out, (uint16_t)k);
      bridge_send_result(n, 0, 0);
      return true;
    }

    case CLT_WIFI_FORGET: {
      char ssid[33] = "";
      if (len == 0) return false;                    /* all of them: bridge.c */
      memcpy(ssid, p, len < sizeof(ssid) ? len : sizeof(ssid) - 1u);
      if (wifi_forget_one(ssid)) bridge_send_result(0, 0, 0);
      else bridge_send_err(CLE_BAD_REQUEST, 0, "that network is not saved");
      return true;
    }

    case CLT_WIFI_SAVE: {
      ClaudeLinkWifiConnect c;
      if (len < sizeof(c)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short Wi-Fi settings"); return true; }
      memcpy(&c, p, sizeof(c));
      c.ssid[sizeof(c.ssid) - 1] = 0;
      c.psk[sizeof(c.psk) - 1] = 0;
      if (!c.ssid[0]) { bridge_send_err(CLE_BAD_REQUEST, 0, "no network name"); return true; }
      bridge_send_result(0, 0, 0);
      wifi_save(c.ssid, c.psk);
      return true;
    }

    case CLT_LINK_SPEED: {
      ClaudeLinkSpeed s;
      if (len < sizeof(s)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short speed request"); return true; }
      memcpy(&s, p, sizeof(s));
      if (s.baud < 9600 || s.baud > 3000000) { bridge_send_err(CLE_BAD_REQUEST, 0, "bad speed"); return true; }
      bridge_send_result(0, 0, 0);            /* still at the old speed */
      link_set_speed(s.baud, s.pace_ms == 0xFFFFu ? -1 : s.pace_ms);
      return true;
    }
    case CLT_CFG_SET:
    case CLT_CFG_GET: {
      ClaudeLinkCfg c;
      if (len < sizeof(c)) { bridge_send_err(CLE_BAD_REQUEST, 0, "short setting"); return true; }
      memcpy(&c, p, sizeof(c));
      c.key[sizeof(c.key) - 1] = 0;
      if (type == CLT_CFG_SET) {
        if (cfg_set(c.key, c.value)) bridge_send_result(0, 0, 0);
        else bridge_send_err(CLE_BAD_REQUEST, 0, "no such setting, or out of range");
      } else {
        bool def;
        c.value = cfg_get(c.key, &def);
        c.is_default = def;
        /* Readings, not settings. */
        if (strcmp(c.key, "vbat_mv") == 0) c.value = pm1_vbat_mv();
        else if (strcmp(c.key, "on_battery") == 0) c.value = !pm1_on_external_power();
        else if (strcmp(c.key, "collisions") == 0) c.value = (int32_t)link_collisions();
        link_send(CLT_CFG_SET, &c, sizeof(c));
      }
      return true;
    }
    case CLT_SLEEP_SOON: {
      uint16_t s = 0;
      if (len >= 2) memcpy(&s, p, 2);
      bridge_sleep_soon(s);
      return true;
    }
    case CLT_RESTART: {
      const uint8_t how = len ? p[0] : CLR_AGAIN;
      const char *why = NULL;
#if CONFIG_BRIDGE_QEMU
      if (how == 0xEE) abort();               /* tests of the crash handling */
#endif
      if (how == CLR_PREVIOUS) why = ota_use_previous();
      else if (how == CLR_DOWNLOAD) {
        /* Nothing but a computer (or a power cut) gets it out again. */
        if (!probe_usb_host_attached()) why = "plug the Stamp into a computer first";
      } else if (how != CLR_AGAIN) why = "unknown restart";
      if (why) { bridge_send_err(CLE_BAD_REQUEST, 0, why); return true; }
      bridge_send_result(0, 0, 0);
      sleep_ms(200);
      if (how == CLR_DOWNLOAD) probe_usb_download_mode();
      esp_restart();
    }
    default: return false;
  }
}
