/* pm1.h — Minimal M5PM1 power-management driver for the Stamp-S3Bat.
 *
 * Register map from M5Stack's M5PM1 library (MIT), src/M5PM1.h; every value is
 * quoted in pm1.c. Only what the bridge needs: keep charging on, report the
 * power source, read the calculator-sense level on the WAKE pad (PM1 G4), and
 * power the board down with that pad armed as the wake source. */
#ifndef ESP32_PM1_H
#define ESP32_PM1_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

/* Attach to the shared I2C bus, enable charging, configure G4 as an input
 * with the pull that matches CONFIG_BRIDGE_CALC_SENSE_ACTIVE_HIGH. */
int  pm1_init(i2c_master_bus_handle_t bus);
bool pm1_present(void);

/* True while USB-C/5 V input is powering the board (charging possible). */
bool pm1_on_external_power(void);

/* Battery voltage in mV, or 0 if unknown. */
uint16_t pm1_vbat_mv(void);

/* Level on the WAKE pad (G4). Returns false if it can't be read. */
bool pm1_read_wake_pin(bool *level);

/* Arm G4 as a wake source on `rising` (else falling) edge and shut down.
 * Does not return on success: the ESP32 loses power. */
int  pm1_sleep_until_wake(bool rising);

#endif
