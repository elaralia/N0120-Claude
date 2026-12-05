/* board.h — Pin map: M5Stack Stamp-S3Bat + Stamp-AddOn Cam3660.
 *
 * Force-included into every file of this component (see CMakeLists.txt), so it
 * must stay macros-only. Sources: docs.m5stack.com Stamp-S3Bat (S015) and
 * Stamp-AddOn Cam3660 (A182) pin tables + M5Stack's own camera examples.
 *
 * Calculator wiring (pad labels G5..G8 are ESP32-S3 GPIO numbers; VERIFY on the
 * Stamp's pinout picture). G3 is avoided: it is an ESP32-S3 strapping pin.
 *   G5  -> calculator SWCLK
 *   G6 <-> calculator SWDIO
 *   G7  -> calculator USART RX   (UART1 TX)
 *   G8  <- calculator USART TX   (UART1 RX)
 *   WAKE pad (M5PM1 G4) <- calculator "on" signal   (see docs/esp32-stamp.md)
 *   BAT (SH1.0) <- calculator battery;  GND common
 */
#ifndef ESP32_BOARD_H
#define ESP32_BOARD_H

/* ---- SWD to the STM32H7 (consumed by ../../pico/src/swd.c and the DAP) ---- */
#define BOARD_SWCLK_PIN            5u
#define BOARD_SWDIO_PIN            6u
#define BOARD_SWD_HALF_PERIOD_US   1u   /* ~500 kHz for the boot-time bring-up */

/* ---- UART link to the calculator ---- */
#define BOARD_CALC_UART_NUM        1    /* UART_NUM_1 */
#define BOARD_CALC_UART_TX_PIN     7
#define BOARD_CALC_UART_RX_PIN     8

/* ---- Internal I2C: M5PM1 (0x6E) + camera SCCB (OV3660, 0x3C) share it ---- */
#define BOARD_I2C_PORT             0
#define BOARD_I2C_SDA_PIN          48
#define BOARD_I2C_SCL_PIN          47

/* ---- Cam3660 on the 24-pin BTB (DVP, 8-bit) ---- */
#define BOARD_CAM_PIN_PWDN         39
#define BOARD_CAM_PIN_RESET        41
#define BOARD_CAM_PIN_XCLK         46
#define BOARD_CAM_PIN_D7           40
#define BOARD_CAM_PIN_D6           38
#define BOARD_CAM_PIN_D5           12
#define BOARD_CAM_PIN_D4           14
#define BOARD_CAM_PIN_D3           15
#define BOARD_CAM_PIN_D2           16
#define BOARD_CAM_PIN_D1           18
#define BOARD_CAM_PIN_D0           21
#define BOARD_CAM_PIN_VSYNC        42
#define BOARD_CAM_PIN_HREF         17
#define BOARD_CAM_PIN_PCLK         13
#define BOARD_CAM_XCLK_HZ          20000000

/* ---- Status LED (WS2812B NeoPixel, shared with CAM D0) ---- */
#define BOARD_LED_PIN              21u
#define BOARD_LED_COUNT            1

#endif /* ESP32_BOARD_H */
