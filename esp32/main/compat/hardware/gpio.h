/* compat/hardware/gpio.h — pico-sdk GPIO calls used by ../../pico/src/swd.c. */
#ifndef ESP32_COMPAT_HARDWARE_GPIO_H
#define ESP32_COMPAT_HARDWARE_GPIO_H

#include <stdint.h>
#include <stdbool.h>

#define GPIO_OUT 1
#define GPIO_IN  0

void compat_gpio_init(unsigned pin);
void compat_gpio_set_dir(unsigned pin, bool out);
void compat_gpio_put(unsigned pin, bool value);
bool compat_gpio_get(unsigned pin);

#define gpio_init(p)        compat_gpio_init(p)
#define gpio_set_dir(p, o)  compat_gpio_set_dir((p), (o))
#define gpio_put(p, v)      compat_gpio_put((p), (v))
#define gpio_get(p)         compat_gpio_get(p)

#endif
