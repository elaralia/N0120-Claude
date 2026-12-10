/* cam_esp.c — camera.h (high-level API) on esp32-camera, Stamp-AddOn Cam3660.
 *
 * Differences from the Pico/ArduCAM build, same contract to bridge.c:
 *   - The sensor is initialised per capture and shut down afterwards, so the
 *     OV3660 draws nothing between photos.
 *   - The preview is decoded from the JPEG itself (1/8 scale), so it is
 *     exactly the photo Claude receives, not a second exposure.
 *   - The JPEG is held in PSRAM, so the hold buffer is far larger than the
 *     Pico's 224 KB.
 * The Cam3660 is fixed focus: sharp from ~20 cm (M5Stack spec), so hold a page
 * a little further away than with an autofocus module. want_autofocus is
 * accepted and ignored.
 *
 * PCLK workaround: this module's PCLK line is shorted to GND, so the sensor's
 * pixel clock never reaches GPIO13.  The sensor's PCLK is derived from XCLK,
 * so instead we (1) switch the sensor's PCLK pad off, so it stops driving
 * into the short, (2) set its PLL so PCLK == XCLK, and (3) read XCLK back
 * through its own pad (GPIO46) into the LCD_CAM PCLK input.  Tested clean
 * at every size up to 2048x1536.
 */
#include "../../pico/src/camera.h"
#include "../../pico/src/cam_preview.h"
#include "claude_link.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_camera.h"
#include "img_converters.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_periph.h"
#include "soc/gpio_sig_map.h"
#include "esp_rom_gpio.h"
#include "bridge_config.h"
#include "pm1.h"

#define ESP_JPEG_CAP     (1024u * 1024u)   /* PSRAM hold buffer for the JPEG */
#define JPEG_W           1600u             /* FRAMESIZE_UXGA: ~Claude's max useful size */
#define JPEG_H           1200u
#define DEC_W            (JPEG_W / 8u)     /* 200 */
#define DEC_H            (JPEG_H / 8u)     /* 150 -> scaled to 160x120 */
#define CAM_XCLK_HZ      10000000          /* also the pixel clock, see above */
#define CAM_XCLK_SLOW_HZ 8000000           /* retry: more timing margin */
#define SETTLE_FRAMES    4                 /* let auto-exposure/white-balance settle */

_Static_assert(DEC_W >= CAM_PREVIEW_W && DEC_H >= CAM_PREVIEW_H, "preview geometry");

static camera_log_fn g_log;
static char          g_err[96] = "camera not initialised";
static bool          g_ready;
static camera_info   g_info;
static uint16_t      g_pid;

static uint8_t *g_jpeg;                   /* PSRAM */
static size_t   g_jpeg_len;
static uint8_t *g_dec;                    /* PSRAM: DEC_W*DEC_H RGB565 */
static uint8_t  g_preview[CAM_PREVIEW_W * CAM_PREVIEW_H * 2u];

void camera_set_log(camera_log_fn fn) { g_log = fn; }

static void logf_(const char *fmt, ...) {
  if (!g_log) return;
  char line[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  g_log(line);
}

int camera_fail(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_err, sizeof(g_err), fmt, ap);
  va_end(ap);
  return -1;
}

const char *camera_error(void) { return g_err; }
bool camera_ready(void) { return g_ready; }
const camera_info *camera_get_info(void) { return g_ready ? &g_info : NULL; }
const uint8_t *camera_held_jpeg(size_t *len) {
  if (len) *len = g_jpeg_len;
  return g_jpeg_len ? g_jpeg : NULL;
}
void camera_discard(void) { g_jpeg_len = 0; }

int camera_hold_jpeg(const uint8_t *jpeg, size_t len) {
  if (!g_jpeg) g_jpeg = heap_caps_malloc(ESP_JPEG_CAP, MALLOC_CAP_SPIRAM);
  if (!g_jpeg) return camera_fail("out of PSRAM");
  if (len == 0 || len > ESP_JPEG_CAP) return camera_fail("JPEG too large");
  memcpy(g_jpeg, jpeg, len);
  g_jpeg_len = len;
  return 0;
}

static camera_config_t make_config(int xclk_hz, framesize_t size) {
  camera_config_t c = {
    .pin_pwdn = BOARD_CAM_PIN_PWDN,
    .pin_reset = BOARD_CAM_PIN_RESET,
    .pin_xclk = BOARD_CAM_PIN_XCLK,
    .pin_sccb_sda = -1,                   /* use the bus main.c already created */
    .pin_sccb_scl = -1,
    .pin_d7 = BOARD_CAM_PIN_D7, .pin_d6 = BOARD_CAM_PIN_D6,
    .pin_d5 = BOARD_CAM_PIN_D5, .pin_d4 = BOARD_CAM_PIN_D4,
    .pin_d3 = BOARD_CAM_PIN_D3, .pin_d2 = BOARD_CAM_PIN_D2,
    .pin_d1 = BOARD_CAM_PIN_D1, .pin_d0 = BOARD_CAM_PIN_D0,
    .pin_vsync = BOARD_CAM_PIN_VSYNC,
    .pin_href = BOARD_CAM_PIN_HREF,
    .pin_pclk = BOARD_CAM_PIN_XCLK,      /* XCLK looped back; GPIO13 is shorted */
    .xclk_freq_hz = xclk_hz,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_JPEG,
    .frame_size = size,
    .jpeg_quality = 12,                   /* 0-63, lower = better */
    .fb_count = 2,                        /* GRAB_LATEST needs >= 2 buffers */
    .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST,
    .sccb_i2c_port = BOARD_I2C_PORT,
  };
  return c;
}

