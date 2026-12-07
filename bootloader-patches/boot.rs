// SPDX-License-Identifier: GPL-3.0-only

use core::ptr::read_volatile;
#[cfg(target_arch = "arm")]
use core::{arch::asm, ptr::write_volatile};
use n0120_hardware::{AXI_SRAM, DTCM, EXTERNAL_FLASH_END, EXTERNAL_FLASH_START, initialize_spi};
#[cfg(target_arch = "arm")]
use n0120_hardware::{
    EPSILON_CPU_MHZ, FAST_CPU_MHZ, initialize_battery, initialize_system, initialize_usb_hardware,
    protect_bootloader_sectors, restore_pcb_revision,
};

pub const SLOTS: [u32; 2] = [
    EXTERNAL_FLASH_START,
    EXTERNAL_FLASH_START + (EXTERNAL_FLASH_END - EXTERNAL_FLASH_START) / 2,
];

const FIRMWARE_START: u32 = 0x400;
const FIRMWARE_LENGTH: u32 = 0x3f_0000;
const LIBRECALC_MAGIC: u32 = u32::from_le_bytes(*b"LCAL");
const EPSILON_MAGIC: u32 = 0xDEC0_0DF0;

pub fn get_slot(slot: usize) -> Option<(&'static str, [u8; 8])> {
    let base = *SLOTS.get(slot)?;
    initialize_spi().ok()?;
    let header = unsafe { read_volatile(base as *const [u8; 32]) };
    let schema = u32::from_le_bytes(header[0..4].try_into().unwrap());
    let image_length = u32::from_le_bytes(header[4..8].try_into().unwrap());
    let magic = u32::from_le_bytes(header[8..12].try_into().unwrap());
    let repeated_magic = u32::from_le_bytes(header[28..32].try_into().unwrap());
    if magic != repeated_magic || !(0x28..=FIRMWARE_LENGTH).contains(&image_length) {
        return None;
    }

    let name = match (schema, magic) {
        (1, LIBRECALC_MAGIC) => "LibreCalc",
        (1 | 2, EPSILON_MAGIC) => "Epsilon",
        _ => return None,
    };
    let mut version: [u8; 8] = header[12..20].try_into().unwrap();
    let length = version.iter().position(|byte| *byte == 0).unwrap_or(8);
    if length == 0 || !version[..length].iter().all(u8::is_ascii_graphic) {
        return None;
    }
    version[length..].fill(0);
    Some((name, version))
}

