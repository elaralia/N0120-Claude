/* board_config.h — Raspberry Pi Pico W side pin map and link tunables.
 *
 * This is the Pico's half of the wiring. The *target* (STM32H7) side register
 * map and USART parameters live in ../shared/target_n0120.h and are shared with
 * the calculator app; this file is Pico-local and describes only how the Pico's
 * own pins are connected.
 *
 * Wiring (Raspberry Pi "debugprobe" convention)
 * ---------------------------------------------
 *   SWD debug link to the STM32H7 target:
 *     GP2  = SWCLK  -> target SWCLK
 *     GP3  = SWDIO <-> target SWDIO
 *     GND  common ground (required)
 *
 *   UART link to the target (the data channel the calc app uses):
 *     GP4  = Pico TX -> STM32 USART RX pin  (TGT_RX_PIN on TGT_RX_PORT)
 *     GP5  = Pico RX <- STM32 USART TX pin  (TGT_TX_PIN on TGT_TX_PORT)
 *     GND  common ground (required)
 *   -> uart1 on the Pico, at TGT_BAUD.
 *
 *   Optional console/debug log for a host terminal (never touches the target):
 *     GP0  = Pico uart0 TX
 *     GP1  = Pico uart0 RX
 *   -> uart0, 115200 8N1. Also mirrored to USB-CDC stdio.
 *
 * Change a pin here and re-wire to match; nothing else in the firmware hardcodes
 * these numbers.
 */

#ifndef PICO_BOARD_CONFIG_H
#define PICO_BOARD_CONFIG_H

#include "target_n0120.h"   /* for TGT_BAUD, shared target params */

/* ---- SWD (bit-banged master) ---- */
#define BOARD_SWCLK_PIN       2u
#define BOARD_SWDIO_PIN       3u

/* SWD clock half-period. The bit-banged master toggles SWCLK with this delay on
 * each phase, so the effective SWD clock is ~1/(2*half_period). 1 us -> ~500 kHz,
 * conservative and reliable over dupont wiring. Lower it for speed once the link
 * is proven. A value of 0 still works (clock limited by GPIO toggling cost). */
#define BOARD_SWD_HALF_PERIOD_US   1u

/* ---- Target UART (data link the calculator uses) ---- */
#define BOARD_TARGET_UART         uart1
#define BOARD_TARGET_UART_TX_PIN  4u   /* -> STM32 USART RX */
#define BOARD_TARGET_UART_RX_PIN  5u   /* <- STM32 USART TX */
#define BOARD_TARGET_UART_BAUD    TGT_BAUD

/* ---- Console/debug UART (optional, host-facing) ---- */
#define BOARD_CONSOLE_UART        uart0
#define BOARD_CONSOLE_UART_TX_PIN 0u
#define BOARD_CONSOLE_UART_RX_PIN 1u
#define BOARD_CONSOLE_UART_BAUD   115200u

#endif /* PICO_BOARD_CONFIG_H */
