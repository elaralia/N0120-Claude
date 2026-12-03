/* main.c — Bare-metal N0120 firmware: USART1 bring-up + claude_link protocol.
 *
 * Runs privileged under the LibreCalc bootloader. Initialises USART1 on
 * PB6 (TX) / PB7 (RX) at 115200 baud using HSI (64 MHz) as the kernel clock,
 * then speaks the claude_link framed protocol to the ESP32-S3 bridge.
 *
 * This is a headless bridge: no display, no keyboard. It boots, brings up
 * UART, sends HELLO, and echoes pings. Display/UI is a separate task.
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>

#include "claude_link.h"
#include "claude_link_frame.h"

/* ---- Memory-mapped register access ---- */
#define REG(addr)  (*(volatile uint32_t *)(uintptr_t)(addr))

/* ---- RCC ---- */
#define RCC_BASE        0x58024400u
#define RCC_CR          (RCC_BASE + 0x00u)
#define RCC_AHB4ENR     (RCC_BASE + 0xE0u)
#define RCC_APB2ENR     (RCC_BASE + 0xF0u)
#define RCC_D2CCIP2R    (RCC_BASE + 0x54u)

#define RCC_CR_HSION    (1u << 0)
#define RCC_CR_HSIRDY   (1u << 2)

/* ---- GPIOB ---- */
#define GPIOB_BASE      (0x58020000u + 1u * 0x400u)
#define GPIOB_MODER     (GPIOB_BASE + 0x00u)
#define GPIOB_OSPEEDR   (GPIOB_BASE + 0x08u)
#define GPIOB_PUPDR     (GPIOB_BASE + 0x0Cu)
#define GPIOB_AFRL      (GPIOB_BASE + 0x20u)

/* ---- USART1 ---- */
#define USART1_BASE     0x40011000u
#define USART1_CR1      (USART1_BASE + 0x00u)
#define USART1_BRR      (USART1_BASE + 0x0Cu)
#define USART1_ISR      (USART1_BASE + 0x1Cu)
#define USART1_ICR      (USART1_BASE + 0x20u)
#define USART1_RDR      (USART1_BASE + 0x24u)
#define USART1_TDR      (USART1_BASE + 0x28u)

#define USART_CR1_UE     (1u << 0)
#define USART_CR1_RE     (1u << 2)
#define USART_CR1_TE     (1u << 3)
#define USART_CR1_FIFOEN (1u << 29)
#define USART_ISR_RXNE   (1u << 5)
#define USART_ISR_TXE    (1u << 7)

/* ---- Constants ---- */
#define HSI_HZ   64000000u
#define BAUD     115200u

/* ---- Cortex-M7 system registers ---- */
#define SCB_VTOR   0xE000ED08u

#define SYST_CSR   0xE000E010u
#define SYST_RVR   0xE000E014u
#define SYST_CVR   0xE000E018u
#define SYST_CSR_ENABLE    (1u << 0)
#define SYST_CSR_CLKSOURCE (1u << 2)
#define SYST_CSR_COUNTFLAG (1u << 16)

static volatile uint32_t g_ticks;

void SysTick_Handler(void) {
    g_ticks++;
}

static uint32_t millis(void) {
    return g_ticks;
}

static void delay_ms(uint32_t ms) {
    uint32_t start = g_ticks;
    while ((g_ticks - start) < ms) {
        __asm volatile("wfi");
    }
}

/* ---- RAM vector table (must be 512-byte aligned for Cortex-M7 VTOR) ---- */
#define NUM_VECTORS 16
static uint32_t g_ram_vectors[NUM_VECTORS] __attribute__((aligned(512)));

extern uint32_t _stack_top;
extern void Reset_Handler(void);
extern void Default_Handler(void);

