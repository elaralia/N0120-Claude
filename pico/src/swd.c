/* swd.c — Bit-banged ARM ADIv5 SW-DP master. See swd.h.
 *
 * Wire format recap (per transfer):
 *   host: 8-bit request  = Start(1) APnDP RnW A2 A3 Parity Stop(0) Park(1)
 *   trn:  1 clock (host releases SWDIO)
 *   tgt:  3-bit ACK (LSB first; OK=0b001)
 *   read:  tgt drives 32 data bits (LSB first) + 1 parity, then trn back to host
 *   write: trn to host, host drives 32 data bits (LSB first) + 1 parity
 *
 * Data and parity are transmitted LSB-first; parity is *even* parity over the
 * 32 data bits. The sequencing below mirrors the CMSIS-DAP reference SWD driver.
 */

#include "swd.h"
#include "board_config.h"

#include "pico/stdlib.h"
#include "hardware/gpio.h"

#define SWCLK BOARD_SWCLK_PIN
#define SWDIO BOARD_SWDIO_PIN
#define SWD_TURNAROUND 1          /* trn period length, in clocks */
#define SWD_IDLE_CYCLES 8         /* idle clocks appended after each transfer */
#define SWD_WAIT_RETRIES 64       /* retries on a WAIT ACK before giving up */

/* ---- low-level pin timing ------------------------------------------------ */

static inline void swd_delay(void) {
#if BOARD_SWD_HALF_PERIOD_US > 0
  busy_wait_us_32(BOARD_SWD_HALF_PERIOD_US);
#else
  /* A couple of nops keep the clock symmetric even at max rate. */
  __asm volatile("nop; nop; nop; nop");
#endif
}

static inline void swdio_out_enable(void)  { gpio_set_dir(SWDIO, GPIO_OUT); }
static inline void swdio_out_disable(void) { gpio_set_dir(SWDIO, GPIO_IN); }
static inline void swdio_set(int b)         { gpio_put(SWDIO, b ? 1 : 0); }
static inline int  swdio_get(void)          { return gpio_get(SWDIO) ? 1 : 0; }

/* Write one bit: set data while clock low, then pulse clock high (target samples
 * on the rising edge). */
static inline void swd_write_bit(int b) {
  swdio_set(b);
  gpio_put(SWCLK, 0);
  swd_delay();
  gpio_put(SWCLK, 1);
  swd_delay();
}

/* Read one bit: sample while clock low (target set it up on the prior edge),
 * then pulse clock high. */
static inline int swd_read_bit(void) {
  int b;
  gpio_put(SWCLK, 0);
  swd_delay();
  b = swdio_get();
  gpio_put(SWCLK, 1);
  swd_delay();
  return b;
}

/* One turnaround clock with SWDIO released. */
static inline void swd_trn(void) {
  gpio_put(SWCLK, 0);
  swd_delay();
  gpio_put(SWCLK, 1);
  swd_delay();
}

/* ---- sequences ----------------------------------------------------------- */

void swd_gpio_init(void) {
  gpio_init(SWCLK);
  gpio_init(SWDIO);
  gpio_set_dir(SWCLK, GPIO_OUT);
  gpio_set_dir(SWDIO, GPIO_OUT);
  gpio_put(SWCLK, 1);
  gpio_put(SWDIO, 1);
}

/* Clock out `n` bits of `val`, LSB first (SWDIO must already be an output). */
static void swd_write_bits(uint32_t val, int n) {
  for (int i = 0; i < n; i++) swd_write_bit((val >> i) & 1u);
}

/* >= 50 clocks with SWDIO driven high. */
static void swd_line_reset(void) {
  swdio_out_enable();
  swdio_set(1);
  for (int i = 0; i < 56; i++) {
    gpio_put(SWCLK, 0);
    swd_delay();
    gpio_put(SWCLK, 1);
    swd_delay();
  }
}

