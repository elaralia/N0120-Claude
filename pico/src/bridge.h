/* bridge.h — Shared calculator message dispatcher (see bridge.c). */
#ifndef BRIDGE_H
#define BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#include "claude_link.h"

#ifndef BRIDGE_LOG_PREFIX
#define BRIDGE_LOG_PREFIX "[pico]"
#endif

/* Handle one decoded frame from the calculator (a link_dispatch_fn). */
void bridge_dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user);

/* Log to the console and to the calculator as CLT_LOG. */
void bridge_log(const char *line);

#if WITH_EXT
/* ---- for the Stamp's own messages (esp32/main/ext.h) ---- */
#include <stdbool.h>
/* Terminal replies. */
void bridge_send_err(uint8_t code, uint16_t detail, const char *msg);
void bridge_send_result(uint32_t total, uint16_t status, uint16_t extra);
/* Between these only PING and CLT_API_CANCEL are acted on; the poll services
 * the link and says whether a cancel has come. */
void bridge_begin_request(void);
void bridge_end_request(void);
bool bridge_poll_cancel(void);
/* Gap after each frame of a picture or reply (CLT_LINK_SPEED, "pace_ms"). */
uint32_t bridge_pace_ms(void);
/* Handles one of the Stamp's messages; false if `type` is not one. */
bool bridge_ext_dispatch(uint8_t type, const uint8_t *payload, uint16_t len);
/* Fills in what the board answers to HELLO; returns its length. */
uint16_t bridge_ext_hello(ClaudeLinkHello base, uint8_t *out, size_t cap);
#endif

#if WITH_GALLERY
/* Gallery id of the photo held for the next Claude request, or 0 if none is
 * held or it was not saved. Lets the idle sleep restore it on waking. */
uint32_t bridge_held_photo_id(void);
/* Hold saved photo `id` again (after waking from sleep). */
void bridge_restore_held_photo(uint32_t id);
#endif

#endif /* BRIDGE_H */
