#include "uart.h"
#include "target_n0120.h"
#include <eadk.h>

/* Memory-mapped register helpers. volatile so the compiler never caches or
 * reorders peripheral accesses. */
static inline volatile uint32_t *reg(uint32_t addr) {
  return (volatile uint32_t *)(uintptr_t)addr;
}

#define USART_CR2      (TGT_USART_BASE + TGT_USART_CR2_OFF)
#define USART_CR3      (TGT_USART_BASE + TGT_USART_CR3_OFF)
#define USART_GTPR     (TGT_USART_BASE + 0x10u)
#define CR2_SWAP       (1u << 15)   /* TX/RX pins swapped */
#define CR3_HDSEL      (1u << 3)    /* single-wire half-duplex */
#define ISR_BUSY       (1u << 16)   /* a byte is being received */

/* ---- bring-up, and bringing it back after sleep ---------------------------
 * The bootloader sets USART1 up and opens MPU windows for it. Epsilon's sleep
 * (closed-source kernel) can turn USART1 off: its clock gated or the
 * peripheral reset, and possibly PB6/PB7 put back to analog. A bootloader
 * from this repository newer than 5607bde also opens windows over the RCC
 * clock enables and GPIOB (MPU regions 9 and 10) and leaves 0x5A in GTPR as
 * a marker, so the app can redo the bring-up itself. */
#define BOOT_MARK      0x5Au
#define BOOT_BRR       1172u        /* what the bootloader writes: 115200 baud */
#define RCC_AHB4ENR    0x580244E0u  /* bit 1: GPIOB clock */
#define RCC_APB2ENR    0x580244F0u  /* bit 4: USART1 clock */
#define GPIOB_BASE     0x58020400u

#ifndef UART_SINGLE_WIRE_DEFAULT    /* make SINGLE_WIRE=1 sets this to 1 */
#define UART_SINGLE_WIRE_DEFAULT 0
#endif

static int      s_windows = -1;     /* 1: RCC/GPIOB windows are open */
static int      s_mode = -1;        /* 1: single wire, 0: two wires */
static unsigned s_restores;
static uint64_t s_last_check;

static bool usart_alive(void) {
  uint32_t cr1 = *reg(TGT_USART_CR1);
  return cr1 != 0u && cr1 != 0xFFFFFFFFu && (cr1 & TGT_USART_CR1_UE) != 0u;
}

static uint32_t gpiob(uint32_t off) { return *reg(GPIOB_BASE + off); }
static void gpiob_set(uint32_t off, uint32_t mask, uint32_t val) {
  *reg(GPIOB_BASE + off) = (gpiob(off) & ~mask) | val;
}

/* PB6/PB7 as the bootloader leaves them. Two wires: both AF7. Single wire:
 * PB6 analog, PB7 AF7 open-drain. Pull-up on PB7, high speed. */
static void pins_setup(int single) {
  *reg(RCC_AHB4ENR) |= 1u << 1;
  (void)*reg(RCC_AHB4ENR);
  gpiob_set(TGT_GPIO_AFRL_OFF, 0xFFu << 24, 0x77u << 24);
  gpiob_set(TGT_GPIO_OSPEEDR_OFF, 0xFu << 12, 0xFu << 12);
  gpiob_set(TGT_GPIO_PUPDR_OFF, 0xFu << 12, 0x4u << 12);
  gpiob_set(TGT_GPIO_OTYPER_OFF, 1u << 7, single ? (1u << 7) : 0u);
  gpiob_set(TGT_GPIO_MODER_OFF, 0xFu << 12, (single ? 0xBu : 0xAu) << 12);
}

static bool pins_ok(int single) {
  uint32_t moder = (gpiob(TGT_GPIO_MODER_OFF) >> 12) & 0xFu;
  uint32_t af = (gpiob(TGT_GPIO_AFRL_OFF) >> 24) & 0xFFu;
  return moder == (single ? 0xBu : 0xAu) && af == 0x77u;
}

static void usart_setup(int single) {
  *reg(RCC_APB2ENR) |= 1u << 4;
  (void)*reg(RCC_APB2ENR);
  *reg(TGT_USART_CR1) = 0u;                 /* BRR, CR2, CR3 need UE=0 */
  *reg(TGT_USART_BRR) = BOOT_BRR;
  uint32_t cr2 = *reg(USART_CR2) & ~CR2_SWAP;
  uint32_t cr3 = *reg(USART_CR3) & ~CR3_HDSEL;
  *reg(USART_CR2) = single ? (cr2 | CR2_SWAP) : cr2;
  *reg(USART_CR3) = single ? (cr3 | CR3_HDSEL) : cr3;
  *reg(USART_GTPR) = BOOT_MARK;
  *reg(TGT_USART_ICR) = 0xFFFFFFFFu;
  *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE;
  *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE |
                        TGT_USART_CR1_UE;
}

/* Which wiring to restore when the USART lost its own settings: what we saw
 * earlier in this run, else PB7 still open-drain (single wire) or PB6 still
 * AF (two wires), else the build default. */
