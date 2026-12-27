/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Machine mode bring-up for the esp32p4-riscv target.

    Entered from startup.S with the hart number in a0 and, for now,
    nothing in a1; the second argument is where a built-in device tree
    would arrive if this platform grows one.

    The order it works in: silence the watchdogs the ROM armed, bring up
    the CLIC and the tick, the memory, the clocks and the PSRAM, load the
    BSP package from flash, and hand the machine to exec.
*/

#define __KERNEL_NOLIBBASE__

#include <inttypes.h>
#include <string.h>

#include <exec/types.h>
#include <asm/cpu.h>

#include <exec/execbase.h>
#include <exec/lists.h>
#include <exec/libraries.h>
#include <exec/resident.h>
#include <exec/memory.h>
#include <aros/kernel.h>
#include <aros/asmcall.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <exec/io.h>
#include <devices/timer.h>

#include <kernel_base.h>
#include <kernel_globals.h>
#include <kernel_romtags.h>
#include <tlsf.h>

#include "hardware.h"
#include "psram.h"
#include "kernel_intern.h"

/* Filled in by the link script; array form so the name is the address */
extern char __text_start[], __text_end[];
extern char __rodata_start[], __rodata_end[];
extern char __data_start[], __data_end[];
extern char __bss_start[], __bss_end[];
extern char __kernel_end[];
extern char __romtags_start[], __romtags_end[];
extern char __kernel_lowest[], __kernel_highest[];

/* Not static: the exec arch layer's CacheClearU() has no range of its own
   and needs to know how much of the external window is real. */
unsigned long __esp32p4_psram_size;
static struct MemHeader *__esp32p4_mh_psram;
static IPTR bsp_low, bsp_high;

/*
 * What the kernel tells exec about the machine. The minimum here: where
 * this image is, so exec does not hand it out, and what the heap is.
 * There is no device tree and no command line to pass on.
 */
/*
 * Room for every tag below plus TAG_DONE, with slack.  A boot tag list that
 * runs off its own end is not diagnosable from the far side: the resource
 * that reads it walks until TAG_DONE and finds whatever follows in memory.
 */
static struct TagItem BootTags[12];

static struct TagItem *krnPrepareBootTags(void)
{
    struct TagItem *tag = BootTags;

    tag->ti_Tag  = KRN_KernelBase;
    tag->ti_Data = (IPTR)__text_start;
    tag++;
    /* The RAM the image sits in, which is not where its code is when the
       code is mapped from flash */
    tag->ti_Tag  = KRN_KernelLowest;
    tag->ti_Data = (IPTR)__kernel_lowest;
    tag++;
    tag->ti_Tag  = KRN_KernelHighest;
    tag->ti_Data = (IPTR)__kernel_highest;
    tag++;
    tag->ti_Tag  = KRN_MEMLower;
    tag->ti_Data = (IPTR)__kernel_end;
    tag++;
    tag->ti_Tag  = KRN_MEMUpper;
    tag->ti_Data = P4_HEAP_LOW_END;
    tag++;
    tag->ti_Tag  = KRN_BootLoader;
    tag->ti_Data = (IPTR)"ESP32-P4 ROM";
    tag++;
    if (__ks_debuginfo)
    {
        tag->ti_Tag  = KRN_DebugInfo;
        tag->ti_Data = (IPTR)__ks_debuginfo;
        tag++;
    }
    tag->ti_Tag  = TAG_DONE;
    tag->ti_Data = 0;

    /*
     * And the same list where kernel.resource hands it out.  Passing it to
     * krnPrepareExecBase() is not enough: that reaches exec, while
     * KrnGetBootInfo() returns this global, and bootloader.resource reads
     * only the latter.  Until this was set, that resource came up with no
     * loader name and no arguments no matter what the tags said, which is
     * how the command line looked plumbed and was not.  The sibling
     * riscv-native/sifive_u port assigns it in the same place.
     */
    BootMsg = BootTags;

    return BootTags;
}

