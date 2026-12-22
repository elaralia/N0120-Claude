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
 *   update: a new firmware can be installed over Wi-Fi from the calculator
 *           (ota.c); it runs on trial until the calculator has talked to it.
 *   idle:   after a while with no frame from the calculator, deep sleep
 *           (Wi-Fi, camera and LED off) until the calculator talks again: the
 *           start bit of its next frame wakes the chip (no extra wiring).
 *   sleep:  with the WAKE pad wired to a calculator "on" signal, the board
 *           powers itself off while the calculator is off and wakes with it.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_core_dump.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "bridge_config.h"

#include "../../pico/src/bridge.h"
#include "../../pico/src/link.h"
#include "../../pico/src/swd_bringup.h"
#include "../../pico/src/wifi.h"
#include "../../pico/src/camera.h"
#include "../../pico/src/gallery.h"

#include "api_client.h"
#include "ext.h"
#include "bridge_build.h"
#include "link_uart.h"
#include "pm1.h"
#include "probe_usb.h"
#include "status_led.h"
#include "store.h"

static const char *TAG = "main";

#if CONFIG_BRIDGE_QEMU
#define BRIDGE_IN_QEMU 1           /* tests: no board hardware to bring up */
#else
#define BRIDGE_IN_QEMU 0
#endif

/* ---- forward ESP_LOG lines to the calculator's Bridge log ----
 * Errors and warnings from any component, plus camera-driver info lines; at
 * most 10 lines a second so a per-frame driver error cannot flood the link. */
static vprintf_like_t s_prev_vprintf;
static volatile bool s_in_hook;

static int log_forward(const char *fmt, va_list ap) {
  va_list ap2;
  va_copy(ap2, ap);
  int r = s_prev_vprintf(fmt, ap);
  if (!s_in_hook && !xPortInIsrContext()) {
    s_in_hook = true;
    char raw[128], line[112];
    vsnprintf(raw, sizeof(raw), fmt, ap2);
    size_t n = 0;
    for (const char *c = raw; *c && n < sizeof(line) - 1; c++) {
      if (*c == '\033') { while (*c && *c != 'm') c++; if (!*c) break; continue; }
      if (*c == '\n' || *c == '\r') continue;
      line[n++] = *c;
    }
    line[n] = 0;
    bool cam = strstr(line, "cam") || strstr(line, "sccb") || strstr(line, "ov3660");
    bool fwd = (line[0] == 'E' || line[0] == 'W') || (line[0] == 'I' && cam);
    static int64_t window;
    static int count;
    int64_t now = esp_timer_get_time() / 1000;
    if (now - window >= 1000) { window = now; count = 0; }
    if (fwd && n && count < 10) { count++; link_log_nonblocking(line); }
    s_in_hook = false;
  }
  va_end(ap2);
  return r;
}

/* ---- idle deep sleep ----
 * Awake, the bridge draws tens of mA (CPU + Wi-Fi associated), which empties
 * the calculator's battery in about a day. Deep sleep is around 1 mA (the
 * WS2812 and the camera regulator stay powered). The link pin that the
 * calculator drives (RX, or the shared pin in single-wire mode) is the wake
 * source: it idles high, so the calculator's next frame wakes the chip. (A
 * lone start bit at 115200 baud is under 9 us, but every short frame carries
 * a 0x00 length byte: 78 us low, plenty for the RTC to see.) That frame is lost while the chip boots, and the app
 * retries. If the line is low when we go to sleep (calculator off and pulling
 * it down), wake on it going high instead, i.e. when the calculator's USART
 * comes back. */
#if CONFIG_BRIDGE_SINGLE_WIRE
#define WAKE_PIN BOARD_CALC_UART_TX_PIN
#else
#define WAKE_PIN BOARD_CALC_UART_RX_PIN
#endif

static int64_t s_last_rx_ms;
/* When this run began: the chip's clock may carry over a warm restart. */
static int64_t s_start_ms;
static int64_t run_ms(void) { return esp_timer_get_time() / 1000 - s_start_ms; }
/* Survives deep sleep: the gallery copy of the photo held for the next Claude
 * request, so it can be held again after waking. */
