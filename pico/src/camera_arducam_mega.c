/* camera_arducam_mega.c — ArduCAM Mega (3MP / 5MP) backend over SPI.
 *
 * The Mega has its own MCU: it takes register commands over SPI and returns
 * finished JPEG (or RGB565) frames from a FIFO over the same bus. No SCCB/I2C,
 * DVP or JPEG encoder is needed on the Pico.
 *
 * Source of truth for every constant below: the official library,
 * https://github.com/ArduCAM/Arducam_Mega  src/Arducam/ArducamCamera.{c,h}
 * (checked against the SDK dated 2025-02-28, V3.0.0). Each is tagged VERIFY:
 * none of this has run on hardware yet. If a register differs on your module,
 * fix it here; nothing else in the firmware knows the register map.
 *
 * Every status poll is bounded and fails with a message (-> CLE_CAMERA) rather
 * than hanging the bridge the way the library's unbounded while-loops would.
 */
#include "camera.h"
#include "board_config.h"

#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/gpio.h"

/* ---- SPI command framing (VERIFY: ArducamCamera.c cameraWriteReg/BusRead) ----
 * write: CS low, (addr | 0x80), value, CS high
 * read : CS low, (addr & 0x7F), dummy, value, CS high   (one dummy byte)
 * burst: CS low, 0x3C, [one dummy byte on the first burst after a capture],
 *        data..., CS high                                (cameraReadBuff) */
#define MEGA_WRITE_FLAG               0x80u
#define MEGA_ADDR_MASK                0x7Fu
#define MEGA_BURST_FIFO_READ          0x3Cu  /* VERIFY: BURST_FIFO_READ */

/* ---- registers (VERIFY: ArducamCamera.c #defines) ---- */
#define MEGA_REG_FIFO                 0x04u  /* ARDUCHIP_FIFO */
#define   MEGA_FIFO_CLEAR_ID_MASK     0x01u  /*   FIFO_CLEAR_ID_MASK (clear done flag) */
#define   MEGA_FIFO_START_MASK        0x02u  /*   FIFO_START_MASK    (start capture)   */
#define MEGA_REG_SENSOR_RESET         0x07u  /* CAM_REG_SENSOR_RESET */
#define   MEGA_SENSOR_RESET_ENABLE    0x40u  /*   CAM_SENSOR_RESET_ENABLE (1<<6) */
#define   MEGA_I2C_READ_MODE          0x01u  /*   CAM_I2C_READ_MODE (sensor reg read) */
#define MEGA_REG_DEBUG_DEVICE_ADDRESS 0x0Au  /* CAM_REG_DEBUG_DEVICE_ADDRESS */
#define   MEGA_SENSOR_I2C_ADDR        0x78u  /*   CameraInfo_*.deviceAddress */
#define MEGA_REG_DEBUG_REGISTER_HIGH  0x0Bu
#define MEGA_REG_DEBUG_REGISTER_LOW   0x0Cu
#define MEGA_REG_FORMAT               0x20u  /* CAM_REG_FORMAT */
#define   MEGA_FMT_JPEG               0x01u  /*   CAM_IMAGE_PIX_FMT_JPG */
#define   MEGA_FMT_RGB565             0x02u  /*   CAM_IMAGE_PIX_FMT_RGB565 */
#define MEGA_REG_CAPTURE_RESOLUTION   0x21u  /* CAM_REG_CAPTURE_RESOLUTION */
#define   MEGA_SET_CAPTURE_MODE       0x00u  /*   CAM_SET_CAPTURE_MODE (0<<7) */
#define MEGA_REG_AUTO_FOCUS_CONTROL   0x29u  /* CAM_REG_AUTO_FOCUS_CONTROL */
#define   MEGA_AF_TRIGGER             0x01u  /*   VERIFY: single-shot AF (library examples pass 1) */
#define MEGA_REG_SENSOR_ID            0x40u  /* CAM_REG_SENSOR_ID */
#define MEGA_REG_SENSOR_STATE         0x44u  /* CAM_REG_SENSOR_STATE (== ARDUCHIP_TRIG) */
#define   MEGA_STATE_MASK             0x03u
#define   MEGA_STATE_IDLE             0x02u  /*   CAM_REG_SENSOR_STATE_IDLE (1<<1) */
#define   MEGA_CAP_DONE_MASK          0x04u  /*   CAP_DONE_MASK */
#define MEGA_REG_FIFO_SIZE1           0x45u  /* FIFO_SIZE1..3: 24-bit length, LSB first */
#define MEGA_REG_FIFO_SIZE2           0x46u
#define MEGA_REG_FIFO_SIZE3           0x47u
#define MEGA_REG_SENSOR_DATA          0x48u  /* SENSOR_DATA: result of an I2C read */

