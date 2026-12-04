/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Kernel startup for the virt-riscv target.

    Entered from startup.S in M-mode on hart 0 with the hart id and the
    device tree address QEMU passed. Prints a banner, starts the CLINT
    tick, builds the memory header and brings exec up from the romtags
    in the image (kernel, exec, task, utility). Self-tests named on the
    command line (kernel_tests.c) then run and end the QEMU run through
    sifive_test with the verdict; otherwise the boot halts.

    Adapted from arch/riscv64-sbi/kernel/kernel_startup.c (krnArgMatch,
    the exec handover): no EFI, framebuffer, MMU, PLIC, ACPI, boot
    package or warm restart.
*/

#include <inttypes.h>

#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/resident.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>
#include <aros/kernel.h>
#include <aros/riscv/cpucontext.h>
#include <asm/cpu.h>
#include <proto/exec.h>

#include "kernel_intern.h"
#include "kernel_romtags.h"

#define __KERNEL_NOLIBBASE__
#include <kernel_globals.h>
#include <proto/kernel.h>
#include "tlsf.h"

/* rom/kernel/kernel_memory.c provides no header for this */
void krnCreateMemHeader(CONST_STRPTR name, BYTE pri, APTR start, IPTR size,
                        ULONG flags);

unsigned long __boot_hartid;

/* kernel.resource publishes the boot tags through KrnGetBootInfo() */
extern struct TagItem *BootMsg;

struct ExecBase *SysBase __attribute__((section(".data"))) = NULL;

/* Linker script symbols delimiting the kernel image */
extern char __text_start[];
extern char __kernel_end[];

/*
 * The command line when QEMU passes none (-append): exec's module init
 * log (DINITCODE, DINITRESIDENT) prints only with sysdebug= in
 * KRN_CmdLine (rom/exec/prepareexecbase.c).
 */
static const char defaultCmdLine[] = "sysdebug=InitCode,InitResident";

#define BOOTTAG_MAX 12
static struct TagItem BootTags[BOOTTAG_MAX];

/* ---------------------------------------------------------------- */
/* The device tree: just /chosen bootargs, read in place             */

static uint32_t be32(const void *p)
{
    const uint8_t *b = p;

    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | b[3];
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return *a == *b;
}

/* /chosen/bootargs, or NULL. A plain walk of the structure block. */
static const char *krnFDTBootArgs(const void *fdt)
{
    const uint8_t *base = fdt;
    const uint8_t *p, *strs;
    int depth = 0, inchosen = 0;

    if (!fdt || be32(base) != 0xd00dfeed)
        return NULL;

    p = base + be32(base + 8);          /* off_dt_struct  */
    strs = base + be32(base + 12);      /* off_dt_strings */

    for (;;)
    {
        uint32_t tok = be32(p);

        p += 4;
        switch (tok)
        {
        case 1:                         /* FDT_BEGIN_NODE */
        {
            const char *name = (const char *)p;
            int len = 0;

            while (name[len])
                len++;
            depth++;
            if (depth == 2)
                inchosen = streq(name, "chosen");
            p += (len + 4) & ~3;
            break;
        }
        case 2:                         /* FDT_END_NODE */
            if (depth == 2)
                inchosen = 0;
            depth--;
            break;
        case 3:                         /* FDT_PROP */
        {
            uint32_t len = be32(p);
            uint32_t nameoff = be32(p + 4);

            if (inchosen && streq((const char *)strs + nameoff, "bootargs") &&
                len > 1)
                return (const char *)(p + 8);
            p += 8 + ((len + 3) & ~3);
            break;
        }
        case 4:                         /* FDT_NOP */
            break;
        default:                        /* FDT_END or garbage */
            return NULL;
        }
    }
}

/* Size of the blob, to keep it out of the free pool */
static uint32_t krnFDTSize(const void *fdt)
{
    if (!fdt || be32(fdt) != 0xd00dfeed)
        return 0;
    return be32((const uint8_t *)fdt + 4);
}

