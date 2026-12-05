/* Host unit test for pico/src/swd_bringup.c — no SDK, no hardware.
 *   cc -std=gnu11 -Wall -Wextra -Itest/shim -I../shared -Isrc test/test_bringup.c src/swd_bringup.c -o /tmp/test_bringup && /tmp/test_bringup
 *
 * Runs the real bring-up against a fake STM32H725 behind a fake SWD link,
 * clocked like the community N0120 CubeMX config (25 MHz HSE, PLL1 193.75 MHz),
 * whose USART only "reaches" the bridge when BRR matches its real clock.
 * Checks: kernel-clock candidates for both plausible crystals, baud
 * calibration, USART1 on PB6/PB7 AF7, the refusal to re-mux a pin already on
 * another alternate function (PB6 as the external flash chip select), and that
 * the calculator is resumed on every path.
 */
#include <stdio.h>
#include <string.h>
#include "swd.h"
#include "swd_bringup.h"
#include "target_n0120.h"

#define NREG 64
static uint32_t addrs[NREG], vals[NREG]; static int nregs;
static uint32_t *reg(uint32_t a) {
  for (int i = 0; i < nregs; i++) if (addrs[i] == a) return &vals[i];
  addrs[nregs] = a; vals[nregs] = 0; return &vals[nregs++];
}
static uint32_t true_kernel_hz;     /* the clock the fake USART really runs at */
static uint8_t tx_log[16]; static int tx_n; static int halted;
static int resumed;

int swd_connect(uint32_t *id) { *id = 0x6BA02477u; return SWD_OK; }
int swd_powerup(void) { return SWD_OK; }
int swd_select_ahb_ap(void) { return SWD_OK; }
int swd_mem_read32(uint32_t a, uint32_t *v) {
  if (a == TGT_DHCSR) { *v = halted ? TGT_DHCSR_S_HALT : 0; return SWD_OK; }
  if (a == TGT_USART_ISR) { *v = TGT_USART_ISR_TXE | TGT_USART_ISR_TC; return SWD_OK; }
  *v = *reg(a); return SWD_OK;
}
int swd_mem_write32(uint32_t a, uint32_t v) {
  if (a == TGT_DHCSR) { halted = (v & TGT_DHCSR_C_HALT) != 0; if (!halted) resumed = 1; return SWD_OK; }
  if (a == TGT_USART_TDR) { if (tx_n < 16) tx_log[tx_n++] = (uint8_t)v; return SWD_OK; }
  *reg(a) = v; return SWD_OK;
}
int swd_mem_rmw32(uint32_t a, uint32_t clr, uint32_t set) {
  uint32_t v; swd_mem_read32(a, &v); return swd_mem_write32(a, (v & ~clr) | set);
}
void compat_busy_wait_us(uint32_t us) { (void)us; }
void compat_sleep_ms(uint32_t ms) { (void)ms; }

/* The bridge "receives" the pattern only if BRR matches the real clock (±2%). */
static int rx_checks;
static bool fake_rx(const uint8_t *p, size_t len, uint32_t t) {
  (void)t; rx_checks++;
  uint32_t brr = *reg(TGT_USART_BRR);
  uint32_t want = true_kernel_hz / TGT_BAUD;
  bool baud_ok = brr * 100 >= want * 98 && brr * 100 <= want * 102;
  bool sent = tx_n >= (int)len && memcmp(tx_log + tx_n - len, p, len) == 0;
  tx_n = 0;
  return baud_ok && sent;
}
static void quiet(const char *l) { (void)l; }
static void loud(const char *l) { printf("    log: %s\n", l); }

static void setup_n0120_clocks(uint32_t usart_kernel_real) {
  nregs = 0; tx_n = 0; halted = 0; resumed = 0; rx_checks = 0;
  /* community .ioc: HSE 25 MHz, DIVM1=4, DIVN1=31, DIVP1=1 -> 193.75 MHz;
   * SYSCLK = PLL1 (SWS=3), D1CPRE /1, HPRE /2, D2PPRE1 /2, D2PPRE2 /2 */
  *reg(TGT_RCC_BASE + 0x10u) = 3u << 3;
  *reg(TGT_RCC_PLLCKSELR) = (4u << 4) | 2u;
  *reg(TGT_RCC_PLL1DIVR) = (31u - 1u) | ((1u - 1u) << 9);
  *reg(TGT_RCC_D1CFGR) = 0x8u;                 /* HPRE field 8 = /2 */
  *reg(TGT_RCC_D2CFGR) = (4u << 8) | (4u << 4); /* D2PPRE2, D2PPRE1 = /2 */
  *reg(TGT_RCC_D2CCIP2R) = 0;                   /* USART16SEL = pclk2 */
  true_kernel_hz = usart_kernel_real;
}

