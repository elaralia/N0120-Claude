#include "uart.h"
#include "target_n0120.h"
#include <eadk.h>

/* Memory-mapped register helpers. volatile so the compiler never caches or
 * reorders peripheral accesses. */
static inline volatile uint32_t *reg(uint32_t addr) {
  return (volatile uint32_t *)(uintptr_t)addr;
}

#define USART_CR3      (TGT_USART_BASE + TGT_USART_CR3_OFF)
#define CR3_HDSEL      (1u << 3)    /* single-wire half-duplex */
#define ISR_BUSY       (1u << 16)   /* a byte is being received */

bool uart_present(void) {
  /* The MPU window (opened by the bootloader or the bridge) makes the USART page unprivileged-RW. If the
   * bring-up has run, UE (CR1 bit0) is set and ISR has its reserved-high TXE
   * bit meaningful. We read CR1; a value with UE set and not all-ones (which a
   * disabled/forbidden read region would not give us cleanly) is our signal.
   *
   * Note: if the window is NOT open, this read faults and the OS reboots the
   * app. There is no portable way to probe a forbidden address without a fault
   * handler, which EADK apps do not get. The UI therefore warns the user to
   * confirm the bootloader or bridge has run bring-up before entering here. */
  uint32_t cr1 = *reg(TGT_USART_CR1);
  if (cr1 == 0xFFFFFFFFu || cr1 == 0u) return false;
  if ((cr1 & TGT_USART_CR1_UE) == 0u) return false;
  /* Without the FIFO, RDR holds one byte (~87 us at 115200), so polling
   * overruns after the first byte of every frame. FIFOEN is writable only
   * while UE=0; BRR is left as the bootloader set it. CR2/CR3 (the
   * single-wire setup) are not touched. */
  if ((cr1 & TGT_USART_CR1_FIFOEN) == 0u) {
    *reg(TGT_USART_CR1) = 0u;
    *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE;
    *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE |
                          TGT_USART_CR1_UE;
    *reg(TGT_USART_ICR) = 0xFu;
  }
  return true;
}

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
  while ((*reg(TGT_USART_ISR) & TGT_USART_ISR_TXE) == 0u) {
    /* spin until TX FIFO not full */
  }
  *reg(TGT_USART_TDR) = (uint32_t)b;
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
