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
 * Pixel clock: the sensor's own PCLK (GPIO13), as the camera is meant to be
 * read, with the driver's settings for a 20 MHz XCLK. The first module used
 * here had that line shorted to ground, so there is a fallback that does
 * without it: (1) switch the sensor's PCLK pad off, so it stops driving into
 * the short, (2) set its PLL so PCLK == XCLK, and (3) read XCLK back through
 * its own pad (GPIO46) into the LCD_CAM PCLK input. After the sensor starts,
 * the PCLK pin is checked for edges; if it has none, the fallback is used at
 * once and remembered until the next power-up.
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
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"
#include "soc/io_mux_reg.h"
#include "soc/gpio_periph.h"
#include "soc/gpio_sig_map.h"
#include "esp_rom_gpio.h"
#include "store.h"
#include "pm1.h"

#define LIVE_SIZE        FRAMESIZE_QVGA    /* the live view: 320x240, */
#define LIVE_QUALITY     22                /* about 5 KB a frame */
#define LIVE_CAP         (48u * 1024u)
#define ESP_JPEG_CAP     (1024u * 1024u)   /* PSRAM hold buffer for the JPEG */
#define DEC_W_MAX        (2048u / 8u)      /* the preview is decoded at 1/8 */
#define DEC_H_MAX        (1536u / 8u)
#define XCLK_NORMAL_HZ   20000000          /* with the sensor's PCLK */
#define XCLK_SLOW_HZ     10000000          /* retry: half the pixel clock */
#define XCLK_LOOP_HZ     10000000          /* fallback: also the pixel clock */
#define XCLK_LOOP_SLOW_HZ 8000000

/* No PCLK from this module. Kept through deep sleep, but looked at again after
 * a restart and every PCLK_RECHECK photos: a loose connector can recover. */
#define PCLK_RECHECK     8
static RTC_DATA_ATTR bool s_no_pclk;
static RTC_DATA_ATTR uint8_t s_loop_photos;

static camera_log_fn g_log;
static char          g_err[96] = "camera not initialised";
static bool          g_ready;
static camera_info   g_info;
static uint16_t      g_pid;

static uint8_t *g_jpeg;                   /* PSRAM */
static size_t   g_jpeg_len;
static uint8_t *g_dec;                    /* PSRAM: DEC_W_MAX*DEC_H_MAX RGB565 */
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

static camera_config_t make_config(int xclk_hz, framesize_t size, bool loop) {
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
    .pin_pclk = loop ? BOARD_CAM_PIN_XCLK : BOARD_CAM_PIN_PCLK,
    .xclk_freq_hz = xclk_hz,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_JPEG,
    .frame_size = size,
    /* 0-63, lower = better */
    .jpeg_quality = size == LIVE_SIZE ? LIVE_QUALITY : (int)cfg_get("cam_quality", NULL),
    .jpeg_buffer_size = size == LIVE_SIZE ? LIVE_CAP : 0,   /* 0: by picture size */
    .fb_count = 2,                        /* GRAB_LATEST needs >= 2 buffers */
    .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST,
    .sccb_i2c_port = BOARD_I2C_PORT,
  };
  return c;
}

/* Does the sensor's pixel clock reach GPIO13? A running clock shows both levels
 * soon, a shorted or broken line only ever one. The clock and the CPU come from
 * the same PLL, so the reads are spaced unevenly to not always hit the same
 * phase. 600 ms spans several frames, should it stop between them. */
static bool pclk_alive(void) {
  int64_t end = esp_timer_get_time() + 600000;
  do {
    unsigned high = 0, low = 0;
    for (unsigned i = 0; i < 2000; i++) {
      if ((REG_READ(GPIO_IN_REG) >> BOARD_CAM_PIN_PCLK) & 1u) high++; else low++;
      for (unsigned k = i % 11u; k; k--) __asm__ volatile("nop");
      if (high > 50 && low > 50) return true;
    }
    vTaskDelay(1);
  } while (esp_timer_get_time() < end);
  return false;
}

