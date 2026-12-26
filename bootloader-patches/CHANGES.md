# LibreCalc bootloader patch for N0120-Claude

These are changes to the [LibreCalc](https://github.com/NumCrack/LibreCalc)
bootloader. With them it boots Epsilon 25.2.0 from external flash and leaves
USART1 and an MPU window ready for the unprivileged "Claude" app, so the
bridge board needs only a UART connection.

| File | What |
|---|---|
| `librecalc.patch` | The complete diff, against LibreCalc commit `f974b6b` ("26.4.1 support"). |
| `boot.rs` | The patched `bootloader/src/boot.rs`, for reading. |
| `../flash/librecalc-bootloader.dfu` | The built image, ready for `dfu-util`. |

## Changes from stock LibreCalc

### 1. Accept Epsilon schema 1 (`get_slot`, boot.rs)
Stock LibreCalc only recognises `(2, EPSILON_MAGIC)`. Epsilon 25.2.0 uses
schema 1, so the match is now `(1 | 2, EPSILON_MAGIC)`.

### 2. Remove the bootloader header version check (`boot_slot`, boot.rs)
Stock checks for `[DEC0B007, 1, DEC0B007]` at base+0x10244. Epsilon 26.x has
version 2, and Epsilon 25.x may not have it at all. The check is removed. The
write protection in item 6 already stops Epsilon from overwriting the
internal flash.

### 3. Bounded USB waits (`hardware/src/usb.rs`)
`initialize_usb_hardware()` had two unbounded loops that could hang forever
if the USB 3.3 V supply never reported ready. Both are now bounded:

```rust
let _ = (0..1_000_000).any(|_| rcc.cr().read().hsi48rdy().bit_is_set());
let _ = (0..1_000_000).any(|_| pwr.cr3().read().usb33rdy().bit_is_set());
```

The stock USB setup in `boot_slot` is kept as it is: USB clock mux to HSI48,
CRS, PA11/PA12 AF10, OTG clock, PHY select, core reset and device config.
**Epsilon depends on the bootloader leaving the PHY and device core ready.**
An earlier version of this patch removed that block, and USB then stopped
enumerating under Epsilon.

### 4. OCTOSPI reinit after the clock change (`boot_slot`, boot.rs)
`initialize_system(EPSILON_CPU_MHZ)` switches the OCTOSPI clock source from
HCLK3 to PLL1_Q while the controller is in memory-mapped mode. The patch adds
an explicit abort, disable and re-init before the jump to Epsilon, so
memory-mapped reads are clean at the new clock.

### 5. UART and MPU bridge (`boot_slot`, boot.rs)
Before jumping to Epsilon, it configures:
- **USART1**: PB6 TX, PB7 RX, AF7, pull-up on RX, 115200 baud from the
  135 MHz APB2 clock (BRR 1172).
- **MPU region 8**: unprivileged read/write over the USART1 register page at
  `0x40011000`.

Epsilon only configures MPU regions 0–7, so region 8 persists. The app
enables the USART's FIFO itself, which can only be set while the USART is
disabled. See `numworks-app/src/uart.c`.

### 5a. Optional single-wire mode (`boot_slot`, boot.rs)
Building with `N0120_SINGLE_WIRE=1 make bootloader` sets USART1 to
half-duplex (`CR3.HDSEL`) with TX and RX swapped (`CR2.SWAP`), and makes PB7
open-drain. The link then runs over the RX pad alone, for a calculator whose
TX pad is damaged. PB6 is set to analog. Without the variable, the build is
byte-identical to the normal one. See
[docs/single-wire.md](../docs/single-wire.md).

### 5b. RCC and GPIOB windows for after sleep (`boot_slot`, boot.rs)
Epsilon's sleep can turn USART1 off (its clock gated or the peripheral
reset). Two more MPU regions let the app bring it back itself:
- **Region 9**: RCC `0x580244E0`, 32 bytes (the AHB4/APB clock enables).
- **Region 10**: GPIOB `0x58020400`, 64 bytes (mode, type, speed, pull and
  alternate-function registers).

Both have the same attributes as region 8. The bootloader also writes `0x5A`
to USART1's `GTPR` (unused outside smartcard and IrDA modes) as a marker the
app can read. See `uart_ensure()` in `numworks-app/src/uart.c`.