static void relocate_vectors(void) {
    g_ram_vectors[0]  = (uint32_t)&_stack_top;
    g_ram_vectors[1]  = (uint32_t)Reset_Handler;
    g_ram_vectors[2]  = (uint32_t)Default_Handler;  /* NMI */
    g_ram_vectors[3]  = (uint32_t)Default_Handler;  /* HardFault */
    g_ram_vectors[4]  = (uint32_t)Default_Handler;  /* MemManage */
    g_ram_vectors[5]  = (uint32_t)Default_Handler;  /* BusFault */
    g_ram_vectors[6]  = (uint32_t)Default_Handler;  /* UsageFault */
    g_ram_vectors[7]  = 0;
    g_ram_vectors[8]  = 0;
    g_ram_vectors[9]  = 0;
    g_ram_vectors[10] = 0;
    g_ram_vectors[11] = (uint32_t)Default_Handler;  /* SVCall */
    g_ram_vectors[12] = (uint32_t)Default_Handler;  /* DebugMon */
    g_ram_vectors[13] = 0;
    g_ram_vectors[14] = (uint32_t)Default_Handler;  /* PendSV */
    g_ram_vectors[15] = (uint32_t)SysTick_Handler;
    REG(SCB_VTOR) = (uint32_t)g_ram_vectors;
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

/* ---- Hardware init ---- */

static void systick_init(uint32_t cpu_hz) {
    relocate_vectors();
    REG(SYST_RVR) = (cpu_hz / 1000u) - 1u;
    REG(SYST_CVR) = 0;
    REG(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_CLKSOURCE | (1u << 1);
    __asm volatile("cpsie i");
}

static void uart_init(void) {
    /* Enable HSI if not already on. */
    REG(RCC_CR) |= RCC_CR_HSION;
    while (!(REG(RCC_CR) & RCC_CR_HSIRDY))
        ;

    /* Enable GPIOB clock. */
    REG(RCC_AHB4ENR) |= (1u << 1);
    { volatile uint32_t dummy = REG(RCC_AHB4ENR); (void)dummy; }

    /* PB6 = AF7 (USART1_TX), PB7 = AF7 (USART1_RX). */
    uint32_t moder = REG(GPIOB_MODER);
    moder &= ~((3u << (6 * 2)) | (3u << (7 * 2)));
    moder |=  ((2u << (6 * 2)) | (2u << (7 * 2)));
    REG(GPIOB_MODER) = moder;

    uint32_t ospeedr = REG(GPIOB_OSPEEDR);
    ospeedr |= (3u << (6 * 2)) | (3u << (7 * 2));
    REG(GPIOB_OSPEEDR) = ospeedr;

    /* RX pull-up (idle-high line). */
    uint32_t pupdr = REG(GPIOB_PUPDR);
    pupdr &= ~((3u << (6 * 2)) | (3u << (7 * 2)));
    pupdr |=  (1u << (7 * 2));
    REG(GPIOB_PUPDR) = pupdr;

    uint32_t afrl = REG(GPIOB_AFRL);
    afrl &= ~((0xFu << (6 * 4)) | (0xFu << (7 * 4)));
    afrl |=  ((7u << (6 * 4)) | (7u << (7 * 4)));
    REG(GPIOB_AFRL) = afrl;

    /* Enable USART1 clock. */
    REG(RCC_APB2ENR) |= (1u << 4);
    { volatile uint32_t dummy = REG(RCC_APB2ENR); (void)dummy; }

    /* Select HSI (64 MHz) as USART1/6 kernel clock.
     * D2CCIP2R bits [5:3] = USART16SEL = 011 (hsi_ker_ck). */
    uint32_t ccip2r = REG(RCC_D2CCIP2R);
    ccip2r &= ~(7u << 3);
    ccip2r |=  (3u << 3);
    REG(RCC_D2CCIP2R) = ccip2r;

    /* Disable USART for configuration. */
    REG(USART1_CR1) = 0;

    /* BRR = 64 MHz / 115200 = 555 (oversampling by 16). */
    REG(USART1_BRR) = HSI_HZ / BAUD;

    /* Enable: TX + RX + FIFO + UE. */
    REG(USART1_CR1) = USART_CR1_FIFOEN | USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

/* ---- Polled UART byte I/O ---- */

static void uart_tx_byte(uint8_t b) {
    while (!(REG(USART1_ISR) & USART_ISR_TXE))
        ;
    REG(USART1_TDR) = b;
}

static void uart_tx(const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++)
        uart_tx_byte(data[i]);
}

static bool uart_rx_byte(uint8_t *out) {
    if (!(REG(USART1_ISR) & USART_ISR_RXNE))
        return false;
    *out = (uint8_t)(REG(USART1_RDR) & 0xFFu);
    return true;
}

/* ---- claude_link framed I/O ---- */

static bool link_send(uint8_t type, const void *payload, uint16_t len) {
    uint8_t frame[CLAUDE_LINK_MAX_FRAME];
    size_t n = claude_frame_encode(type, payload, len, frame);
    if (n == 0) return false;
    uart_tx(frame, n);
    return true;
}

static ClaudeFrameDecoder g_dec;

typedef bool (*frame_cb)(uint8_t type, const uint8_t *payload, uint16_t len);

static int link_pump(frame_cb cb, uint32_t timeout_ms) {
    int delivered = 0;
    uint32_t last_progress = millis();

    for (;;) {
        uint8_t b;
        bool progressed = false;

        while (uart_rx_byte(&b)) {
            progressed = true;
            uint8_t type;
            uint16_t len;
            if (claude_frame_feed(&g_dec, b, &type, &len)) {
                delivered++;
                last_progress = millis();
                if (!cb(type, g_dec.payload, len))
                    return delivered;
            }
        }

        uint32_t now = millis();
        if (progressed) {
            last_progress = now;
        } else if ((now - last_progress) >= timeout_ms) {
            return delivered;
        }
    }
}

/* ---- Protocol handlers ---- */

static bool g_connected;

static bool handshake_cb(uint8_t type, const uint8_t *payload, uint16_t len) {
    (void)payload;
    if (type == CLT_HELLO && len >= sizeof(ClaudeLinkHello)) {
        g_connected = true;
        return false;
    }
    if (type == CLT_PONG) {
        g_connected = true;
        return false;
    }
    return true;
}

static bool link_handshake(void) {
    claude_frame_reset(&g_dec);
    g_connected = false;

    ClaudeLinkHello hello = {
        .version = CLAUDE_LINK_VERSION,
        .role = 0,
        .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
    };
    link_send(CLT_HELLO, &hello, sizeof(hello));
    link_send(CLT_PING, NULL, 0);
    link_pump(handshake_cb, 2000);
    return g_connected;
}

static bool main_cb(uint8_t type, const uint8_t *payload, uint16_t len) {
    (void)payload; (void)len;
    switch (type) {
    case CLT_PING:
        link_send(CLT_PONG, NULL, 0);
        break;
    case CLT_HELLO: {
        ClaudeLinkHello hello = {
            .version = CLAUDE_LINK_VERSION,
            .role = 0,
            .max_payload = CLAUDE_LINK_MAX_PAYLOAD,
        };
        link_send(CLT_HELLO, &hello, sizeof(hello));
        break;
    }
    default:
        break;
    }
    return true;
}

/* ---- Main ---- */

int main(void) {
    /* LibreCalc bootloader has already configured the PLL and core clock.
     * We use a rough 480 MHz estimate for SysTick; a few percent off
     * only affects delay_ms accuracy, not UART (which uses HSI). */
    systick_init(480000000u);
    uart_init();

    /* Retry handshake indefinitely until the ESP32 responds. */
    while (!link_handshake())
        delay_ms(500);

    /* Main loop: pump incoming frames, respond to pings. */
    for (;;)
        link_pump(main_cb, 5000);
}