/* loop: take the pixel clock from XCLK instead of the sensor. */
static int power_up_with(int xclk_hz, framesize_t size, bool loop) {
  camera_config_t c = make_config(xclk_hz, size, loop);
  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) return camera_fail("camera init failed (%s) - check the BTB connector", esp_err_to_name(e));
  sensor_t *s = esp_camera_sensor_get();
  if (!s) { esp_camera_deinit(); return camera_fail("no sensor"); }
  if (loop) {
    /* The fallback (see top of file).  0x3017 bit 4 is the PCLK pad output
     * enable.  PLL: VCO = 10 MHz * 16 = 160 MHz, SYSCLK 40 MHz,
     * PCLK = 160 / 2 / 8 = 10 MHz = XCLK, the driver's own JPEG ratio. */
    s->set_reg(s, 0x3017, 0x10, 0x00);
    s->set_pll(s, 0, 16, 1, 0, 0, 0, 1, 8);
    PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[BOARD_CAM_PIN_XCLK]);
    esp_rom_gpio_connect_in_signal(BOARD_CAM_PIN_XCLK, CAM_PCLK_IDX, false);
  } else if (!pclk_alive()) {
    s_no_pclk = true;
    esp_camera_deinit();
    return camera_fail("no pixel clock from the sensor");
  }
  s->set_hmirror(s, cfg_get("cam_mirror", NULL));
  s->set_vflip(s, cfg_get("cam_flip", NULL));
  if (cfg_get("cam_level", NULL)) s->set_ae_level(s, (int)cfg_get("cam_level", NULL));
  if (cfg_get("cam_night", NULL)) s->set_aec2(s, 1);   /* longer frames in the dark */
  g_pid = s->id.PID;
  g_info.sensor_id = (uint8_t)(s->id.PID & 0xFFu);
  g_info.name = s->id.PID == OV3660_PID ? "OV3660 (Cam3660)" : "camera";
  g_info.has_autofocus = false;
  g_info.rgb565_big_endian = cfg_get("preview_be", NULL) != 0;
  return 0;
}

static void power_down(void) {
  esp_camera_deinit();
  /* Hold PWDN high so the sensor stays in power-down between photos. */
  gpio_set_direction(BOARD_CAM_PIN_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(BOARD_CAM_PIN_PWDN, 1);
}

/* The buffers, and the sensor on at this size. 0 on success. */
static int power_up_any(framesize_t size) {
  if (!g_jpeg) g_jpeg = heap_caps_malloc(ESP_JPEG_CAP, MALLOC_CAP_SPIRAM);
  if (!g_dec)  g_dec  = heap_caps_malloc(DEC_W_MAX * DEC_H_MAX * 2u, MALLOC_CAP_SPIRAM);
  if (!g_jpeg || !g_dec) return camera_fail("out of PSRAM");
  int rc = s_no_pclk ? -1 : power_up_with(XCLK_NORMAL_HZ, size, false);
  if (rc != 0 && s_no_pclk) rc = power_up_with(XCLK_LOOP_HZ, size, true);
  g_ready = rc == 0;
  return rc;
}

#if CONFIG_BRIDGE_QEMU
/* Tests: no camera, but something that moves to look at. */
static uint8_t *fake_jpeg(unsigned w, unsigned h, size_t *len) {
  static unsigned t;
  uint8_t *rgb = heap_caps_malloc(w * h * 3u, MALLOC_CAP_SPIRAM), *out = NULL;
  if (!rgb) return NULL;
  t += 8;
  for (unsigned y = 0; y < h; y++)
    for (unsigned x = 0; x < w; x++) {
      uint8_t *p = rgb + (y * w + x) * 3u;
      const unsigned u = x * 320u / w, v = y * 240u / h;
      const bool bar = (u + 320u - t % 320u) % 320u < 40u;
      p[0] = (uint8_t)(u * 255u / 320u); p[1] = bar ? 255 : (uint8_t)(v); p[2] = bar ? 255 : 40;
    }
  if (!fmt2jpg(rgb, w * h * 3u, (uint16_t)w, (uint16_t)h, PIXFORMAT_RGB888, 60, &out, len)) out = NULL;
  free(rgb);
  return out;
}
#endif

/* The JPEG must end with its EOI marker (FF D9), allowing for padding. */
static bool jpeg_complete(const uint8_t *b, size_t n) {
  size_t stop = n > 64 ? n - 64 : 2;
  for (size_t i = n; i-- > stop;) {
    if (b[i - 1] == 0xFF && b[i] == 0xD9) return true;
  }
  return false;
}

/* ---- live view ---- */
static uint8_t *g_live;                   /* PSRAM: LIVE_CAP */
static bool     s_live;
static int64_t  s_live_ms;                /* when a frame was last asked for */

bool camera_live_on(void) { return s_live; }

void camera_live_stop(void) {
  if (!s_live) return;
  s_live = false;
#if !CONFIG_BRIDGE_QEMU
  power_down();
#endif
  logf_("camera: live view off");
}

void camera_live_tick(void) {
  if (s_live && esp_timer_get_time() / 1000 - s_live_ms > CLAUDE_LIVE_IDLE_MS) camera_live_stop();
}

int camera_live_frame(const uint8_t **jpeg, size_t *len, unsigned *w, unsigned *h) {
  if (!g_live) g_live = heap_caps_malloc(LIVE_CAP, MALLOC_CAP_SPIRAM);
  if (!g_live) return camera_fail("out of PSRAM");
#if CONFIG_BRIDGE_QEMU
  size_t n = 0;
  uint8_t *f = fake_jpeg(320, 240, &n);
  if (!f || n > LIVE_CAP) { free(f); return camera_fail("no test picture"); }
  memcpy(g_live, f, n);
  free(f);
  s_live = true;
  s_live_ms = esp_timer_get_time() / 1000;
  *jpeg = g_live; *len = n; *w = 320; *h = 240;
  return 0;
#else
  if (!s_live) {
    if (power_up_any(LIVE_SIZE) != 0) return -1;
    s_live = true;
    logf_("camera: live view on");
  }
  /* A damaged frame is skipped; a missing one took the driver 4 s to give up
   * on, so that ends it. */
  for (int i = 0; i < 5; i++) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) { camera_live_stop(); return camera_fail("no picture from the camera"); }
    const bool good = fb->format == PIXFORMAT_JPEG && fb->len > 4 && fb->len <= LIVE_CAP &&
                      fb->buf[0] == 0xFF && fb->buf[1] == 0xD8 && jpeg_complete(fb->buf, fb->len);
    if (good) {
      memcpy(g_live, fb->buf, fb->len);
      *jpeg = g_live; *len = fb->len; *w = fb->width; *h = fb->height;
    }
    esp_camera_fb_return(fb);
    if (good) { s_live_ms = esp_timer_get_time() / 1000; return 0; }
  }
  camera_live_stop();
  return camera_fail("damaged pictures from the camera");