/* JTAG-to-SWD select sequence: line reset, 16-bit 0xE79E (LSB first), line
 * reset, then at least one idle clock with SWDIO low. */
static void swd_jtag_to_swd(void) {
  swd_line_reset();
  swdio_out_enable();
  swd_write_bits(0xE79Eu, 16);   /* magic JTAG->SWD switch code */
  swd_line_reset();
  /* 2+ idle cycles, SWDIO low, to leave the DP ready for a request. */
  swdio_set(0);
  for (int i = 0; i < 4; i++) { gpio_put(SWCLK, 0); swd_delay(); gpio_put(SWCLK, 1); swd_delay(); }
}

/* One raw transfer. Returns ACK (SWD_ACK_*) or SWD_ERR_PARITY on read parity. */
int swd_transfer(int apndp, int rnw, uint32_t addr, uint32_t *data) {
  int a2 = (addr >> 2) & 1u;
  int a3 = (addr >> 3) & 1u;
  int parity = (apndp & 1) ^ (rnw & 1) ^ a2 ^ a3;

  /* --- request packet (host drives) --- */
  swdio_out_enable();
  swd_write_bit(1);                 /* Start */
  swd_write_bit(apndp & 1);
  swd_write_bit(rnw & 1);
  swd_write_bit(a2);
  swd_write_bit(a3);
  swd_write_bit(parity & 1);
  swd_write_bit(0);                 /* Stop */
  swd_write_bit(1);                 /* Park */

  /* --- turnaround to target --- */
  swdio_out_disable();
  for (int i = 0; i < SWD_TURNAROUND; i++) swd_trn();

  /* --- ACK (3 bits, LSB first) --- */
  int ack = 0;
  for (int i = 0; i < 3; i++) ack |= swd_read_bit() << i;

  if (ack == SWD_ACK_OK) {
    if (rnw) {
      /* read: 32 data bits + parity, target driving */
      uint32_t val = 0;
      int par = 0;
      for (int i = 0; i < 32; i++) {
        int b = swd_read_bit();
        val |= (uint32_t)b << i;
        par ^= b;
      }
      int rxpar = swd_read_bit();
      /* turnaround back to host */
      for (int i = 0; i < SWD_TURNAROUND; i++) swd_trn();
      swdio_out_enable();
      /* idle cycles, SWDIO low */
      swdio_set(0);
      for (int i = 0; i < SWD_IDLE_CYCLES; i++) swd_write_bit(0);
      if (data) *data = val;
      if ((par & 1) != rxpar) return SWD_ERR_PARITY;
      return SWD_ACK_OK;
    } else {
      /* write: turnaround to host, then 32 data bits + parity */
      for (int i = 0; i < SWD_TURNAROUND; i++) swd_trn();
      swdio_out_enable();
      uint32_t val = data ? *data : 0;
      int par = 0;
      for (int i = 0; i < 32; i++) {
        int b = (val >> i) & 1u;
        swd_write_bit(b);
        par ^= b;
      }
      swd_write_bit(par & 1);
      /* idle cycles, SWDIO low */
      swdio_set(0);
      for (int i = 0; i < SWD_IDLE_CYCLES; i++) swd_write_bit(0);
      return SWD_ACK_OK;
    }
  }

  /* WAIT or FAULT: there is still a trn to reclaim the line. For a data-phase
   * transfer the (undriven) data phase is skipped by the target per ADIv5. */
  for (int i = 0; i < SWD_TURNAROUND; i++) swd_trn();
  swdio_out_enable();
  swdio_set(0);
  for (int i = 0; i < SWD_IDLE_CYCLES; i++) swd_write_bit(0);
  return ack ? ack : SWD_ACK_FAULT;
}

