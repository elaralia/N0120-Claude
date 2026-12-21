/* probe_usb.h — USB probe mode: the Stamp as a debug probe for the calculator.
 *
 * When a USB host (a computer, not a charger) enumerates the Stamp, it becomes
 * a debugprobe-style composite device:
 *   - CMSIS-DAP v2 (vendor/bulk, WinUSB-bound on Windows) on the calculator's
 *     SWD pins, driven by the vendored Free-DAP core, for OpenOCD / pyOCD:
 *     flash Epsilon or apps, read/write option bytes (RDP), halt, inspect.
 *   - CDC-ACM bridged raw to the calculator UART (G7/G8); or, opened at
 *     PROBE_CONSOLE_BAUD, speaking the calculator's protocol with the bridge
 *     itself; or, opened at 1200 baud and closed, a restart into the chip's
 *     USB download mode.
 * The Claude bridge stops while the probe is active. Unplugging the host
 * restarts the board into bridge mode (re-running the USART bring-up).
 */
#ifndef ESP32_PROBE_USB_H
#define ESP32_PROBE_USB_H

#include <stdbool.h>
#include "../../pico/src/link.h"

#define PROBE_CONSOLE_BAUD 2000000u

/* Install TinyUSB with the probe descriptors (call once, after the boot-time
 * SWD bring-up has finished with the pins). */
void probe_usb_start(void);

/* True once a host has enumerated the device. */
bool probe_usb_host_attached(void);

/* Enter probe mode; `console` handles frames from the console port. Does not
 * return: restarts the board when the host goes. */
void probe_usb_run(link_dispatch_fn console);

/* Restart into the ROM's USB download mode. */
void probe_usb_download_mode(void);

#endif
