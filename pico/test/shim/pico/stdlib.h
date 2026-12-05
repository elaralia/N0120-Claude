/* Host-test stand-in for the two pico-sdk calls swd_bringup.c uses. The test
 * provides compat_busy_wait_us() / compat_sleep_ms() (no-ops). */
#ifndef HOST_SHIM_PICO_STDLIB_H
#define HOST_SHIM_PICO_STDLIB_H
#include <stdint.h>
#include <stdbool.h>
void compat_busy_wait_us(uint32_t us);
void compat_sleep_ms(uint32_t ms);
#define busy_wait_us_32(us)  compat_busy_wait_us(us)
#define sleep_ms(ms)         compat_sleep_ms(ms)
#endif
