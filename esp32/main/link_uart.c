/* link_uart.c — link.h over UART1 to the calculator.
 *
 * Two wiring options (menuconfig "Claude bridge" -> BRIDGE_SINGLE_WIRE):
 *   two wires (default): G7 TX -> calculator RX pad (PB7),
 *                        G8 RX <- calculator TX pad (PB6)
 *   single wire:         G7 <-> calculator RX pad (PB7) only, open-drain,
 *                        4.7 kOhm pull-up from G7 to 3V3. Needs the
 *                        single-wire bootloader, which puts USART1 in
 *                        half-duplex mode with TX/RX swapped onto PB7.
 *
 * Same contract as the Pico's link.c: link_send() returns once the frame has
 * left the wire (the shared preview pacing in bridge.c relies on that), and
 * link_poll() is non-blocking and may be re-entered from the cancel poll. */
#include "../../pico/src/link.h"
#include "claude_link_frame.h"
#include "link_uart.h"
#include "target_n0120.h"   /* TGT_BAUD */

#include <string.h>
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_BRIDGE_SINGLE_WIRE
#include "driver/gpio.h"
#include "esp_private/gpio.h"   /* gpio_od_enable */
#include "esp_random.h"
#include "esp_timer.h"
#endif

#define LINK_UART ((uart_port_t)BOARD_CALC_UART_NUM)

static ClaudeFrameDecoder g_dec;
static SemaphoreHandle_t  g_tx_lock;
static bool               g_paused;   /* probe mode owns the UART */

#if CONFIG_BRIDGE_SINGLE_WIRE
/* ---- single wire: listen before talk, check the echo, back off ----------
 *
 * Both ends drive the same open-drain line, and each one hears everything on
 * it, its own bytes included. A send therefore:
 *   1. waits until the line has been quiet for SW_IDLE_US, keeping any bytes
 *      the calculator sent meanwhile in s_stash for link_poll;
 *   2. sends the frame and reads back exactly as many bytes;
 *   3. if the echo differs, both ends talked at once: it sends a jam (two
 *      0x00 bytes, so the calculator sees the collision too), waits for
 *      quiet, discards what it heard, backs off 20-40 ms and tries again.
 * The calculator backs off 6-14 ms, so after a collision it goes first. */
#define SW_PIN          BOARD_CALC_UART_TX_PIN
#define SW_IDLE_US      2000
#define SW_IDLE_MAX_US  200000
#define SW_TRIES        6
#define SW_STASH        2048

static uint8_t  s_stash[SW_STASH];
static size_t   s_stash_head, s_stash_tail;   /* head: write, tail: read */
static int64_t  s_last_rx_us;
static unsigned s_collisions;

static void stash_put(const uint8_t *b, int n) {
  for (int i = 0; i < n; i++) {
    size_t next = (s_stash_head + 1) % SW_STASH;
    if (next == s_stash_tail) return;           /* full: drop, the CRC catches it */
    s_stash[s_stash_head] = b[i];
    s_stash_head = next;
  }
}

static int stash_get(uint8_t *b, int max) {
  int n = 0;
  while (n < max && s_stash_tail != s_stash_head) {
    b[n++] = s_stash[s_stash_tail];
    s_stash_tail = (s_stash_tail + 1) % SW_STASH;
  }
  return n;
}

/* Move bytes already received from the calculator into the stash. */
static void sw_collect(void) {
  uint8_t buf[128];
  int n;
  while ((n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0)) > 0) {
    stash_put(buf, n);
    s_last_rx_us = esp_timer_get_time();
  }
}

static void sw_wait_idle(void) {
  int64_t start = esp_timer_get_time();
  for (;;) {
    sw_collect();
    int64_t now = esp_timer_get_time();
    if (now - s_last_rx_us >= SW_IDLE_US && gpio_get_level(SW_PIN)) return;
    if (now - start >= SW_IDLE_MAX_US) return;   /* stuck low or busy: try anyway */
    vTaskDelay(1);
  }
}

static bool sw_send_once(const uint8_t *frame, size_t n) {
  static uint8_t echo[CLAUDE_LINK_MAX_FRAME];
  uart_write_bytes(LINK_UART, frame, n);
  size_t got = 0;
  TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(n / 10 + 30);
  while (got < n) {
    int32_t left = (int32_t)(end - xTaskGetTickCount());
    if (left <= 0) break;
    int r = uart_read_bytes(LINK_UART, echo + got, n - got, (TickType_t)left);
    if (r > 0) got += (size_t)r;
  }
  uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(200));
  return got == n && memcmp(echo, frame, n) == 0;
}

static void sw_recover(void) {
  static const uint8_t jam[2] = { 0x00, 0x00 };
  uart_write_bytes(LINK_UART, jam, sizeof(jam));
  uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(20));
  /* Throw away everything until the line has been quiet for 3 ms. */
  uint8_t buf[64];
  int64_t start = esp_timer_get_time(), quiet_from = start;
  for (;;) {
    int64_t now = esp_timer_get_time();
    if (uart_read_bytes(LINK_UART, buf, sizeof(buf), pdMS_TO_TICKS(1)) > 0) quiet_from = now;
    else if (now - quiet_from >= 3000) break;
    if (now - start >= 100000) break;
  }
  vTaskDelay(pdMS_TO_TICKS(20 + esp_random() % 21));
}

