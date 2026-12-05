/*
    Linker script for the virt-riscv kickstart (core.elf).

    QEMU's virt machine with -bios none jumps to 0x80000000 in M-mode, so
    _start (.aros.init) must come first there. Adapted from
    arch/riscv64-sbi/kernel/ldscript.lds: no PE/COFF tail, 32-bit
    ctor/dtor terminators, no MMU page alignment.
*/

OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
    . = 0x80000000;

    .text : {
        __text_start = .;
        KEEP(*(SORT_NONE(.aros.init*)))
        *(.text*)                   /* wildcard for "gcc -ffunction-sections" */
        *(.gnu.linkonce.t.*)
        . = ALIGN(16);
        __text_end = .;
    }

    .rodata : {
        __rodata_start = .;
        *(.rodata*)
        *(.srodata*)
        *(.gnu.linkonce.r.*)
        *(.eh_frame_hdr)
        *(.eh_frame)
        . = ALIGN(16);
        __rodata_end = .;
    }

    .data : {
        __data_start = .;
        *(.data*)                   /* wildcard for "gcc -fdata-sections" */
        *(.gnu.linkonce.d.*)
        . = ALIGN(16);
        start_ctors = .; *(SORT(.ctor*)) LONG(0)
        start_dtors = .; *(SORT(.dtor*)) LONG(0)
    }

    .sdata : {
        __global_pointer$ = . + 0x800;
        *(.sdata*)
    }

    .bss : {
        . = ALIGN(16);
        __bss_start = .;
        *(.sbss*)
        *(.bss*)                    /* wildcard for "gcc -fdata-sections" */
        *(.gnu.linkonce.b.*)
        *(COMMON)
        . = ALIGN(16);
        __bss_end = .;
    }

    . = ALIGN(4096);
    __kernel_end = .;
}
