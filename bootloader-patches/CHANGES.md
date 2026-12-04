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

### 3. Bounded USB waits (hardware/src/usb.rs)
**Root cause of Epsilon boot hang.** `initialize_usb_hardware()` contains two
unbounded `while` loops:
- `while rcc.cr().read().hsi48rdy().bit_is_clear() {}` (usb.rs:36)
- `while pwr.cr3().read().usb33rdy().bit_is_clear() {}` (usb.rs:44)

These could hang forever if the USB 3.3V supply is not ready. In
`hardware/src/usb.rs` both are now bounded:

```rust
let _ = (0..1_000_000).any(|_| rcc.cr().read().hsi48rdy().bit_is_set());
let _ = (0..1_000_000).any(|_| pwr.cr3().read().usb33rdy().bit_is_set());
```

The stock USB setup in `boot_slot` (USB clock mux to HSI48, CRS, PA11/PA12
AF10, OTG clock, PHY select, core reset, device config) is kept as-is.
Epsilon depends on the bootloader leaving the PHY and device core ready.
Removing that block (an earlier version of this patch) stops USB from
enumerating under Epsilon.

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
```

### Flashing via wirehax (recommended)

The release binary is ~523 KB — 99.8% of the 512 KB internal flash. LibreCalc's
recovery DFU (`erase_internal_flash` in flash.rs) preserves a 512-byte metadata
region at `0x0807FA00` by writing it back after erasing sector 3. Since the
binary overlaps this region, `program_words` will fail (it requires the target
to be erased / all `0xFF`). Use wirehax `overwrite_bootloader` instead — it
programs flash directly without metadata preservation.

```bash
cd Wirehax/examples/overwrite_bootloader
# Copy the binary into the payload source, then build and run:
# 1. Put the calculator into ST ROM DFU (black screen, red LED)
# 2. cargo run --release
```

### Flashing via recovery DFU (broken for large binaries)

Recovery DFU (hold key 6 during reset) works only when the binary is small
enough to avoid the metadata region at `0x0807FA00`–`0x0807FBFF`. With the
current ~523 KB binary this will fail at ~96%.

```bash
# Will fail — documented here for reference only
dfu-util -a 0 -s 0x08000000 -D /tmp/librecalc_fix.bin
```
