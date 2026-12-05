/* camtest v2 — capture without the sensor's PCLK pin.
 * The Cam3660's PCLK line is shorted to GND on the module.  The sensor's
 * pixel clock is derived from XCLK, so: disable the sensor's PCLK pad,
 * program its PLL so PCLK == XCLK, and feed the ESP's own XCLK (GPIO46,
 * read back through the pad) into the LCD_CAM PCLK input.
 * Everything is printed to the USB-Serial-JTAG console; one JPEG per
 * variant is dumped as base64 between IMG/ENDIMG lines. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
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
#include "soc/gpio_sig_map.h"
#include "esp_rom_gpio.h"
#include "img_converters.h"

#define P_PWDN  39
#define P_RESET 41
#define P_XCLK  46
#define P_SDA   48
#define P_SCL   47
#define P_VSYNC 42
#define P_HREF  17
#define P_PCLK  13
static const int P_D[8] = { 21, 18, 16, 15, 14, 12, 38, 40 };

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

static void b64_dump(const char *tag, const uint8_t *d, size_t n) {
  static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  printf("IMG %s %u\n", tag, (unsigned)n);
  char line[80];
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16;
    if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8;
    if (i + 2 < n) v |= d[i + 2];
    line[o++] = t[(v >> 18) & 63];
    line[o++] = t[(v >> 12) & 63];
    line[o++] = (i + 1 < n) ? t[(v >> 6) & 63] : '=';
    line[o++] = (i + 2 < n) ? t[v & 63] : '=';
    if (o >= 76) { line[o] = 0; printf("%s\n", line); o = 0; fflush(stdout); vTaskDelay(1); }
  }
  if (o) { line[o] = 0; printf("%s\n", line); }
  printf("ENDIMG\n");
  fflush(stdout);
}

/* Mean |b[i] - b[i+2]|: same byte of neighbouring pixels.  A real image
 * scores low (roughly < 25); random noise scores about 85. */
static unsigned roughness(const uint8_t *b, size_t n) {
  if (n < 4) return 0;
  uint64_t s = 0;
  for (size_t i = 0; i + 2 < n; i++) s += (unsigned)abs((int)b[i] - (int)b[i + 2]);
  return (unsigned)(s / (n - 2));
}

typedef struct {
  const char *name;
  int xclk_hz;
  framesize_t fs;
  pixformat_t pf;
  int mul, seld5, pclk_div;   /* sensor PLL, chosen so PCLK == XCLK */
  bool inv;                   /* sample on the other XCLK edge */
} variant_t;

