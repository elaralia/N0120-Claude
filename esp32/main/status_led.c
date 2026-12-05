#include "status_led.h"
#include "board.h"
#include "led_strip.h"
#include "esp_log.h"

static led_strip_handle_t s_strip;

void status_led_init(void) {
#if WITH_CAMERA
    /* The LED's data pin (GPIO21) is also the camera's D0 line: leave it to
     * the camera. */
    s_strip = NULL;
    return;
#endif
    led_strip_config_t cfg = {
        .strip_gpio_num = BOARD_LED_PIN,
        .max_leds = BOARD_LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };
    if (led_strip_new_rmt_device(&cfg, &rmt_cfg, &s_strip) != ESP_OK) {
        ESP_LOGE("led", "LED strip init failed");
        s_strip = NULL;
    }
    status_led_off();
}

void status_led_set(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_strip) return;
    led_strip_set_pixel(s_strip, 0, r, g, b);
    led_strip_refresh(s_strip);
}

void status_led_off(void) {
    if (!s_strip) return;
    led_strip_clear(s_strip);
}