static int power_up_with(int xclk_hz, framesize_t size) {
  camera_config_t c = make_config(xclk_hz, size);
  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) return camera_fail("camera init failed (%s) - check the BTB connector", esp_err_to_name(e));
  sensor_t *s = esp_camera_sensor_get();
  if (!s) { esp_camera_deinit(); return camera_fail("no sensor"); }
  /* PCLK workaround (see top of file).  0x3017 bit 4 is the PCLK pad
   * output enable.  PLL: VCO = 10 MHz * 16 = 160 MHz, SYSCLK 40 MHz,
   * PCLK = 160 / 2 / 8 = 10 MHz = XCLK, the driver's own JPEG ratio. */
  s->set_reg(s, 0x3017, 0x10, 0x00);
  s->set_pll(s, 0, 16, 1, 0, 0, 0, 1, 8);
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[BOARD_CAM_PIN_XCLK]);
  esp_rom_gpio_connect_in_signal(BOARD_CAM_PIN_XCLK, CAM_PCLK_IDX, false);
  s->set_hmirror(s, BRIDGE_CAM_HMIRROR);
  s->set_vflip(s, BRIDGE_CAM_VFLIP);
  g_pid = s->id.PID;
  g_info.sensor_id = (uint8_t)(s->id.PID & 0xFFu);
  g_info.name = s->id.PID == OV3660_PID ? "OV3660 (Cam3660)" : "camera";
  g_info.has_autofocus = false;
  g_info.rgb565_big_endian = BRIDGE_PREVIEW_RGB565_BE;
  return 0;
}

static int power_up(void) { return power_up_with(CAM_XCLK_HZ, FRAMESIZE_UXGA); }

static void power_down(void) {
  esp_camera_deinit();
  /* Hold PWDN high so the sensor stays in power-down between photos. */
  gpio_set_direction(BOARD_CAM_PIN_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(BOARD_CAM_PIN_PWDN, 1);
}

int camera_init(void) {
  if (!g_jpeg) g_jpeg = heap_caps_malloc(ESP_JPEG_CAP, MALLOC_CAP_SPIRAM);
  if (!g_dec)  g_dec  = heap_caps_malloc(DEC_W * DEC_H * 2u, MALLOC_CAP_SPIRAM);
  if (!g_jpeg || !g_dec) return camera_fail("out of PSRAM");
  if (power_up() != 0) { g_ready = false; return -1; }
  power_down();
  g_ready = true;
  return 0;
}

int camera_selftest(void) {
  int rc = camera_init();
  if (rc == 0) logf_("camera: %s (PID 0x%04x), PSRAM free %u KB", g_info.name, (unsigned)g_pid,
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u));
  else         logf_("camera selftest FAILED: %s", g_err);
  return rc;
}

/* JPEG -> 1/8-scale (1/4 for the 800x600 fallback) RGB565 -> centre-cropped
 * 160x120 preview in wire format. */
static int make_preview(camera_photo *out) {
  const bool small = out->jpeg_w < JPEG_W;
  if (!jpg2rgb565_bounded(g_jpeg, g_jpeg_len, g_dec, DEC_W * DEC_H * 2u,
                          small ? JPG_SCALE_4X : JPG_SCALE_8X))
    return camera_fail("preview decode failed");
  const uint8_t fmt = CAM_PREVIEW_FORMAT;
  const size_t out_row = (size_t)CAM_PREVIEW_W * claude_cam_fmt_bpp(fmt);
  static uint8_t row[CAM_PREVIEW_W * 2u];
  for (unsigned y = 0; y < CAM_PREVIEW_H; y++) {
    const uint8_t *src = g_dec + (size_t)(y * DEC_H / CAM_PREVIEW_H) * DEC_W * 2u;
    for (unsigned x = 0; x < CAM_PREVIEW_W; x++) {
      const uint8_t *px = src + (size_t)(x * DEC_W / CAM_PREVIEW_W) * 2u;
      row[2u * x] = px[0];
      row[2u * x + 1u] = px[1];
    }
    cam_preview_convert_row(row, CAM_PREVIEW_W, 1, g_info.rgb565_big_endian, fmt,
                            g_preview + y * out_row);
  }
  out->preview = g_preview;
  out->preview_format = fmt;
  out->preview_bytes = (uint32_t)(out_row * CAM_PREVIEW_H);
  return 0;
}

