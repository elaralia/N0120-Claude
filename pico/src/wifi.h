/* wifi.h — CYW43 (Pico W) Wi-Fi: scan, connect, status.
 *
 * Wraps pico_cyw43_arch (lwIP, threadsafe-background mode). All calls are made
 * from the single cooperative main loop; the arch layer services lwIP and the
 * CYW43 driver from its background worker, so no explicit polling is required
 * here beyond yielding time.
 */

#ifndef PICO_WIFI_H
#define PICO_WIFI_H

#include <stdint.h>
#include <stdbool.h>
#include "claude_link.h"   /* ClaudeLinkWifiPhase */

/* Bring up the CYW43 chip and join STA mode. Returns 0 on success, <0 on a
 * chip init failure (no radio). */
int wifi_init(void);

/* One scan result, delivered to the callback during wifi_scan(). */
typedef void (*wifi_ap_cb)(const char *ssid, int8_t rssi,
                           uint8_t auth, uint8_t channel, void *user);

/* Active scan. Invokes `cb` once per network found (deduplicated by SSID), then
 * returns when the scan completes or `timeout_ms` elapses. Returns the number of
 * networks reported, or <0 on error. */
int wifi_scan(wifi_ap_cb cb, void *user, uint32_t timeout_ms);

/* Associate with `ssid`/`psk` (empty psk => open network). Blocks up to
 * `timeout_ms`. Returns 0 on success (associated + IP), CLE_WIFI_AUTH on auth
 * failure, CLE_WIFI_DOWN / CLE_TIMEOUT otherwise. The credentials are retained
 * in RAM so wifi_status() can report the SSID. */
int wifi_connect(const char *ssid, const char *psk, uint32_t timeout_ms);

/* Keep this network, whether or not it is in reach, and start joining it
 * without waiting. If it can't be joined the other saved ones are tried.
 * (Stamp only.) */
void wifi_save(const char *ssid, const char *psk);

/* Forget one saved network; false if it was not saved. (Stamp only.) */
bool wifi_forget_one(const char *ssid);

/* Drop the retained credentials and deauth (best effort). */
void wifi_forget(void);

/* Current association phase + SSID + IPv4 (0.0.0.0 until connected). */
typedef struct {
  uint8_t phase;      /* ClaudeLinkWifiPhase */
  char    ssid[33];
  uint8_t ip[4];
} wifi_status_t;

void wifi_status(wifi_status_t *out);

/* True once associated with an IP (ready for the TLS client). */
bool wifi_is_up(void);

#endif /* PICO_WIFI_H */