/* OV5640 autofocus firmware status, read through the debug-register window
 * (VERIFY: cameraGetAutoFocusSta reads sensor reg 0x3029; 0x10 = focused per
 * the OV5640 AF firmware notes). */
#define OV5640_AF_STATUS_REG          0x3029u
#define OV5640_AF_FOCUSED             0x10u

/* ---- sensor ids (VERIFY: ArducamCamera.h SENSOR_*) ---- */
#define SENSOR_5MP_1  0x81u   /* legacy firmware */
#define SENSOR_3MP_1  0x82u   /* legacy */
#define SENSOR_5MP_2  0x83u   /* legacy */
#define SENSOR_3MP_2  0x84u   /* legacy */
#define SENSOR_5MP    0x85u
#define SENSOR_3MP    0x86u
#define SENSOR_2MP    0x87u
/* Library: "legacy" = id below SENSOR_5MP; those use a different resolution
 * code table and support fewer modes (no QQVGA, SVGA, XGA or 1280x1024). */
#define IS_LEGACY(id) ((id) < SENSOR_5MP)

/* The library marks autofocus only on the legacy 5MP info (ids 0x81/0x83).
 * Set to 1 to also attempt AF on id 0x85 if your 5MP AF module reports that
 * id (VERIFY on hardware; a failed attempt only costs the AF timeout). */
#ifndef CAM_AF_ON_NEW_5MP
#define CAM_AF_ON_NEW_5MP 0
#endif

/* Byte order of RGB565 out of the FIFO (VERIFY: OV sensors normally send the
 * high byte first). Flip if the preview shows false colours. */
#ifndef CAM_RGB565_BIG_ENDIAN
#define CAM_RGB565_BIG_ENDIAN 1
#endif

/* ---- timeouts ---- */
#define MEGA_IDLE_TIMEOUT_MS      500u
#define MEGA_RESET_TIMEOUT_MS     2000u
#define MEGA_CAPTURE_TIMEOUT_MS   4000u

static uint8_t g_id = 0;
static bool    g_first_burst = false;

/* ---- SPI primitives ---- */
static inline void cs_low(void)  { gpio_put(BOARD_CAM_CS_PIN, 0); }
static inline void cs_high(void) { gpio_put(BOARD_CAM_CS_PIN, 1); }

static void reg_write(uint8_t addr, uint8_t val) {
  uint8_t tx[2] = { (uint8_t)(addr | MEGA_WRITE_FLAG), val };
  cs_low();
  spi_write_blocking(BOARD_CAM_SPI, tx, 2);
  cs_high();
}

static uint8_t reg_read(uint8_t addr) {
  uint8_t tx[3] = { (uint8_t)(addr & MEGA_ADDR_MASK), 0x00, 0x00 };
  uint8_t rx[3] = { 0 };
  cs_low();
  spi_write_read_blocking(BOARD_CAM_SPI, tx, rx, 3);   /* addr, dummy, value */
  cs_high();
  return rx[2];
}

/* The Mega's MCU talks to the sensor over its own I2C; wait for that to settle
 * after every configuration write (library: cameraWaitI2cIdle, unbounded). */
