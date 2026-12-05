/* swd_bringup.c — Program the STM32H7 target over SWD so its USART is live and
 * reachable by the unprivileged EADK app.
 *
 * Every register address, bit, and tunable comes from ../shared/target_n0120.h;
 * nothing here is hardcoded silicon. The sequence mirrors exactly what the
 * calculator's uart.c expects to find when it starts polling (USART CR1 UE/TE/RE
 * set, pins muxed to AF, MPU region open over the USART page).
 *
 * Steps (see swd.h for the ADIv5 primitives):
 *   1. SWD attach + DPIDR            (swd_connect)
 *   2. debug/system power-up         (swd_powerup)
 *   3. select AHB-AP, CSW=word       (swd_select_ahb_ap)
 *   4. halt the core                 (DHCSR)
 *   5. RCC: GPIO port + USART clocks
 *   6. GPIO: refuse pins the firmware already uses for something else, then
 *      MODER/OSPEEDR/PUPDR/AFR for TX and RX
 *   7. USART: CR1=0, BRR, CR1=UE|TE|RE, calibrating BRR against the bridge's
 *      own UART when the board supplies a receive check
 *   8. MPU: open one unprivileged RW device region over the USART page
 *   9. resume the core (also on every failure after step 4)
 */

#include "swd_bringup.h"
#include "swd.h"
#include "target_n0120.h"

#include "pico/stdlib.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>

/* ---- logging ---- */
static swd_bringup_log_fn g_log = NULL;
void swd_bringup_set_log(swd_bringup_log_fn fn) { g_log = fn; }

static void bringup_log(const char *fmt, ...) {
  char buf[128];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (g_log) g_log(buf);
}

/* ---- optional receive check, used to calibrate the baud ---- */
static swd_bringup_rx_check_fn g_rx_check = NULL;
void swd_bringup_set_rx_check(swd_bringup_rx_check_fn fn) { g_rx_check = fn; }

/* Fail helper: log and return the negated step. */
#define FAIL(step, rc) do { \
    bringup_log("bringup: FAIL at step %d (swd rc=%d)", (int)(step), (int)(rc)); \
    return -(int)(step); \
  } while (0)

/* ---- USART kernel-clock candidates ------------------------------------- *
 *
 * BRR = kernel_clock / baud, and the N0120's clock tree is not documented, so
 * the kernel clock is derived from the live RCC registers:
 *
 *   USART1/6 use RCC_D2CCIP2R.USART16SEL [5:3], the rest USART234578SEL [2:0]:
 *     0 = rcc_pclk2 (USART1/6) or rcc_pclk1 (others)  <- reset default
 *     3 = hsi_ker_ck (64 MHz), 4 = csi_ker_ck (4 MHz); others are not computed.
 *   PCLK = SYSCLK / D1CPRE / HPRE / D2PPRE2 (USART1/6) or D2PPRE1 (others).
 *   SYSCLK comes from RCC_CFGR.SWS: PLL1 (P output), HSE, HSI or CSI; the PLL
 *   input from PLLCKSELR.PLLSRC.
 *
 * The HSE crystal is not confirmed for the N0120, so each HSE-dependent value
 * is computed for TGT_HSE_HZ, 25 MHz and 8 MHz. The list ends with the
 * TGT_USART_KERNEL_HZ guess and HSI. The bring-up then tries the candidates in
 * order and keeps the first one the bridge receives correctly.
 */
#define TGT_RCC_CFGR_ADDR  (TGT_RCC_BASE + 0x10u)
#define HSI_HZ             64000000u
#define CSI_HZ             4000000u

static uint32_t div_pow2(uint32_t field, uint32_t first_divided) {
  /* RCC prescaler fields: values below `first_divided` mean /1, then /2,/4,... */
  return field < first_divided ? 1u : (1u << ((field - first_divided) + 1u));
}

