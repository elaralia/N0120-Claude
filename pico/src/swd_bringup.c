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
 *   6. GPIO: MODER/OSPEEDR/PUPDR/AFR for TX and RX
 *   7. USART: CR1=0, BRR, CR1=UE|TE|RE
 *   8. MPU: open one unprivileged RW device region over the USART page
 *   9. resume the core
 */

#include "swd_bringup.h"
#include "swd.h"
#include "target_n0120.h"

#include "pico/stdlib.h"
#include <stdio.h>
#include <stdarg.h>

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

/* Fail helper: log and return the negated step. */
#define FAIL(step, rc) do { \
    bringup_log("bringup: FAIL at step %d (swd rc=%d)", (int)(step), (int)(rc)); \
    return -(int)(step); \
  } while (0)

/* ---- USART kernel-clock measurement (best effort) ---------------------- *
 *
 * On the STM32H7 the USART2/3/4/5/7/8 kernel clock is selected by
 * RCC_D2CCIP2R.USART234578SEL (bits 0..2). Its reset value (0b000) is
 * rcc_pclk1 = APB1 peripheral clock, which is what the NumWorks kernel leaves
 * in place. Deriving PCLK1 exactly means walking SYSCLK -> D1CPRE -> HPRE ->
 * D2PPRE1, and SYSCLK itself from the PLL (HSE * DIVN / (DIVM * DIVP)). That is
 * a lot of silicon-specific arithmetic for a value we can also just measure
 * against a known-good baud, so we take the conservative road:
 *
 *   - If the USART clock mux is NOT the default PCLK1 source, we bail (return 0)
 *     and let the caller use the TGT_USART_KERNEL_HZ macro.
 *   - If it IS PCLK1, we attempt the PLL1 -> PCLK1 computation assuming an 8 MHz
 *     HSE (the common NumWorks reference input). Any field that looks
 *     out-of-range makes us bail to the macro.
 *
 * This is intentionally cautious: a wrong computed clock gives a wrong BRR and a
 * dead link, whereas the macro is a known-tested default. TODO: replace with a
 * true measurement (e.g. time the target's SysTick over SWD) for full accuracy.
 */
uint32_t swd_measure_usart_clock(void) {
  uint32_t d2ccip2r = 0, pllckselr = 0, pll1divr = 0, d1cfgr = 0, d2cfgr = 0;
  if (swd_mem_read32(TGT_RCC_D2CCIP2R, &d2ccip2r) != SWD_OK) return 0;

  /* USART234578SEL = bits [2:0]. 0b000 => rcc_pclk1. Anything else: bail. */
  if ((d2ccip2r & 0x7u) != 0u) {
    bringup_log("usartclk: non-default mux (0x%lx), using macro", (unsigned long)(d2ccip2r & 7u));
    return 0;
  }

  if (swd_mem_read32(TGT_RCC_PLLCKSELR, &pllckselr) != SWD_OK) return 0;
  if (swd_mem_read32(TGT_RCC_PLL1DIVR, &pll1divr) != SWD_OK) return 0;
  if (swd_mem_read32(TGT_RCC_D1CFGR, &d1cfgr) != SWD_OK) return 0;
  if (swd_mem_read32(TGT_RCC_D2CFGR, &d2cfgr) != SWD_OK) return 0;

  /* PLL source: PLLSRC = PLLCKSELR[1:0]. 0b10 = HSE on H7. */
  uint32_t pllsrc = pllckselr & 0x3u;
  if (pllsrc != 0x2u) {
    bringup_log("usartclk: PLL src not HSE (%lu), using macro", (unsigned long)pllsrc);
    return 0;
  }
  /* DIVM1 = PLLCKSELR[9:4]. */
  uint32_t divm1 = (pllckselr >> 4) & 0x3Fu;
  /* DIVN1 = PLL1DIVR[8:0] (value = N-1), DIVP1 = PLL1DIVR[15:9] (value = P-1). */
  uint32_t divn1 = (pll1divr & 0x1FFu) + 1u;
  uint32_t divp1 = ((pll1divr >> 9) & 0x7Fu) + 1u;
  if (divm1 == 0 || divn1 == 0 || divp1 == 0) return 0;

  const uint32_t hse_hz = 8000000u;    /* assumed NumWorks HSE */
  /* pll1_p_ck = HSE / DIVM1 * DIVN1 / DIVP1 (do the mul before div to keep bits).
   * Use 64-bit to avoid overflow: HSE*DIVN1 can exceed 32 bits. */
  uint64_t vco = (uint64_t)hse_hz / divm1 * divn1;
  uint32_t sysclk = (uint32_t)(vco / divp1);

  /* SYSCLK -> D1CPRE (D1CFGR[11:8]) -> HPRE (D1CFGR[3:0]) gives HCLK (=rcc_hclk3). */
  uint32_t d1cpre_f = (d1cfgr >> 8) & 0xFu;
  uint32_t hpre_f   = d1cfgr & 0xFu;
  uint32_t d1cpre = (d1cpre_f < 0x8u) ? 1u : (1u << ((d1cpre_f & 0x7u) + 1u));
  uint32_t hpre   = (hpre_f   < 0x8u) ? 1u : (1u << ((hpre_f   & 0x7u) + 1u));
  uint32_t hclk = sysclk / d1cpre / hpre;

  /* HCLK -> D2PPRE1 (D2CFGR[6:4]) gives PCLK1. */
  uint32_t d2ppre1_f = (d2cfgr >> 4) & 0x7u;
  uint32_t d2ppre1 = (d2ppre1_f < 0x4u) ? 1u : (1u << ((d2ppre1_f & 0x3u) + 1u));
  uint32_t pclk1 = hclk / d2ppre1;

  if (pclk1 < 1000000u || pclk1 > 240000000u) {
    bringup_log("usartclk: computed %lu Hz implausible, using macro", (unsigned long)pclk1);
    return 0;
  }
  bringup_log("usartclk: measured PCLK1 = %lu Hz", (unsigned long)pclk1);
  return pclk1;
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

static int program_gpio(void) {
  int rc;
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

  rc = program_clocks();
  if (rc != SWD_OK) FAIL(BRINGUP_CLOCKS, rc);

  rc = program_gpio();
  if (rc != SWD_OK) FAIL(BRINGUP_GPIO, rc);

  /* Use the measured kernel clock if we could derive it, else the macro. */
  uint32_t kernel = swd_measure_usart_clock();
  if (kernel == 0) kernel = (uint32_t)TGT_USART_KERNEL_HZ;
  rc = program_usart(kernel);
  if (rc != SWD_OK) FAIL(BRINGUP_USART, rc);

  rc = program_mpu();
  if (rc != SWD_OK) FAIL(BRINGUP_MPU, rc);

  rc = resume_core();
  if (rc != SWD_OK) FAIL(BRINGUP_RESUME, rc);
  bringup_log("bringup: core resumed, USART live");

  return BRINGUP_DONE;
}