static int fails;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { printf("FAIL " __VA_ARGS__); fails++; } printf("\n"); } while (0)

int main(void) {
  uint32_t c[8];
  /* 1. candidates: 25 MHz crystal first -> 193.75/2/2 = 48.4375 MHz PCLK2 */
  setup_n0120_clocks(48437500u);
  int n = swd_usart_clock_candidates(c, 8);
  printf("candidates:"); for (int i = 0; i < n; i++) printf(" %lu", (unsigned long)c[i]); printf("\n");
  CHECK(n >= 3 && c[0] == 48437500u, "first candidate is PCLK2 for a 25 MHz crystal");
  CHECK(c[1] == 15500000u, "8 MHz-crystal variant present (15.5 MHz)");

  /* 2. full bring-up, real clock = 25 MHz-crystal value: verified first try */
  setup_n0120_clocks(48437500u);
  swd_bringup_set_log(quiet);
  swd_bringup_set_rx_check(fake_rx);
  uint32_t id;
  int rc = swd_bringup_run(&id);
  CHECK(rc == BRINGUP_DONE && rx_checks == 1, "bring-up OK, baud verified on first candidate");
  CHECK(*reg(TGT_USART_BRR) == 48437500u / TGT_BAUD, "BRR = %lu", (unsigned long)*reg(TGT_USART_BRR));
  uint32_t moder = *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_MODER_OFF);
  uint32_t afrl  = *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_AFRL_OFF);
  CHECK(((moder >> 12) & 3) == 2 && ((moder >> 14) & 3) == 2, "PB6/PB7 switched to alternate function");
  CHECK(((afrl >> 24) & 0xF) == 7 && ((afrl >> 28) & 0xF) == 7, "PB6/PB7 on AF7 (USART1)");
  CHECK((*reg(TGT_RCC_APB2ENR) >> 4) & 1, "USART1 clock enabled (APB2ENR bit 4)");
  CHECK(resumed && !halted, "calculator resumed");

  /* 3. real crystal is 8 MHz: falls through to the second candidate */
  setup_n0120_clocks(15500000u);
  rc = swd_bringup_run(&id);
  CHECK(rc == BRINGUP_DONE && rx_checks == 2 && *reg(TGT_USART_BRR) == 15500000u / TGT_BAUD,
        "8 MHz crystal: verified on second candidate (BRR %lu)", (unsigned long)*reg(TGT_USART_BRR));

  /* 4. PB6 is the external flash chip select (AF10): refuse, resume, leave it */
  setup_n0120_clocks(48437500u);
  *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_MODER_OFF) = 2u << 12;          /* PB6 = AF mode */
  *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_AFRL_OFF)  = 10u << 24;         /* AF10 */
  swd_bringup_set_log(loud);
  rc = swd_bringup_run(&id);
  swd_bringup_set_log(quiet);
  CHECK(rc == -BRINGUP_GPIO, "flash-CS PB6: bring-up refused at GPIO step");
  CHECK(((*reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_AFRL_OFF) >> 24) & 0xF) == 10, "PB6 left on AF10");
  CHECK(resumed && !halted, "calculator resumed after refusal (not left frozen)");

  /* 5. PB6/PB7 already USART1 (factory console): accepted */
  setup_n0120_clocks(48437500u);
  *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_MODER_OFF) = (2u << 12) | (2u << 14);
  *reg(TGT_GPIO_ADDR(TGT_GPIOB) + TGT_GPIO_AFRL_OFF)  = (7u << 24) | (7u << 28);
  rc = swd_bringup_run(&id);
  CHECK(rc == BRINGUP_DONE, "pins already on AF7 (console): accepted");

  /* 6. RX wire missing: nothing verifies, still completes and resumes */
  setup_n0120_clocks(1u);   /* no candidate matches */
  rc = swd_bringup_run(&id);
  CHECK(rc == BRINGUP_DONE && resumed && *reg(TGT_USART_BRR) == 48437500u / TGT_BAUD,
        "no clock verified: falls back to best guess and resumes");

  printf(fails ? "\n%d FAILURES\n" : "\nALL PASS\n", fails);
  return fails != 0;
}