static int wait_idle(uint32_t timeout_ms) {
  absolute_time_t dl = make_timeout_time_ms(timeout_ms);
  while ((reg_read(MEGA_REG_SENSOR_STATE) & MEGA_STATE_MASK) != MEGA_STATE_IDLE) {
    if (absolute_time_diff_us(get_absolute_time(), dl) < 0)
      return camera_fail("camera busy (state 0x%02x) - check SPI wiring",
                         reg_read(MEGA_REG_SENSOR_STATE));
    sleep_us(200);
  }
  return 0;
}

static int write_idle(uint8_t addr, uint8_t val) {
  reg_write(addr, val);
  return wait_idle(MEGA_IDLE_TIMEOUT_MS);
}

/* ---- resolution codes ---- */
static int res_code(cam_res r) {
  if (!IS_LEGACY(g_id)) {
    /* VERIFY: CAM_IMAGE_MODE enum */
    switch (r) {
      case CAM_RES_QQVGA: return 0x02;
      case CAM_RES_QVGA:  return 0x03;
      case CAM_RES_VGA:   return 0x05;
      case CAM_RES_SVGA:  return 0x06;
      case CAM_RES_XGA:   return 0x07;
      case CAM_RES_HD:    return 0x08;
      case CAM_RES_SXGA:  return 0x09;
      case CAM_RES_UXGA:  return 0x0a;
      default:            return -1;
    }
  }
  /* VERIFY: legacyMode() remap table */
  switch (r) {
    case CAM_RES_QVGA: return 0x01;
    case CAM_RES_VGA:  return 0x02;
    case CAM_RES_HD:   return 0x04;
    case CAM_RES_UXGA: return 0x06;
    default:           return -1;
  }
}

static bool mega_supports(cam_res res, cam_pix pix) {
  (void)pix;   /* VERIFY: RGB565 at QQVGA/QVGA is assumed (brief gotcha #2) */
  return res_code(res) >= 0;   /* every listed mode is <= UXGA, so 2MP is covered */
}