/*
 * Is word present in the command line? Matched on whole words so that
 * "testsched" does not also fire on "notestsched".
 */
int krnArgMatch(const char *args, const char *word)
{
    const char *s;

    for (s = args; *s; s++)
    {
        const char *a = s, *w = word;

        if (s != args && s[-1] != ' ')
            continue;
        while (*w && *a == *w)
        {
            a++;
            w++;
        }
        if (!*w && (!*a || *a == ' '))
            return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- */

static struct TagItem *krnPrepareBootTags(void *fdt, const char *cmdline)
{
    struct TagItem *tag = BootTags;

    tag->ti_Tag  = KRN_KernelBase;
    tag->ti_Data = (IPTR)__text_start;
    tag++;
    tag->ti_Tag  = KRN_KernelLowest;
    tag->ti_Data = (IPTR)__text_start;
    tag++;
    tag->ti_Tag  = KRN_KernelHighest;
    tag->ti_Data = (IPTR)__kernel_end;
    tag++;
    tag->ti_Tag  = KRN_MEMLower;
    tag->ti_Data = (IPTR)__kernel_end;
    tag++;
    tag->ti_Tag  = KRN_MEMUpper;
    tag->ti_Data = (IPTR)(VIRT_RAM_BASE + VIRT_RAM_SIZE);
    tag++;
    tag->ti_Tag  = KRN_FlattenedDeviceTree;
    tag->ti_Data = (IPTR)fdt;
    tag++;
    tag->ti_Tag  = KRN_BootLoader;
    tag->ti_Data = (IPTR)"QEMU virt (-bios none)";
    tag++;
    tag->ti_Tag  = KRN_CmdLine;
    tag->ti_Data = (IPTR)cmdline;
    tag++;
    tag->ti_Tag  = TAG_DONE;
    tag->ti_Data = 0;

    return BootTags;
}

void __attribute__((noreturn)) kernel_cstart(unsigned long hartid, void *fdt)
{
    const char *cmdline;
    struct TagItem *msg;
    unsigned int fail = 0;

    __boot_hartid = hartid;

    /* Before anything can read the time (krnRVIdleWait, the tick) */
    __riscv_arosintern.RVI_TimebaseFreq = VIRT_TIMEBASE_HZ;
    __riscv_arosintern.RVI_TimerTick = krnTimerTick;

    cmdline = krnFDTBootArgs(fdt);
    if (!cmdline)
        cmdline = defaultCmdLine;

    krnUartPutStr("\nAROS/riscv virt-riscv (QEMU virt, M-mode, no MMU)\n");
    krnUartPutStr("hart:      ");
    krnUartPutDec(hartid);
    krnUartPutStr("\nmisa:      ");
    krnUartPutHex(csr_read(misa));
    krnUartPutStr("\nRAM:       ");
    krnUartPutHex(VIRT_RAM_BASE);
    krnUartPutStr(" - ");
    krnUartPutHex(VIRT_RAM_BASE + VIRT_RAM_SIZE - 1);
    krnUartPutStr("\nkernel:    ");
    krnUartPutHex((IPTR)__text_start);
    krnUartPutStr(" - ");
    krnUartPutHex((IPTR)__kernel_end);
    krnUartPutStr("\ndtb:       ");
    krnUartPutHex((IPTR)fdt);
    krnUartPutStr("\ncmdline:   ");
    krnUartPutStr(cmdline);
    krnUartPutStr("\n");

    /* The 100 Hz tick, and M-mode interrupt delivery */
    krnTimerInit(VIRT_TIMEBASE_HZ, 100);
    csr_set(RV_CSR_STATUS, RV_STATUS_IE);

    msg = krnPrepareBootTags(fdt, cmdline);
    BootMsg = msg;

    /*
     * Hand over to exec: one memory header in the RAM after the kernel
     * image (and below the device tree, which QEMU puts near the top),
     * scan the image for residents, create ExecBase and run the resident
     * init chain.
     */
    {
        struct MemHeader *mh;
        UWORD *ranges[3];
        IPTR memlow  = ((IPTR)__kernel_end + 4095) & ~(IPTR)4095;
        IPTR memhigh = VIRT_RAM_BASE + VIRT_RAM_SIZE;
        IPTR dtb = (IPTR)fdt;

        if (krnFDTSize(fdt) && dtb >= memlow && dtb < memhigh)
            memhigh = dtb & ~(IPTR)4095;

        mh = (struct MemHeader *)memlow;
        krnCreateMemHeader("System Memory", 0, (APTR)memlow, memhigh - memlow,
                           MEMF_FAST | MEMF_PUBLIC | MEMF_KICK | MEMF_LOCAL |
                           MEMF_31BIT);
        {
            struct MemHeader *tmh = krnConvertMemHeaderToTLSF(mh);
            if (tmh)
                mh = tmh;
        }

        ranges[0] = (UWORD *)__text_start;
        ranges[1] = (UWORD *)__kernel_end;
        ranges[2] = (UWORD *)-1;

        krnUartPutStr("exec:      preparing ExecBase (memory ");
        krnUartPutHex(memlow);
        krnUartPutStr(" - ");
        krnUartPutHex(memhigh);
        krnUartPutStr(")\n");

        if (!krnPrepareExecBase(ranges, mh, msg))
        {
            krnUartPutStr("[boot] FAIL: krnPrepareExecBase failed\n");
            krnVirtExit(FAIL_EXEC);
        }

        krnUartPutStr("exec:      SysBase @ ");
        krnUartPutHex((IPTR)SysBase);
        krnUartPutStr("\n[boot] InitCode(RTF_SINGLETASK)\n");
        InitCode(RTF_SINGLETASK, 0);

        krnUartPutStr("[boot] InitCode(RTF_COLDSTART)\n");
        InitCode(RTF_COLDSTART, 0);

        /* Nothing (like dos.library) takes over the machine, so
           InitCode returns. Smoke test through the LVO table. */
        {
            struct Task *me = FindTask(NULL);
            struct Library *ub;
            APTR mem;

            krnUartPutStr("exec:      ThisTask = ");
            krnUartPutStr((me && me->tc_Node.ln_Name) ? me->tc_Node.ln_Name
                                                      : "(unnamed)");
            krnUartPutStr("\n");

            mem = AllocMem(64 << 10, MEMF_ANY | MEMF_CLEAR);
            krnUartPutStr("exec:      AllocMem(64K) = ");
            krnUartPutHex((IPTR)mem);
            krnUartPutStr("\n");
            if (mem)
                FreeMem(mem, 64 << 10);

            krnUartPutStr("exec:      AvailMem(MEMF_ANY) = ");
            krnUartPutDec(AvailMem(MEMF_ANY) >> 10);
            krnUartPutStr(" KiB free\n");

            ub = OpenLibrary("utility.library", 0);
            krnUartPutStr("exec:      OpenLibrary(utility) = ");
            krnUartPutHex((IPTR)ub);
            if (ub)
            {
                krnUartPutStr(" v");
                krnUartPutDec(ub->lib_Version);
                CloseLibrary(ub);
            }
            krnUartPutStr("\n");
            if (!me || !mem || !ub)
                fail |= FAIL_EXEC;
        }

        /* Self-tests named on the command line (kernel_tests.c): the
           QEMU run then ends through sifive_test with the verdict */
        if (krnRunTests(cmdline, &fail))
        {
            krnUartPutStr(fail ? "[virt] FAIL, code " : "[virt] PASS\n");
            if (fail)
            {
                krnUartPutDec(fail);
                krnUartPutStr("\n");
            }
            krnVirtExit(fail);
        }
    }

    krnUartPutStr("[virt] early startup complete - halting\n");
    for (;;)
        asm volatile("wfi");
}
