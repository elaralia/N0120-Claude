/* store.h — Persist the API key and Wi-Fi credentials in NVS.
 *
 * Needed because the M5PM1 sleep powers the ESP32 off entirely (see
 * CONFIG_BRIDGE_PERSIST_SECRETS). With that option off, every call is a no-op
 * and the getters return false, so secrets stay RAM-only. */
#ifndef ESP32_STORE_H
#define ESP32_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void store_init(void);

bool store_get_api_key(char *out, size_t cap);
void store_set_api_key(const char *key);

/* Several networks are kept, number 0 is tried first. store_set_wifi() puts
 * one in front; the oldest falls out. */
#define STORE_NETWORKS 4
bool store_get_wifi(int i, char *ssid, size_t ssid_cap, char *psk, size_t psk_cap);
void store_set_wifi(const char *ssid, const char *psk);
void store_clear_wifi(void);
bool store_forget_wifi(const char *ssid);     /* false: not saved */

/* Settings the calculator can change (CLT_CFG_SET; the keys are listed in
 * claude_link.h). Unknown keys are refused. */
int32_t cfg_get(const char *key, bool *is_default);
bool cfg_set(const char *key, int32_t value);

#endif