#[cfg(target_arch = "arm")]
pub fn boot_slot(base: u32) -> Result<(), &'static str> {
    initialize_spi()?;
    let stack = unsafe { read_volatile((base + 0x20) as *const u32) };
    let reset = unsafe { read_volatile((base + 0x24) as *const u32) };
    let epsilon = unsafe { read_volatile((base + 8) as *const u32) } == EPSILON_MAGIC;
    // Bootloader write protection (protect_bootloader_sectors) prevents Epsilon
    // from overwriting internal flash, so the embedded bootloader version check
    // is no longer needed.  Accepting any Epsilon that passes the vector-table
    // validation below.
    let stack_valid = stack & 7 == 0
        && [DTCM, AXI_SRAM]
            .iter()
            .any(|ram| (ram.start..=ram.end).contains(&stack));
    if !stack_valid {
        return Err("invalid initial stack pointer");
    }
    if reset & 1 == 0 || !(base + FIRMWARE_START..base + FIRMWARE_LENGTH).contains(&(reset & !1)) {
        return Err("invalid reset address for this slot");
    }
    if epsilon {
        initialize_system(EPSILON_CPU_MHZ);
        restore_pcb_revision()?;
        initialize_battery()?;
        initialize_usb_hardware();
        let otg = unsafe { &*stm32h7::stm32h725::OTG1_HS_GLOBAL::ptr() };
        let device = unsafe { &*stm32h7::stm32h725::OTG1_HS_DEVICE::ptr() };
        let power = unsafe { &*stm32h7::stm32h725::OTG1_HS_PWRCLK::ptr() };
        // Leave the embedded full-speed PHY and device core ready for Epsilon.
        power.pcgcr().write(|w| w.stppclk().clear_bit());
        if !(0..5_000_000).any(|_| otg.grstctl().read().ahbidl().bit_is_set()) {
            return Err("USB bus idle timeout");
        }
        otg.gusbcfg()
            .write(|w| w.physel().set_bit().fdmod().set_bit());
        cortex_m::asm::delay(1000);
        if !(0..5_000_000).any(|_| otg.grstctl().read().ahbidl().bit_is_set()) {
            return Err("USB PHY bus idle timeout");
        }
        otg.grstctl().write(|w| w.csrst().set_bit());
        if !(0..5_000_000).any(|_| otg.grstctl().read().csrst().bit_is_clear()) {
            return Err("USB controller reset timeout");
        }
        otg.gccfg()
            .write(|w| w.pwrdwn().set_bit().vbden().set_bit());
        otg.gusbcfg().modify(|_, w| unsafe { w.trdt().bits(6) });
        device.dcfg().write(|w| unsafe { w.dspd().bits(3) });
        otg.grxfsiz().write(|w| unsafe { w.rxfd().bits(128) });
        otg.gahbcfg().write(|w| w.gintmsk().set_bit());
        otg.gintmsk().write(|w| {
            w.enumdnem()
                .set_bit()
                .rxflvlm()
                .set_bit()
                .iepint()
                .set_bit()
        });
        device.daintmsk().write(|w| unsafe { w.iepm().bits(1) });
        device.diepmsk().write(|w| w.xfrcm().set_bit());
    } else {
        initialize_system(FAST_CPU_MHZ);
    }

    // initialize_system switched the OCTOSPI clock source (HCLK3 → PLL1_Q);
    // force a clean re-init so memory-mapped reads work at the new clock.
    {
        let ospi = unsafe { &*stm32h7::stm32h725::OCTOSPI1::ptr() };
        if ospi.cr().read().fmode().is_memory_mapped() {
            ospi.cr().modify(|_, w| w.abort().requested());
            for _ in 0..1_000_000u32 {
                if ospi.sr().read().busy().bit_is_clear() {
                    break;
                }
            }
        }
        ospi.cr().write(|w| unsafe { w.bits(0) });
    }
    cortex_m::asm::dsb();
    initialize_spi().map_err(|_| "external flash reinit failed")?;

    // Re-apply write protection before handing control to user firmware.
    // restore_pcb_revision() may have removed it via unlock(); ensure it is
    // active so the firmware cannot erase or reprogram the bootloader.
    let _ = protect_bootloader_sectors();

    // N0120-Claude bridge: configure USART1 and an MPU region so the
    // unprivileged EADK app can use the serial link to the ESP32 bridge.
    // USART1 on PB6 (TX) / PB7 (RX) AF7, 115200 baud.  Epsilon does not
    // touch these pins or USART1, so the config survives the boot handoff.
    // MPU region 8 grants unprivileged RW over the USART register page;
    // Epsilon only configures regions 0-7, so region 8 persists.
    //
    // Single-wire build (N0120_SINGLE_WIRE=1 make bootloader), for a
    // calculator whose TX pad is gone: USART1 in half-duplex mode (CR3.HDSEL)
    // with TX/RX swapped (CR2.SWAP), so PB7, the RX pad, carries both
    // directions. PB7 is open-drain with its pull-up (the bridge adds a
    // stronger one); PB6 is left in analog mode.
    const SINGLE_WIRE: bool = option_env!("N0120_SINGLE_WIRE").is_some();
    if epsilon {
        unsafe {
            let apb2enr = 0x5802_44F0 as *mut u32;
            write_volatile(apb2enr, read_volatile(apb2enr) | (1 << 4));
            let _ = read_volatile(apb2enr);

            let gpiob: usize = 0x5802_0400;
            let moder = (gpiob + 0x00) as *mut u32;
            if SINGLE_WIRE {
                let otyper = (gpiob + 0x04) as *mut u32;
                write_volatile(otyper, read_volatile(otyper) | (1 << 7));
            } else {
                // PB6 and PB7 alternate function (10).
                write_volatile(moder, (read_volatile(moder) & !(0xF << 12)) | (0xA << 12));
            }
            let ospeedr = (gpiob + 0x08) as *mut u32;
            write_volatile(ospeedr, read_volatile(ospeedr) | (0xF << 12));
            let pupdr = (gpiob + 0x0C) as *mut u32;
            write_volatile(pupdr, (read_volatile(pupdr) & !(0xF << 12)) | (0x4 << 12));
            let afrl = (gpiob + 0x20) as *mut u32;
            write_volatile(afrl, (read_volatile(afrl) & !(0xFF << 24)) | (0x77 << 24));

            let usart1: usize = 0x4001_1000;
            write_volatile((usart1 + 0x00) as *mut u32, 0);
            write_volatile((usart1 + 0x0C) as *mut u32, 1172);
            if SINGLE_WIRE {
                let cr2 = (usart1 + 0x04) as *mut u32;
                write_volatile(cr2, read_volatile(cr2) | (1 << 15));
                let cr3 = (usart1 + 0x08) as *mut u32;
                write_volatile(cr3, read_volatile(cr3) | (1 << 3));
                // PB6 analog (11), PB7 alternate function (10).
                write_volatile(moder, (read_volatile(moder) & !(0xF << 12)) | (0xB << 12));
            }
            // GTPR (unused outside smartcard/IrDA mode) carries a marker that
            // tells the app this bootloader opened the RCC and GPIOB windows
            // below, so it may redo this bring-up itself after Epsilon's
            // sleep turns the USART off.
            write_volatile((usart1 + 0x10) as *mut u32, 0x5A);
            write_volatile((usart1 + 0x00) as *mut u32, 0x0D);

            let mpu_type = read_volatile(0xE000_ED90 as *const u32);
            if (mpu_type >> 8) & 0xFF > 10 {
                write_volatile(0xE000_ED98 as *mut u32, 8);
                write_volatile(0xE000_ED9C as *mut u32, 0x4001_1000);
                write_volatile(0xE000_EDA0 as *mut u32,
                    (1 << 28)
                    | (3 << 24)
                    | (1 << 18)
                    | (1 << 16)
                    | (9 << 1)
                    | 1,
                );
                // Region 9: RCC AHB4ENR..APB4ENR (0x580244E0, 32 bytes), for
                // the GPIOB and USART1 clock enables. Region 10: GPIOB mode,
                // type, speed, pull and AF registers (0x58020400, 64 bytes).
                // Same attributes as region 8: device memory, full access,
                // never execute.
                for (rnr, base, size_field) in [(9u32, 0x5802_44E0u32, 4u32), (10, 0x5802_0400, 5)] {
                    write_volatile(0xE000_ED98 as *mut u32, rnr);
                    write_volatile(0xE000_ED9C as *mut u32, base);
                    write_volatile(0xE000_EDA0 as *mut u32,
                        (1 << 28)
                        | (3 << 24)
                        | (1 << 18)
                        | (1 << 16)
                        | (size_field << 1)
                        | 1,
                    );
                }
            }
        }
    }

    unsafe {
        asm!("cpsid i", options(nomem, nostack, preserves_flags));
        write_volatile(0xE000_E010 as *mut u32, 0); // SysTick CTRL
        write_volatile(0xE000_E014 as *mut u32, 0); // SysTick LOAD
        write_volatile(0xE000_E018 as *mut u32, 0); // SysTick VAL
        write_volatile(0xE000_ED04 as *mut u32, (1 << 25) | (1 << 27));
        for bank in 0..8 {
            write_volatile((0xE000_E180usize + bank * 4) as *mut u32, u32::MAX);
            write_volatile((0xE000_E280usize + bank * 4) as *mut u32, u32::MAX);
        }
        write_volatile(0xE000_ED94 as *mut u32, 0); // MPU CTRL
        asm!("dsb sy", "isb sy", options(nomem, nostack));
        asm!(
            "msr BASEPRI, r2",
            "msr FAULTMASK, r2",
            "msr CONTROL, r2",
            "isb sy",
            "msr MSP, {stack}",
            "cpsie i",
            "bx {reset}",
            stack = in(reg) stack,
            reset = in(reg) reset,
            in("r2") 0u32,
            options(noreturn),
        );
    }
}
