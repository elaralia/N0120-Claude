/* uart.h — Polled USART access from the unprivileged EADK app.
 *
 * This works ONLY after the USART has been enabled and an MPU window opened
 * for it: by the modified LibreCalc bootloader (bootloader-patches/, MPU
 * region 8) or by the bridge over SWD (pico/src/swd_bringup.c,
 * shared/target_n0120.h). Until then, reads/writes here would fault. The app
 * calls uart_present() first to decide whether the bring-up has happened.
 */

#ifndef NWAPP_UART_H
#define NWAPP_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True if the USART looks alive (UE set, sane ISR). Because a faulting read of
 * a locked-down register would reset the calculator, this is implemented as a
 * best-effort check that assumes the MPU window is already open; see uart.c. */
bool uart_present(void);

/* Blocking single-byte TX. Spins until the TX FIFO has room. */
void uart_write_byte(uint8_t b);

/* Blocking write of a whole buffer. */
void uart_write(const uint8_t *data, size_t len);

/* Non-blocking RX. Returns 1 and sets *out if a byte was available, else 0. */
int uart_read_byte(uint8_t *out);

/* Drain any pending RX bytes (used to resync after an error). */
void uart_flush_rx(void);

#endif /* NWAPP_UART_H */