static RTC_DATA_ATTR uint32_t s_sleep_held_photo;
/* Survive deep sleep too: wake statistics for the log, and how many wakes in
 * a row brought no frame from the calculator (noise on the link line). */
static RTC_DATA_ATTR uint32_t s_wakes, s_spurious_total, s_spurious_run;

/* After this many wakes in a row with no frame, the line is taken to be
 * noisy (calculator off and the pin floating) and the next sleep ignores it
 * for a while, waking on a timer instead, so noise can't keep the chip
 * awake. The calculator app keeps retrying, so a real wake is only delayed
 * by up to the blind time when the line was noisy. */
#define SPURIOUS_RUN_LIMIT   3
#define BLIND_SLEEP_S        30
/* How long a wake waits for a valid frame before going back to sleep. */
#define WAKE_LISTEN_MS       2500

/* Set by CLT_SLEEP_SOON when an app closes: sleep then, not a minute later. */
static int64_t s_sleep_at_ms;

void bridge_sleep_soon(uint16_t seconds) {
  if (seconds > 600) seconds = 600;
  s_sleep_at_ms = esp_timer_get_time() / 1000 + seconds * 1000LL;
}

static void dispatch_and_stamp(uint8_t type, const uint8_t *payload, uint16_t len,
                               void *user) {
  s_last_rx_ms = esp_timer_get_time() / 1000;
  s_sleep_at_ms = 0;                             /* the app is back */
  ota_confirm();                                 /* an update that can hear us stays */
  bridge_dispatch(type, payload, len, user);
  s_last_rx_ms = esp_timer_get_time() / 1000;   /* a long reply counts as busy */
}

static bool woke_from_idle_sleep(void) {
  esp_sleep_wakeup_cause_t c = esp_sleep_get_wakeup_cause();
  return c == ESP_SLEEP_WAKEUP_EXT0 || c == ESP_SLEEP_WAKEUP_TIMER;
}

/* Undo the pad setup from idle_sleep(); a no-op after a cold boot. */
static void release_sleep_pads(void) {
  if (rtc_gpio_is_valid_gpio(WAKE_PIN)) rtc_gpio_deinit(WAKE_PIN);
  gpio_hold_dis(BOARD_CAM_PIN_PWDN);
  gpio_hold_dis(BOARD_LED_PIN);
#if !CONFIG_BRIDGE_SINGLE_WIRE
  gpio_hold_dis(BOARD_CALC_UART_TX_PIN);
#endif
  gpio_deep_sleep_hold_dis();
}

#if CONFIG_BRIDGE_IDLE_SLEEP
/* `quiet`: straight back to sleep after a wake that brought no frame; Wi-Fi
 * and the camera were never started and the held photo is still recorded. */
