/*
    Linker script for the rp2350-riscv kickstart booted from flash
    (core.elf).

    The boot ROM enters the image at its lowest address, 0x10000000 (XIP
    flash), so _start (.aros.init) comes first, with the IMAGE_DEF block
    after it in the first 4 KB. Code and read-only data run from flash,
    except RP2350_SRAMCODE (kernel_intern.h), which goes with .data;
    the boot stack, .data (copied from flash by startup.S) and .bss sit
    at the bottom of main SRAM, and the SRAM from _end up to 0x20082000
    is the AROS memory pool (kernel_startup.c). Adapted from
    arch/riscv-virt/kernel/ldscript.lds.
*/

OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
    SRAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 0x82000
}

SECTIONS
{
    .text : {
        __text_start = .;
        KEEP(*(SORT_NONE(.aros.init*)))
        . = ALIGN(4);
        __image_def_start = .;
        KEEP(*(.image_def))
        __image_def_end = .;
        *(.text*)                   /* wildcard for "gcc -ffunction-sections" */
        *(.gnu.linkonce.t.*)
        . = ALIGN(16);
        __text_end = .;
    } > FLASH

    .rodata : {
        __rodata_start = .;
        *(.rodata*)
        *(.srodata*)
        *(.gnu.linkonce.r.*)
        *(.eh_frame_hdr)
        *(.eh_frame)
        . = ALIGN(16);
        __rodata_end = .;
    } > FLASH

    /* At the bottom of SRAM: an overflow runs below SRAM's start
       (0x20000000) rather than into .data */
    .stack (NOLOAD) : {
        __boot_stack = .;
        . += 0x4000;
        __boot_stack_end = .;
    } > SRAM

    .data : {
        . = ALIGN(16);
        __data_start = .;
        /* RP2350_SRAMCODE/SRAMDATA (kernel_intern.h): first, so the
           code runs from SRAM in both images */
        __sramtext_start = .;
        *(.sramtext*)
        . = ALIGN(4);
        __sramtext_end = .;
        *(.sramdata*)
        . = ALIGN(4);
        *(.data*)                   /* wildcard for "gcc -fdata-sections" */
        *(.gnu.linkonce.d.*)
        . = ALIGN(16);
        start_ctors = .; *(SORT(.ctor*)) LONG(0)
        start_dtors = .; *(SORT(.dtor*)) LONG(0)
        __global_pointer$ = . + 0x800;
        *(.sdata*)
        . = ALIGN(16);
        __data_end = .;
    } > SRAM AT > FLASH
    __data_load = LOADADDR(.data);

    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.sbss*)
        *(.bss*)                    /* wildcard for "gcc -fdata-sections" */
        *(.gnu.linkonce.b.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } > SRAM

    /* End of the image in flash, and start of the memory pool */
    __kernel_end = __data_load + SIZEOF(.data);
    _end = ALIGN(__bss_end, 64);

    ASSERT(__image_def_end - __image_def_start == 20, "IMAGE_DEF missing")
    ASSERT(__image_def_end <= 0x10001000, "IMAGE_DEF past the first 4 KB")
    ASSERT(_end < 0x20082000, "nothing left of SRAM for the pool")
}
