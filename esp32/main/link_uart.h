/* link_uart.h — ESP32-only additions to link.h. */
#ifndef ESP32_LINK_UART_H
#define ESP32_LINK_UART_H
/* Stop framing the calculator UART: probe mode bridges it raw to USB CDC. */
void link_pause_for_probe(void);

/* swd_bringup baud-calibration hook: true if `pattern` arrives, in order, on
 * the calculator UART within `timeout_ms`. Only used at boot, before framing. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* link_log for the ESP_LOG forwarder: drops the line rather than block. */
void link_log_nonblocking(const char *msg);
bool link_rx_check(const uint8_t *pattern, size_t len, uint32_t timeout_ms);
/* Single-wire builds: collisions seen so far (each one is retried). */
unsigned link_collisions(void);
#endif