#endif
}

int camera_init(void) {
  camera_live_stop();
  if (power_up_any(FRAMESIZE_UXGA) != 0) return -1;
  power_down();
  return 0;
}

int camera_selftest(void) {
  int rc = camera_init();
  if (rc == 0) logf_("camera: %s (PID 0x%04x), pixel clock from %s, PSRAM free %u KB",
                     g_info.name, (unsigned)g_pid, s_no_pclk ? "XCLK (fallback)" : "the sensor",
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024u));
  else         logf_("camera selftest FAILED: %s", g_err);
  return rc;
}

/* JPEG -> 1/8-scale (1/4 for the 800x600 fallback) RGB565 -> 160x120 preview
 * in wire format. */
static int make_preview(camera_photo *out) {
  const bool small = out->jpeg_w / 8u < CAM_PREVIEW_W;
  const unsigned dw = out->jpeg_w / (small ? 4u : 8u), dh = out->jpeg_h / (small ? 4u : 8u);
  if (dw > DEC_W_MAX || dh > DEC_H_MAX) return camera_fail("preview geometry");
  if (!jpg2rgb565_bounded(g_jpeg, g_jpeg_len, g_dec, DEC_W_MAX * DEC_H_MAX * 2u,
                          small ? JPG_SCALE_4X : JPG_SCALE_8X))
    return camera_fail("preview decode failed");
  const uint8_t fmt = CAM_PREVIEW_FORMAT;
  const size_t out_row = (size_t)CAM_PREVIEW_W * claude_cam_fmt_bpp(fmt);
  static uint8_t row[CAM_PREVIEW_W * 2u];
  for (unsigned y = 0; y < CAM_PREVIEW_H; y++) {
    const uint8_t *src = g_dec + (size_t)(y * dh / CAM_PREVIEW_H) * dw * 2u;
    for (unsigned x = 0; x < CAM_PREVIEW_W; x++) {
      const uint8_t *px = src + (size_t)(x * dw / CAM_PREVIEW_W) * 2u;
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

/* One capture at the given clock and size into g_jpeg, plus its preview. */
static int capture_once(int xclk_hz, framesize_t size, unsigned w, unsigned h,
                        bool loop, camera_photo *out) {
  g_jpeg_len = 0;
  if (power_up_with(xclk_hz, size, loop) != 0) { g_ready = !loop && s_no_pclk; return -1; }

  /* Give up on the first missing frame: each one is a 4 s driver timeout. */
  /* The first frames let the exposure and white balance settle. */
  const int settle = (int)cfg_get("cam_settle", NULL);
  for (int i = 0; i < settle; i++) {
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
  sensor_t *s = esp_camera_sensor_get();
  const int gain = s ? (s->get_reg(s, 0x350a, 0x03) << 8) | s->get_reg(s, 0x350b, 0xff) : 0;
  const int lines = s ? (s->get_reg(s, 0x3500, 0x0f) << 12) | (s->get_reg(s, 0x3501, 0xff) << 4) |
                        (s->get_reg(s, 0x3502, 0xf0) >> 4) : 0;
  power_down();

  out->jpeg_len = g_jpeg_len;
  logf_("camera: JPEG %u bytes, exposure %d lines, gain %d/16", (unsigned)g_jpeg_len, lines, gain);
  if (make_preview(out) != 0) { g_jpeg_len = 0; return -1; }
  return 0;
}

int camera_take_photo(bool want_autofocus, camera_photo *out) {
  (void)want_autofocus;                  /* fixed-focus module */
  memset(out, 0, sizeof(*out));
  out->focus = -2;
  g_jpeg_len = 0;                        /* a new capture always replaces the held image */
  camera_live_stop();
#if CONFIG_BRIDGE_QEMU
  size_t fl = 0;
  uint8_t *f = fake_jpeg(800, 600, &fl);
  if (!g_jpeg) g_jpeg = heap_caps_malloc(ESP_JPEG_CAP, MALLOC_CAP_SPIRAM);
  if (!g_dec)  g_dec  = heap_caps_malloc(DEC_W_MAX * DEC_H_MAX * 2u, MALLOC_CAP_SPIRAM);
  if (!f || !g_jpeg || !g_dec) { free(f); return camera_fail("no test picture"); }
  memcpy(g_jpeg, f, fl);
  free(f);
  out->jpeg_len = g_jpeg_len = fl;
  out->jpeg_w = 800; out->jpeg_h = 600;
  return make_preview(out);
#endif
  /* Not probed yet (skipped after an idle wake to save power). */
  if (!g_ready && camera_init() != 0) return -1;

  /* Corrupt or missing frames come and go with a marginal connection or a
   * sagging supply, so retry: same settings after a full power cycle, then a
   * slower clock, then without the sensor's pixel clock (see the top), and
   * last 800x600 (a smaller JPEG: fewer bytes to get wrong). Each attempt
   * logs, which also keeps the calculator waiting. */
  const bool full = cfg_get("cam_full", NULL) != 0;
  const framesize_t big = full ? FRAMESIZE_QXGA : FRAMESIZE_UXGA;
  const unsigned bw = full ? 2048 : 1600, bh = full ? 1536 : 1200;
  const struct { int xclk; framesize_t size; unsigned w, h; bool loop; } k_tries[] = {
    { XCLK_NORMAL_HZ,    big,            bw,   bh,   false },
    { XCLK_NORMAL_HZ,    big,            bw,   bh,   false },
    { XCLK_SLOW_HZ,      FRAMESIZE_UXGA, 1600, 1200, false },
    { XCLK_LOOP_HZ,      big,            bw,   bh,   true },
    { XCLK_LOOP_SLOW_HZ, FRAMESIZE_UXGA, 1600, 1200, true },
    { XCLK_LOOP_SLOW_HZ, FRAMESIZE_SVGA, 800,  600,  true },
  };
  if (s_no_pclk && ++s_loop_photos >= PCLK_RECHECK) { s_no_pclk = false; s_loop_photos = 0; }
  char first[96] = "";
  unsigned tried = 0;
  for (unsigned t = 0; t < sizeof(k_tries) / sizeof(k_tries[0]); t++) {
    if (s_no_pclk && !k_tries[t].loop) continue;
    if (tried == 0) logf_("camera: capturing %ux%u", k_tries[t].w, k_tries[t].h);
    else logf_("camera: %s; retry %u (%ux%u, %u MHz%s)", g_err, tried, k_tries[t].w,
               k_tries[t].h, (unsigned)(k_tries[t].xclk / 1000000), k_tries[t].loop ? ", XCLK" : "");
    memset(out, 0, sizeof(*out));
    out->focus = -2;
    if (capture_once(k_tries[t].xclk, k_tries[t].size, k_tries[t].w, k_tries[t].h,
                     k_tries[t].loop, out) == 0) {
      if (tried > 0) logf_("camera: OK on retry %u", tried);
      return 0;
    }
    if (tried++ == 0) snprintf(first, sizeof(first), "%s", g_err);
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
