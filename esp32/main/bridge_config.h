/* bridge_config.h — Kconfig booleans as plain 0/1 values.
 *
 * ESP-IDF leaves a bool Kconfig option *undefined* when it is off, so it can
 * only be tested with #if. These wrappers make the options usable in ordinary
 * C expressions. */
#ifndef ESP32_BRIDGE_CONFIG_H
#define ESP32_BRIDGE_CONFIG_H

#include "sdkconfig.h"

#if CONFIG_BRIDGE_CAM_HMIRROR
#define BRIDGE_CAM_HMIRROR 1
#else
#define BRIDGE_CAM_HMIRROR 0
#endif

#if CONFIG_BRIDGE_CAM_VFLIP
#define BRIDGE_CAM_VFLIP 1
#else
#define BRIDGE_CAM_VFLIP 0
#endif

#if CONFIG_BRIDGE_PREVIEW_RGB565_BE
#define BRIDGE_PREVIEW_RGB565_BE 1
#else
#define BRIDGE_PREVIEW_RGB565_BE 0
#endif

#if CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH
#define BRIDGE_CALC_SENSE_ACTIVE_HIGH 1
#else
#define BRIDGE_CALC_SENSE_ACTIVE_HIGH 0
#endif

#endif