### 6. Write-protect the bootloader (`main.rs`, `hardware/src/flash.rs`)
`protect_bootloader_sectors()` sets the option-byte write protection on
internal flash sectors 0–3. It runs at every boot, and again just before
handing over to Epsilon. A firmware update from Epsilon or the ROM can't
overwrite the bootloader by accident. Recovery DFU (hold **6** at reset) is
still the way to update it.

## Build and flash

```bash
git clone https://github.com/NumCrack/LibreCalc && cd LibreCalc
git checkout f974b6b
git apply /path/to/N0120-Claude/bootloader-patches/librecalc.patch
make bootloader          # -> build/librecalc-bootloader.dfu
```

Hold **6** while resetting the calculator to enter LibreCalc's recovery DFU,
then:

```bash
dfu-util -a 0 -D build/librecalc-bootloader.dfu
```

**Use the `.dfu` from `make bootloader`, not a raw `objcopy` binary.** The
Makefile splits off the `.trampoline` section and packs about 120 KB. A raw
`objcopy -O binary` of the ELF is about 523 KB, and it overlaps the 512-byte
metadata page at `0x0807FA00` that recovery DFU preserves. A flash of that
raw image fails at about 96 %.

## LibreCalc 1.0

`librecalc-1.0.patch` ports these changes to LibreCalc's `v1.0.1` tag
(`6ff7f7f`); `boot-1.0.rs` is the patched `boot.rs`. Built images are in
`../flash/librecalc-1.0/`, and [docs/librecalc-1.0.md](../docs/librecalc-1.0.md)
has the install steps for LibreCalc in slot A with Epsilon in slot B.

| Change above | In 1.0 |
|---|---|
| 1. Epsilon schema 1 | Ported, now in `hardware/src/flash.rs` (`firmware_at`). |
| 2. Header version check | Not needed: 1.0 has no such check. |
| 3. Bounded USB waits | Ported (`hardware/src/usb.rs`). |
| 4. OCTOSPI reinit | Not needed: 1.0's `initialize_system` aborts and re-enables OCTOSPI itself. |
| 5, 5a, 5b. UART and MPU bridge | Ported as `claude_bridge()` in `boot.rs`, called only for Epsilon, after the stock USB setup. It also turns on the GPIOB clock. |
| 6. Write protection | Ported (`protect_bootloader_sectors`, at every start and before the jump). |
| Recovery DFU (new file `recovery.rs`) | LibreCalc 1.0.1 starts the STM32's ROM DFU when **6** is held. The ROM can't write to protected sectors, so with item 6 the bootloader could never be updated again. It also refuses at RDP level 1 and erases the factory metadata page. The patch keeps LibreCalc's own recovery DFU from before (internal flash only; `unlock()` lifts the protection first, and the metadata is kept). The **DFU** menu item writes external flash only, as in 1.0.1. **Back** leaves it while nothing is erased. |
| Start address | LibreCalc 1.0.1 has the chip start in ST's ROM loader when the BOOT0 pin is high at a reset (`claim_boot_address`). After restarts and crashes in Epsilon the calculator could be left with a black screen and a red LED until it was reset at the back; the likely cause is that this pin, which on NumWorks' calculators goes to key **6**, reads high at that moment. The bootloader is now at both addresses. While it is being replaced the ROM is put back, as a way out if the power fails. **Not confirmed on hardware.** |
| Crash screen | Restarts after 20 seconds instead of staying there. |
| Requests (new file `request.rs`) | Epsilon or a computer can ask for DFU, recovery DFU or a slot at the next start, by four checked words at `0x24036FE0` in AXI SRAM, which a software reset keeps. They are read once and cleared, and ignored after a power-on. `dfu-util -s :leave` ends either DFU: the slot that was written is started. |

Build:

```bash
git clone https://github.com/NumCrack/LibreCalc && cd LibreCalc
git checkout v1.0.1
git apply /path/to/N0120-Claude/bootloader-patches/librecalc-1.0.patch
N0120_SINGLE_WIRE=1 make bootloader   # or plain `make bootloader` for two wires
make kernel                           # LibreCalc itself, for slot A: keep the patch
                                      # applied, or it treats Epsilon 25 in slot B as free space
```
