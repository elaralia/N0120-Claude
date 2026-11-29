/* compat_gpio.c — implementation of compat/pico + compat/hardware.
 *
 * Direct register access (pins < 32 only, which covers the SWD pins) keeps the
 * bit-banged SWD clock fast; the pins are configured input+output once so a
 * direction change is a single output-enable write.
 *
 * This file deliberately does not include compat/pico/stdlib.h or
 * compat/hardware/gpio.h: their gpio_* / GPIO_* macros must never meet ESP-IDF
 * headers. The prototypes below must match those headers. */
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

void compat_busy_wait_us(uint32_t us);
void compat_sleep_ms(uint32_t ms);
void compat_gpio_init(unsigned pin);
void compat_gpio_set_dir(unsigned pin, bool out);
void compat_gpio_put(unsigned pin, bool value);
bool compat_gpio_get(unsigned pin);

void compat_busy_wait_us(uint32_t us) { esp_rom_delay_us(us); }

void compat_sleep_ms(uint32_t ms) {
  TickType_t t = pdMS_TO_TICKS(ms);
  vTaskDelay(t ? t : 1);
}

void compat_gpio_init(unsigned pin) {
  gpio_config_t c = {
    .pin_bit_mask = 1ULL << pin,
    .mode = GPIO_MODE_INPUT_OUTPUT,   /* input stays readable when driving */
    .pull_up_en = GPIO_PULLUP_ENABLE, /* SWD idles high */
    .pull_down_en = GPIO_PULLDOWN_DISABLE,
    .intr_type = GPIO_INTR_DISABLE,
  };
  gpio_config(&c);
  REG_WRITE(GPIO_ENABLE_W1TC_REG, 1u << pin);   /* start as input */
}

void compat_gpio_set_dir(unsigned pin, bool out) {
  REG_WRITE(out ? GPIO_ENABLE_W1TS_REG : GPIO_ENABLE_W1TC_REG, 1u << pin);
}

void compat_gpio_put(unsigned pin, bool value) {
  REG_WRITE(value ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1u << pin);
}

bool compat_gpio_get(unsigned pin) {
  return (REG_READ(GPIO_IN_REG) >> pin) & 1u;
}
