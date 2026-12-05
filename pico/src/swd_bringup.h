/* swd_bringup.h — Bring the STM32H7 target's USART up over SWD so the
 * unprivileged calculator app can use it. See swd_bringup.c for the sequence.
 */

#ifndef PICO_SWD_BRINGUP_H
#define PICO_SWD_BRINGUP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Progress codes, also used as the failure point if bring-up aborts. Returned
 * by swd_bringup_run(); >=0 means success (BRINGUP_DONE), <0 is the step that
 * failed (negated BringupStep). */
typedef enum {
  BRINGUP_CONNECT = 1,   /* SWD attach + DPIDR */
  BRINGUP_POWERUP,       /* debug/system power domains */
  BRINGUP_SELECT_AP,     /* AHB-AP + CSW */
  BRINGUP_HALT,          /* core halted */
  BRINGUP_CLOCKS,        /* RCC GPIO + USART clocks */
  BRINGUP_GPIO,          /* TX/RX pin mux */
  BRINGUP_USART,         /* BRR + CR1 */
  BRINGUP_MPU,           /* MPU window opened */
  BRINGUP_RESUME,        /* core resumed */
  BRINGUP_DONE,          /* all steps OK */
} BringupStep;

/* Run the whole bring-up. Returns BRINGUP_DONE (>0) on success, or the negated
 * step at which it failed. *idcode (if non-NULL) receives the DP IDCODE on a
 * successful connect. Logging is done via the callback in swd_bringup_set_log(),
 * if set. */
int swd_bringup_run(uint32_t *idcode);

/* Optional logger: called with NUL-terminated advisory lines during bring-up.
 * Wire this to CLT_LOG / uart0 printf from main. */
typedef void (*swd_bringup_log_fn)(const char *line);
void swd_bringup_set_log(swd_bringup_log_fn fn);

/* Best-effort read of the live USART kernel clock from the target's RCC regs.
 * Returns the computed frequency in Hz, or 0 if it could not be determined (the
 * caller then falls back to TGT_USART_KERNEL_HZ). */
uint32_t swd_measure_usart_clock(void);

/* Candidate USART kernel clocks derived from the live RCC registers (crystal
 * 25 MHz and 8 MHz variants included), best guess first, then the
 * TGT_USART_KERNEL_HZ and HSI fallbacks. Returns the count written. */
int swd_usart_clock_candidates(uint32_t *out, int cap);

/* Optional board hook for baud calibration. During bring-up the calculator's
 * USART sends `pattern`; return true if those `len` bytes arrive, in order, on
 * the bridge's UART within `timeout_ms`. With a hook registered, the bring-up
 * tries each candidate clock until one is received intact. */
typedef bool (*swd_bringup_rx_check_fn)(const uint8_t *pattern, size_t len, uint32_t timeout_ms);
void swd_bringup_set_rx_check(swd_bringup_rx_check_fn fn);

#endif /* PICO_SWD_BRINGUP_H */
