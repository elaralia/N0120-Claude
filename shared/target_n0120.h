/* target_n0120.h — NumWorks N0120 (STM32H7, Cortex-M7) register map and the
 * *configurable* UART bring-up parameters.
 *
 * IMPORTANT — why this file is shared
 * -----------------------------------
 * The N0120 runs third-party apps unprivileged, behind an MPU that makes
 * peripheral registers privileged-only (see docs/architecture.md). A normal
 * EADK app therefore cannot, by itself, turn a USART on. In this project the
 * Pi Pico W — wired to the calculator's SWD port — does the privileged work
 * over the debug link: it enables the USART clock, muxes the GPIO pins, sets
 * the baud rate, and opens one MPU region so the unprivileged app may touch the
 * USART data registers. The app then does ordinary polled TX/RX.
 *
 * Because the Pico *programs* these registers and the app *uses* them, the two
 * must agree on every address, pin and bit. They do by both including this one
 * header. Change a value here, rebuild both sides, and re-wire to match.
 *
 * None of the N0120 schematics are public. The defaults below are a sane,
 * collision-free choice (USART3 on PD8/PD9), NOT a confirmed factory pinout.
 * Pick the STM32 pins you actually wired the Pico's UART to, set them here,
 * and wire Pico-TX -> STM32-RX, Pico-RX -> STM32-TX, common ground.
 *
 * All addresses are from ST RM0468 (STM32H72x/73x reference manual).
 */

#ifndef TARGET_N0120_H
#define TARGET_N0120_H

#include <stdint.h>

/* ============================ USER CONFIG ============================= *
 * Edit this block. Everything below it is derived or fixed silicon.      */

/* --- Which USART, and on which pins ---------------------------------- *
 * Default: UART7, TX=PB4, RX=PB3, alternate function AF11.
 *
 * Why PB3/PB4 are the best pins on the N0120:
 *   Because the Pico brings the USART up over SWD, we are NOT limited to a
 *   factory UART pad -- any GPIO with a USART AF works, as long as it is
 *   physically reachable AND not already driven by the kernel. On the N0120
 *   the only pin pair that is *guaranteed* free at runtime is the JTAG group:
 *     - PB3 = JTDO/SWO, PB4 = NJTRST, PA15 = JTDI.
 *   The calculator debugs over SWD (PA13/PA14), so the JTAG pins sit idle.
 *   PA15 is out (it is a keyboard row), leaving PB3 + PB4. Neither is in the
 *   keyboard matrix (cols PC1/4/5/6/9/11, rows PA0/1/2/3/6/7/8/10/15), neither
 *   is a QUADSPI/OCTOSPI pin (external flash), and -- because PB3 is physically
 *   broken out as the JTDO pad in the SWD debug block (ayabusa.dev teardown) --
 *   the LCD's 16-bit FMC data bus must be routed on the other FMC-capable pins
 *   (PD8/PD9/PD10...), not PB3/PB4. UART7 maps to PB3(RX)/PB4(TX) at AF11 on
 *   every classic STM32H7 (H72x/H73x included; verified against the ST AF
 *   table). Best of all, PB3 is right in the pad cluster you already solder for
 *   SWD, so TX/RX can share that connector.
 *
 * ACTION REQUIRED: confirm PB4 (NJTRST) is physically reachable on your unit.
 *   The teardown clearly shows SWDIO/SWCLK/JTDO/NRST on the debug block; NJTRST
 *   may or may not be broken out. If PB4 is NOT reachable, see the candidate
 *   table in docs/pinout.md and pick another TX pin on the SAME USART, or fall
 *   back to a different instance. Avoid PD8/PD9 unless you have ruled out that
 *   the N0120 uses them as LCD FMC_D13/D14.
 *
 * Candidate pin pairs (see docs/pinout.md for the full matrix):
 *   UART7  RX=PB3  TX=PB4   AF11   <-- default: JTAG pins, free in SWD mode
 *   UART7  RX=PB3  TX=PE8   AF7/11 if PB4 unreachable but PE8 is
 *   USART2 RX=PD6  TX=PD5   AF7    if port D is reachable and free
 *   USART3 RX=PD9  TX=PD8   AF7    WARNING: likely LCD FMC data on N0120       */
#define TGT_USART                 TGT_UART7_ID

#define TGT_TX_PORT               TGT_GPIOB
#define TGT_TX_PIN                4          /* PB4 = NJTRST, UART7_TX AF11 */
#define TGT_RX_PORT               TGT_GPIOB
#define TGT_RX_PIN                3          /* PB3 = JTDO,   UART7_RX AF11 */
#define TGT_GPIO_AF               11         /* AF11 => UART7/UART8 on H7   */

