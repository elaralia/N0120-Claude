/* startup.s — Bare-metal startup for the N0120 external-flash firmware.
 *
 * Layout matches what LibreCalc bootloader's boot_slot() expects:
 *   offset 0x00: schema (u32) = 1
 *   offset 0x04: magic  (u32) = 0x4C43414C ("LCAL")
 *   offset 0x08: version (8 bytes, NUL-padded)
 *   offset 0x20: initial SP
 *   offset 0x24: Reset handler (Thumb)
 */

    .syntax unified
    .cpu    cortex-m7
    .fpu    fpv5-sp-d16
    .thumb

/* ---- LibreCalc slot header (offset 0x00) ---- */
    .section .lc_header, "a", %progbits
    .word   1                   /* schema = 1 (LibreCalc native) */
    .word   0x4C43414C          /* magic  = "LCAL" */
    .ascii  "1.0.0\0\0\0"      /* version, 8 bytes */
    .word   0                   /* padding to 0x14 */
    .word   0                   /* padding to 0x18 */
    .word   0                   /* padding to 0x1C */

/* ---- Vector table (offset 0x20) ---- */
    .section .vectors, "a", %progbits
    .word   _stack_top          /* +0x20: initial SP */
    .word   Reset_Handler       /* +0x24: Reset */
    .word   NMI_Handler         /* +0x28 */
    .word   HardFault_Handler   /* +0x2C */
    .word   MemManage_Handler   /* +0x30 */
    .word   BusFault_Handler    /* +0x34 */
    .word   UsageFault_Handler  /* +0x38 */
    .word   0, 0, 0, 0         /* +0x3C..0x48: reserved */
    .word   SVC_Handler         /* +0x4C */
    .word   DebugMon_Handler    /* +0x50 */
    .word   0                   /* +0x54: reserved */
    .word   PendSV_Handler      /* +0x58 */
    .word   SysTick_Handler     /* +0x5C */

/* ---- Reset handler ---- */
    .section .text, "ax", %progbits
    .thumb_func
    .global Reset_Handler
    .type   Reset_Handler, %function
Reset_Handler:
    /* Copy .data from flash (LMA) to RAM (VMA). */
    ldr     r0, =_data_start
    ldr     r1, =_data_end
    ldr     r2, =_data_load
    cmp     r0, r1
    beq     .Ldata_done
.Ldata_copy:
    ldr     r3, [r2], #4
    str     r3, [r0], #4
    cmp     r0, r1
    blo     .Ldata_copy
.Ldata_done:

    /* Zero .bss. */
    ldr     r0, =_bss_start
    ldr     r1, =_bss_end
    movs    r2, #0
    cmp     r0, r1
    beq     .Lbss_done
.Lbss_zero:
    str     r2, [r0], #4
    cmp     r0, r1
    blo     .Lbss_zero
.Lbss_done:

    bl      main
    b       .               /* hang if main ever returns */
    .size   Reset_Handler, . - Reset_Handler

/* ---- Default handler (infinite loop) ---- */
    .thumb_func
    .global Default_Handler
    .type   Default_Handler, %function
Default_Handler:
    b       .
    .size   Default_Handler, . - Default_Handler

    .weak   NMI_Handler
    .thumb_set NMI_Handler, Default_Handler
    .weak   HardFault_Handler
    .thumb_set HardFault_Handler, Default_Handler
    .weak   MemManage_Handler
    .thumb_set MemManage_Handler, Default_Handler
    .weak   BusFault_Handler
    .thumb_set BusFault_Handler, Default_Handler
    .weak   UsageFault_Handler
    .thumb_set UsageFault_Handler, Default_Handler
    .weak   SVC_Handler
    .thumb_set SVC_Handler, Default_Handler
    .weak   DebugMon_Handler
    .thumb_set DebugMon_Handler, Default_Handler
    .weak   PendSV_Handler
    .thumb_set PendSV_Handler, Default_Handler
    .weak   SysTick_Handler
    .thumb_set SysTick_Handler, Default_Handler