static void deep_sleep(bool quiet) {
  if (!quiet) {
    bridge_log("idle: deep sleep until the calculator talks again");
    vTaskDelay(pdMS_TO_TICKS(50));        /* let the log frame go out */
    s_sleep_held_photo = bridge_held_photo_id();
    status_led_off();
    esp_wifi_stop();
    camera_discard();
  }

  /* Hold the outputs where they are: camera powered down, LED data low (a
   * floating WS2812 input can light it), and in two-wire mode our TX idle
   * high so the calculator's RX does not see noise. */
  gpio_set_direction(BOARD_CAM_PIN_PWDN, GPIO_MODE_OUTPUT);
  gpio_set_level(BOARD_CAM_PIN_PWDN, 1);
  gpio_hold_en(BOARD_CAM_PIN_PWDN);
  gpio_reset_pin(BOARD_LED_PIN);
  gpio_set_direction(BOARD_LED_PIN, GPIO_MODE_OUTPUT);
  gpio_set_level(BOARD_LED_PIN, 0);
  gpio_hold_en(BOARD_LED_PIN);
#if !CONFIG_BRIDGE_SINGLE_WIRE
  gpio_set_direction(BOARD_CALC_UART_TX_PIN, GPIO_MODE_OUTPUT);
  gpio_set_level(BOARD_CALC_UART_TX_PIN, 1);
  gpio_hold_en(BOARD_CALC_UART_TX_PIN);
#endif
  gpio_deep_sleep_hold_en();

  if (s_spurious_run >= SPURIOUS_RUN_LIMIT) {
    /* Noisy line: ignore it for a while. */
    s_spurious_run = 0;
    esp_sleep_enable_timer_wakeup((uint64_t)BLIND_SLEEP_S * 1000000u);
    esp_deep_sleep_start();               /* does not return */
  }
  const int level_now = gpio_get_level(WAKE_PIN);
  rtc_gpio_init(WAKE_PIN);
  rtc_gpio_set_direction(WAKE_PIN, RTC_GPIO_MODE_INPUT_ONLY);
  if (level_now) {                        /* idle-high line: wake on a start bit */
    rtc_gpio_pulldown_dis(WAKE_PIN);
    rtc_gpio_pullup_en(WAKE_PIN);
    esp_sleep_enable_ext0_wakeup(WAKE_PIN, 0);
  } else {
    /* Held low, or floating with the calculator off: pull it down so noise
     * can't wake us, and wake when the calculator drives it high again. */
    rtc_gpio_pullup_dis(WAKE_PIN);
    rtc_gpio_pulldown_en(WAKE_PIN);
    esp_sleep_enable_ext0_wakeup(WAKE_PIN, 1);
  }
  esp_deep_sleep_start();                 /* does not return */
}

static void idle_sleep(void) { deep_sleep(false); }

/* After an idle wake: wait briefly for a valid frame (the calculator app
 * pings until the bridge answers). The frame itself is dropped; the app
 * sends another. False if nothing came: a spurious wake. */
static void note_frame(uint8_t type, const uint8_t *payload, uint16_t len,
                       void *user) {
  (void)type; (void)payload; (void)len;
  *(bool *)user = true;
}

static bool wake_has_traffic(void) {
  bool got = false;
  int64_t end = esp_timer_get_time() / 1000 + WAKE_LISTEN_MS;
  while (!got && esp_timer_get_time() / 1000 < end) {
    link_poll(note_frame, &got);
    vTaskDelay(1);
  }
  return got;
}

static void idle_tick(void) {
  int64_t now = esp_timer_get_time() / 1000;
  size_t held = 0;
  camera_held_jpeg(&held);
  int64_t limit_s = cfg_get(held ? "photo_idle_s" : "idle_s", NULL);
  bool app_closed = s_sleep_at_ms && now >= s_sleep_at_ms;
  if (!app_closed && now - s_last_rx_ms < limit_s * 1000) return;
  if (ota_on_trial()) return;                    /* trial_tick decides */
  /* No need to save power on USB, and a USB host may be using the probe. */
  if (pm1_on_external_power() || probe_usb_host_attached()) {
    s_last_rx_ms = now;
    s_sleep_at_ms = 0;
    return;
  }
  idle_sleep();
}
#else
static void idle_tick(void) {}
#endif

/* An update that has not heard from the calculator in this long is undone. */
#define TRIAL_MS ((BRIDGE_IN_QEMU ? 25 : 4 * 60) * 1000)
static void trial_tick(void) {
  if (ota_on_trial() && run_ms() > TRIAL_MS) ota_roll_back();
}

/* There is no reset button within reach: if the main loop (or a request,
 * which also polls the link) has been stuck for this long, start again. */
#define HANG_MS (5 * 60 * 1000)
static void hang_check(void *arg) {
  (void)arg;
  if (link_poll_age_ms() > HANG_MS && !probe_usb_host_attached()) esp_restart();
}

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

/* ---- crash loops ----
 * A confirmed firmware that keeps crashing at start could not be reached for
 * an update any more. So after 3 crashes in a row, each within a minute of
 * starting, leave out what the link and Wi-Fi can do without (camera, stored
 * photos); after 6, start the previous firmware. */
