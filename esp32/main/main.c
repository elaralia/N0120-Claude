/* main.c — ESP32-S3 (M5Stack Stamp-S3Bat) firmware for the Claude bridge.
 *
 * Same job as the Pico 2 W firmware, on one board with battery power
 * management, Wi-Fi and a camera, plus a USB debug-probe mode:
 *
 *   boot:   M5PM1 (charging on) -> calculator UART -> SWD bring-up of the
 *           calculator's USART -> saved API key + Wi-Fi -> camera probe -> USB
 *   bridge: the shared dispatcher (../../pico/src/bridge.c) serves the
 *           unmodified calculator app: Wi-Fi setup, API key, questions with
 *           streamed replies, photos with preview.
 *   probe:  a computer enumerating the USB-C port turns the board into a
 *           CMSIS-DAP probe + UART bridge for the calculator (probe_usb.c);
 *           unplugging returns to bridge mode.
 *   sleep:  with the WAKE pad wired to a calculator "on" signal, the board
 *           powers itself off while the calculator is off and wakes with it.
 */
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "bridge_config.h"
#if CONFIG_BRIDGE_SWD_DIAG
#include "driver/gpio.h"
#include "tinyusb_cdc_acm.h"
#endif

#include "../../pico/src/bridge.h"
#include "../../pico/src/link.h"
#include "../../pico/src/swd_bringup.h"
#include "../../pico/src/wifi.h"
#include "../../pico/src/camera.h"

#include "api_client.h"
#include "link_uart.h"
#include "pm1.h"
#include "probe_usb.h"
#include "store.h"

static const char *TAG = "main";

#if CONFIG_BRIDGE_SWD_DIAG
/* Diagnostic build: report the SWD line state and the bridge's own swd.c
 * bring-up over the USB-CDC serial port, in a loop, so a reading is caught
 * whenever the calculator is awake. Not built in a normal firmware. */
static void cdc_log(const char *line) {
  char buf[200];
  int n = snprintf(buf, sizeof(buf), "%s\r\n", line);
  if (n > 0) {
    tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)buf, (size_t)n);
    tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(100));
  }
}

/* Read the two SWD lines with the ESP pulls off/up/down. A connected, powered
 * STM32 holds SWDIO high (pull-up) and SWCLK low (pull-down) with pulls off. */
static void pin_char(void) {
  static const char *names[3] = { "float  ", "pull-up", "pull-dn" };
  const gpio_pull_mode_t pulls[3] = { GPIO_FLOATING, GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY };
  for (int i = 0; i < 3; i++) {
    gpio_set_direction(BOARD_SWCLK_PIN, GPIO_MODE_INPUT);
    gpio_set_direction(BOARD_SWDIO_PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BOARD_SWCLK_PIN, pulls[i]);
    gpio_set_pull_mode(BOARD_SWDIO_PIN, pulls[i]);
    vTaskDelay(pdMS_TO_TICKS(5));
    char l[96];
    snprintf(l, sizeof(l), "  pins %s : SWCLK(G5)=%d  SWDIO(G6)=%d",
             names[i], gpio_get_level(BOARD_SWCLK_PIN), gpio_get_level(BOARD_SWDIO_PIN));
    cdc_log(l);
  }
}