/* --- Baud rate ------------------------------------------------------- *
 * BRR = USART_kernel_clock / baud  (oversampling by 16, the reset value).
 *
 * The N0120 kernel has already configured the PLLs by the time our app runs,
 * and that clock tree is not documented publicly. TGT_USART_KERNEL_HZ is
 * therefore a *tuning* value, not a measured constant. If the Pico sees
 * garbage, the kernel clock guess is wrong: the Pico can also read the live
 * RCC registers over SWD to compute it (see pico/src/swd_bringup.c,
 * swd_measure_usart_clock()), which overrides this default when it succeeds.
 *
 * 115200 baud is the debugprobe/picoprobe convention. Drop to 9600 if you
 * want maximum tolerance to a wrong clock estimate while bringing the link up.*/
#define TGT_BAUD                  115200u
#define TGT_USART_KERNEL_HZ       100000000u  /* initial guess: 100 MHz */

/* --- MPU window the Pico opens for the app --------------------------- *
 * The last public NumWorks kernel programs MPU regions 0..7 and explicitly
 * leaves region 7 DISABLED ("empty sector ... override the bootloader").
 * We reuse that free slot so we don't clobber a live region. The region is
 * made unprivileged read/write, device-typed, execute-never, and just large
 * enough to cover the chosen USART's 1 KiB peripheral page.               */
#define TGT_MPU_REGION            7u
#define TGT_MPU_REGION_SIZE_POW2  9u   /* 2^(9+1)=1024 bytes, covers one USART */

/* ========================= FIXED SILICON ============================= *
 * Do not edit below unless porting to a different STM32 family.          */

/* ---- RCC ---- */
#define TGT_RCC_BASE              0x58024400u
#define TGT_RCC_AHB4ENR           (TGT_RCC_BASE + 0xE0u) /* GPIO port clocks  */
#define TGT_RCC_APB1LENR          (TGT_RCC_BASE + 0xE8u) /* USART2/3,UART4..8 */
#define TGT_RCC_APB2ENR           (TGT_RCC_BASE + 0xF0u) /* USART1,USART6     */
#define TGT_RCC_D1CFGR            (TGT_RCC_BASE + 0x18u)
#define TGT_RCC_D2CFGR            (TGT_RCC_BASE + 0x1Cu)
#define TGT_RCC_PLLCKSELR         (TGT_RCC_BASE + 0x28u)
#define TGT_RCC_PLL1DIVR          (TGT_RCC_BASE + 0x30u)
#define TGT_RCC_D2CCIP2R          (TGT_RCC_BASE + 0x54u) /* USART clock mux   */

/* ---- GPIO ---- */
#define TGT_GPIO_BASE             0x58020000u
#define TGT_GPIO_STRIDE           0x400u
#define TGT_GPIOA                 0u
#define TGT_GPIOB                 1u
#define TGT_GPIOC                 2u
#define TGT_GPIOD                 3u
#define TGT_GPIOE                 4u
#define TGT_GPIOF                 5u
#define TGT_GPIOG                 6u
#define TGT_GPIOH                 7u
#define TGT_GPIO_ADDR(port)       (TGT_GPIO_BASE + (uint32_t)(port) * TGT_GPIO_STRIDE)
#define TGT_GPIO_MODER_OFF        0x00u
#define TGT_GPIO_OTYPER_OFF       0x04u
#define TGT_GPIO_OSPEEDR_OFF      0x08u
#define TGT_GPIO_PUPDR_OFF        0x0Cu
#define TGT_GPIO_IDR_OFF          0x10u
#define TGT_GPIO_AFRL_OFF         0x20u
#define TGT_GPIO_AFRH_OFF         0x24u

/* ---- USART instances ---- */
#define TGT_USART1_ID             1u
#define TGT_USART2_ID             2u
#define TGT_USART3_ID             3u
#define TGT_UART4_ID              4u
#define TGT_UART5_ID              5u
#define TGT_USART6_ID             6u
#define TGT_UART7_ID              7u
#define TGT_UART8_ID              8u

/* Base address and the RCC enable (register,bit) for every instance.
 * Selected by TGT_USART through the macros just below. */
#define TGT_USART1_BASE   0x40011000u
#define TGT_USART2_BASE   0x40004400u
#define TGT_USART3_BASE   0x40004800u
#define TGT_UART4_BASE    0x40004C00u
#define TGT_UART5_BASE    0x40005000u
#define TGT_USART6_BASE   0x40011400u
#define TGT_UART7_BASE    0x40007800u
#define TGT_UART8_BASE    0x40007C00u

