/* bridge.h — Shared calculator message dispatcher (see bridge.c). */
#ifndef BRIDGE_H
#define BRIDGE_H

#include <stdint.h>

#ifndef BRIDGE_LOG_PREFIX
#define BRIDGE_LOG_PREFIX "[pico]"
#endif

/* Handle one decoded frame from the calculator (a link_dispatch_fn). */
void bridge_dispatch(uint8_t type, const uint8_t *payload, uint16_t len, void *user);

/* Log to the console and to the calculator as CLT_LOG. */
void bridge_log(const char *line);

#if WITH_GALLERY
/* Gallery id of the photo held for the next Claude request, or 0 if none is
 * held or it was not saved. Lets the idle sleep restore it on waking. */
uint32_t bridge_held_photo_id(void);
/* Hold saved photo `id` again (after waking from sleep). */
void bridge_restore_held_photo(uint32_t id);
#endif

#endif /* BRIDGE_H */
