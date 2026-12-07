/* Reboot: an EADK app that crashes as soon as it opens, so the calculator
 * restarts and the bootloader runs again. Hold 6 while opening it to land in
 * LibreCalc's recovery DFU, which otherwise needs the reset pin.
 *
 * It first asks for a system reset through SCB->AIRCR. Apps run
 * unprivileged, so that write normally faults, which is the crash wanted;
 * if it is allowed, the chip simply resets. A null write and an undefined
 * instruction follow, in case the first fault is ignored. Epsilon counts the
 * crash as a software reset and keeps the installed apps. */
#include <eadk.h>
#include <stdint.h>

const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "Reboot";
const uint32_t eadk_api_level __attribute__((section(".rodata.eadk_api_level"))) = 0;

int main(void) {
  *(volatile uint32_t *)0xE000ED0Cu = 0x05FA0004u;   /* AIRCR: VECTKEY | SYSRESETREQ */
  __asm volatile("dsb");
  *(volatile uint32_t *)0x00000000u = 0u;
  __builtin_trap();
  return 0;
}
