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

static void b64_dump(const char *tag, const uint8_t *d, size_t n) {
  static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  printf("IMG %s %u\n", tag, (unsigned)n);
  char line[80];
  size_t o = 0;
  unsigned nl = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16;
    if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8;
    if (i + 2 < n) v |= d[i + 2];
    line[o++] = t[(v >> 18) & 63];
    line[o++] = t[(v >> 12) & 63];
    line[o++] = (i + 1 < n) ? t[(v >> 6) & 63] : '=';
    line[o++] = (i + 2 < n) ? t[v & 63] : '=';
    if (o >= 76) { line[o] = 0; printf("%s\n", line); o = 0; if ((++nl & 31u) == 0) { fflush(stdout); vTaskDelay(1); } }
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
  const char *tag;
  framesize_t fs;
  pixformat_t pf;
  int mul, seld5, pclk_div;   /* sensor PLL, chosen so PCLK == XCLK */
  int fb_count;
} variant_t;

#define XCLK_HZ 10000000

static void run(const variant_t *v, int cycle) {
  printf("\n=== %s ===\n", v->name);
  camera_config_t c = {
    .pin_pwdn = P_PWDN, .pin_reset = P_RESET, .pin_xclk = P_XCLK,
    .pin_sccb_sda = P_SDA, .pin_sccb_scl = P_SCL,
    .pin_d7 = P_D[7], .pin_d6 = P_D[6], .pin_d5 = P_D[5], .pin_d4 = P_D[4],
    .pin_d3 = P_D[3], .pin_d2 = P_D[2], .pin_d1 = P_D[1], .pin_d0 = P_D[0],
    .pin_vsync = P_VSYNC, .pin_href = P_HREF,
    .pin_pclk = P_XCLK,   /* routes CAM_PCLK_IDX from the XCLK pad */
    .xclk_freq_hz = XCLK_HZ,
    .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = v->pf, .frame_size = v->fs, .jpeg_quality = 10,
    .fb_count = v->fb_count, .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = v->fb_count > 1 ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY,
    .sccb_i2c_port = 0,
  };
  int64_t t0 = esp_timer_get_time();
  esp_err_t e = esp_camera_init(&c);
  printf("  init: %s (%lld ms)\n", esp_err_to_name(e), (esp_timer_get_time() - t0) / 1000);
  if (e != ESP_OK) goto off;
  sensor_t *s = esp_camera_sensor_get();
  if (!s) goto deinit;

  /* Stop the sensor driving its PCLK pad into the short (0x3017 bit 4). */
  s->set_reg(s, 0x3017, 0xff, (s->get_reg(s, 0x3017, 0xff) & 0xff) & ~0x10);
  /* PLL: VCO = xclk*mul, PLLCLK = VCO*2/seld5x2, PCLK = PLLCLK/2/pclk_div. */
  s->set_pll(s, 0, v->mul, 1, 0, 0, v->seld5, 1, v->pclk_div);
  /* Read XCLK back through its own pad into the camera's PCLK input. */
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[P_XCLK]);
  esp_rom_gpio_connect_in_signal(P_XCLK, CAM_PCLK_IDX, false);
  printf("  PSRAM free %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u));
  vTaskDelay(pdMS_TO_TICKS(300));

  int ok = 0;
  const int N = 5;   /* let auto-exposure settle; dump the last good frame */
  for (int i = 0; i < N; i++) {
    int64_t t = esp_timer_get_time();
    camera_fb_t *fb = esp_camera_fb_get();
    int ms = (int)((esp_timer_get_time() - t) / 1000);
    if (!fb) { printf("  frame %d: NONE (%d ms)\n", i, ms); continue; }
    ok++;
    bool jpeg = fb->format == PIXFORMAT_JPEG;
    bool soi = fb->len > 2 && fb->buf[0] == 0xff && fb->buf[1] == 0xd8;
    printf("  frame %d: OK %ux%u len %u (%d ms)", i, (unsigned)fb->width, (unsigned)fb->height,
           (unsigned)fb->len, ms);
    if (jpeg) printf(" SOI %s\n", soi ? "yes" : "NO");
    else printf(" rough %u\n", roughness(fb->buf, fb->len));
    if (i == N - 1) {
      char tag[48];
      snprintf(tag, sizeof(tag), "c%d_%s", cycle, v->tag);
      if (jpeg) {
        b64_dump(tag, fb->buf, fb->len);
      } else {
        uint8_t *jpg = NULL; size_t jl = 0;
        int64_t tj = esp_timer_get_time();
        if (frame2jpg(fb, 80, &jpg, &jl)) {
          printf("  frame2jpg %u bytes (%lld ms)\n", (unsigned)jl, (esp_timer_get_time() - tj) / 1000);
          b64_dump(tag, jpg, jl);
          free(jpg);
        } else {
          printf("  frame2jpg failed\n");
        }
      }
    }
    esp_camera_fb_return(fb);
  }
  printf("  RESULT %s: %d/%d frames\n", v->name, ok, N);
deinit:
  esp_camera_deinit();
off:
  gpio_reset_pin(P_PWDN);
  gpio_set_direction(P_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(P_PWDN, 1);
}

/* RGB565: SYSCLK 10 MHz, PCLK 10 MHz.  JPEG: SYSCLK 40 MHz, PCLK 10 MHz
 * (the driver's own JPEG ratio, so the compressor has headroom). */
static const variant_t VARIANTS[] = {
  { "VGA 640x480 RGB565",     "vga_rgb",   FRAMESIZE_VGA,  PIXFORMAT_RGB565, 8, 2, 2, 2 },
  { "SVGA 800x600 RGB565",    "svga_rgb",  FRAMESIZE_SVGA, PIXFORMAT_RGB565, 8, 2, 2, 1 },
  { "VGA 640x480 JPEG",       "vga_jpg",   FRAMESIZE_VGA,  PIXFORMAT_JPEG,  16, 0, 8, 2 },
  { "XGA 1024x768 JPEG",      "xga_jpg",   FRAMESIZE_XGA,  PIXFORMAT_JPEG,  16, 0, 8, 2 },
  { "SXGA 1280x1024 JPEG",    "sxga_jpg",  FRAMESIZE_SXGA, PIXFORMAT_JPEG,  16, 0, 8, 2 },
  { "UXGA 1600x1200 JPEG",    "uxga_jpg",  FRAMESIZE_UXGA, PIXFORMAT_JPEG,  16, 0, 8, 2 },
  { "QXGA 2048x1536 JPEG",    "qxga_jpg",  FRAMESIZE_QXGA, PIXFORMAT_JPEG,  16, 0, 8, 2 },
};

void app_main(void) {
  vTaskDelay(pdMS_TO_TICKS(3000));
  for (int cycle = 1;; cycle++) {
    printf("\n##### camtest v3 cycle %d #####\n", cycle);
    for (size_t i = 0; i < sizeof(VARIANTS) / sizeof(VARIANTS[0]); i++) run(&VARIANTS[i], cycle);
    printf("\n##### end of cycle %d; next in 60 s #####\n", cycle);
    vTaskDelay(pdMS_TO_TICKS(60000));
  }
}
