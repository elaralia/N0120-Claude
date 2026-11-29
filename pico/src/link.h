/* link.h — Pico-side claude_link transport over the target UART (uart1).
 *
 * Thin wrapper around the shared framing (../shared/claude_link_frame.h): TX
 * encodes a frame and writes it to the target UART; RX feeds incoming bytes
 * into a streaming decoder and hands completed frames to a dispatcher.
 */

#ifndef PICO_LINK_H
#define PICO_LINK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Initialise the target UART (uart1, GP4/GP5, TGT_BAUD) and the RX decoder. */
void link_init(void);

/* Encode and send one frame. type is a ClaudeLinkType; payload may be NULL when
 * len==0. Returns false only if the payload is too large to frame. */
bool link_send(uint8_t type, const void *payload, uint16_t len);

/* Convenience: send a CLT_LOG line (advisory debug text). */
void link_log(const char *msg);

/* Called for each CRC-valid decoded frame. */
typedef void (*link_dispatch_fn)(uint8_t type, const uint8_t *payload,
                                 uint16_t len, void *user);

/* Drain the target UART RX FIFO, decoding frames and invoking `cb` for each.
 * Non-blocking: processes only bytes already received, then returns. Call it
 * from the main loop. */
void link_poll(link_dispatch_fn cb, void *user);

#endif /* PICO_LINK_H */
