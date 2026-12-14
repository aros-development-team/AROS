/*
    Copyright (C) 2024-2026, The AROS Development Team. All rights reserved.

    Desc: AArch64 bootstrap memory layout
*/

#ifndef _BOOTMEM_H
#define _BOOTMEM_H

#include <stdint.h>

/*
 * AArch64 boot memory layout. Boot data lives in .bss, not below the
 * image: on the Pi 5, 0x1000-0x80000 is BL31.
 *
 * Page table structure for AArch64 with 4KB granule:
 *   Level 0 (PGD): 512 entries, each covering 512GB -> 1 page  (4KB)
 *   Level 1 (PUD): 512 entries, each covering 1GB   -> 1 page  (4KB)
 *   Level 2 (PMD): 512 entries, each covering 2MB   -> 4 pages (16KB, for 4GB coverage)
 *
 * We use 2MB block descriptors at level 2 (similar to ARM32's 1MB sections).
 */

#define __boot_vectsize              0x800    /* AArch64 exception vector table: 2KB */
#define __boot_bootstacksize         (768 << 3)
#define __boot_boottagssize          (64 << 4)

/* Page table sizes */
#define PGD_SIZE                        4096     /* Level 0: 512 entries x 8 bytes */
#define PUD_SIZE                        4096     /* Level 1: 512 entries x 8 bytes */
#define PMD_SIZE                        (4*4096) /* Level 2: 4 pages for 4GB coverage */

struct bootmem
{
    uint8_t     bm_vectors[__boot_vectsize];                          /* 0x0000 */
    uint8_t     bm_padding1[(0x4000 - __boot_vectsize - __boot_bootstacksize - __boot_boottagssize - 16)];
    uint8_t     bm_boottags[__boot_boottagssize];
    uint8_t     bm_bootstack[__boot_bootstacksize];
    uint8_t     bm_padding2[16];
    /* 0x4000 */
    uint8_t     bm_mboxmsg[0x1000];                                     /* 0x4000 - platform scratch (Pi: VideoCore mailbox) */
    uint8_t     bm_mctrampoline[0x2000];                                 /* 0x5000 - SMP trampoline */
    /* 0x7000 - Page tables */
    uint8_t     bm_pgd[PGD_SIZE];                                        /* Level 0 page table */
    uint8_t     bm_pud[PUD_SIZE];                                        /* Level 1 page table */
    uint8_t     bm_pmd[PMD_SIZE];                                        /* Level 2 page tables (2MB blocks) */
}  __attribute__((packed));

extern struct bootmem __bootmem;

#define BOOTMEMADDR(offset) (&__bootmem.offset)

#endif	/* _BOOTMEM_H */
