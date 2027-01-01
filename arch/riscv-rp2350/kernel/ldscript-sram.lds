/*
    Linker script for the rp2350-riscv kickstart loaded into SRAM by a
    debugger (core-sram.elf: gdb `load`, then start at 0x20000000).

    The same objects as core.elf (ldscript.lds), everything in main SRAM
    from 0x20000000, _start first; .data needs no copy. No IMAGE_DEF:
    the boot ROM never sees this image. The SRAM from _end up to
    0x20082000 is the AROS memory pool (kernel_startup.c).
*/

OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    SRAM  (rwx) : ORIGIN = 0x20000000, LENGTH = 0x82000
}

SECTIONS
{
    .text : {
        __text_start = .;
        KEEP(*(SORT_NONE(.aros.init*)))
        *(.text*)                   /* wildcard for "gcc -ffunction-sections" */
        *(.gnu.linkonce.t.*)
        . = ALIGN(16);
        __text_end = .;
    } > SRAM

    .rodata : {
        __rodata_start = .;
        *(.rodata*)
        *(.srodata*)
        *(.gnu.linkonce.r.*)
        *(.eh_frame_hdr)
        *(.eh_frame)
        . = ALIGN(16);
        __rodata_end = .;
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
    } > SRAM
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

    /* After .bss: an overflow runs into .bss */
    .stack (NOLOAD) : {
        __boot_stack = .;
        . += 0x4000;
        __boot_stack_end = .;
    } > SRAM

    /DISCARD/ : { *(.image_def) }

    /* End of the loaded image, and start of the memory pool */
    __kernel_end = __data_end;
    _end = ALIGN(__boot_stack_end, 64);

    ASSERT(_end < 0x20082000, "nothing left of SRAM for the pool")
}