static uint32_t pll1p_hz(uint32_t in_hz, uint32_t pllckselr, uint32_t pll1divr) {
  uint32_t divm1 = (pllckselr >> 4) & 0x3Fu;          /* PLLCKSELR[9:4]  */
  uint32_t divn1 = (pll1divr & 0x1FFu) + 1u;          /* PLL1DIVR[8:0]+1 */
  uint32_t divp1 = ((pll1divr >> 9) & 0x7Fu) + 1u;    /* PLL1DIVR[15:9]+1 */
  if (divm1 == 0) return 0;
  return (uint32_t)((uint64_t)in_hz * divn1 / divm1 / divp1);
}

typedef struct { uint32_t cfgr, pllckselr, pll1divr, d1cfgr, d2cfgr, d2ccip2r; } rcc_snapshot;

static uint32_t pclk_for_hse(const rcc_snapshot *r, uint32_t hse_hz) {
  uint32_t sysclk;
  switch ((r->cfgr >> 3) & 0x7u) {                    /* SWS */
    case 0: sysclk = HSI_HZ; break;
    case 1: sysclk = CSI_HZ; break;
    case 2: sysclk = hse_hz; break;
    case 3: {
      uint32_t src = r->pllckselr & 0x3u;              /* PLLSRC */
      uint32_t in = src == 0 ? HSI_HZ : src == 1 ? CSI_HZ : src == 2 ? hse_hz : 0;
      sysclk = in ? pll1p_hz(in, r->pllckselr, r->pll1divr) : 0;
      break;
    }
    default: sysclk = 0;
  }
  if (!sysclk) return 0;
  uint32_t hclk = sysclk / div_pow2((r->d1cfgr >> 8) & 0xFu, 8u)   /* D1CPRE */
                         / div_pow2(r->d1cfgr & 0xFu, 8u);          /* HPRE   */
#if TGT_USART == TGT_USART1_ID || TGT_USART == TGT_USART6_ID
  return hclk / div_pow2((r->d2cfgr >> 8) & 0x7u, 4u);              /* D2PPRE2 */
#else
  return hclk / div_pow2((r->d2cfgr >> 4) & 0x7u, 4u);              /* D2PPRE1 */
#endif
}

static int add_candidate(uint32_t *out, int n, int cap, uint32_t hz) {
  /* oversampling by 16 needs BRR >= 16; anything above ~300 MHz is bogus */
  if (n >= cap || hz < 16u * (uint32_t)TGT_BAUD || hz > 300000000u) return n;
  for (int i = 0; i < n; i++) if (out[i] == hz) return n;
  out[n] = hz;
  return n + 1;
}

int swd_usart_clock_candidates(uint32_t *out, int cap) {
  int n = 0;
  rcc_snapshot r;
  if (swd_mem_read32(TGT_RCC_D2CCIP2R, &r.d2ccip2r) == SWD_OK &&
      swd_mem_read32(TGT_RCC_CFGR_ADDR, &r.cfgr) == SWD_OK &&
      swd_mem_read32(TGT_RCC_PLLCKSELR, &r.pllckselr) == SWD_OK &&
      swd_mem_read32(TGT_RCC_PLL1DIVR, &r.pll1divr) == SWD_OK &&
      swd_mem_read32(TGT_RCC_D1CFGR, &r.d1cfgr) == SWD_OK &&
      swd_mem_read32(TGT_RCC_D2CFGR, &r.d2cfgr) == SWD_OK) {
#if TGT_USART == TGT_USART1_ID || TGT_USART == TGT_USART6_ID
    uint32_t sel = (r.d2ccip2r >> 3) & 0x7u;           /* USART16SEL */
#else
    uint32_t sel = r.d2ccip2r & 0x7u;                  /* USART234578SEL */
#endif
    if (sel == 0) {
      static const uint32_t hse[] = { TGT_HSE_HZ, 25000000u, 8000000u };
      for (unsigned i = 0; i < sizeof(hse) / sizeof(hse[0]); i++)
        n = add_candidate(out, n, cap, pclk_for_hse(&r, hse[i]));
    } else if (sel == 3) {
      n = add_candidate(out, n, cap, HSI_HZ);
    } else if (sel == 4) {
      n = add_candidate(out, n, cap, CSI_HZ);
    }
    bringup_log("usartclk: mux=%lu SWS=%lu PLLSRC=%lu",
                (unsigned long)sel, (unsigned long)((r.cfgr >> 3) & 7u),
                (unsigned long)(r.pllckselr & 3u));
  }
  n = add_candidate(out, n, cap, (uint32_t)TGT_USART_KERNEL_HZ);
  n = add_candidate(out, n, cap, HSI_HZ);
  return n;
}