#define CRASH_MAGIC     0x43525348u
#define CRASH_SAFE      3
#define CRASH_PREVIOUS  6
#define CRASH_CLEAR_MS  60000
static RTC_NOINIT_ATTR uint32_t s_crash_magic, s_crashes;

static bool count_crash(esp_reset_reason_t why) {
  const bool crash = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT ||
                     why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
  if (s_crash_magic != CRASH_MAGIC || !crash) s_crashes = 0;
  s_crash_magic = CRASH_MAGIC;
  if (crash) s_crashes++;
  return s_crashes >= CRASH_SAFE;
}

/* Where the last crash was, for the log: look the addresses up with
 * xtensa-esp32s3-elf-addr2line and the matching .elf. */
static void report_crash(void) {
  static esp_core_dump_summary_t s;
  if (esp_core_dump_image_check() != ESP_OK) return;
  if (esp_core_dump_get_summary(&s) == ESP_OK) {
    char l[160];
    int n = snprintf(l, sizeof(l), "last crash: %.15s pc %08lx, from", s.exc_task,
                     (unsigned long)s.exc_pc);
    for (uint32_t i = 0; i < s.exc_bt_info.depth && i < 6; i++)
      n += snprintf(l + n, sizeof(l) - (size_t)n, " %08lx", (unsigned long)s.exc_bt_info.bt[i]);
    bridge_log(l);
  }
  esp_core_dump_image_erase();
}

static void *json_alloc(size_t n) {
  void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  return p ? p : heap_caps_malloc(n, MALLOC_CAP_DEFAULT);
}