/* Resolve the selected instance to a base address. */
#if   TGT_USART == TGT_USART1_ID
#  define TGT_USART_BASE      TGT_USART1_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB2ENR
#  define TGT_USART_EN_BIT    4u
#elif TGT_USART == TGT_USART2_ID
#  define TGT_USART_BASE      TGT_USART2_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    17u
#elif TGT_USART == TGT_USART3_ID
#  define TGT_USART_BASE      TGT_USART3_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    18u
#elif TGT_USART == TGT_UART4_ID
#  define TGT_USART_BASE      TGT_UART4_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    19u
#elif TGT_USART == TGT_UART5_ID
#  define TGT_USART_BASE      TGT_UART5_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    20u
#elif TGT_USART == TGT_USART6_ID
#  define TGT_USART_BASE      TGT_USART6_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB2ENR
#  define TGT_USART_EN_BIT    5u
#elif TGT_USART == TGT_UART7_ID
#  define TGT_USART_BASE      TGT_UART7_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    30u
#elif TGT_USART == TGT_UART8_ID
#  define TGT_USART_BASE      TGT_UART8_BASE
#  define TGT_USART_EN_REG    TGT_RCC_APB1LENR
#  define TGT_USART_EN_BIT    31u
#else
#  error "TGT_USART must be one of TGT_USART1_ID..TGT_UART8_ID"
#endif

/* USART register offsets (H7 FIFO USART, RM0468 §55.8). */
#define TGT_USART_CR1_OFF   0x00u
#define TGT_USART_CR2_OFF   0x04u
#define TGT_USART_CR3_OFF   0x08u
#define TGT_USART_BRR_OFF   0x0Cu
#define TGT_USART_ISR_OFF   0x1Cu
#define TGT_USART_ICR_OFF   0x20u
#define TGT_USART_RDR_OFF   0x24u
#define TGT_USART_TDR_OFF   0x28u

#define TGT_USART_CR1    (TGT_USART_BASE + TGT_USART_CR1_OFF)
#define TGT_USART_BRR    (TGT_USART_BASE + TGT_USART_BRR_OFF)
#define TGT_USART_ISR    (TGT_USART_BASE + TGT_USART_ISR_OFF)
#define TGT_USART_ICR    (TGT_USART_BASE + TGT_USART_ICR_OFF)
#define TGT_USART_RDR    (TGT_USART_BASE + TGT_USART_RDR_OFF)
#define TGT_USART_TDR    (TGT_USART_BASE + TGT_USART_TDR_OFF)

/* CR1 bits */
#define TGT_USART_CR1_UE      (1u << 0)
#define TGT_USART_CR1_RE      (1u << 2)
#define TGT_USART_CR1_TE      (1u << 3)
#define TGT_USART_CR1_FIFOEN  (1u << 29)
/* ISR bits (FIFO names) */
#define TGT_USART_ISR_RXNE    (1u << 5)   /* RXFNE: RX FIFO not empty */
#define TGT_USART_ISR_TC      (1u << 6)
#define TGT_USART_ISR_TXE     (1u << 7)   /* TXFNF: TX FIFO not full  */

/* ---- GPIO addresses for the chosen TX/RX pins ---- */
#define TGT_TX_GPIO_ADDR   TGT_GPIO_ADDR(TGT_TX_PORT)
#define TGT_RX_GPIO_ADDR   TGT_GPIO_ADDR(TGT_RX_PORT)
/* AFR[pin<8 ? L : H], 4 bits per pin. */
#define TGT_AFR_OFF(pin)   ((pin) < 8 ? TGT_GPIO_AFRL_OFF : TGT_GPIO_AFRH_OFF)
#define TGT_AFR_SHIFT(pin) (((pin) & 7u) * 4u)

/* ---- Cortex-M7 MPU (PMSAv7), fixed by the architecture ---- */
#define TGT_MPU_TYPE   0xE000ED90u
#define TGT_MPU_CTRL   0xE000ED94u
#define TGT_MPU_RNR    0xE000ED98u
#define TGT_MPU_RBAR   0xE000ED9Cu
#define TGT_MPU_RASR   0xE000EDA0u
/* CTRL bits */
#define TGT_MPU_CTRL_ENABLE     (1u << 0)
#define TGT_MPU_CTRL_PRIVDEF    (1u << 2)
/* RASR fields */
#define TGT_MPU_RASR_ENABLE     (1u << 0)
#define TGT_MPU_RASR_SIZE(p)    ((uint32_t)(p) << 1)   /* region=2^(p+1) */
#define TGT_MPU_RASR_AP_FULL    (3u << 24)             /* priv+unpriv RW   */
#define TGT_MPU_RASR_XN         (1u << 28)
#define TGT_MPU_RASR_TEX_DEVICE (0u << 19)             /* TEX=0,S=1,C=0,B=1 */
#define TGT_MPU_RASR_S          (1u << 18)
#define TGT_MPU_RASR_B          (1u << 16)

/* ---- Cortex-M7 core debug (used by the Pico over SWD) ---- */
#define TGT_DHCSR   0xE000EDF0u
#define TGT_DCRSR   0xE000EDF4u
#define TGT_DCRDR   0xE000EDF8u
#define TGT_DEMCR   0xE000EDFCu
#define TGT_DHCSR_DBGKEY   0xA05F0000u
#define TGT_DHCSR_C_DEBUGEN (1u << 0)
#define TGT_DHCSR_C_HALT    (1u << 1)
#define TGT_DHCSR_S_HALT    (1u << 17)

#endif /* TARGET_N0120_H */