/* Kept for compatibility: the best register-derived guess, or 0. */
uint32_t swd_measure_usart_clock(void) {
  uint32_t c[8];
  int n = swd_usart_clock_candidates(c, 8);
  return n > 0 ? c[0] : 0;
}

/* ---- the bring-up ------------------------------------------------------- */

static int halt_core(void) {
  int rc = swd_mem_write32(TGT_DHCSR,
                           TGT_DHCSR_DBGKEY | TGT_DHCSR_C_DEBUGEN | TGT_DHCSR_C_HALT);
  if (rc != SWD_OK) return rc;
  for (int i = 0; i < 1000; i++) {
    uint32_t dhcsr = 0;
    rc = swd_mem_read32(TGT_DHCSR, &dhcsr);
    if (rc != SWD_OK) return rc;
    if (dhcsr & TGT_DHCSR_S_HALT) return SWD_OK;
    busy_wait_us_32(50);
  }
  return SWD_ERR_TIMEOUT;
}

static int program_clocks(void) {
  int rc;
  /* GPIO port clocks for TX and RX ports: AHB4ENR bit = port index. */
  rc = swd_mem_rmw32(TGT_RCC_AHB4ENR, 0u, (1u << TGT_TX_PORT) | (1u << TGT_RX_PORT));
  if (rc != SWD_OK) return rc;
  /* USART peripheral clock. */
  rc = swd_mem_rmw32(TGT_USART_EN_REG, 0u, (1u << TGT_USART_EN_BIT));
  if (rc != SWD_OK) return rc;
  /* RCC register writes need a couple of cycles to take; a read-back barriers it. */
  uint32_t tmp;
  (void)swd_mem_read32(TGT_RCC_AHB4ENR, &tmp);
  return SWD_OK;
}

/* Configure one pin to Alternate-Function mode with AF = TGT_GPIO_AF.
 * pull: 0 = none, 1 = pull-up. */
static int config_af_pin(uint32_t gpio_base, uint32_t pin, uint32_t pull) {
  int rc;
  uint32_t sh2 = pin * 2u;
  /* MODER[pin] = 0b10 (alternate). */
  rc = swd_mem_rmw32(gpio_base + TGT_GPIO_MODER_OFF, 0x3u << sh2, 0x2u << sh2);
  if (rc != SWD_OK) return rc;
  /* OSPEEDR[pin] = 0b11 (very high speed). */
  rc = swd_mem_rmw32(gpio_base + TGT_GPIO_OSPEEDR_OFF, 0x3u << sh2, 0x3u << sh2);
  if (rc != SWD_OK) return rc;
  /* PUPDR[pin] = pull ? 0b01 : 0b00. */
  rc = swd_mem_rmw32(gpio_base + TGT_GPIO_PUPDR_OFF, 0x3u << sh2, (pull ? 0x1u : 0x0u) << sh2);
  if (rc != SWD_OK) return rc;
  /* AFR nibble = TGT_GPIO_AF. */
  uint32_t afr_off = TGT_AFR_OFF(pin);
  uint32_t afr_sh  = TGT_AFR_SHIFT(pin);
  rc = swd_mem_rmw32(gpio_base + afr_off, 0xFu << afr_sh,
                     ((uint32_t)TGT_GPIO_AF & 0xFu) << afr_sh);
  return rc;
}

/* Refuse to re-mux a pin the running firmware already uses as a *different*
 * alternate function (e.g. PB6 as the external flash's OCTOSPI chip select):
 * taking it over would crash the calculator. Input/output/analog pins, or a
 * pin already on our AF (a factory console), are fine. Returns 0 if free. */
