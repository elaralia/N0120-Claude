/* linker.ld — Linker script for N0120 bare-metal firmware in external flash.
 *
 * Loaded at 0x90000000 (slot A) by the LibreCalc bootloader.
 * Stack in DTCM (fastest, zero wait-state on Cortex-M7).
 * Variables in AXI SRAM (the main 320 KB block).
 */

MEMORY
{
    FLASH   (rx)  : ORIGIN = 0x90000000, LENGTH = 4M
    DTCM    (rw)  : ORIGIN = 0x20000000, LENGTH = 128K
    AXISRAM (rw)  : ORIGIN = 0x24000000, LENGTH = 320K
}

_stack_top = ORIGIN(DTCM) + LENGTH(DTCM);   /* 0x20020000 */

SECTIONS
{
    .lc_header 0x90000000 :
    {
        KEEP(*(.lc_header))
    } > FLASH

    /* Vector table at exactly offset 0x20 from slot base. */
    .vectors 0x90000020 :
    {
        KEEP(*(.vectors))
    } > FLASH

    .text :
    {
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    .data :
    {
        _data_start = .;
        *(.data*)
        . = ALIGN(4);
        _data_end = .;
    } > AXISRAM AT> FLASH
    _data_load = LOADADDR(.data);

    .bss (NOLOAD) :
    {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > AXISRAM

    /* Discard exception-unwinding tables (not needed bare-metal). */
    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
    }
}
