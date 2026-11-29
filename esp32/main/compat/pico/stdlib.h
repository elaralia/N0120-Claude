/* compat/pico/stdlib.h — the few pico-sdk calls the shared core uses
 * (../../pico/src/swd*.c, bridge.c), mapped onto ESP-IDF.
 *
 * Macros, not same-named functions: the ESP32-S3 ROM already exports symbols
 * such as gpio_init(), and redefining those would silently break IDF code. */
#ifndef ESP32_COMPAT_PICO_STDLIB_H
#define ESP32_COMPAT_PICO_STDLIB_H

#include <stdint.h>
#include <stdbool.h>

void compat_busy_wait_us(uint32_t us);
void compat_sleep_ms(uint32_t ms);

#define busy_wait_us_32(us)  compat_busy_wait_us(us)
#define sleep_ms(ms)         compat_sleep_ms(ms)

#endif