#define PIN_IN_USE (-20)
static int check_pin_free(const char *name, uint32_t gpio_base, uint32_t pin) {
  uint32_t moder = 0, afr = 0;
  if (swd_mem_read32(gpio_base + TGT_GPIO_MODER_OFF, &moder) != SWD_OK) return SWD_ERR_ACK;
  if (swd_mem_read32(gpio_base + TGT_AFR_OFF(pin), &afr) != SWD_OK) return SWD_ERR_ACK;
  uint32_t mode = (moder >> (pin * 2u)) & 0x3u;
  uint32_t af = (afr >> TGT_AFR_SHIFT(pin)) & 0xFu;
  bringup_log("gpio: %s mode=%lu af=%lu", name, (unsigned long)mode, (unsigned long)af);
  if (mode == 0x2u && af != (uint32_t)TGT_GPIO_AF) {
    bringup_log("gpio: %s is already AF%lu in the calculator firmware - NOT touching it",
                name, (unsigned long)af);
    return PIN_IN_USE;
  }
  return SWD_OK;
}

static int program_gpio(void) {
  int rc;
  rc = check_pin_free("TX", TGT_TX_GPIO_ADDR, TGT_TX_PIN);
  if (rc != SWD_OK) return rc;
  rc = check_pin_free("RX", TGT_RX_GPIO_ADDR, TGT_RX_PIN);
  if (rc != SWD_OK) return rc;
  /* TX: push-pull AF, no pull. RX: AF, pull-up (idle-high line). */
  rc = config_af_pin(TGT_TX_GPIO_ADDR, TGT_TX_PIN, 0u);
  if (rc != SWD_OK) return rc;
  rc = config_af_pin(TGT_RX_GPIO_ADDR, TGT_RX_PIN, 1u);
  return rc;
}

static int program_usart(uint32_t kernel_hz) {
  int rc;
  /* Disable first so BRR can be written. */
  rc = swd_mem_write32(TGT_USART_CR1, 0u);
  if (rc != SWD_OK) return rc;
  /* BRR = kernel / baud, oversampling by 16 (CR1.OVER8=0). */
  uint32_t brr = kernel_hz / (uint32_t)TGT_BAUD;
  if (brr == 0) brr = 1;
  rc = swd_mem_write32(TGT_USART_BRR, brr);
  if (rc != SWD_OK) return rc;
  bringup_log("usart: BRR=%lu (kernel=%lu baud=%lu)",
       (unsigned long)brr, (unsigned long)kernel_hz, (unsigned long)TGT_BAUD);
  /* Enable UART, TX, RX. (FIFO left disabled; ISR TXE/RXNE used as in uart.c.) */
  rc = swd_mem_write32(TGT_USART_CR1,
                       TGT_USART_CR1_UE | TGT_USART_CR1_TE | TGT_USART_CR1_RE);
  return rc;
}

/* Transmit `len` bytes from the calculator's USART by writing TDR over SWD
 * (the core is halted, so nothing else is using it). */
static int send_test_pattern(const uint8_t *p, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint32_t isr = 0;
    int spins = 0;
    do {
      if (swd_mem_read32(TGT_USART_ISR, &isr) != SWD_OK) return SWD_ERR_ACK;
      if (++spins > 2000) return SWD_ERR_TIMEOUT;
    } while (!(isr & TGT_USART_ISR_TXE));
    if (swd_mem_write32(TGT_USART_TDR, p[i]) != SWD_OK) return SWD_ERR_ACK;
  }
  return SWD_OK;
}

/* Program BRR from the candidate clocks, verifying each with the board's
 * receive check when one is registered. */
static int program_usart_calibrated(void) {
  static const uint8_t pattern[] = { 0xA5, 0x3C, 0x96 };
  uint32_t cand[8];
  int n = swd_usart_clock_candidates(cand, 8);
  if (n == 0) cand[n++] = (uint32_t)TGT_USART_KERNEL_HZ;

  if (!g_rx_check) return program_usart(cand[0]);

  for (int i = 0; i < n; i++) {
    int rc = program_usart(cand[i]);
    if (rc != SWD_OK) return rc;
    if (send_test_pattern(pattern, sizeof(pattern)) == SWD_OK &&
        g_rx_check(pattern, sizeof(pattern), 30u)) {
      bringup_log("usart: verified at kernel clock %lu Hz", (unsigned long)cand[i]);
      return SWD_OK;
    }
  }
  bringup_log("usart: no clock verified (check the RX wire: calculator TX pad -> bridge RX); using %lu Hz",
              (unsigned long)cand[0]);
  return program_usart(cand[0]);
}