/* ---- backend ops ---- */
static int mega_init(camera_info *info) {
  static bool bus_up = false;
  if (!bus_up) {
    spi_init(BOARD_CAM_SPI, BOARD_CAM_SPI_BAUD);
    spi_set_format(BOARD_CAM_SPI, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    gpio_set_function(BOARD_CAM_MISO_PIN, GPIO_FUNC_SPI);
    gpio_set_function(BOARD_CAM_SCK_PIN,  GPIO_FUNC_SPI);
    gpio_set_function(BOARD_CAM_MOSI_PIN, GPIO_FUNC_SPI);
    gpio_init(BOARD_CAM_CS_PIN);
    gpio_set_dir(BOARD_CAM_CS_PIN, GPIO_OUT);
    cs_high();
    bus_up = true;
    sleep_ms(100);   /* let the Mega's MCU boot if it powered up with us */
  }

  /* Reset (VERIFY: cameraBegin). A missing camera reads 0x00 or 0xFF. */
  reg_write(MEGA_REG_SENSOR_RESET, MEGA_SENSOR_RESET_ENABLE);
  if (wait_idle(MEGA_RESET_TIMEOUT_MS) != 0)
    return camera_fail("no camera on SPI0 (no idle after reset)");

  g_id = reg_read(MEGA_REG_SENSOR_ID);
  if (wait_idle(MEGA_IDLE_TIMEOUT_MS) != 0) return -1;
  if (g_id < SENSOR_5MP_1 || g_id > SENSOR_2MP)
    return camera_fail("unknown sensor id 0x%02x (camera missing?)", g_id);

  if (write_idle(MEGA_REG_DEBUG_DEVICE_ADDRESS, MEGA_SENSOR_I2C_ADDR) != 0) return -1;

  const bool five = (g_id == SENSOR_5MP_1 || g_id == SENSOR_5MP_2 || g_id == SENSOR_5MP);
  info->sensor_id = g_id;
  info->name = g_id == SENSOR_2MP ? "ArduCAM Mega 2MP"
             : five               ? "ArduCAM Mega 5MP" : "ArduCAM Mega 3MP";
  info->has_autofocus = (g_id == SENSOR_5MP_1 || g_id == SENSOR_5MP_2) ||
                        (CAM_AF_ON_NEW_5MP && g_id == SENSOR_5MP);
  info->rgb565_big_endian = CAM_RGB565_BIG_ENDIAN;
  return 0;
}

static int read_sensor_reg(uint16_t reg, uint8_t *val) {
  if (write_idle(MEGA_REG_DEBUG_REGISTER_HIGH, (uint8_t)(reg >> 8)) != 0) return -1;
  if (write_idle(MEGA_REG_DEBUG_REGISTER_LOW,  (uint8_t)(reg & 0xFFu)) != 0) return -1;
  if (write_idle(MEGA_REG_SENSOR_RESET, MEGA_I2C_READ_MODE) != 0) return -1;
  sleep_ms(5);   /* library: "wait read finish" */
  *val = reg_read(MEGA_REG_SENSOR_DATA);
  return 0;
}

static int mega_autofocus(uint32_t timeout_ms) {
  if (write_idle(MEGA_REG_AUTO_FOCUS_CONTROL, MEGA_AF_TRIGGER) != 0) return -1;
  absolute_time_t dl = make_timeout_time_ms(timeout_ms);
  for (;;) {
    uint8_t st = 0;
    if (read_sensor_reg(OV5640_AF_STATUS_REG, &st) != 0) return -1;
    if (st == OV5640_AF_FOCUSED) return 0;
    if (absolute_time_diff_us(get_absolute_time(), dl) < 0) return 1;
    sleep_ms(50);
  }
}

static int mega_capture(cam_res res, cam_pix pix, uint32_t *fifo_len) {
  int code = res_code(res);
  if (code < 0) return camera_fail("resolution not supported by this sensor");

  /* Always (re)write format then resolution: on current firmware a format
   * change only takes effect with a resolution write (cameraTakePicture). */
  if (write_idle(MEGA_REG_FORMAT, pix == CAM_PIX_JPEG ? MEGA_FMT_JPEG : MEGA_FMT_RGB565) != 0) return -1;
  if (write_idle(MEGA_REG_CAPTURE_RESOLUTION, (uint8_t)(MEGA_SET_CAPTURE_MODE | (uint8_t)code)) != 0) return -1;

  /* cameraSetCapture: clear the done flag, start, poll CAP_DONE, read length. */
  reg_write(MEGA_REG_FIFO, MEGA_FIFO_CLEAR_ID_MASK);
  reg_write(MEGA_REG_FIFO, MEGA_FIFO_START_MASK);
  absolute_time_t dl = make_timeout_time_ms(MEGA_CAPTURE_TIMEOUT_MS);
  while ((reg_read(MEGA_REG_SENSOR_STATE) & MEGA_CAP_DONE_MASK) == 0) {
    if (absolute_time_diff_us(get_absolute_time(), dl) < 0)
      return camera_fail("capture timed out");
    sleep_ms(1);
  }
  uint32_t l1 = reg_read(MEGA_REG_FIFO_SIZE1);
  uint32_t l2 = reg_read(MEGA_REG_FIFO_SIZE2);
  uint32_t l3 = reg_read(MEGA_REG_FIFO_SIZE3);
  *fifo_len = ((l3 << 16) | (l2 << 8) | l1) & 0xFFFFFFu;
  g_first_burst = true;
  return 0;
}

static int mega_read(uint8_t *buf, size_t n) {
  const uint8_t cmd = MEGA_BURST_FIFO_READ;
  cs_low();
  spi_write_blocking(BOARD_CAM_SPI, &cmd, 1);
  if (g_first_burst) {   /* VERIFY: cameraReadBuff burstFirstFlag dummy byte */
    uint8_t dummy;
    spi_read_blocking(BOARD_CAM_SPI, 0x00, &dummy, 1);
    g_first_burst = false;
  }
  spi_read_blocking(BOARD_CAM_SPI, 0x00, buf, n);
  cs_high();
  return 0;
}

const camera_backend camera_backend_arducam_mega = {
  .name      = "arducam_mega",
  .init      = mega_init,
  .supports  = mega_supports,
  .autofocus = mega_autofocus,
  .capture   = mega_capture,
  .read      = mega_read,
};