void app_main(void) {
  s_start_ms = esp_timer_get_time() / 1000;
  esp_log_level_set("HTTP_CLIENT", ESP_LOG_ERROR);   /* quiet the 1 s read timeouts */
  printf("\n" BRIDGE_LOG_PREFIX " Claude bridge (Stamp-S3Bat) starting\n");

  /* cJSON builds many small nodes: keep them out of the scarce internal RAM. */
  cJSON_Hooks hooks = { json_alloc, heap_caps_free };
  cJSON_InitHooks(&hooks);
#if CONFIG_PM_ENABLE
  /* Full speed while anything runs, 80 MHz while waiting. */
  esp_pm_config_t pm = { .max_freq_mhz = 240, .min_freq_mhz = 80, .light_sleep_enable = false };
  esp_pm_configure(&pm);
#endif

  const bool from_idle = woke_from_idle_sleep();
  /* After our own restart (an update, a rollback, a hang) the calculator is
   * running and its USART already works: don't halt it for a bring-up. */
  const esp_reset_reason_t why = esp_reset_reason();
  const bool warm = why == ESP_RST_SW || why == ESP_RST_PANIC || why == ESP_RST_INT_WDT ||
                    why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
  const bool safe = count_crash(why);
  release_sleep_pads();
  status_led_init();
  STATUS_LED_BOOT();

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
#if CONFIG_BRIDGE_QEMU
  (void)bus; (void)bc;
  if (0) {}
#else
  if (i2c_new_master_bus(&bc, &bus) == ESP_OK) pm1_init(bus);
#endif
  else ESP_LOGE(TAG, "I2C bus init failed");

  /* Calculator link first, so bring-up progress also reaches the calculator. */
  link_init();
  s_prev_vprintf = esp_log_set_vprintf(log_forward);

  /* The SWD bring-up halts the calculator's core while it sets the USART up.
   * After an idle sleep the calculator is running (it is what woke us) and its
   * USART already works, so skip it. */
  if (from_idle) {
#if CONFIG_BRIDGE_IDLE_SLEEP
    s_wakes++;
    /* USB in: stay up whatever the line did (charging, or a probe host). */
    if (!wake_has_traffic() && !pm1_on_external_power()) {
      s_spurious_total++;
      s_spurious_run++;
      deep_sleep(true);                   /* does not return */
    }
    s_spurious_run = 0;
    char wl[80];
    snprintf(wl, sizeof(wl), "woke from idle sleep (%lu wakes, %lu without traffic), battery %u mV",
             (unsigned long)s_wakes, (unsigned long)s_spurious_total, pm1_vbat_mv());
    bridge_log(wl);
#endif
  } else if (warm) {
    char rl[64];
    snprintf(rl, sizeof(rl), "restarted (reason %d)%s", (int)why,
             safe ? "; keeps crashing: no camera or photos" : "");
    bridge_log(rl);
    if (s_crashes >= CRASH_PREVIOUS) {
      s_crashes = 0;
      if (ota_use_previous() == NULL) esp_restart();
    }
  } else if (!BRIDGE_IN_QEMU) {
    STATUS_LED_SWD();
    swd_bringup_set_log(bridge_log);
    swd_bringup_set_rx_check(link_rx_check);   /* calibrate the baud on the wire */
    uint32_t idcode = 0;
    int bg = swd_bringup_run(&idcode);
    char msg[64];
    if (bg == BRINGUP_DONE) {
      snprintf(msg, sizeof(msg), "SWD bring-up OK (DPIDR=0x%08lx)", (unsigned long)idcode);
      STATUS_LED_UART_OK();
    } else {
      snprintf(msg, sizeof(msg), "SWD bring-up FAILED at step %d; continuing", -bg);
      STATUS_LED_SWD_FAIL();
    }
    bridge_log(msg);
  }

  report_crash();
  claude_api_load_saved_key();
  bridge_log(wifi_init() == 0 ? "Wi-Fi radio ready" : "Wi-Fi init failed");

  camera_set_log(bridge_log);
  /* After an idle wake the camera is probed on the first photo instead:
   * powering the sensor up on every wake costs battery. */
  if (!from_idle && !warm && !BRIDGE_IN_QEMU) camera_selftest();

  if (safe) {
    camera_fail("camera off after repeated crashes; restart the Stamp");
  } else if (gallery_init() == 0) {
    char gl[48];
    snprintf(gl, sizeof(gl), "Photos: %u stored", gallery_count());
    bridge_log(gl);
  } else {
    bridge_log(gallery_error());
  }
  if (from_idle && !safe) bridge_restore_held_photo(s_sleep_held_photo);
  s_sleep_held_photo = 0;

  /* USB last: from here on the SWD pins may be claimed by a CMSIS-DAP host. */
  if (!BRIDGE_IN_QEMU) probe_usb_start();

  STATUS_LED_READY();
#if CONFIG_BRIDGE_SINGLE_WIRE
  bridge_log("ready (single-wire link on G7); waiting for calculator");
#else
  bridge_log("ready; waiting for calculator");
#endif
  char bl[64];
  snprintf(bl, sizeof(bl), "firmware build %lu%s", (unsigned long)BRIDGE_BUILD,
           ota_on_trial() ? ", on trial" : "");
  bridge_log(bl);
  esp_timer_handle_t hang;
  const esp_timer_create_args_t ha = { .callback = hang_check, .name = "hang" };
  if (esp_timer_create(&ha, &hang) == ESP_OK) esp_timer_start_periodic(hang, 30 * 1000000ULL);

  unsigned collisions_logged = 0;
  s_last_rx_ms = esp_timer_get_time() / 1000;

  for (;;) {
    camera_live_tick();
    if (probe_usb_host_attached()) probe_usb_run(dispatch_and_stamp);   /* does not return */
    link_poll(dispatch_and_stamp, NULL);
    if (link_collisions() != collisions_logged) {
      collisions_logged = link_collisions();
      char cl[48];
      snprintf(cl, sizeof(cl), "single-wire: %u collisions (retried)", collisions_logged);
      bridge_log(cl);
    }
    link_speed_tick();
    trial_tick();
    if (s_crashes && run_ms() > CRASH_CLEAR_MS) s_crashes = 0;
    power_tick();
    idle_tick();
    vTaskDelay(1);
  }
}