static int program_mpu(void) {
  int rc;
  /* Disable the MPU while reprogramming a region. */
  rc = swd_mem_write32(TGT_MPU_CTRL, 0u);
  if (rc != SWD_OK) return rc;
  /* Select the region. */
  rc = swd_mem_write32(TGT_MPU_RNR, (uint32_t)TGT_MPU_REGION);
  if (rc != SWD_OK) return rc;
  /* Base address (region already selected via RNR, so VALID bit left clear). */
  rc = swd_mem_write32(TGT_MPU_RBAR, (TGT_USART_BASE & ~0x3Fu) | (uint32_t)TGT_MPU_REGION);
  if (rc != SWD_OK) return rc;
  /* Attributes: size, full (priv+unpriv) RW, execute-never, device-typed (S,B). */
  uint32_t rasr = TGT_MPU_RASR_SIZE(TGT_MPU_REGION_SIZE_POW2)
                | TGT_MPU_RASR_AP_FULL
                | TGT_MPU_RASR_XN
                | TGT_MPU_RASR_TEX_DEVICE
                | TGT_MPU_RASR_S
                | TGT_MPU_RASR_B
                | TGT_MPU_RASR_ENABLE;
  rc = swd_mem_write32(TGT_MPU_RASR, rasr);
  if (rc != SWD_OK) return rc;
  /* Re-enable: honour the default memory map for privileged accesses + enable. */
  rc = swd_mem_write32(TGT_MPU_CTRL, TGT_MPU_CTRL_PRIVDEF | TGT_MPU_CTRL_ENABLE);
  if (rc != SWD_OK) return rc;
  bringup_log("mpu: region %u open over 0x%08lx (RASR=0x%08lx)",
       (unsigned)TGT_MPU_REGION, (unsigned long)TGT_USART_BASE, (unsigned long)rasr);
  return SWD_OK;
}

static int resume_core(void) {
  /* Clear C_HALT, keep C_DEBUGEN (leave debug enabled so a re-attach is cheap). */
  return swd_mem_write32(TGT_DHCSR, TGT_DHCSR_DBGKEY | TGT_DHCSR_C_DEBUGEN);
}

int swd_bringup_run(uint32_t *idcode) {
  int rc;
  uint32_t id = 0;

  bringup_log("bringup: connecting over SWD...");
  rc = swd_connect(&id);
  if (rc != SWD_OK) FAIL(BRINGUP_CONNECT, rc);
  bringup_log("bringup: DPIDR=0x%08lx", (unsigned long)id);
  if (idcode) *idcode = id;

  rc = swd_powerup();
  if (rc != SWD_OK) FAIL(BRINGUP_POWERUP, rc);

  rc = swd_select_ahb_ap();
  if (rc != SWD_OK) FAIL(BRINGUP_SELECT_AP, rc);

  rc = halt_core();
  if (rc != SWD_OK) FAIL(BRINGUP_HALT, rc);
  bringup_log("bringup: core halted");

  /* From here on the calculator is halted: every failure must resume it, or
   * the calculator would stay frozen until reset. */
  rc = program_clocks();
  if (rc != SWD_OK) { resume_core(); FAIL(BRINGUP_CLOCKS, rc); }

  rc = program_gpio();
  if (rc != SWD_OK) { resume_core(); FAIL(BRINGUP_GPIO, rc); }

  rc = program_usart_calibrated();
  if (rc != SWD_OK) { resume_core(); FAIL(BRINGUP_USART, rc); }

  rc = program_mpu();
  if (rc != SWD_OK) { resume_core(); FAIL(BRINGUP_MPU, rc); }

  rc = resume_core();
  if (rc != SWD_OK) FAIL(BRINGUP_RESUME, rc);
  bringup_log("bringup: core resumed, USART live");

  return BRINGUP_DONE;
}