/* Transfer with automatic retry on WAIT. */
static int swd_xfer_retry(int apndp, int rnw, uint32_t addr, uint32_t *data) {
  for (int tries = 0; tries < SWD_WAIT_RETRIES; tries++) {
    int ack = swd_transfer(apndp, rnw, addr, data);
    if (ack == SWD_ACK_OK) return SWD_OK;
    if (ack == SWD_ERR_PARITY) return SWD_ERR_PARITY;
    if (ack == SWD_ACK_WAIT) continue;      /* target busy, retry */
    return SWD_ERR_ACK;                      /* FAULT or junk */
  }
  return SWD_ERR_ACK;
}

static int swd_dp_read(uint32_t addr, uint32_t *out)  { return swd_xfer_retry(0, 1, addr, out); }
static int swd_dp_write(uint32_t addr, uint32_t val)  { return swd_xfer_retry(0, 0, addr, &val); }
static int swd_ap_read(uint32_t addr, uint32_t *out)  { return swd_xfer_retry(1, 1, addr, out); }
static int swd_ap_write(uint32_t addr, uint32_t val)  { return swd_xfer_retry(1, 0, addr, &val); }

int swd_connect(uint32_t *idcode) {
  swd_gpio_init();
  swd_jtag_to_swd();

  /* After the switch sequence the first DP read must be DPIDR. */
  uint32_t id = 0;
  int rc = swd_dp_read(SWD_DP_DPIDR, &id);
  if (rc != SWD_OK) return rc;
  if (id == 0u || id == 0xFFFFFFFFu) return SWD_ERR_IDCODE;

  /* Clear any sticky error flags via ABORT before using the DP. */
  (void)swd_dp_write(SWD_DP_ABORT, 0x1Eu);   /* STKCMPCLR|STKERRCLR|WDERRCLR|ORUNERRCLR */

  if (idcode) *idcode = id;
  return SWD_OK;
}

int swd_powerup(void) {
  int rc = swd_dp_write(SWD_DP_CTRLSTAT, SWD_CTRL_CSYSPWRUPREQ | SWD_CTRL_CDBGPWRUPREQ);
  if (rc != SWD_OK) return rc;

  const uint32_t want = SWD_CTRL_CSYSPWRUPACK | SWD_CTRL_CDBGPWRUPACK;
  for (int i = 0; i < 1000; i++) {
    uint32_t st = 0;
    rc = swd_dp_read(SWD_DP_CTRLSTAT, &st);
    if (rc != SWD_OK) return rc;
    if ((st & want) == want) return SWD_OK;
    busy_wait_us_32(50);
  }
  return SWD_ERR_PWRUP;
}

int swd_select_ahb_ap(void) {
  /* SELECT: APSEL=0 (bits31:24), APBANKSEL=0 (bits7:4), DPBANKSEL=0. */
  int rc = swd_dp_write(SWD_DP_SELECT, 0x00000000u);
  if (rc != SWD_OK) return rc;
  return swd_ap_write(SWD_AP_CSW, SWD_CSW_WORD);
}

int swd_mem_write32(uint32_t addr, uint32_t val) {
  int rc = swd_ap_write(SWD_AP_TAR, addr);
  if (rc != SWD_OK) return rc;
  return swd_ap_write(SWD_AP_DRW, val);
}

int swd_mem_read32(uint32_t addr, uint32_t *out) {
  int rc = swd_ap_write(SWD_AP_TAR, addr);
  if (rc != SWD_OK) return rc;
  /* AP reads are posted: the first DRW read returns stale data, the real value
   * arrives on the next AP read or on a DP RDBUFF read. Do the DRW read to
   * launch the access, then read RDBUFF for the result. */
  uint32_t dummy = 0;
  rc = swd_ap_read(SWD_AP_DRW, &dummy);
  if (rc != SWD_OK) return rc;
  return swd_dp_read(SWD_DP_RDBUFF, out);
}

int swd_mem_rmw32(uint32_t addr, uint32_t clear_mask, uint32_t set_mask) {
  uint32_t v = 0;
  int rc = swd_mem_read32(addr, &v);
  if (rc != SWD_OK) return rc;
  v = (v & ~clear_mask) | set_mask;
  return swd_mem_write32(addr, v);
}
