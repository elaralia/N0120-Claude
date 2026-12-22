/* camera.h — Camera abstraction for the vision feature (WITH_CAMERA builds).
 *
 * Two layers:
 *   - a small backend interface (camera_backend) that a sensor driver
 *     implements: probe, capture one frame into the sensor's FIFO, read it out,
 *     autofocus. The only backend today is the ArduCAM Mega over SPI
 *     (camera_arducam_mega.c); a bare OV2640 + PIO DVP driver would be a second.
 *   - the high-level API used by main.c: take a photo (JPEG held in RAM for the
 *     next API request + a small preview for the calculator), discard it.
 *
 * All calls are blocking and bounded by timeouts; failures return -1 and leave
 * a human-readable reason in camera_error(), which main.c forwards as CLE_CAMERA.
 */
#ifndef PICO_CAMERA_H
#define PICO_CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- capture resolutions (backend maps these to its own codes) ---- */
typedef enum {
  CAM_RES_QQVGA,   /*  160x120  */
  CAM_RES_QVGA,    /*  320x240  */
  CAM_RES_VGA,     /*  640x480  */
  CAM_RES_SVGA,    /*  800x600  */
  CAM_RES_XGA,     /* 1024x768  */
  CAM_RES_HD,      /* 1280x720  */
  CAM_RES_SXGA,    /* 1280x1024 */
  CAM_RES_UXGA,    /* 1600x1200 */
  CAM_RES_COUNT
} cam_res;

typedef enum { CAM_PIX_JPEG, CAM_PIX_RGB565 } cam_pix;

void cam_res_size(cam_res r, uint16_t *w, uint16_t *h);

typedef struct {
  const char *name;        /* e.g. "ArduCAM Mega 5MP" */
  uint8_t     sensor_id;   /* backend-specific id register value */
  bool        has_autofocus;
  bool        rgb565_big_endian;
} camera_info;

typedef struct {
  const char *name;
  /* Bring the bus up, reset and probe. 0 on success (fills *info), else -1. */
  int  (*init)(camera_info *info);
  bool (*supports)(cam_res res, cam_pix pix);
  /* Single-shot AF. 0 = focused, 1 = ran but not confirmed in time, -1 = error. */
  int  (*autofocus)(uint32_t timeout_ms);
  /* Capture one frame into the sensor FIFO; *fifo_len = bytes available. */
  int  (*capture)(cam_res res, cam_pix pix, uint32_t *fifo_len);
  /* Read the next n bytes of the captured frame (sequential). */
  int  (*read)(uint8_t *buf, size_t n);
} camera_backend;

extern const camera_backend camera_backend_arducam_mega;

/* Backends report failures through this: stores the message, returns -1. */
int camera_fail(const char *fmt, ...);

/* ---- high-level API ---- */

/* Hold buffer for the JPEG sent to Claude. RP2350 (Pico 2 W) only: this plus
 * the TLS/lwIP buffers does not fit an RP2040's 264 KB. */
#define CAM_JPEG_CAP      (224u * 1024u)

/* Preview sent to the calculator: 160x120, upscaled x2 there to 320x240. */
#define CAM_PREVIEW_W     160u
#define CAM_PREVIEW_H     120u
/* Wire format of the preview (ClaudeCamFormat). GRAY8 halves the UART time of
 * RGB565 (19.2 KB, ~1.7 s at 115200 vs ~3.3 s) and keeps 256 levels, which
 * reads better than RGB332 for printed text. The JPEG sent to Claude is always
 * full colour. Override with -DCAM_PREVIEW_FORMAT=0 (RGB565) or 1 (RGB332). */
#ifndef CAM_PREVIEW_FORMAT
#define CAM_PREVIEW_FORMAT 2   /* CLAUDE_CAM_FMT_GRAY8 */
#endif

typedef struct {
  const uint8_t *preview;      /* CAM_PREVIEW_W*CAM_PREVIEW_H*bpp bytes */
  uint8_t        preview_format;
  uint32_t       preview_bytes;
  size_t         jpeg_len;
  uint16_t       jpeg_w, jpeg_h;
  int            focus;        /* autofocus result, or -2 if not attempted */
} camera_photo;

typedef void (*camera_log_fn)(const char *line);
void camera_set_log(camera_log_fn fn);

/* Probe the sensor. Safe to call again after a failure (e.g. camera plugged
 * in late). 0 on success. */
int  camera_init(void);
bool camera_ready(void);
const camera_info *camera_get_info(void);

/* Re-probe and report the sensor ID; 0 if a supported sensor answers. */
int  camera_selftest(void);

/* Optional AF, then capture the JPEG into the hold buffer (replacing any held
 * image) and a preview frame. On failure nothing is held. */
int  camera_take_photo(bool want_autofocus, camera_photo *out);

/* Live view: the newest small frame, as a JPEG valid until the next call. The
 * first call switches the camera on, which takes about a second; it then stays
 * on until camera_live_stop() (also done by taking a photo). The held photo is
 * not touched. Only with WITH_LIVE. */
int  camera_live_frame(const uint8_t **jpeg, size_t *len, unsigned *w, unsigned *h);
bool camera_live_on(void);
void camera_live_stop(void);
void camera_live_tick(void);     /* call often: stops it when nobody asks any more */

/* The held JPEG, or NULL if none. */
const uint8_t *camera_held_jpeg(size_t *len);
void camera_discard(void);

/* Hold this JPEG (copied) as if it had just been taken, e.g. a saved photo
 * after the bridge woke from sleep. 0 on success. */
int  camera_hold_jpeg(const uint8_t *jpeg, size_t len);

const char *camera_error(void);

#endif /* PICO_CAMERA_H */
