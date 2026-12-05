#ifndef ESP32_STATUS_LED_H
#define ESP32_STATUS_LED_H

#include <stdint.h>

void status_led_init(void);
void status_led_set(uint8_t r, uint8_t g, uint8_t b);
void status_led_off(void);

/* Predefined states */
#define STATUS_LED_BOOT()       status_led_set(20,  0,  0)   /* dim red */
#define STATUS_LED_SWD()        status_led_set(20, 15,  0)   /* yellow */
#define STATUS_LED_SWD_FAIL()   status_led_set(40,  0,  0)   /* bright red */
#define STATUS_LED_UART_OK()    status_led_set( 0,  0, 20)   /* blue */
#define STATUS_LED_READY()      status_led_set( 0, 20,  0)   /* green */

#endif
