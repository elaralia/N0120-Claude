// SPDX-License-Identifier: GPL-3.0-only

use core::ptr::read_volatile;
#[cfg(target_arch = "arm")]
use core::{arch::asm, ptr::write_volatile};
use n0120_hardware::{
    AXI_SRAM, DTCM, EPSILON_MAGIC, EXTERNAL_FLASH_START, FIRMWARE_HEADER_SIZE, FIRMWARE_SLOT_SIZE,
    NWA_MAGIC, SLOT_CAPACITY, firmware_at, initialize_spi,
};
#[cfg(target_arch = "arm")]
use n0120_hardware::{
    EPSILON_CPU_MHZ, FAST_CPU_MHZ, initialize_battery, initialize_system, initialize_usb_hardware,
    protect_bootloader_sectors, restore_pcb_revision,
};

pub const SLOT_STARTS: [u32; 2] = [
    EXTERNAL_FLASH_START,
    EXTERNAL_FLASH_START + FIRMWARE_SLOT_SIZE,
];

/// A slot that holds external apps instead of a firmware (kernel/src/external_apps.rs).
pub const APPS: &str = "LC Apps";

pub fn get_slot(slot: usize) -> Option<(&'static str, [u8; 8])> {
    let base = *SLOT_STARTS.get(slot)?;
    initialize_spi().ok()?;
    if unsafe { read_volatile(base as *const u32) } == NWA_MAGIC {
        return Some((APPS, [0; 8]));
    }
    firmware_at(base)
}

pub fn epsilon_exam_mode(slot: usize) -> bool {
    let Some(("Epsilon", _)) = get_slot(slot) else {
        return false;
    };
    let start = SLOT_STARTS[slot];
    let value = (start + SLOT_CAPACITY + 0x400..start + FIRMWARE_SLOT_SIZE)
        .step_by(2)
        .rev()
        .map(|address| unsafe { read_volatile(address as *const u16) })
        .find(|value| *value != u16::MAX)
        .unwrap_or(0);
    value & 0x8000 == 0 && (value & 1 == 1 || (1..=11).contains(&(value >> 1)))
}

#[cfg(target_arch = "arm")]
pub fn boot_slot(base: u32) -> Result<(), &'static str> {
    initialize_spi()?;
    let stack = unsafe { read_volatile((base + 0x20) as *const u32) };
    let reset = unsafe { read_volatile((base + 0x24) as *const u32) };
    let epsilon = unsafe { read_volatile((base + 8) as *const u32) } == EPSILON_MAGIC;
    let stack_valid = stack & 7 == 0
        && [DTCM, AXI_SRAM]
            .iter()
            .any(|ram| (ram.start..=ram.end).contains(&stack));
    if !stack_valid {
        return Err("invalid initial stack pointer");
    }
    if reset & 1 == 0
        || !(base + FIRMWARE_HEADER_SIZE..base + SLOT_CAPACITY).contains(&(reset & !1))
    {
        return Err("invalid reset address for this slot");
    }
    if epsilon {
        initialize_system(EPSILON_CPU_MHZ);
        // The bootloader runs in DTCM; AXI SRAM is free until the firmware starts.
        let scratch = unsafe {
            core::slice::from_raw_parts_mut(
                AXI_SRAM.start as *mut u8,
                (AXI_SRAM.end - AXI_SRAM.start) as usize,
            )
        };
        restore_pcb_revision(scratch)?;
        initialize_battery()?;
        initialize_usb_hardware();
        let otg = unsafe { &*stm32h7::stm32h725::OTG1_HS_GLOBAL::ptr() };
        let device = unsafe { &*stm32h7::stm32h725::OTG1_HS_DEVICE::ptr() };
        let power = unsafe { &*stm32h7::stm32h725::OTG1_HS_PWRCLK::ptr() };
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

    // N0120-Claude: restore_pcb_revision() may have lifted the write protection (through
    // unlock()); set it again so the firmware can't erase or reprogram the bootloader.
    let _ = protect_bootloader_sectors();
    if epsilon {
        claude_bridge();
    }

    unsafe { jump(stack, reset, None) }
}

