/* camera.c — High-level photo capture for the vision feature. See camera.h.
 *
 * Capture policy:
 *   - JPEG for Claude: 1280x1024 when the sensor offers it (~1.3 MP: the API
 *     downsizes anything above ~1.15 MP / 1568 px long edge, so more pixels
 *     would only cost upload time). Legacy Mega firmware lacks that mode and
 *     gets 1600x1200. If a JPEG does not fit CAM_JPEG_CAP, retry at the next
 *     smaller supported resolution.
 *   - Preview: a second, separate RGB565 capture (no JPEG decoder on the Pico),
 *     QQVGA directly, or QVGA subsampled x2 on sensors without QQVGA. Taken
 *     right after the JPEG, so framing matches closely but not pixel-for-pixel.
 */
#include "camera.h"
#include "cam_preview.h"
#include "claude_link.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const camera_backend *g_be = &camera_backend_arducam_mega;
static camera_info   g_info;
static bool          g_ready = false;
static camera_log_fn g_log = NULL;
static char          g_err[96] = "camera not initialised";

static uint8_t  g_jpeg[CAM_JPEG_CAP];
static size_t   g_jpeg_len = 0;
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

void cam_res_size(cam_res r, uint16_t *w, uint16_t *h) {
  static const uint16_t sz[CAM_RES_COUNT][2] = {
    {160, 120}, {320, 240}, {640, 480}, {800, 600},
    {1024, 768}, {1280, 720}, {1280, 1024}, {1600, 1200},
  };
  *w = sz[r][0];
  *h = sz[r][1];
}

static uint32_t res_pixels(cam_res r) {
  uint16_t w, h;
  cam_res_size(r, &w, &h);
  return (uint32_t)w * h;
}

int camera_init(void) {
  g_ready = false;
  memset(&g_info, 0, sizeof(g_info));
  if (g_be->init(&g_info) != 0) {
    logf_("camera: %s", g_err);
    return -1;
  }
  g_ready = true;
  logf_("camera: %s (id 0x%02x)%s", g_info.name, g_info.sensor_id,
        g_info.has_autofocus ? ", autofocus" : ", fixed focus");
  return 0;
}

int camera_selftest(void) {
  int rc = camera_init();
  if (rc == 0) logf_("camera selftest OK: %s", g_info.name);
  else         logf_("camera selftest FAILED: %s", g_err);
  return rc;
}

const uint8_t *camera_held_jpeg(size_t *len) {
  if (len) *len = g_jpeg_len;
  return g_jpeg_len ? g_jpeg : NULL;
}

void camera_discard(void) { g_jpeg_len = 0; }

/* Capture a JPEG at `res` into g_jpeg. Returns 0, -1 on error, 1 if too big. */
static int capture_jpeg_at(cam_res res) {
  uint32_t flen = 0;
  if (g_be->capture(res, CAM_PIX_JPEG, &flen) != 0) return -1;
  if (flen == 0) return camera_fail("JPEG capture returned 0 bytes");
  if (flen > CAM_JPEG_CAP) return 1;

  for (uint32_t off = 0; off < flen; off += 4096u) {
    uint32_t k = flen - off < 4096u ? flen - off : 4096u;
    if (g_be->read(g_jpeg + off, k) != 0) return -1;
  }
  if (flen < 4 || g_jpeg[0] != 0xFF || g_jpeg[1] != 0xD8)
    return camera_fail("not a JPEG (starts %02x %02x)", g_jpeg[0], g_jpeg[1]);

  /* The FIFO length can include padding after the image: trim to EOI. */
  size_t len = flen;
  for (size_t i = flen - 1; i >= 2; i--) {
    if (g_jpeg[i - 1] == 0xFF && g_jpeg[i] == 0xD9) { len = i + 1; break; }
  }
  g_jpeg_len = len;
  return 0;
}

static int capture_jpeg(camera_photo *out) {
  /* Preference order; on overflow only strictly smaller modes are tried. */
  static const cam_res pref[] = {
    CAM_RES_SXGA, CAM_RES_UXGA, CAM_RES_XGA, CAM_RES_HD, CAM_RES_SVGA, CAM_RES_VGA,
  };
  uint32_t ceiling = UINT32_MAX;
  for (size_t i = 0; i < sizeof(pref) / sizeof(pref[0]); i++) {
    cam_res r = pref[i];
    if (!g_be->supports(r, CAM_PIX_JPEG) || res_pixels(r) >= ceiling) continue;
    cam_res_size(r, &out->jpeg_w, &out->jpeg_h);
    logf_("camera: JPEG %ux%u", out->jpeg_w, out->jpeg_h);
    int rc = capture_jpeg_at(r);
    if (rc == 0) {
      out->jpeg_len = g_jpeg_len;
      return 0;
    }
    if (rc < 0) return -1;
    logf_("camera: JPEG over %u KB, trying smaller", (unsigned)(CAM_JPEG_CAP / 1024u));
    ceiling = res_pixels(r);
  }
  return camera_fail("JPEG too large at every resolution");
}

static int capture_preview(camera_photo *out) {
  cam_res res;
  uint8_t step;
  if (g_be->supports(CAM_RES_QQVGA, CAM_PIX_RGB565))     { res = CAM_RES_QQVGA; step = 1; }
  else if (g_be->supports(CAM_RES_QVGA, CAM_PIX_RGB565)) { res = CAM_RES_QVGA;  step = 2; }
  else return camera_fail("no RGB565 preview mode");

  uint16_t sw, sh;
  cam_res_size(res, &sw, &sh);
  uint32_t flen = 0;
  if (g_be->capture(res, CAM_PIX_RGB565, &flen) != 0) return -1;
  if (flen < (uint32_t)sw * sh * 2u)
    return camera_fail("preview short: %lu of %lu bytes", (unsigned long)flen,
                       (unsigned long)((uint32_t)sw * sh * 2u));

  const uint8_t fmt = CAM_PREVIEW_FORMAT;
  const size_t out_row = (size_t)CAM_PREVIEW_W * claude_cam_fmt_bpp(fmt);
  static uint8_t row[320u * 2u];
  for (uint16_t y = 0; y < sh; y++) {
    if (g_be->read(row, (size_t)sw * 2u) != 0) return -1;
    if (y % step) continue;
    uint16_t oy = (uint16_t)(y / step);
    if (oy >= CAM_PREVIEW_H) break;
    cam_preview_convert_row(row, sw, step, g_info.rgb565_big_endian, fmt,
                            g_preview + (size_t)oy * out_row);
  }
  out->preview = g_preview;
  out->preview_format = fmt;
  out->preview_bytes = (uint32_t)(out_row * CAM_PREVIEW_H);
  return 0;
}

int camera_take_photo(bool want_autofocus, camera_photo *out) {
  memset(out, 0, sizeof(*out));
  out->focus = -2;
  g_jpeg_len = 0;   /* a new capture always replaces the held image */

  if (!g_ready && camera_init() != 0) return -1;

  if (want_autofocus && g_info.has_autofocus) {
    logf_("camera: autofocus...");
    out->focus = g_be->autofocus(2500);
    if (out->focus < 0) return -1;
    if (out->focus == 1) logf_("camera: focus not confirmed, capturing anyway");
  }

  /* On any failure drop the image and force a re-probe next time, so a loose
   * connector re-seated between attempts is picked up. */
  if (capture_jpeg(out) != 0)    { g_jpeg_len = 0; g_ready = false; return -1; }
  logf_("camera: JPEG %u bytes", (unsigned)g_jpeg_len);
  if (capture_preview(out) != 0) { g_jpeg_len = 0; g_ready = false; return -1; }
  return 0;
}
