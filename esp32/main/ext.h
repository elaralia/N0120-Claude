/* ext.h — the calculator messages only the Stamp handles: web requests the
 * calculator writes itself (web.c), firmware updates over Wi-Fi (ota.c),
 * link speed and settings. bridge.c passes on the types it does not know. */
#ifndef ESP32_EXT_H
#define ESP32_EXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* web.c */
void web_open(const uint8_t *p, uint16_t len);
void web_put(const uint8_t *p, uint16_t len);
void web_send(void);
void web_read(const uint8_t *p, uint16_t len);
void web_json(const uint8_t *p, uint16_t len);
void web_image(void);
void web_file(const uint8_t *p, uint16_t len);
void web_forget(void);        /* drop the kept connection's TLS session */

/* ota.c */
void ota_check(const uint8_t *p, uint16_t len);
void ota_start(void);
/* After an update the new firmware runs on trial: ota_confirm() (called on the
 * first valid frame from the calculator) keeps it. */
bool ota_on_trial(void);
void ota_confirm(void);
/* Trial failed: go back to the previous firmware and restart. */
void ota_roll_back(void);
/* Make the other slot's firmware the next to start (on trial, like an
 * update). NULL, or why it can't be. */
const char *ota_use_previous(void);

/* Quiet GET into a PSRAM buffer (freed with heap_caps_free) for small files:
 * 0, an HTTP status, 413 when larger than max, or -1 (no connection). */
int web_get_small(const char *url, size_t max, uint8_t **out, size_t *len);

#endif /* ESP32_EXT_H */
