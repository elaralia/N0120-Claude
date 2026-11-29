/* link.h — Message layer on top of uart.c for the calculator side.
 *
 * Wraps the shared framing (shared/claude_link_frame.h) and the message set
 * (shared/claude_link.h) into a few blocking, timeout-bounded calls the UI can
 * use without knowing anything about bytes on the wire.
 */

#ifndef NWAPP_LINK_H
#define NWAPP_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include "claude_link.h"

/* Callback invoked for every frame received during a transaction. Return true
 * to keep pumping, false to stop early. `payload` is valid only for the
 * duration of the call. */
typedef bool (*link_frame_cb)(uint8_t type, const uint8_t *payload,
                              uint16_t len, void *ctx);

/* Send one frame. Returns false only if the payload is oversized. */
bool link_send(uint8_t type, const void *payload, uint16_t len);

/* Pump incoming frames until `cb` returns false, or `timeout_ms` elapses with
 * no progress. Returns the number of valid frames delivered. A single long
 * operation (an API call) resets the idle timer on every frame, so streaming a
 * long reply does not spuriously time out. */
int link_pump(link_frame_cb cb, void *ctx, uint32_t timeout_ms);

/* Convenience: exchange HELLO and confirm the Pico answers. Returns true if it
 * does, whatever its protocol version (the structs stay layout-compatible);
 * compare link_peer_version() with CLAUDE_LINK_VERSION to warn on mismatch. */
bool link_handshake(uint32_t timeout_ms);

/* Protocol version from the Pico's last HELLO, or 0 if none was seen. */
uint8_t link_peer_version(void);

#endif /* NWAPP_LINK_H */
