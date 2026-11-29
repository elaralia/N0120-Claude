/* swd.h — Minimal bit-banged SWD (Serial Wire Debug) master for the Pico W.
 *
 * Implements an ARM ADIv5 SW-DP master targeting a Cortex-M7 (STM32H7). Only the
 * subset needed to power up the debug domain, select the AHB-AP, and perform
 * 32-bit system-memory reads/writes is provided. That is enough to halt the
 * core and program peripherals (see swd_bringup.c).
 *
 * The transport is two GPIOs (SWCLK, SWDIO) toggled in software. Timing is set
 * by BOARD_SWD_HALF_PERIOD_US in board_config.h. Not fast, but the whole
 * bring-up is a few dozen transfers done once at boot, so speed is irrelevant.
 */

#ifndef PICO_SWD_H
#define PICO_SWD_H

#include <stdint.h>
#include <stdbool.h>

/* ACK codes returned on the wire (3-bit, LSB first). */
#define SWD_ACK_OK        0x1u
#define SWD_ACK_WAIT      0x2u
#define SWD_ACK_FAULT     0x4u

/* swd_* status codes (returned by the higher-level helpers). */
typedef enum {
  SWD_OK          = 0,
  SWD_ERR_ACK     = -1,   /* non-OK ACK (FAULT, or WAIT after retries) */
  SWD_ERR_PARITY  = -2,   /* read data parity mismatch */
  SWD_ERR_IDCODE  = -3,   /* DPIDR read back implausible (all-0/all-1) */
  SWD_ERR_PWRUP   = -4,   /* CSYSPWRUPACK/CDBGPWRUPACK never asserted */
  SWD_ERR_TIMEOUT = -5,   /* a poll loop expired */
} swd_status;

/* DP register addresses (A[3:2] significant). */
#define SWD_DP_DPIDR      0x00u   /* read  */
#define SWD_DP_ABORT      0x00u   /* write */
#define SWD_DP_CTRLSTAT   0x04u   /* read/write (DPBANKSEL=0) */
#define SWD_DP_SELECT     0x08u   /* write */
#define SWD_DP_RDBUFF     0x0Cu   /* read  */

/* AHB-AP register addresses (bank 0 via SELECT). */
#define SWD_AP_CSW        0x00u
#define SWD_AP_TAR        0x04u
#define SWD_AP_DRW        0x0Cu

/* CTRL/STAT bits. */
#define SWD_CTRL_CDBGPWRUPREQ   (1u << 28)
#define SWD_CTRL_CDBGPWRUPACK   (1u << 29)
#define SWD_CTRL_CSYSPWRUPREQ   (1u << 30)
#define SWD_CTRL_CSYSPWRUPACK   (1u << 31)

/* AP CSW value: 32-bit word access, master debug, as mandated by the task.
 * 0x23000052: Size=word(0b010), AddrInc=single, DbgSwEnable, HPROT defaults. */
#define SWD_CSW_WORD      0x23000052u

/* Bring GPIOs up and put the line in the idle (host-driven, high) state. */
void swd_gpio_init(void);

/* Full attach: line reset -> JTAG-to-SWD -> line reset -> read DPIDR.
 * On success *idcode holds the DP IDCODE. Returns SWD_OK or an swd_status<0. */
int swd_connect(uint32_t *idcode);

/* Power up the debug + system power domains (CTRL/STAT req+ack). */
int swd_powerup(void);

/* Select AHB-AP (APSEL 0, bank 0) and set CSW to 32-bit word access. */
int swd_select_ahb_ap(void);

/* 32-bit system-memory accessors over the AHB-AP (TAR/DRW, posted-read aware). */
int swd_mem_read32(uint32_t addr, uint32_t *out);
int swd_mem_write32(uint32_t addr, uint32_t val);

/* Read-modify-write: *addr = (*addr & ~clear_mask) | set_mask. */
int swd_mem_rmw32(uint32_t addr, uint32_t clear_mask, uint32_t set_mask);

/* Low-level single transfer, exposed for diagnostics/tests.
 * apndp: 0=DP,1=AP. rnw: 0=write,1=read. addr: register addr (A[3:2] used).
 * For a read *data receives the value; for a write *data supplies it.
 * Returns the raw 3-bit ACK (SWD_ACK_*), or SWD_ERR_PARITY on read parity fail. */
int swd_transfer(int apndp, int rnw, uint32_t addr, uint32_t *data);

#endif /* PICO_SWD_H */