static int guess_mode(void) {
  if (s_mode >= 0) return s_mode;
  if (*reg(USART_CR3) & CR3_HDSEL) return 1;
  if (gpiob(TGT_GPIO_OTYPER_OFF) & (1u << 7)) return 1;
  if (((gpiob(TGT_GPIO_MODER_OFF) >> 12) & 0x3u) == 0x2u) return 0;
  return UART_SINGLE_WIRE_DEFAULT;
}

/* Check the USART and bring it back if sleep turned it off. With the clock
 * gated every USART register reads 0, which is how "dead" shows up.
 *
 * If the USART is dead and no marker was seen (a bootloader without the
 * RCC/GPIOB windows, or the marker wiped with the rest), the restore is
 * tried anyway: with an old bootloader that write faults, Epsilon resets,
 * and the bootloader's own bring-up runs again, which also fixes it. */
static void uart_ensure(void) {
  if (usart_alive()) {
    if ((*reg(USART_GTPR) & 0xFFu) == BOOT_MARK) s_windows = 1;
    s_mode = (*reg(USART_CR3) & CR3_HDSEL) ? 1 : 0;
    if (s_windows == 1 && !pins_ok(s_mode)) {
      pins_setup(s_mode);
      s_restores++;
    }
    /* Without the FIFO, RDR holds one byte (~87 us at 115200), so polling
     * overruns after the first byte of every frame. FIFOEN needs UE=0. */
    if ((*reg(TGT_USART_CR1) & TGT_USART_CR1_FIFOEN) == 0u) {
      *reg(TGT_USART_CR1) = 0u;
      *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE;
      *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE |
                            TGT_USART_CR1_UE;
      *reg(TGT_USART_ICR) = 0xFu;
    }
    return;
  }
  /* Dead. Clock first, so the registers (if kept) can be read back. */
  *reg(RCC_APB2ENR) |= 1u << 4;
  (void)*reg(RCC_APB2ENR);
  int single = guess_mode();
  pins_setup(single);
  usart_setup(single);
  s_mode = single;
  s_windows = 1;
  s_restores++;
}

/* At most every 200 ms, from the read and send paths. */
static void uart_ensure_sometimes(void) {
  uint64_t now = eadk_timing_millis();
  if (now - s_last_check < 200u) return;
  s_last_check = now;
  uart_ensure();
}

static unsigned s_times = 1;

unsigned uart_speed(void) { return s_times; }

void uart_set_speed(unsigned times) {
  uint32_t cr1 = *reg(TGT_USART_CR1);
  uint64_t t0 = eadk_timing_millis();
  while ((*reg(TGT_USART_ISR) & TGT_USART_ISR_TC) == 0u && eadk_timing_millis() - t0 < 20u) {}
  *reg(TGT_USART_CR1) = cr1 & ~TGT_USART_CR1_UE;    /* BRR needs UE=0 */
  *reg(TGT_USART_BRR) = (BOOT_BRR + times / 2u) / times;
  *reg(TGT_USART_ICR) = 0xFFFFFFFFu;
  *reg(TGT_USART_CR1) = cr1 | TGT_USART_CR1_UE;
  s_times = times;
}

bool uart_present(void) {
  /* The MPU window (opened by the bootloader or the bridge) makes the USART
   * page unprivileged-RW. Note: if the window is NOT open, the first read
   * faults and the OS restarts. There is no portable way to probe a
   * forbidden address without a fault handler, which EADK apps do not get. */
  uart_ensure();
  s_last_check = eadk_timing_millis();
  if (!usart_alive()) return false;
  /* An app closed with Home during a fast transfer leaves its speed behind. */
  if (s_times == 1 && *reg(TGT_USART_BRR) != BOOT_BRR && *reg(TGT_USART_BRR) <= BOOT_BRR / 2u + 1u)
    uart_set_speed(1);
  return true;
}

unsigned uart_restores(void) { return s_restores; }

bool uart_single_wire(void) {
  return (*reg(USART_CR3) & CR3_HDSEL) != 0u;
}

/* ---- receive: hardware FIFO, plus bytes put aside while sending ---- */
#define STASH 1024u
static uint8_t  s_stash[STASH];
static uint16_t s_head, s_tail;

static void stash_put(uint8_t b) {
  uint16_t next = (uint16_t)((s_head + 1u) % STASH);
  if (next == s_tail) return;               /* full: drop, the CRC catches it */
  s_stash[s_head] = b;
  s_head = next;
}

static int hw_read_byte(uint8_t *out) {
  uint32_t isr = *reg(TGT_USART_ISR);
  if (isr & 0xFu) *reg(TGT_USART_ICR) = 0xFu;   /* PE/FE/NE/ORE: clear so RX keeps going */
  if ((isr & TGT_USART_ISR_RXNE) == 0u) {
    return 0;
  }
  *out = (uint8_t)(*reg(TGT_USART_RDR) & 0xFFu);
  return 1;
}

