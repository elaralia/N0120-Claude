/* camtest — standalone Cam3660 bring-up test for the Stamp-S3Bat.
 * Loops forever, printing every result to the USB-Serial-JTAG console. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_camera.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_heap_caps.h"
#include "soc/soc.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_periph.h"

#define P_PWDN  39
#define P_RESET 41
#define P_XCLK  46
#define P_SDA   48
#define P_SCL   47
#define P_VSYNC 42
#define P_HREF  17
#define P_PCLK  13
static const int P_D[8] = { 21, 18, 16, 15, 14, 12, 38, 40 };

static void pull_one(const char *when, const char *name, int pin, bool reconfigure) {
  if (reconfigure) {
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_INPUT);
  }
  gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);   esp_rom_delay_us(500); int up = gpio_get_level(pin);
  gpio_set_pull_mode(pin, GPIO_PULLDOWN_ONLY); esp_rom_delay_us(500); int dn = gpio_get_level(pin);
  gpio_set_pull_mode(pin, GPIO_FLOATING);
  printf("  pull %-16s %-5s G%-2d up->%d down->%d  %s\n", when, name, pin, up, dn,
         (up == 1 && dn == 0) ? "(floating)" : (up == dn ? "(HELD)" : "(?)"));
}

static void pull_set(const char *when, bool reconfigure) {
  pull_one(when, "PCLK", P_PCLK, reconfigure);
  pull_one(when, "HREF", P_HREF, reconfigure);
  pull_one(when, "VSYNC", P_VSYNC, reconfigure);
  pull_one(when, "D0", P_D[0], reconfigure);
  pull_one(when, "D7", P_D[7], reconfigure);
}

static void scan(unsigned ms) {
  static const uint8_t cand[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                  17, 18, 21, 38, 39, 40, 41, 42, 45, 46, 47, 48 };
  static unsigned edges[49];
  for (size_t i = 0; i < sizeof(cand); i++) gpio_input_enable(cand[i]);
  memset(edges, 0, sizeof(edges));
  uint32_t p0 = REG_READ(GPIO_IN_REG), p1 = REG_READ(GPIO_IN1_REG);
  int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
  unsigned samples = 0;
  for (unsigned it = 0;; it++) {
    if ((it & 255u) == 0 && esp_timer_get_time() >= end) break;
    uint32_t a = REG_READ(GPIO_IN_REG), b = REG_READ(GPIO_IN1_REG);
    uint32_t x = a ^ p0, y = b ^ p1;
    p0 = a; p1 = b; samples++;
    while (x) { edges[__builtin_ctz(x)]++; x &= x - 1; }
    while (y) { unsigned k = 32u + (unsigned)__builtin_ctz(y); if (k < 49u) edges[k]++; y &= y - 1; }
  }
  printf("  edges in %u ms (%u samples):", ms, samples);
  for (size_t i = 0; i < sizeof(cand); i++)
    if (edges[cand[i]]) printf(" G%u:%u", cand[i], edges[cand[i]]);
  printf("\n");
}

static void esp_pin_state(int pin) {
  printf("  esp G%d: oe=%lu outsel=0x%03lx mux=0x%08lx in=%d\n", pin,
         (unsigned long)((REG_READ(GPIO_ENABLE_REG) >> pin) & 1u),
         (unsigned long)REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4u * (uint32_t)pin),
         (unsigned long)REG_READ(GPIO_PIN_MUX_REG[pin]), gpio_get_level(pin));
}

static unsigned count_edges(int pin, unsigned ms) {
  unsigned e = 0;
  int last = gpio_get_level(pin);
  int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
  for (unsigned it = 0;; it++) {
    if ((it & 255u) == 0 && esp_timer_get_time() >= end) break;
    int v = gpio_get_level(pin);
    if (v != last) { e++; last = v; }
  }
  return e;
}

static void run(const char *name, framesize_t fs, pixformat_t pf, int xclk_hz) {
  printf("\n=== %s ===\n", name);
  camera_config_t c = {
    .pin_pwdn = P_PWDN, .pin_reset = P_RESET, .pin_xclk = P_XCLK,
    .pin_sccb_sda = P_SDA, .pin_sccb_scl = P_SCL,
    .pin_d7 = P_D[7], .pin_d6 = P_D[6], .pin_d5 = P_D[5], .pin_d4 = P_D[4],
    .pin_d3 = P_D[3], .pin_d2 = P_D[2], .pin_d1 = P_D[1], .pin_d0 = P_D[0],
    .pin_vsync = P_VSYNC, .pin_href = P_HREF, .pin_pclk = P_PCLK,
    .xclk_freq_hz = xclk_hz,
    .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = pf, .frame_size = fs, .jpeg_quality = 12,
    .fb_count = 2, .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST, .sccb_i2c_port = 0,
  };
  int64_t t0 = esp_timer_get_time();
  esp_err_t e = esp_camera_init(&c);
  printf("  init: %s (%lld ms)\n", esp_err_to_name(e), (esp_timer_get_time() - t0) / 1000);
  if (e != ESP_OK) return;
  sensor_t *s = esp_camera_sensor_get();
  if (s) printf("  sensor PID 0x%04x\n", s->id.PID);
  vTaskDelay(pdMS_TO_TICKS(300));

  scan(200);
  pull_set("running", false);
  esp_pin_state(P_PCLK);
  esp_pin_state(P_HREF);
  if (s && s->get_reg) {
    printf("  ov 3017=%02x 3018=%02x 4740=%02x 4300=%02x 3824=%02x 460c=%02x\n",
           s->get_reg(s, 0x3017, 0xff) & 0xff, s->get_reg(s, 0x3018, 0xff) & 0xff,
           s->get_reg(s, 0x4740, 0xff) & 0xff, s->get_reg(s, 0x4300, 0xff) & 0xff,
           s->get_reg(s, 0x3824, 0xff) & 0xff, s->get_reg(s, 0x460c, 0xff) & 0xff);
  }

  for (int i = 0; i < 3; i++) {
    int64_t t = esp_timer_get_time();
    camera_fb_t *fb = esp_camera_fb_get();
    int ms = (int)((esp_timer_get_time() - t) / 1000);
    if (fb) {
      printf("  frame %d: OK %ux%u fmt %d len %u (%d ms) first bytes %02x %02x\n", i,
             (unsigned)fb->width, (unsigned)fb->height, fb->format, (unsigned)fb->len, ms,
             fb->buf[0], fb->buf[1]);
      esp_camera_fb_return(fb);
    } else {
      printf("  frame %d: NONE (%d ms)\n", i, ms);
    }
  }

  if (s && s->get_reg && s->set_reg) {
    int r = s->get_reg(s, 0x4740, 0xff) & 0xff;
    s->set_reg(s, 0x4740, 0xff, r ^ 0x20);
    vTaskDelay(pdMS_TO_TICKS(50));
    printf("  4740 -> %02x (PCLK polarity flipped): G13 edges %u in 50 ms\n",
           s->get_reg(s, 0x4740, 0xff) & 0xff, count_edges(P_PCLK, 50));
    s->set_reg(s, 0x4740, 0xff, r);
  }
  esp_camera_deinit();
  gpio_reset_pin(P_PWDN);
  gpio_set_direction(P_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(P_PWDN, 1);
}

void app_main(void) {
  vTaskDelay(pdMS_TO_TICKS(3000));
  for (int cycle = 1;; cycle++) {
    printf("\n##### camtest cycle %d  (PSRAM free %u KB) #####\n", cycle,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u));

    gpio_reset_pin(P_PWDN);  gpio_set_direction(P_PWDN, GPIO_MODE_OUTPUT);  gpio_set_level(P_PWDN, 1);
    gpio_reset_pin(P_RESET); gpio_set_direction(P_RESET, GPIO_MODE_OUTPUT); gpio_set_level(P_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    pull_set("sensor-off", true);

    gpio_set_level(P_PWDN, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    pull_set("on-no-xclk", true);
    gpio_set_level(P_PWDN, 1);

    run("QVGA JPEG xclk 20MHz", FRAMESIZE_QVGA, PIXFORMAT_JPEG, 20000000);
    run("SXGA JPEG xclk 20MHz", FRAMESIZE_SXGA, PIXFORMAT_JPEG, 20000000);
    run("QVGA RGB565 xclk 10MHz", FRAMESIZE_QVGA, PIXFORMAT_RGB565, 10000000);

    printf("\n##### end of cycle %d; next in 15 s #####\n", cycle);
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}
