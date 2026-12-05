/* main.c — Pico W firmware entry point for the "Claude over Pico" bridge.
 *
 * Boot sequence:
 *   1. stdio + console UART (uart0 / USB) for debug.
 *   2. target UART link (uart1) up, so we can emit CLT_LOG early.
 *   3. SWD bring-up of the STM32H7 USART (best effort; failure is non-fatal —
 *      the user may have brought the USART up another way).
 *   4. CYW43 Wi-Fi init.
 *   5. cooperative main loop: decode link frames and dispatch them.
 *
 * The calculator is the initiator; this firmware is a pure responder. The
 * message handling itself lives in bridge.c, shared with the ESP32-S3 build.
 */

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"

#include "claude_link.h"
#include "board_config.h"
#include "link.h"
#include "swd.h"
#include "swd_bringup.h"
#include "wifi.h"
#if WITH_CAMERA
#include "camera.h"
#endif

#include "bridge.h"

/* ---- baud calibration hook for swd_bringup: did the pattern arrive? ---- */
static bool target_rx_check(const uint8_t *pattern, size_t len, uint32_t timeout_ms) {
  size_t matched = 0;
  absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
  while (absolute_time_diff_us(get_absolute_time(), deadline) > 0) {
    if (!uart_is_readable(BOARD_TARGET_UART)) continue;
    uint8_t c = (uint8_t)uart_getc(BOARD_TARGET_UART);
    matched = (c == pattern[matched]) ? matched + 1 : (c == pattern[0] ? 1u : 0u);
    if (matched == len) return true;
  }
  return false;
}

/* ---- console UART (optional host debug log) ---- */
static void console_init(void) {
  uart_init(BOARD_CONSOLE_UART, BOARD_CONSOLE_UART_BAUD);
  gpio_set_function(BOARD_CONSOLE_UART_TX_PIN, GPIO_FUNC_UART);
  gpio_set_function(BOARD_CONSOLE_UART_RX_PIN, GPIO_FUNC_UART);
}

int main(void) {
  stdio_init_all();            /* USB-CDC (and uart0 if configured for stdio) */
  console_init();
  sleep_ms(200);               /* let USB enumerate before the first prints */

  printf("\n[pico] Claude-over-Pico bridge starting\n");

  /* Bring up the target UART link first so bring-up progress can be logged out
   * over CLT_LOG as well as the console. */
  link_init();

  /* SWD bring-up of the STM32H7 USART. Best effort: on failure we log and keep
   * running, since the USART may already be up by other means. */
  swd_bringup_set_log(bridge_log);
  swd_bringup_set_rx_check(target_rx_check);   /* calibrate the baud on the wire */
  uint32_t idcode = 0;
  int bg = swd_bringup_run(&idcode);
  if (bg == BRINGUP_DONE) {
    char msg[64];
    snprintf(msg, sizeof(msg), "SWD bring-up OK (DPIDR=0x%08lx)", (unsigned long)idcode);
    bridge_log(msg);
  } else {
    char msg[64];
    snprintf(msg, sizeof(msg), "SWD bring-up FAILED at step %d; continuing", -bg);
    bridge_log(msg);
  }

  /* Wi-Fi radio up (STA mode). */
  if (wifi_init() != 0) {
    bridge_log("CYW43 init failed: no Wi-Fi");
  } else {
    bridge_log("Wi-Fi radio ready");
  }

#if WITH_CAMERA
  /* Probe the camera (non-fatal: capture retries the probe). */
  camera_set_log(bridge_log);
  camera_selftest();
#endif

  bridge_log("ready; waiting for calculator");

  /* Cooperative main loop. */
  for (;;) {
    link_poll(bridge_dispatch, NULL);
#if PICO_CYW43_ARCH_POLL
    cyw43_arch_poll();
#endif
    sleep_ms(1);
  }
  /* not reached */
}
