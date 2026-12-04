# LibreCalc Bootloader Patches for N0120-Claude

Patches applied to LibreCalc bootloader (`bootloader/src/boot.rs`) to enable
Epsilon 25.2.0 booting from external flash and add the UART/MPU bridge for
the ESP32 serial link.

## Changes from stock LibreCalc

### 1. Accept Epsilon schema 1 (get_slot)
Stock LibreCalc only recognizes `(2, EPSILON_MAGIC)`. Epsilon 25.2.0 uses
schema 1. Changed to `(1 | 2, EPSILON_MAGIC)`.

### 2. Remove bootloader header version check (boot_slot)
Stock checks for `[DEC0B007, 1, DEC0B007]` at base+0x10244. Epsilon 26.x has
version 2, Epsilon 25.x may not have it at all. Removed the check since
`protect_bootloader_sectors()` already prevents Epsilon from overwriting
internal flash via WRP option bytes.

### 3. Skip USB pre-initialization (boot_slot)
**Root cause of Epsilon boot hang.** `initialize_usb_hardware()` contains two
unbounded `while` loops:
- `while rcc.cr().read().hsi48rdy().bit_is_clear() {}` (usb.rs:36)
- `while pwr.cr3().read().usb33rdy().bit_is_clear() {}` (usb.rs:44)

These hang forever if the USB 3.3V supply is not ready (e.g. battery-only boot
without USB cable). Epsilon initializes USB itself, so the bootloader
pre-init is not strictly required.

### 4. OCTOSPI reinit after clock change (boot_slot)
`initialize_system(EPSILON_CPU_MHZ)` switches the OCTOSPI clock source from
HCLK3 to PLL1_Q while the controller is in memory-mapped mode. Although the
effective SPI clock rate stays at 67.5 MHz, the source switch could leave the
controller in a dirty state. Added an explicit abort + disable + reinit
sequence before the jump to Epsilon, ensuring clean memory-mapped reads at the
new clock.

### 5. UART/MPU bridge (boot_slot)
Configures USART1 (PB6 TX / PB7 RX, AF7, 115200 baud @ 135 MHz APB2) and
MPU region 8 (unprivileged RW over the USART1 register page at 0x40011000)
before jumping to Epsilon. Epsilon only configures MPU regions 0-7, so
region 8 persists, allowing the EADK app to communicate with the ESP32
bridge over serial.

## Build & flash

```bash
cd LibreCalc
cargo build --release
arm-none-eabi-objcopy -O binary \
  target/thumbv7em-none-eabihf/release/librecalc-bootloader \
  /tmp/librecalc_fix.bin

# Enter recovery DFU (hold key 6 during reset)
dfu-util -a 0 -s 0x08000000 -D /tmp/librecalc_fix.bin
```
