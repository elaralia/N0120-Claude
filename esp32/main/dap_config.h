/* dap_config.h — Free-DAP board hooks for the Stamp-S3Bat (SWD only).
 *
 * Maps Free-DAP's pin and delay hooks onto the same two pins the bridge uses
 * for its boot-time USART bring-up (board.h: G5 = SWCLK, G6 = SWDIO). Only SWD
 * is wired to the calculator, so the JTAG and reset hooks are no-ops: nRESET
 * reads back as released, which means OpenOCD's "connect under reset" is not
 * available (use a normal attach / `reset halt` over SWD instead).
 *
 * GPIO is driven through the set/clear registers directly (pins < 32), the
 * same way as compat_gpio.c, for a usable SWD clock.
 */
#ifndef _DAP_CONFIG_H_
#define _DAP_CONFIG_H_

#include <stdint.h>
#include "soc/gpio_reg.h"
#include "soc/soc.h"

/* ---- capabilities ---- */
#define DAP_CONFIG_DEFAULT_PORT        DAP_PORT_SWD
#define DAP_CONFIG_DEFAULT_CLOCK       1000000 /* Hz */

#define DAP_CONFIG_PACKET_SIZE         64      /* full-speed bulk endpoint */
#define DAP_CONFIG_PACKET_COUNT        1

/* The product string must contain "CMSIS-DAP" for OpenOCD/pyOCD to find it. */
#define DAP_CONFIG_VENDOR_STR          "N0120-Claude"
#define DAP_CONFIG_PRODUCT_STR         "Stamp-S3Bat CMSIS-DAP"
#define DAP_CONFIG_SER_NUM_STR         probe_serial_number
#define DAP_CONFIG_CMSIS_DAP_VER_STR   "2.0.0"
#define DAP_CONFIG_BOARD_VENDOR_STR    "M5Stack"
#define DAP_CONFIG_BOARD_NAME_STR      "Stamp-S3Bat"

#define DAP_CONFIG_PERFORMANCE_ATTR

/* Delay loop calibration. dap_clock_test(DAP_CONFIG_DELAY_CONSTANT) should
 * produce 1 kHz on SWCLK; FAST_CLOCK is the rate with no added delay.
 * VERIFY with a scope: these are estimates for a 240 MHz ESP32-S3 (~4 cycles
 * per delay iteration). They only scale the SWD clock, not correctness:
 * a wrong constant just means the clock differs from what the host asked. */
#define DAP_CONFIG_DELAY_CONSTANT      30000
#define DAP_CONFIG_FAST_CLOCK          4000000 /* Hz */

extern char probe_serial_number[16];

/* ---- pin helpers ---- */
#define DAP_SWCLK_MASK  (1u << BOARD_SWCLK_PIN)
#define DAP_SWDIO_MASK  (1u << BOARD_SWDIO_PIN)

static inline void dap_pin_write(uint32_t mask, int v) {
  REG_WRITE(v ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, mask);
}
static inline int dap_pin_read(uint32_t mask) { return (REG_READ(GPIO_IN_REG) & mask) ? 1 : 0; }
static inline void dap_pin_out(uint32_t mask) { REG_WRITE(GPIO_ENABLE_W1TS_REG, mask); }
static inline void dap_pin_in(uint32_t mask)  { REG_WRITE(GPIO_ENABLE_W1TC_REG, mask); }

/* ---- hooks used by dap.c ---- */
static inline void DAP_CONFIG_SWCLK_TCK_write(int v) { dap_pin_write(DAP_SWCLK_MASK, v); }
static inline void DAP_CONFIG_SWDIO_TMS_write(int v) { dap_pin_write(DAP_SWDIO_MASK, v); }
static inline void DAP_CONFIG_TDI_write(int v)       { (void)v; }
static inline void DAP_CONFIG_TDO_write(int v)       { (void)v; }
static inline void DAP_CONFIG_nTRST_write(int v)     { (void)v; }
static inline void DAP_CONFIG_nRESET_write(int v)    { (void)v; }

static inline int DAP_CONFIG_SWCLK_TCK_read(void)    { return dap_pin_read(DAP_SWCLK_MASK); }
static inline int DAP_CONFIG_SWDIO_TMS_read(void)    { return dap_pin_read(DAP_SWDIO_MASK); }
static inline int DAP_CONFIG_TDO_read(void)          { return 0; }
static inline int DAP_CONFIG_TDI_read(void)          { return 0; }
static inline int DAP_CONFIG_nTRST_read(void)        { return 0; }
static inline int DAP_CONFIG_nRESET_read(void)       { return 1; }   /* not wired */

static inline void DAP_CONFIG_SWCLK_TCK_set(void)    { dap_pin_write(DAP_SWCLK_MASK, 1); }
static inline void DAP_CONFIG_SWCLK_TCK_clr(void)    { dap_pin_write(DAP_SWCLK_MASK, 0); }
static inline void DAP_CONFIG_SWDIO_TMS_in(void)     { dap_pin_in(DAP_SWDIO_MASK); }
static inline void DAP_CONFIG_SWDIO_TMS_out(void)    { dap_pin_out(DAP_SWDIO_MASK); }

/* Pins were set up input+output (pull-up) by probe_usb.c via compat_gpio_init,
 * so these only flip output enables. Released = both inputs (calculator free). */
static inline void DAP_CONFIG_SETUP(void)            { dap_pin_in(DAP_SWCLK_MASK | DAP_SWDIO_MASK); }
static inline void DAP_CONFIG_DISCONNECT(void)       { dap_pin_in(DAP_SWCLK_MASK | DAP_SWDIO_MASK); }

static inline void DAP_CONFIG_CONNECT_SWD(void) {
  dap_pin_write(DAP_SWDIO_MASK, 1);
  dap_pin_out(DAP_SWDIO_MASK);
  dap_pin_write(DAP_SWCLK_MASK, 1);
  dap_pin_out(DAP_SWCLK_MASK);
}

static inline void DAP_CONFIG_CONNECT_JTAG(void)     { DAP_CONFIG_CONNECT_SWD(); }  /* JTAG not wired */

static inline void DAP_CONFIG_LED(int index, int state) { (void)index; (void)state; }

__attribute__((always_inline))
static inline void DAP_CONFIG_DELAY(uint32_t cycles) {
  while (cycles--) __asm__ volatile ("nop");
}

#endif /* _DAP_CONFIG_H_ */
