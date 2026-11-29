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
 *   Camera (WITH_CAMERA builds only): ArduCAM Mega on SPI0
 *     GP16 = MISO <- camera MISO
 *     GP17 = CS   -> camera CS
 *     GP18 = SCK  -> camera SCK
 *     GP19 = MOSI -> camera MOSI
 *     3V3(OUT) -> camera VCC,  GND -> camera GND
 *   -> see docs/camera.md.
 *
 * Change a pin here and re-wire to match; nothing else in the firmware hardcodes
 * these numbers.
 */

#ifndef PICO_BOARD_CONFIG_H
#define PICO_BOARD_CONFIG_H

#include "target_n0120.h"   /* for TGT_BAUD, shared target params */

/* ---- SWD (bit-banged master) ----
 * Guarded so the ESP32-S3 build (../../esp32), which compiles swd.c and
 * swd_bringup.c unchanged, can supply its own pins. */
#ifndef BOARD_SWCLK_PIN
#define BOARD_SWCLK_PIN       2u
#endif
#ifndef BOARD_SWDIO_PIN
#define BOARD_SWDIO_PIN       3u
#endif

/* SWD clock half-period. The bit-banged master toggles SWCLK with this delay on
 * each phase, so the effective SWD clock is ~1/(2*half_period). 1 us -> ~500 kHz,
 * conservative and reliable over dupont wiring. Lower it for speed once the link
 * is proven. A value of 0 still works (clock limited by GPIO toggling cost). */
#ifndef BOARD_SWD_HALF_PERIOD_US
#define BOARD_SWD_HALF_PERIOD_US   1u
#endif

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

/* ---- Camera (ArduCAM Mega, SPI0) — only used when WITH_CAMERA=1 ---- */
#define BOARD_CAM_SPI             spi0
#define BOARD_CAM_MISO_PIN        16u
#define BOARD_CAM_CS_PIN          17u
#define BOARD_CAM_SCK_PIN         18u
#define BOARD_CAM_MOSI_PIN        19u
/* SPI clock. The Mega is SPI mode 0, MSB first. ArduCAM's own Pico examples run
 * 12 MHz; 8 MHz leaves margin for dupont wiring. VERIFY on your wiring: drop to
 * 4 MHz if the sensor ID reads back as 0x00/0xFF or JPEGs come back corrupt. */
#define BOARD_CAM_SPI_BAUD        (8u * 1000u * 1000u)

#endif /* PICO_BOARD_CONFIG_H */
