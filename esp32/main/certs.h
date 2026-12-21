/* certs.h — see certs.c. */
#ifndef ESP32_CERTS_H
#define ESP32_CERTS_H

#include <stdint.h>
#include "esp_err.h"

/* For esp_http_client's crt_bundle_attach: the built-in roots and the user's. */
esp_err_t certs_attach(void *conf);

void certs_put(const uint8_t *p, uint16_t len);
void certs_list(void);
void certs_delete(const uint8_t *p, uint16_t len);

#endif /* ESP32_CERTS_H */