/* Register the verified PSRAM as an Exec memory region. */
static int krnP4PublishPSRAM(IPTR first_free)
{
    IPTR end = P4_PSRAM_WINDOW_BASE + __esp32p4_psram_size;

    if (first_free > ~(IPTR)0 - 15)
        return 0;
    first_free = (first_free + 15) & ~(IPTR)15;
    if (first_free >= end || end - first_free <= sizeof(struct MemHeader) * 2)
    {
        krnP4PutStr("[psram]  no room remains for an external memory header\n");
        return 0;
    }

    /*
     * MEMF_FAST means ordinary, non-chip RAM, as on every other port; it
     * says nothing about speed.  Without it AvailMem(MEMF_FAST) left out
     * the PSRAM and an explicit MEMF_FAST request could only get internal
     * SRAM.  The priority below the code-capable SRAM still keeps untyped
     * allocations there first.
     */
    __esp32p4_mh_psram = (struct MemHeader *)first_free;
    krnCreateMemHeader("External Memory", -20, (APTR)first_free,
                       end - first_free,
                       MEMF_FAST | MEMF_PUBLIC | MEMF_KICK | MEMF_LOCAL);
    return 1;
}

#ifdef P4_FLASH_LAYOUT_AB
extern const unsigned char __p4_bsp_start[], __p4_bsp_end[];

/* Wait for the watchdog reset that rolls a failed trial back. */
static void krnP4ABWaitForReset(void)
{
    for (;;)
        asm volatile("wfi");
}
#else
#define BSP_HEADER_SIZE 128
#endif

static IPTR krnP4LoadBSP(void)
{
    const IPTR base = P4_PSRAM_WINDOW_BASE;
    const IPTR end = base + __esp32p4_psram_size;
    const unsigned char *package = (const unsigned char *)base;
    IPTR size, start, lo, hi, used;
#ifdef P4_FLASH_LAYOUT_AB
    if (krnP4ABBoot() < 0)
    {
        if (krnP4ABStop("A/B slot or OTA data not recognised"))
            krnP4ABWaitForReset();
        return base;
    }
    /* The second stage verified the app image including these bytes. */
    size = (IPTR)__p4_bsp_end - (IPTR)__p4_bsp_start;
    if (size <= 8 || size > end - base)
        goto rejected;
    start = (base + size + 15) & ~(IPTR)15;
    if (start >= end)
        goto rejected;
    memcpy((void *)base, __p4_bsp_start, size);
#else
    static const unsigned char magic[8] = "P4ABPKG\1";
    static const unsigned char reserved[16];
    unsigned long offset, part_size;
    _Alignas(4) unsigned char header[BSP_HEADER_SIZE];
    IPTR core_size;
    int found = krnP4BSPPartition(&offset, &part_size);

    if (found == 0)
        return base;
    if (found < 0 || part_size < sizeof(header) ||
        !krnP4FlashBootCopy(offset, header, sizeof(header)) ||
        memcmp(header, magic, sizeof(magic)) != 0 ||
        memcmp(header + 112, reserved, sizeof(reserved)) != 0 ||
        !krnP4BSPSHA256Matches(header, 80, header + 80))
        goto rejected;
    core_size = (IPTR)header[8] | ((IPTR)header[9] << 8) |
                ((IPTR)header[10] << 16) | ((IPTR)header[11] << 24);
    size = (IPTR)header[12] | ((IPTR)header[13] << 8) |
           ((IPTR)header[14] << 16) | ((IPTR)header[15] << 24);
    if (core_size < 56 || size <= 8 || size > part_size - sizeof(header) || size > end - base)
        goto rejected;
    start = (base + size + 15) & ~(IPTR)15;
    if (start >= end || !krnP4FlashBootCopy(offset + sizeof(header), (void *)base, size))
        goto rejected;
    if (!krnP4BSPSHA256Matches(package, size, header + 48))
    {
        krnP4PutStr("[bsp] Flash payload SHA-256 mismatch\n");
        goto rejected;
    }
#endif
    if (memcmp(package, "PKG\1", 4) != 0 ||
        (((IPTR)package[4] << 24) | ((IPTR)package[5] << 16) |
         ((IPTR)package[6] << 8) | package[7]) != size)
        goto rejected;
    if (krnLoadPackage((void *)base, size, start, end, &lo, &hi, &used) <= 0 ||
        lo < start || hi <= lo || used < hi || used > end ||
        !krnP4SyncCode((void *)lo, hi - lo))
        goto rejected;
    bsp_low = lo;
    bsp_high = hi;
    krnP4PutStr("[bsp] Flash modules ready\n");
    return used;

rejected:
    __ks_debuginfo = NULL;
    krnP4PutStr("[bsp] Flash package rejected\n");
#ifdef P4_FLASH_LAYOUT_AB
    if (krnP4ABStop("A/B BSP rejected"))
        krnP4ABWaitForReset();
#endif
    return base;
}

