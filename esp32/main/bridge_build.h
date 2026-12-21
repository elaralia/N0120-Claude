/* bridge_build.h — which firmware this is: the build number is esp32/build_number.txt
 * (the app version), the variant is the calculator wiring. Both decide which
 * update fits (ota.c). */
#ifndef ESP32_BRIDGE_BUILD_H
#define ESP32_BRIDGE_BUILD_H

#include <stdlib.h>
#include "esp_app_desc.h"
#include "sdkconfig.h"

#define BRIDGE_BUILD ((uint32_t)strtoul(esp_app_get_description()->version, NULL, 10))

#if CONFIG_BRIDGE_SINGLE_WIRE
#define BRIDGE_VARIANT "s3-1wire"
#else
#define BRIDGE_VARIANT "s3-2wire"
#endif

#endif