int uart_read_byte(uint8_t *out) {
  uart_ensure_sometimes();
  if (s_tail != s_head) {
    *out = s_stash[s_tail];
    s_tail = (uint16_t)((s_tail + 1u) % STASH);
    return 1;
  }
  return hw_read_byte(out);
}

void uart_flush_rx(void) {
  uint8_t tmp;
  int guard = 4096;
  s_tail = s_head;
  while (guard-- > 0 && hw_read_byte(&tmp)) {
    /* discard */
  }
}

/* ---- transmit ---- */
void uart_write_byte(uint8_t b) {
  /* Wait for room in the TX FIFO. A byte takes 87 us; if there is no room
   * after 20 ms the USART is off (sleep gates its clock, and then ISR reads
   * 0 forever), so bring it back once, then give up on this byte. */
  for (int attempt = 0; attempt < 2; attempt++) {
    uint64_t t0 = eadk_timing_millis();
    while ((*reg(TGT_USART_ISR) & TGT_USART_ISR_TXE) == 0u) {
      if (eadk_timing_millis() - t0 > 20u) break;
    }
    if (*reg(TGT_USART_ISR) & TGT_USART_ISR_TXE) {
      *reg(TGT_USART_TDR) = (uint32_t)b;
      return;
    }
    uart_ensure();
  }
}

void uart_write(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uart_write_byte(data[i]);
  }
}

static void wait_tc(void) {
  uint64_t t0 = eadk_timing_millis();
  while ((*reg(TGT_USART_ISR) & TGT_USART_ISR_TC) == 0u) {
    if (eadk_timing_millis() - t0 > 20u) return;
  }
}

/* ---- single wire ----------------------------------------------------------
 * The single-wire bootloader sets USART1 to half-duplex (CR3.HDSEL) with TX
 * and RX swapped (CR2.SWAP), so PB7, the RX pad, carries both directions as
 * an open-drain line. Both ends hear everything on it, their own bytes too.
 * A send therefore waits for the line to be quiet (keeping whatever the
 * bridge sent meanwhile), sends one byte at a time and checks its echo, and
 * on a mismatch jams the line, backs off 6-14 ms and tries again. The
 * bridge backs off longer (20-40 ms), so the calculator retries first. */
#define SW_TRIES 6

static int      s_echo = -1;     /* does the receiver hear our own bytes? */
static unsigned s_collisions;

static void sw_wait_idle(void) {
  uint64_t start = eadk_timing_millis(), last = start;
  for (;;) {
    uint8_t b;
    bool got = false;
    while (hw_read_byte(&b)) { stash_put(b); got = true; }
    uint64_t now = eadk_timing_millis();
    if (got || (*reg(TGT_USART_ISR) & ISR_BUSY)) last = now;
    if (now - last >= 3u) return;           /* >= 2 ms quiet */
    if (now - start >= 300u) return;         /* never quiet: try anyway */
  }
}

/* Read one byte within ~3 ms. */
static bool read_echo(uint8_t *out) {
  uint64_t t0 = eadk_timing_millis();
  while (!hw_read_byte(out)) {
    if (eadk_timing_millis() - t0 > 3u) return false;
  }
  return true;
}

static void sw_probe_echo(void) {
  /* 0xFF is a lone start bit on the wire; the bridge's decoder ignores it. */
  for (int i = 0; i < 3 && s_echo != 1; i++) {
    sw_wait_idle();
    uart_write_byte(0xFFu);
    uint8_t e;
    s_echo = (read_echo(&e) && e == 0xFFu) ? 1 : 0;
    wait_tc();
  }
}

static bool sw_send_once(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uart_write_byte(data[i]);
    if (s_echo == 1) {
      uint8_t e;
      if (!read_echo(&e) || e != data[i]) return false;
    }
  }
  wait_tc();
  return true;
}

static void sw_recover(void) {
  wait_tc();
  uart_write_byte(0x00u);                   /* jam: make sure the bridge sees it */
  uart_write_byte(0x00u);
  wait_tc();
  uint8_t b;
  uint64_t start = eadk_timing_millis(), quiet = start;
  for (;;) {                                /* discard until quiet for 3 ms */
    uint64_t now = eadk_timing_millis();
    if (hw_read_byte(&b) || (*reg(TGT_USART_ISR) & ISR_BUSY)) quiet = now;
    else if (now - quiet >= 3u) break;
    if (now - start >= 100u) break;
  }
  uint64_t until = eadk_timing_millis() + 6u + (eadk_random() % 9u);
  while (eadk_timing_millis() < until) {
    while (hw_read_byte(&b)) stash_put(b);
  }
}

bool uart_send_frame(const uint8_t *data, size_t len) {
  uart_ensure_sometimes();
  if (!uart_single_wire()) {
    uart_write(data, len);
    return true;
  }
  if (s_echo < 0) sw_probe_echo();
  for (int i = 0; i < SW_TRIES; i++) {
    sw_wait_idle();
    if (sw_send_once(data, len)) return true;
    s_collisions++;
    sw_recover();
  }
  return false;
}

int uart_echo_mode(void) { return s_echo; }
unsigned uart_collisions(void) { return s_collisions; }
