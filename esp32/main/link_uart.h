/* link_uart.h — ESP32-only additions to link.h. */
#ifndef ESP32_LINK_UART_H
#define ESP32_LINK_UART_H
/* Stop framing the calculator UART: probe mode bridges it raw to USB CDC. */
void link_pause_for_probe(void);
#endif