/*
 * Hand the machine to exec. Everything above this point exists to make
 * this call possible: a heap it can allocate from, the extent of the
 * image it must not hand out, and a tick to schedule on.
 */
static void krnStartExec(void)
{
    struct MemHeader *mh = __esp32p4_mh_low;
    UWORD *ranges[5];

    if (!mh)
    {
        krnP4PutStr("[exec]   no usable heap - cannot start exec\n");
        return;
    }

    /* TLSF, as the other modern ports do. The converted header is placed
       at the first free chunk, so the returned pointer is not the region
       base. */
    {
        struct MemHeader *tmh = krnConvertMemHeaderToTLSF(mh);

        if (tmh)
        {
            mh = tmh;
        }
    }

    ranges[0] = (UWORD *)__romtags_start;
    ranges[1] = (UWORD *)__romtags_end;
    if (bsp_high > bsp_low)
    {
        ranges[2] = (UWORD *)bsp_low;
        ranges[3] = (UWORD *)bsp_high;
        ranges[4] = (UWORD *)-1;
    }
    else
        ranges[2] = (UWORD *)-1;

    if (!krnPrepareExecBase(ranges, mh, krnPrepareBootTags()))
    {
        krnP4PutStr("[exec]   krnPrepareExecBase FAILED\n");
        return;
    }

    /*
     * The rate the VBlank chain is raised at. timer.device reads it for
     * its EClock and derives VBlankTime from it, so a wrong value here
     * becomes wrong time everywhere later.
     */
    SysBase->VBlankFrequency = P4_TICK_HZ;

    /* Exec owns a memory list now, so the data-only region can join it */
    if (__esp32p4_mh_high)
    {
        Enqueue(&SysBase->MemList, &__esp32p4_mh_high->mh_Node);
    }

    /* And the external memory, converted like the primary region: thirty
       two megabytes is more than the plain allocator's linear scan should
       be asked to walk. */
    if (__esp32p4_mh_psram)
    {
        struct MemHeader *tmh = krnConvertMemHeaderToTLSF(__esp32p4_mh_psram);

        if (tmh)
            __esp32p4_mh_psram = tmh;

        Enqueue(&SysBase->MemList, &__esp32p4_mh_psram->mh_Node);
    }

    {
        struct MemHeader *m;

        ForeachNode(&SysBase->MemList, m)
        {
            krnP4PutStr("[exec]   memory ");
            krnP4PutHex32((uint32_t)(IPTR)m->mh_Lower);
            krnP4PutStr(" - ");
            krnP4PutHex32((uint32_t)(IPTR)m->mh_Upper);
            krnP4PutStr(", ");
            krnP4PutDec((uint32_t)m->mh_Free);
            krnP4PutStr(" bytes free\n");
        }
    }

    /* From here on tasks print, and the console must not block them */
    krnP4ConsoleRuntime();

    InitCode(RTF_SINGLETASK, 0);
    InitCode(RTF_COLDSTART, 0);
    krnP4PutStr("[exec]   cold-start residents initialized\n");
#ifdef P4_FLASH_LAYOUT_AB
    /* Both are mandatory residents in the board's BSP package. Presence
     * on Exec's lists means their initialization published each module. */
    Forbid();
    int bsp_ready = FindName(&SysBase->ResourceList, "bootloader.resource") &&
                    FindName(&SysBase->LibList, "expansion.library");
    Permit();
    krnP4ABReady(bsp_ready);
#endif
}

