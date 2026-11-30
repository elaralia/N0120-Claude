/* pm1.c — see pm1.h. Register values from M5Stack's M5PM1 library (MIT). */
#include "pm1.h"
#include "sdkconfig.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "pm1";

#define PM1_ADDR            0x6E   /* M5PM1_DEFAULT_ADDR */

#define REG_DEVICE_ID       0x00
#define REG_PWR_SRC         0x04   /* [2:0] 0=5VIN (USB/DC), 1=5VINOUT, 2=battery */
#define REG_WAKE_SRC        0x05   /* write 0 to clear; [5] external GPIO wake */
#define REG_PWR_CFG         0x06   /* [0] CHG_EN, [1] DCDC_EN, [2] LDO_EN, [3] BOOST_EN */
#define   PWR_CFG_CHG_EN    0x01   /*   auto-clears on some reset events -> set at boot */
#define REG_SYS_CMD         0x0C   /* [7:4] key 0xA, [1:0] 01 = shutdown */
#define   SYS_CMD_SHUTDOWN  0xA1
#define REG_GPIO_MODE       0x10   /* [4:0] 1 = output */
#define REG_GPIO_IN         0x12   /* [4:0] input levels */
#define REG_GPIO_PUPD1      0x15   /* [1:0] G4 pull: 00 none, 01 up, 10 down */
#define REG_GPIO_FUNC1      0x17   /* [1:0] G4 func: 00 GPIO, 01 IRQ, 10 WAKE */
#define REG_GPIO_WAKE_EN    0x18   /* [4:0] wake enable */
#define REG_GPIO_WAKE_CFG   0x19   /* [4:0] 0 = falling, 1 = rising */
#define REG_VBAT_L          0x22   /* mV, 12-bit: VBAT_H holds the top 4 bits */
#define REG_VBAT_H          0x23

#define G4                  (1u << 4)

static i2c_master_dev_handle_t g_dev;
static i2c_master_bus_handle_t g_bus;
static bool g_ok;

/* The PM1's I2C interface can doze; an address probe (any START on SDA) wakes
 * it. The library sends one before talking and retries once after a pause. */
static void wake_i2c(void) {
  i2c_master_probe(g_bus, PM1_ADDR, 10);
  vTaskDelay(pdMS_TO_TICKS(10));
}

static bool rd(uint8_t reg, uint8_t *val) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (i2c_master_transmit_receive(g_dev, &reg, 1, val, 1, 50) == ESP_OK) return true;
    wake_i2c();
  }
  return false;
}

static bool wr(uint8_t reg, uint8_t val) {
  uint8_t b[2] = { reg, val };
  for (int attempt = 0; attempt < 2; attempt++) {
    if (i2c_master_transmit(g_dev, b, 2, 50) == ESP_OK) return true;
    wake_i2c();
  }
  return false;
}

static bool rmw(uint8_t reg, uint8_t clear, uint8_t set) {
  uint8_t v;
  if (!rd(reg, &v)) return false;
  return wr(reg, (uint8_t)((v & ~clear) | set));
}

int pm1_init(i2c_master_bus_handle_t bus) {
  g_bus = bus;
  i2c_device_config_t dc = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = PM1_ADDR,
    .scl_speed_hz = 100000,
  };
  if (i2c_master_bus_add_device(bus, &dc, &g_dev) != ESP_OK) return -1;
  wake_i2c();

  uint8_t id;
  if (!rd(REG_DEVICE_ID, &id)) { ESP_LOGW(TAG, "M5PM1 not answering at 0x%02x", PM1_ADDR); return -1; }
  g_ok = true;

  /* Charging on (default 200 mA: PY_G3_CHG_PROG floating; this code never
   * drives G3 low, which would select 650 mA). */
  rmw(REG_PWR_CFG, 0, PWR_CFG_CHG_EN);

  /* WAKE pad as a plain input while running, pulled to the "calculator off"
   * level so an unwired pad reads as off (and auto-sleep never arms). */
  rmw(REG_GPIO_FUNC1, 0x03, 0x00);
  rmw(REG_GPIO_MODE, G4, 0);
#if CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH
  rmw(REG_GPIO_PUPD1, 0x03, 0x02);   /* pull-down */
#else
  rmw(REG_GPIO_PUPD1, 0x03, 0x01);   /* pull-up */
#endif

  uint8_t src = 0, wake = 0;
  rd(REG_PWR_SRC, &src);
  rd(REG_WAKE_SRC, &wake);
  wr(REG_WAKE_SRC, 0);
  ESP_LOGI(TAG, "M5PM1 id 0x%02x, power source %u, wake flags 0x%02x, vbat %u mV",
           id, src & 7u, wake, pm1_vbat_mv());
  return 0;
}

bool pm1_present(void) { return g_ok; }

bool pm1_on_external_power(void) {
  uint8_t src;
  if (!g_ok || !rd(REG_PWR_SRC, &src)) return false;
  return (src & 7u) != 2u;   /* anything but battery */
}

uint16_t pm1_vbat_mv(void) {
  uint8_t lo, hi;
  if (!g_ok || !rd(REG_VBAT_L, &lo) || !rd(REG_VBAT_H, &hi)) return 0;
  return (uint16_t)(((hi & 0x0Fu) << 8) | lo);
}

bool pm1_read_wake_pin(bool *level) {
  uint8_t in;
  if (!g_ok || !rd(REG_GPIO_IN, &in)) return false;
  *level = (in & G4) != 0;
  return true;
}

int pm1_sleep_until_wake(bool rising) {
  if (!g_ok) return -1;
  rmw(REG_GPIO_FUNC1, 0x03, 0x02);                        /* G4 = WAKE */
  rmw(REG_GPIO_WAKE_CFG, G4, rising ? G4 : 0);
  rmw(REG_GPIO_WAKE_EN, 0, G4);
  wr(REG_WAKE_SRC, 0);
  vTaskDelay(pdMS_TO_TICKS(120));                          /* as the library's sysCmd() */
  if (!wr(REG_SYS_CMD, SYS_CMD_SHUTDOWN)) return -1;
  vTaskDelay(pdMS_TO_TICKS(2000));                         /* power should be gone by now */
  return -1;
}