static void swd_diag_main(void) {
  link_init();                              /* UART, for baud calibration if we get that far */
  swd_bringup_set_log(cdc_log);             /* bring-up steps -> USB serial */
  swd_bringup_set_rx_check(link_rx_check);
  probe_usb_start();                        /* USB up: the CDC we print to */
  vTaskDelay(pdMS_TO_TICKS(2000));          /* let the host open the port */

  for (;;) {
    cdc_log("");
    cdc_log("=== N0120 SWD diag (keep the calculator awake) ===");
    pin_char();
    cdc_log("  expect when connected+awake: float -> SWCLK=0 SWDIO=1");
    uint32_t id = 0;
    int r = swd_bringup_run(&id);           /* logs each step via cdc_log */
    char l[96];
    snprintf(l, sizeof(l), "bring-up: %s  (step/DPIDR 0x%08lx)",
             r == BRINGUP_DONE ? "DONE" : "FAILED", (unsigned long)id);
    cdc_log(l);
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}
#endif /* CONFIG_BRIDGE_SWD_DIAG */

#if CONFIG_BRIDGE_CALC_SENSE
/* Follow the calculator's power state on the WAKE pad (M5PM1 G4). */
static void power_tick(void) {
  static int64_t next_check, off_since;
  static bool armed;                    /* seen the calculator "on" since boot */
  int64_t now = esp_timer_get_time() / 1000;
  if (now < next_check || !pm1_present()) return;
  next_check = now + 500;

  bool level;
  if (!pm1_read_wake_pin(&level)) return;
  const bool calc_on = BRIDGE_CALC_SENSE_ACTIVE_HIGH ? level : !level;
  if (calc_on) { armed = true; off_since = 0; return; }
  if (!armed) return;                   /* unwired pad: never sleep */
  if (off_since == 0) { off_since = now; return; }
  if (now - off_since < (int64_t)CONFIG_BRIDGE_SLEEP_DELAY_S * 1000) return;

  /* Never cut power while USB is in: it may be charging the battery. */
  if (pm1_on_external_power() || probe_usb_host_attached()) return;

  bridge_log("calculator off: powering down until it turns on");
  vTaskDelay(pdMS_TO_TICKS(50));
  pm1_sleep_until_wake(BRIDGE_CALC_SENSE_ACTIVE_HIGH);
  ESP_LOGE(TAG, "M5PM1 shutdown did not take effect");
  off_since = 0;
}
#else
static void power_tick(void) {}
#endif

void app_main(void) {
  esp_log_level_set("HTTP_CLIENT", ESP_LOG_ERROR);   /* quiet the 1 s read timeouts */
  printf("\n" BRIDGE_LOG_PREFIX " Claude bridge (Stamp-S3Bat) starting\n");

#if CONFIG_BRIDGE_SWD_DIAG
  swd_diag_main();   /* never returns: SWD diagnostics over USB-CDC */
#endif

  store_init();

  /* One I2C bus for the M5PM1 and the camera's SCCB (cam_esp.c reuses it). */
  i2c_master_bus_handle_t bus = NULL;
  i2c_master_bus_config_t bc = {
    .i2c_port = BOARD_I2C_PORT,
    .sda_io_num = BOARD_I2C_SDA_PIN,
    .scl_io_num = BOARD_I2C_SCL_PIN,
    .clk_source = I2C_CLK_SRC_DEFAULT,
    .glitch_ignore_cnt = 7,
    .flags.enable_internal_pullup = true,
  };
  if (i2c_new_master_bus(&bc, &bus) == ESP_OK) pm1_init(bus);
  else ESP_LOGE(TAG, "I2C bus init failed");

  /* Calculator link first, so bring-up progress also reaches the calculator. */
  link_init();

  swd_bringup_set_log(bridge_log);
  swd_bringup_set_rx_check(link_rx_check);   /* calibrate the baud on the wire */
  uint32_t idcode = 0;
  int bg = swd_bringup_run(&idcode);
  char msg[64];
  if (bg == BRINGUP_DONE) snprintf(msg, sizeof(msg), "SWD bring-up OK (DPIDR=0x%08lx)", (unsigned long)idcode);
  else                    snprintf(msg, sizeof(msg), "SWD bring-up FAILED at step %d; continuing", -bg);
  bridge_log(msg);

  claude_api_load_saved_key();
  bridge_log(wifi_init() == 0 ? "Wi-Fi radio ready" : "Wi-Fi init failed");

  camera_set_log(bridge_log);
  camera_selftest();

  /* USB last: from here on the SWD pins may be claimed by a CMSIS-DAP host. */
  probe_usb_start();

  bridge_log("ready; waiting for calculator");

  for (;;) {
    if (probe_usb_host_attached()) probe_usb_run();   /* does not return */
    link_poll(bridge_dispatch, NULL);
    power_tick();
    vTaskDelay(1);
  }
}
