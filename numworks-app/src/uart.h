/* uart.h — Polled USART access from the unprivileged EADK app.
 *
 * This works ONLY after the USART has been enabled and an MPU window opened
 * for it: by the modified LibreCalc bootloader (bootloader-patches/, MPU
 * region 8) or by the bridge over SWD (pico/src/swd_bringup.c,
 * shared/target_n0120.h). Until then, reads/writes here would fault. The app
 * calls uart_present() first to decide whether the bring-up has happened.
 *
 * Two wirings are supported, chosen by the bootloader: two wires (TX pad PB6,
 * RX pad PB7), or a single wire on the RX pad (half-duplex, see uart.c).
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

/* True if the bootloader set USART1 up as a single wire on the RX pad. */
bool uart_single_wire(void);

/* Send one whole frame. Two wires: plain write. Single wire: waits for a
 * quiet line, checks the echo and retries on a collision; false if it never
 * got through. */
bool uart_send_frame(const uint8_t *data, size_t len);

/* Blocking single-byte TX. Spins until the TX FIFO has room. No collision
 * handling: use uart_send_frame for frames. */
void uart_write_byte(uint8_t b);

/* Blocking write of a whole buffer (no collision handling). */
void uart_write(const uint8_t *data, size_t len);

/* Non-blocking RX. Returns 1 and sets *out if a byte was available, else 0. */
int uart_read_byte(uint8_t *out);

/* Drain any pending RX bytes (used to resync after an error). */
void uart_flush_rx(void);

/* Single-wire diagnostics: whether our own bytes are heard back (1 yes, 0
 * no, -1 not probed yet), and how many collisions were retried. */
int uart_echo_mode(void);
unsigned uart_collisions(void);

/* How many times the app brought the USART back after Epsilon's sleep (or
 * anything else) turned it off. Reading, sending and uart_present() check it
 * and redo the bootloader's bring-up when needed. */
unsigned uart_restores(void);

/* Speed of the line: the bootloader's 115200 baud times 1, 2, 4 or 8. Anything
 * in the FIFO is lost. Use link_fast_begin(), which tests the line. */
void uart_set_speed(unsigned times);
unsigned uart_speed(void);

#endif /* NWAPP_UART_H */
