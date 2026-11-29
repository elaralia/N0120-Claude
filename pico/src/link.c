/* link.c — Pico-side claude_link transport. See link.h. */

#include "link.h"
#include "board_config.h"

#include "claude_link.h"
#include "claude_link_frame.h"

#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"

#include <string.h>

static ClaudeFrameDecoder g_dec;

void link_init(void) {
  uart_init(BOARD_TARGET_UART, BOARD_TARGET_UART_BAUD);
  gpio_set_function(BOARD_TARGET_UART_TX_PIN, GPIO_FUNC_UART);
  gpio_set_function(BOARD_TARGET_UART_RX_PIN, GPIO_FUNC_UART);
  uart_set_format(BOARD_TARGET_UART, 8, 1, UART_PARITY_NONE);   /* 8N1 */
  uart_set_fifo_enabled(BOARD_TARGET_UART, true);
  claude_frame_reset(&g_dec);
}

bool link_send(uint8_t type, const void *payload, uint16_t len) {
  uint8_t frame[CLAUDE_LINK_MAX_FRAME];
  size_t n = claude_frame_encode(type, payload, len, frame);
  if (n == 0) return false;
  /* Blocking write; the frames are small and the UART is fast relative to the
   * cooperative main loop. */
  uart_write_blocking(BOARD_TARGET_UART, frame, n);
  return true;
}

void link_log(const char *msg) {
  if (!msg) return;
  size_t n = strlen(msg);
  if (n > CLAUDE_LINK_MAX_PAYLOAD) n = CLAUDE_LINK_MAX_PAYLOAD;
  link_send(CLT_LOG, msg, (uint16_t)n);
}

void link_poll(link_dispatch_fn cb, void *user) {
  while (uart_is_readable(BOARD_TARGET_UART)) {
    uint8_t b = (uint8_t)uart_getc(BOARD_TARGET_UART);
    uint8_t type;
    uint16_t len;
    if (claude_frame_feed(&g_dec, b, &type, &len)) {
      if (cb) cb(type, g_dec.payload, len, user);
    }
  }
}
