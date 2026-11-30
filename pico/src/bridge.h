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

#endif /* BRIDGE_H */