static void run(const variant_t *v, int cycle) {
  printf("\n=== %s ===\n", v->name);
  camera_config_t c = {
    .pin_pwdn = P_PWDN, .pin_reset = P_RESET, .pin_xclk = P_XCLK,
    .pin_sccb_sda = P_SDA, .pin_sccb_scl = P_SCL,
    .pin_d7 = P_D[7], .pin_d6 = P_D[6], .pin_d5 = P_D[5], .pin_d4 = P_D[4],
    .pin_d3 = P_D[3], .pin_d2 = P_D[2], .pin_d1 = P_D[1], .pin_d0 = P_D[0],
    .pin_vsync = P_VSYNC, .pin_href = P_HREF,
    .pin_pclk = P_XCLK,   /* routes CAM_PCLK_IDX from the XCLK pad */
    .xclk_freq_hz = v->xclk_hz,
    .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = v->pf, .frame_size = v->fs, .jpeg_quality = 12,
    .fb_count = 2, .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST, .sccb_i2c_port = 0,
  };
  int64_t t0 = esp_timer_get_time();
  esp_err_t e = esp_camera_init(&c);
  printf("  init: %s (%lld ms)\n", esp_err_to_name(e), (esp_timer_get_time() - t0) / 1000);
  if (e != ESP_OK) goto off;
  sensor_t *s = esp_camera_sensor_get();
  if (!s) goto deinit;
  printf("  sensor PID 0x%04x\n", s->id.PID);

  /* Stop the sensor driving its PCLK pad into the short (0x3017 bit 4). */
  int r3017 = s->get_reg(s, 0x3017, 0xff) & 0xff;
  s->set_reg(s, 0x3017, 0xff, r3017 & ~0x10);
  printf("  ov 3017 %02x -> %02x (PCLK pad off)\n", r3017, s->get_reg(s, 0x3017, 0xff) & 0xff);

  /* PLL: VCO = xclk*mul, PLLCLK = VCO*2/seld5x2, PCLK = PLLCLK/2/pclk_div. */
  s->set_pll(s, 0, v->mul, 1, 0, 0, v->seld5, 1, v->pclk_div);
  printf("  ov 303a=%02x 303b=%02x 303c=%02x 303d=%02x 3824=%02x 460c=%02x 4740=%02x\n",
         s->get_reg(s, 0x303a, 0xff) & 0xff, s->get_reg(s, 0x303b, 0xff) & 0xff,
         s->get_reg(s, 0x303c, 0xff) & 0xff, s->get_reg(s, 0x303d, 0xff) & 0xff,
         s->get_reg(s, 0x3824, 0xff) & 0xff, s->get_reg(s, 0x460c, 0xff) & 0xff,
         s->get_reg(s, 0x4740, 0xff) & 0xff);

  /* Read XCLK back through its own pad into the camera's PCLK input. */
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[P_XCLK]);
  esp_rom_gpio_connect_in_signal(P_XCLK, CAM_PCLK_IDX, v->inv);
  vTaskDelay(pdMS_TO_TICKS(300));
  scan(150);

  bool dumped = false;
  int ok = 0;
  for (int i = 0; i < 5; i++) {
    int64_t t = esp_timer_get_time();
    camera_fb_t *fb = esp_camera_fb_get();
    int ms = (int)((esp_timer_get_time() - t) / 1000);
    if (!fb) { printf("  frame %d: NONE (%d ms)\n", i, ms); continue; }
    ok++;
    printf("  frame %d: OK %ux%u len %u (%d ms) rough %u bytes", i,
           (unsigned)fb->width, (unsigned)fb->height, (unsigned)fb->len, ms,
           roughness(fb->buf, fb->len));
    for (int k = 0; k < 12 && k < (int)fb->len; k++) printf(" %02x", fb->buf[fb->len / 2 + k]);
    printf("\n");
    if (!dumped && i >= 1) {
      uint8_t *jpg = NULL; size_t jl = 0;
      if (frame2jpg(fb, 70, &jpg, &jl)) {
        char tag[48];
        snprintf(tag, sizeof(tag), "c%d_%s", cycle, v->inv ? "inv" : "norm");
        b64_dump(tag, jpg, jl);
        free(jpg);
        dumped = true;
      } else {
        printf("  frame2jpg failed\n");
      }
    }
    esp_camera_fb_return(fb);
  }
  printf("  RESULT %s: %d/5 frames\n", v->name, ok);
deinit:
  esp_camera_deinit();
off:
  gpio_reset_pin(P_PWDN);
  gpio_set_direction(P_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(P_PWDN, 1);
}

static const variant_t VARIANTS[] = {
  { "QVGA RGB565 xclk 10MHz pclk=xclk, rising",  10000000, FRAMESIZE_QVGA, PIXFORMAT_RGB565, 8, 2, 2, false },
  { "QVGA RGB565 xclk 10MHz pclk=xclk, falling", 10000000, FRAMESIZE_QVGA, PIXFORMAT_RGB565, 8, 2, 2, true  },
};

void app_main(void) {
  vTaskDelay(pdMS_TO_TICKS(3000));
  for (int cycle = 1;; cycle++) {
    printf("\n##### camtest v2 cycle %d  (PSRAM free %u KB) #####\n", cycle,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u));
    for (size_t i = 0; i < sizeof(VARIANTS) / sizeof(VARIANTS[0]); i++) run(&VARIANTS[i], cycle);
    printf("\n##### end of cycle %d; next in 20 s #####\n", cycle);
    vTaskDelay(pdMS_TO_TICKS(20000));
  }
}
