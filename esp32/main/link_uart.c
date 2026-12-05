/* link_uart.c — link.h over UART1 (G7 TX / G8 RX) to the calculator.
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

#define LINK_UART ((uart_port_t)BOARD_CALC_UART_NUM)

static ClaudeFrameDecoder g_dec;
static SemaphoreHandle_t  g_tx_lock;
static bool               g_paused;   /* probe mode owns the UART */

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
  uart_set_pin(LINK_UART, BOARD_CALC_UART_TX_PIN, BOARD_CALC_UART_RX_PIN,
               UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
  g_tx_lock = xSemaphoreCreateMutex();
  claude_frame_reset(&g_dec);
}

bool link_send(uint8_t type, const void *payload, uint16_t len) {
  if (g_paused) return true;
  uint8_t frame[CLAUDE_LINK_MAX_FRAME];
  size_t n = claude_frame_encode(type, payload, len, frame);
  if (n == 0) return false;
  xSemaphoreTake(g_tx_lock, portMAX_DELAY);
  uart_write_bytes(LINK_UART, frame, n);
  uart_wait_tx_done(LINK_UART, pdMS_TO_TICKS(200));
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
    int n = uart_read_bytes(LINK_UART, buf, sizeof(buf), 0);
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
