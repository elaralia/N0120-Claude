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
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"

#if CONFIG_BRIDGE_SINGLE_WIRE
#include "driver/gpio.h"
#include "esp_private/gpio.h"   /* gpio_od_enable */
#include "esp_random.h"
#endif
#include "esp_timer.h"

#define LINK_UART ((uart_port_t)BOARD_CALC_UART_NUM)

static ClaudeFrameDecoder g_dec;
static SemaphoreHandle_t  g_tx_lock;
static bool               g_paused;   /* probe mode owns the UART */
static volatile bool      g_usb;      /* frames go over USB (link_use_usb) */
static StreamBufferHandle_t g_usb_rx;

/* Give up on a computer that has stopped reading, rather than hang. */
static void usb_write(const uint8_t *d, size_t n) {
  int64_t end = esp_timer_get_time() + 1000000;
  while (n && g_usb && esp_timer_get_time() < end) {
    size_t k = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, d, n);
    tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
    d += k; n -= k;
    if (n) vTaskDelay(1);
  }
}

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
    .source_clk = UART_SCLK_XTAL,        /* unaffected by CPU clock scaling */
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
  if (g_usb) {
    usb_write(frame, n);
    xSemaphoreGive(g_tx_lock);
    return true;
  }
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

/* ---- link speed ---- */
#define SPEED_PROVE_MS 1000       /* first valid frame after a switch */
#define SPEED_QUIET_MS 3000       /* later on, while idle */

static uint32_t s_baud = TGT_BAUD;
static int      s_pace = -1;
static bool     s_proven;
static int64_t  s_speed_ms;       /* when it was set, or last proven */
static volatile int64_t s_poll_ms;

static int64_t ms_now(void) { return esp_timer_get_time() / 1000; }

static void apply_baud(uint32_t baud) {
  xSemaphoreTake(g_tx_lock, portMAX_DELAY);
  uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(200));
  uart_set_baudrate(LINK_UART, baud);
  uart_flush_input(LINK_UART);
  claude_frame_reset(&g_dec);
#if CONFIG_BRIDGE_SINGLE_WIRE
  s_stash_head = s_stash_tail = 0;
#endif
  xSemaphoreGive(g_tx_lock);
  s_baud = baud;
}

void link_set_speed(uint32_t baud, int pace_ms) {
  if (g_usb) return;
  s_pace = pace_ms;
  s_proven = false;
  s_speed_ms = ms_now();
  if (baud != s_baud) apply_baud(baud);
}

int link_pace_ms(void) { return g_usb ? 0 : s_pace; }
int64_t link_poll_age_ms(void) { return s_poll_ms ? ms_now() - s_poll_ms : 0; }

void link_speed_tick(void) {
  if (s_baud == TGT_BAUD) return;
  if (ms_now() - s_speed_ms < (s_proven ? SPEED_QUIET_MS : SPEED_PROVE_MS)) return;
  s_pace = -1;
  apply_baud(TGT_BAUD);
}

void link_poll(link_dispatch_fn cb, void *user) {
  s_poll_ms = ms_now();
  if (g_paused) return;
  uint8_t buf[128];
  for (;;) {
    int n;
    if (g_usb) n = (int)xStreamBufferReceive(g_usb_rx, buf, sizeof(buf), 0);
    else {
#if CONFIG_BRIDGE_SINGLE_WIRE
    /* A send in progress (another task) is reading its own echo: leave the
     * receive buffer alone until it is done. The lock is not held while
     * dispatching, so handlers can send. */
    if (xSemaphoreTake(g_tx_lock, 0) != pdTRUE) return;
    n = stash_get(buf, sizeof(buf));
    if (n == 0) n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
    if (n > 0) s_last_rx_us = esp_timer_get_time();
    xSemaphoreGive(g_tx_lock);
#else
    n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
#endif
    }
    if (n <= 0) return;
    for (int i = 0; i < n; i++) {
      uint8_t type;
      uint16_t len;
      if (claude_frame_feed(&g_dec, buf[i], &type, &len)) {
        s_proven = true;
        const uint32_t before = s_baud;
        cb(type, g_dec.payload, len, user);
        s_speed_ms = ms_now();              /* a long reply is not silence */
        if (s_baud != before) { s_proven = false; return; }   /* buf is stale */
      }
    }
  }
}

/* Probe mode: hand the raw UART to the USB CDC bridge (probe_usb.c). */
void link_pause_for_probe(void) { g_paused = true; }

void link_use_usb(bool on) {
  if (on && !g_usb_rx) g_usb_rx = xStreamBufferCreate(8192, 1);
  if (on && !g_usb_rx) return;
  claude_frame_reset(&g_dec);
  if (on) xStreamBufferReset(g_usb_rx);
  g_usb = on;
  g_paused = !on;
}

/* From the USB task: waits when the buffer is full, which holds the
 * computer back too. */
void link_usb_rx(const uint8_t *d, size_t n) {
  if (g_usb) xStreamBufferSend(g_usb_rx, d, n, pdMS_TO_TICKS(2000));
}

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
