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
/* CLT_LINK_SPEED. Switches after the frames already queued have gone out.
 * pace_ms < 0: leave the pace at its setting. */
void link_set_speed(uint32_t baud, int pace_ms);
/* The pace asked for with the speed, or -1. */
int link_pace_ms(void);
/* Call from the main loop: back to 115200 when the calculator goes quiet. */
void link_speed_tick(void);
/* Milliseconds since link_poll() last ran, for the hang check. */
int64_t link_poll_age_ms(void);
/* USB console (probe_usb.c): frames go over the USB serial port instead of
 * the calculator's wire, so a computer can do all that the calculator can. */
void link_use_usb(bool on);
void link_usb_rx(const uint8_t *d, size_t n);
/* Single-wire builds: collisions seen so far (each one is retried). */
unsigned link_collisions(void);
#endif