/// N0120-Claude bridge: USART1 and MPU windows for the unprivileged "Claude" app, which
/// talks to the ESP32 bridge over a serial link.
///
/// USART1 on PB6 (TX) / PB7 (RX), AF7, 115200 baud from the 135 MHz APB2 clock. Epsilon
/// doesn't touch these pins or USART1, so the setup survives the handover. MPU region 8
/// gives unprivileged read/write over the USART1 register page; regions 9 and 10 do the
/// same for the RCC clock enables and the GPIOB configuration, so the app can bring the
/// USART back after Epsilon's sleep turns it off. Epsilon only programs regions 0-7, so
/// these persist once it enables the MPU again.
///
/// Single-wire build (N0120_SINGLE_WIRE=1 make bootloader), for a calculator whose TX pad
/// is gone: half-duplex (CR3.HDSEL) with TX/RX swapped (CR2.SWAP), so PB7, the RX pad,
/// carries both directions. PB7 is open-drain with its pull-up; PB6 is analog.
#[cfg(target_arch = "arm")]
fn claude_bridge() {
    const SINGLE_WIRE: bool = option_env!("N0120_SINGLE_WIRE").is_some();
    unsafe {
        let apb2enr = 0x5802_44F0 as *mut u32;
        write_volatile(apb2enr, read_volatile(apb2enr) | (1 << 4));
        let _ = read_volatile(apb2enr);
        let ahb4enr = 0x5802_44E0 as *mut u32;
        write_volatile(ahb4enr, read_volatile(ahb4enr) | (1 << 1)); // GPIOB clock
        let _ = read_volatile(ahb4enr);

        let gpiob: usize = 0x5802_0400;
        let moder = gpiob as *mut u32;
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
        write_volatile(usart1 as *mut u32, 0);
        write_volatile((usart1 + 0x0C) as *mut u32, 1172);
        if SINGLE_WIRE {
            let cr2 = (usart1 + 0x04) as *mut u32;
            write_volatile(cr2, read_volatile(cr2) | (1 << 15));
            let cr3 = (usart1 + 0x08) as *mut u32;
            write_volatile(cr3, read_volatile(cr3) | (1 << 3));
            // PB6 analog (11), PB7 alternate function (10).
            write_volatile(moder, (read_volatile(moder) & !(0xF << 12)) | (0xB << 12));
        }
        // GTPR (unused outside smartcard/IrDA) holds a marker telling the app that the
        // RCC and GPIOB windows below exist, so it may redo this bring-up after sleep.
        write_volatile((usart1 + 0x10) as *mut u32, 0x5A);
        write_volatile(usart1 as *mut u32, 0x0D);

        let mpu_type = read_volatile(0xE000_ED90 as *const u32);
        if (mpu_type >> 8) & 0xFF > 10 {
            // Device memory, full access, never execute.
            let attributes = (1 << 28) | (3 << 24) | (1 << 18) | (1 << 16) | 1;
            for (region, base, size_field) in [
                (8u32, 0x4001_1000u32, 9u32), // USART1, 1 KiB
                (9, 0x5802_44E0, 4),          // RCC AHB4ENR..APB4ENR, 32 bytes
                (10, 0x5802_0400, 5),         // GPIOB mode..AFRL, 64 bytes
            ] {
                write_volatile(0xE000_ED98 as *mut u32, region);
                write_volatile(0xE000_ED9C as *mut u32, base);
                write_volatile(0xE000_EDA0 as *mut u32, attributes | (size_field << 1));
            }
        }
    }
}

#[cfg(target_arch = "arm")]
pub unsafe fn jump(stack: u32, reset: u32, vectors: Option<u32>) -> ! {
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
        if let Some(vectors) = vectors {
            write_volatile(0xE000_ED08 as *mut u32, vectors); // VTOR
        }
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

#[cfg(target_arch = "arm")]
pub fn claim_boot_address() -> Result<(), ()> {
    use stm32h7::stm32h725::FLASH;

    const LIBRECALC: u16 = 0x0800;
    const ROM_DFU: u16 = 0x1FF0;
    const BOOT_PRG_VALUE: u32 = (ROM_DFU as u32) << 16 | LIBRECALC as u32;
    const BOOT_PRG: *mut u32 = 0x5200_2044 as *mut u32;

    let flash = unsafe { &*FLASH::ptr() };

    let boot = flash.boot_cur().read();
    if boot.boot_cm_add0().bits() == LIBRECALC && boot.boot_cm_add1().bits() == ROM_DFU {
        return Ok(());
    }

    if flash.sr().read().bits() & ((1 << 0) | (1 << 2) | (1 << 3)) != 0
        || flash.optsr_cur().read().opt_busy().bit_is_set()
    {
        return Err(());
    }

    cortex_m::interrupt::free(|_| {
        flash.ccr().write(|w| unsafe { w.bits(0x0FFE_0000) });
        flash.optccr().write(|w| w.clr_optchangeerr().set_bit());
        cortex_m::asm::dsb();

        if flash.cr().read().lock().bit_is_set() {
            flash.keyr().write(|w| unsafe { w.bits(0x4567_0123) });
            flash.keyr().write(|w| unsafe { w.bits(0xCDEF_89AB) });
        }
        if flash.optcr().read().optlock().bit_is_set() {
            flash.optkeyr().write(|w| unsafe { w.bits(0x0819_2A3B) });
            flash.optkeyr().write(|w| unsafe { w.bits(0x4C5D_6E7F) });
        }
        if flash.cr().read().lock().bit_is_set() || flash.optcr().read().optlock().bit_is_set() {
            flash.optcr().modify(|_, w| w.optlock().set_bit());
            flash.cr().modify(|_, w| w.lock().set_bit());
            return Err(());
        }

        unsafe { write_volatile(BOOT_PRG, BOOT_PRG_VALUE) };
        cortex_m::asm::dsb();
        flash.optcr().modify(|_, w| w.optstart().set_bit());

        let mut done = false;
        for _ in 0..5_000_000 {
            if flash.optsr_cur().read().opt_busy().bit_is_clear()
                && flash.optcr().read().optstart().bit_is_clear()
            {
                done = true;
                break;
            }
        }

        flash.optcr().modify(|_, w| w.optlock().set_bit());
        flash.cr().modify(|_, w| w.lock().set_bit());

        let boot = flash.boot_cur().read();
        if done
            && flash.optsr_cur().read().optchangeerr().bit_is_clear()
            && boot.boot_cm_add0().bits() == LIBRECALC
            && boot.boot_cm_add1().bits() == ROM_DFU
        {
            Ok(())
        } else {
            Err(())
        }
    })
}
