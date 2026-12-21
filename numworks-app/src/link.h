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

/* Send one frame. Returns false if the payload is oversized, or (single
 * wire) if it kept colliding and never got through. */
bool link_send(uint8_t type, const void *payload, uint16_t len);

/* Pump incoming frames until `cb` returns false, or `timeout_ms` elapses with
 * no progress. Returns the number of valid frames delivered. A single long
 * operation (an API call) resets the idle timer on every frame, so streaming a
 * long reply does not spuriously time out. */
int link_pump(link_frame_cb cb, void *ctx, uint32_t timeout_ms);

/* Convenience: exchange HELLO and confirm the bridge answers. Returns true if it
 * does, whatever its protocol version (the structs stay layout-compatible);
 * compare link_peer_version() with CLAUDE_LINK_VERSION to warn on mismatch. */
bool link_handshake(uint32_t timeout_ms);

/* Protocol version from the bridge's last HELLO, or 0 if none was seen. */
uint8_t link_peer_version(void);

/* What the bridge said it can do (CLF_*; 0 for older firmware), its firmware
 * build and variant. From the last HELLO that had them. */
uint32_t link_features(void);
uint32_t link_build(void);
const char *link_variant(void);

/* Called about ten times a second while link_pump waits; false stops the wait.
 * NULL: none. */
void link_set_idle(bool (*fn)(void));

/* Speed the line up for a large transfer, if the bridge can and the wire is
 * good enough: tries 460800, then 230400 baud, and checks each. pace_ms is the
 * gap the bridge leaves after each frame, for drawing. Call link_fast_end()
 * right after the transfer: the bridge goes back by itself after 3 s. */
void link_fast_begin(uint16_t pace_ms);
void link_fast_end(void);
/* Pieces were lost at this speed: use a slower one from the next time on. */
void link_fast_lossy(void);

/* The app is closing: the bridge need not wait its full minute to sleep. */
void link_bye(void);

/* Bridge log: every CLT_LOG seen by link_pump, wrapped into lines. */
#define LINK_LOG_LINES 64
#define LINK_LOG_W     45
unsigned link_log_total(void);            /* lines ever stored */
const char *link_log_line(unsigned i);    /* valid for i in [total-64, total) */

#endif /* NWAPP_LINK_H */
