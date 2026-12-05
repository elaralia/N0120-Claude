#include "uart.h"
#include "target_n0120.h"

/* Memory-mapped register helpers. volatile so the compiler never caches or
 * reorders peripheral accesses. */
static inline volatile uint32_t *reg(uint32_t addr) {
  return (volatile uint32_t *)(uintptr_t)addr;
}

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
   * while UE=0; BRR is left as the bootloader set it. */
  if ((cr1 & TGT_USART_CR1_FIFOEN) == 0u) {
    *reg(TGT_USART_CR1) = 0u;
    *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE;
    *reg(TGT_USART_CR1) = TGT_USART_CR1_FIFOEN | TGT_USART_CR1_TE | TGT_USART_CR1_RE |
                          TGT_USART_CR1_UE;
    *reg(TGT_USART_ICR) = 0xFu;
  }
  return true;
}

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

int uart_read_byte(uint8_t *out) {
  uint32_t isr = *reg(TGT_USART_ISR);
  if (isr & 0xFu) *reg(TGT_USART_ICR) = 0xFu;   /* PE/FE/NE/ORE: clear so RX keeps going */
  if ((isr & TGT_USART_ISR_RXNE) == 0u) {
    return 0;
  }
  *out = (uint8_t)(*reg(TGT_USART_RDR) & 0xFFu);
  return 1;
}

void uart_flush_rx(void) {
  uint8_t tmp;
  int guard = 4096;
  while (guard-- > 0 && uart_read_byte(&tmp)) {
    /* discard */
  }
}