void kernel_cstart(unsigned long hartid, void *fdt)
{
    (void)fdt;

    /*
     * platform_init() comes after a line of output, not before, so that a
     * hang inside it is still attributable to it.
     */
    krnP4PutStr("\n\n[kernel] entered on hart ");
    krnP4PutDec((uint32_t)hartid);
    krnP4PutStr("\n");
    krnWdtReportReset();
    platform_init();

    krnCLICInit();
    /* riscv-native dispatches the tick through the hook table, so the
       table has to be filled before the tick starts */
    krnP4PlatformHooks();
    krnTimerInit();
    csr_set(mstatus, MSTATUS_MIE);
    krnWdtArm();

    krnRAMInit();

    /*
     * The digital supply, before the clock that runs on it. Reset leaves
     * the setting at 20; this chip's PSRAM needs 26, and the PMU survives a
     * CPU reset, so a boot after the vendor firmware would inherit a working
     * supply and a boot from cold would not. It is not part of the PSRAM
     * bring-up because it is not a PSRAM setting, and 20 does not carry the
     * clock raised below.
     */
    krnP4SupplyUp();

#ifdef P4_CPU_MHZ
    /*
     * The CPU clock, before PSRAM: the PSRAM read sampling is calibrated
     * below, and the AXI path to the controller runs on MEM_CLK, which this
     * changes.
     */
    if (!krnP4CPUClockSet(P4_CPU_MHZ))
        krnP4PutStr("[clock]  the divider change was refused, unchanged\n");
#endif

    /*
     * Whatever the last boot left running, before the PSRAM is touched. A
     * CPU reset does not reset the GDMA, so a scanout left running by
     * earlier firmware is still reading over AXI while the bring-up below
     * reconfigures the MSPI controller it reads through; that has hung the
     * bring-up until a power cycle.
     */
    krnP4ScanoutQuiesce();

    {
        struct P4PSRAMInfo psram;
        unsigned long bad = 0;
        int up;

        /*
         * With interrupts off: the tick is already running, and a bring-up
         * that can be interrupted between a controller write and the
         * transaction that depends on it is not a sequence.
         */
        csr_clear(mstatus, MSTATUS_MIE);
        up = krnPSRAMBringUp(&psram, P4_PSRAM_TARGET_HZ);
        csr_set(mstatus, MSTATUS_MIE);

        if (up)
        {
            krnPSRAMMap(psram.size);
            if (!krnPSRAMVerify(psram.size, &bad))
            {
                krnP4PutStr("[psram]  mapped, but ");
                krnP4PutHex32((uint32_t)bad);
                krnP4PutStr(" did not read back\n");
                psram.size = 0;
            }
        }
        else
            psram.size = 0;

        krnP4PutStr("[psram]  ");
        if (psram.size)
        {
            krnP4PutDec((uint32_t)(psram.size / (1024 * 1024)));
            krnP4PutStr(" MB at ");
            krnP4PutDec((uint32_t)(psram.clock_hz / 1000000));
            krnP4PutStr(" MHz\n");
        }
        else
            krnP4PutStr("not available\n");

        __esp32p4_psram_size = psram.size;
    }

#ifdef P4_FLASH_LAYOUT_AB
    if (!__esp32p4_psram_size && krnP4ABStop("A/B boot requires PSRAM"))
        krnP4ABWaitForReset();
#endif
    if (__esp32p4_psram_size)
        (void)krnP4PublishPSRAM(krnP4LoadBSP());

    krnStartExec();

    /* The headless core has no DOS startup to take over this thread. */
    for (;;)
        krnTimerWait(P4_TICK_HZ);
}