unsigned link_collisions(void) { return s_collisions; }
#else
unsigned link_collisions(void) { return 0; }
#endif /* CONFIG_BRIDGE_SINGLE_WIRE */

void link_init(void) {
  uart_config_t c = {
    .baud_rate = TGT_BAUD,
    .data_bits = UART_DATA_8_BITS,
    .parity = UART_PARITY_DISABLE,
    .stop_bits = UART_STOP_BITS_1,
    .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
    .source_clk = UART_SCLK_DEFAULT,
  };
  uart_driver_install(LINK_UART, 4096, 4096, 0, NULL, 0);
  uart_param_config(LINK_UART, &c);
#if CONFIG_BRIDGE_SINGLE_WIRE
  /* TX and RX on the same pad (ESP-IDF routes both through the GPIO matrix),
   * open-drain so neither end can fight the other. */
  uart_set_pin(LINK_UART, SW_PIN, SW_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  gpio_od_enable(SW_PIN);
  gpio_pullup_en(SW_PIN);
  /* Hand received bytes to the driver within ~1 ms, so "quiet for 2 ms"
   * really means the line is idle. */
  uart_set_rx_full_threshold(LINK_UART, 8);
  uart_set_rx_timeout(LINK_UART, 2);
#else
  uart_set_pin(LINK_UART, BOARD_CALC_UART_TX_PIN, BOARD_CALC_UART_RX_PIN,
               UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
#endif
  g_tx_lock = xSemaphoreCreateMutex();
  claude_frame_reset(&g_dec);
}

bool link_send(uint8_t type, const void *payload, uint16_t len) {
  if (g_paused) return true;
  uint8_t frame[CLAUDE_LINK_MAX_FRAME];
  size_t n = claude_frame_encode(type, payload, len, frame);
  if (n == 0) return false;
  xSemaphoreTake(g_tx_lock, portMAX_DELAY);
#if CONFIG_BRIDGE_SINGLE_WIRE
  bool ok = false;
  for (int i = 0; i < SW_TRIES && !ok; i++) {
    sw_wait_idle();
    ok = sw_send_once(frame, n);
    if (!ok) { s_collisions++; sw_recover(); }
  }
#else
  uart_write_bytes(LINK_UART, frame, n);
  uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(200));
#endif
  xSemaphoreGive(g_tx_lock);
  return true;
}

/* For the ESP_LOG hook: never blocks on, or re-enters, the TX lock. */
void link_log_nonblocking(const char *msg) {
  if (!g_tx_lock || g_paused) return;
  if (xSemaphoreGetMutexHolder(g_tx_lock) == xTaskGetCurrentTaskHandle()) return;
  if (xSemaphoreTake(g_tx_lock, pdMS_TO_TICKS(20)) != pdTRUE) return;
  xSemaphoreGive(g_tx_lock);
  link_log(msg);
}

void link_log(const char *msg) {
  size_t n = strlen(msg);
  if (n > CLAUDE_LINK_MAX_PAYLOAD) n = CLAUDE_LINK_MAX_PAYLOAD;
  link_send(CLT_LOG, msg, (uint16_t)n);
}

void link_poll(link_dispatch_fn cb, void *user) {
  if (g_paused) return;
  uint8_t buf[128];
  for (;;) {
#if CONFIG_BRIDGE_SINGLE_WIRE
    /* A send in progress (another task) is reading its own echo: leave the
     * receive buffer alone until it is done. The lock is not held while
     * dispatching, so handlers can send. */
    if (xSemaphoreTake(g_tx_lock, 0) != pdTRUE) return;
    int n = stash_get(buf, sizeof(buf));
    if (n == 0) n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
    if (n > 0) s_last_rx_us = esp_timer_get_time();
    xSemaphoreGive(g_tx_lock);
#else
    int n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
#endif
    if (n <= 0) return;
    for (int i = 0; i < n; i++) {
      uint8_t type;
      uint16_t len;
      if (claude_frame_feed(&g_dec, buf[i], &type, &len)) cb(type, g_dec.payload, len, user);
    }
  }
}

/* Probe mode: hand the raw UART to the USB CDC bridge (probe_usb.c). */
void link_pause_for_probe(void) { g_paused = true; }

bool link_rx_check(const uint8_t *pattern, size_t len, uint32_t timeout_ms) {
  size_t matched = 0;
  TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms) + 1;
  while ((int32_t)(end - xTaskGetTickCount()) > 0) {
    uint8_t c;
    if (uart_read_bytes(LINK_UART, &c, 1, 1) != 1) continue;
    matched = (c == pattern[matched]) ? matched + 1 : (c == pattern[0] ? 1u : 0u);
    if (matched == len) return true;
  }
  return false;
}