/* The JPEG must end with its EOI marker (FF D9), allowing for padding. */
static bool jpeg_complete(const uint8_t *b, size_t n) {
  size_t stop = n > 64 ? n - 64 : 2;
  for (size_t i = n; i-- > stop;) {
    if (b[i - 1] == 0xFF && b[i] == 0xD9) return true;
  }
  return false;
}

/* One capture at the given clock and size into g_jpeg, plus its preview. */
static int capture_once(int xclk_hz, framesize_t size, unsigned w, unsigned h,
                        camera_photo *out) {
  g_jpeg_len = 0;
  if (power_up_with(xclk_hz, size) != 0) { g_ready = false; return -1; }

  /* Give up on the first missing frame: each one is a 4 s driver timeout. */
  for (int i = 0; i < SETTLE_FRAMES; i++) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) { power_down(); return camera_fail("no frame %d", i); }
    esp_camera_fb_return(fb);
  }
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) { power_down(); return camera_fail("capture timed out"); }
  if (fb->format != PIXFORMAT_JPEG || fb->len < 4 || fb->buf[0] != 0xFF || fb->buf[1] != 0xD8) {
    esp_camera_fb_return(fb);
    power_down();
    return camera_fail("not a JPEG");
  }
  if (!jpeg_complete(fb->buf, fb->len)) {
    esp_camera_fb_return(fb);
    power_down();
    return camera_fail("JPEG cut short");
  }
  if (fb->len > ESP_JPEG_CAP) {
    esp_camera_fb_return(fb);
    power_down();
    return camera_fail("JPEG too large (%u KB)", (unsigned)(fb->len / 1024u));
  }
  if (fb->width != w || fb->height != h) {
    unsigned fw = (unsigned)fb->width, fh = (unsigned)fb->height;
    esp_camera_fb_return(fb);
    power_down();
    return camera_fail("unexpected frame size %ux%u", fw, fh);
  }
  memcpy(g_jpeg, fb->buf, fb->len);
  g_jpeg_len = fb->len;
  out->jpeg_w = (uint16_t)fb->width;
  out->jpeg_h = (uint16_t)fb->height;
  esp_camera_fb_return(fb);
  power_down();

  out->jpeg_len = g_jpeg_len;
  logf_("camera: JPEG %u bytes", (unsigned)g_jpeg_len);
  if (make_preview(out) != 0) { g_jpeg_len = 0; return -1; }
  return 0;
}

int camera_take_photo(bool want_autofocus, camera_photo *out) {
  (void)want_autofocus;                  /* fixed-focus module */
  memset(out, 0, sizeof(*out));
  out->focus = -2;
  g_jpeg_len = 0;                        /* a new capture always replaces the held image */
  /* Not probed yet (skipped after an idle wake to save power). */
  if (!g_ready && camera_init() != 0) return -1;

  /* Corrupt or missing frames come and go with a marginal connection or a
   * sagging supply, so retry: same settings after a full power cycle, then
   * a slower clock, then 800x600 (a smaller JPEG: fewer bytes to get
   * wrong). Each attempt logs, which also keeps the calculator waiting. */
  static const struct { int xclk; framesize_t size; unsigned w, h; } k_tries[] = {
    { CAM_XCLK_HZ,      FRAMESIZE_UXGA, JPEG_W, JPEG_H },
    { CAM_XCLK_HZ,      FRAMESIZE_UXGA, JPEG_W, JPEG_H },
    { CAM_XCLK_SLOW_HZ, FRAMESIZE_UXGA, JPEG_W, JPEG_H },
    { CAM_XCLK_SLOW_HZ, FRAMESIZE_SVGA, 800, 600 },
  };
  char first[96] = "";
  for (unsigned t = 0; t < sizeof(k_tries) / sizeof(k_tries[0]); t++) {
    if (t == 0) logf_("camera: capturing %ux%u", k_tries[t].w, k_tries[t].h);
    else logf_("camera: %s; retry %u (%ux%u, %u MHz)", g_err, t, k_tries[t].w,
               k_tries[t].h, (unsigned)(k_tries[t].xclk / 1000000));
    memset(out, 0, sizeof(*out));
    out->focus = -2;
    if (capture_once(k_tries[t].xclk, k_tries[t].size, k_tries[t].w, k_tries[t].h, out) == 0) {
      if (t > 0) logf_("camera: OK on retry %u", t);
      return 0;
    }
    if (t == 0) snprintf(first, sizeof(first), "%s", g_err);
    if (!g_ready) break;                 /* sensor gone: retrying won't help */
    vTaskDelay(pdMS_TO_TICKS(300));      /* sensor fully off before the next try */
  }
  /* Say what failed first, and the battery, which is the usual suspect. */
  uint16_t mv = pm1_vbat_mv();
  char last[96];
  snprintf(last, sizeof(last), "%s", g_err);
  if (mv) camera_fail("%s (then %s), battery %u.%02u V", first, last, mv / 1000u, (mv % 1000u) / 10u);
  else camera_fail("%s (then %s)", first, last);
  return -1;
}
