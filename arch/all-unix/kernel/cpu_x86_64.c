/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.
*/

#include "cpu_i386.c"

#ifdef HOST_OS_linux
#include <aros/symbolsets.h>
#include <cpuid.h>
#include <proto/exec.h>
#include <sys/syscall.h>
#include "kernel_debug.h"

enum
{
    LinuxLegacyPayload = 464,
    LinuxXSaveHeaderEnd = 576,
    LinuxMagic1 = 0x46505853,
    LinuxMagic2 = 0x46505845
};

struct LinuxFPEnvelope
{
    ULONG magic;
    ULONG extendedSize;
    UQUAD features;
    ULONG stateSize;
};

static ULONG fpCapacity = sizeof(struct FPFXSContext);
static UQUAD cpuFeatures;
static volatile sig_atomic_t frameSize;
static UQUAD frameFeatures;

/* Reserve the CPUID upper bound before Exec creates its bootstrap task. */
static int linux_InitFPContext(struct KernelBase *KernelBase)
{
    unsigned a, b, c, d;
    if (__get_cpuid(1, &a, &b, &c, &d) &&
        (c & (bit_XSAVE | bit_OSXSAVE)) == (bit_XSAVE | bit_OSXSAVE))
    {
        if (__get_cpuid_max(0, NULL) < 0x0d)
            return TRUE;
        asm volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
        const UQUAD features = ((UQUAD)d << 32) | a;
        if ((features & 3) != 3)
            return TRUE;
        __cpuid_count(0x0d, 0, a, b, c, d);
        if (b < LinuxXSaveHeaderEnd || b > 65536)
            return TRUE;
        cpuFeatures = features;
        fpCapacity = b;
        KernelBase->kb_ContextSize = sizeof(struct AROSCPUContext) + fpCapacity + 63;
    }
    return TRUE;
}
ADD2INITLIB(linux_InitFPContext, 11);

static ULONG linux_FPFrameSize(const UBYTE *fp, UQUAD *features)
{
    struct LinuxFPEnvelope envelope;
    ULONG trailer;
    UQUAD header[2];
    if (!fp)
        return 0;

    /* A host whose XSAVE configuration was rejected uses the legacy
     * payload even if the signal frame contains extended state. */
    if (fpCapacity == sizeof(struct FPFXSContext))
    {
        *features = 0;
        return sizeof(struct FPFXSContext);
    }

    __builtin_memcpy(&envelope, fp + LinuxLegacyPayload, sizeof(envelope));
    if (envelope.magic == 0 && (cpuFeatures & ~3ULL) == 0)
    {
        *features = 0;
        return sizeof(struct FPFXSContext);
    }
    if (envelope.magic != LinuxMagic1 ||
        envelope.stateSize < LinuxXSaveHeaderEnd ||
        envelope.stateSize > fpCapacity ||
        envelope.extendedSize < sizeof(trailer) ||
        envelope.extendedSize - sizeof(trailer) != envelope.stateSize ||
        (envelope.features & 3) != 3 ||
        (envelope.features & ~cpuFeatures) != 0)
        return 0;

    __builtin_memcpy(&trailer, fp + envelope.stateSize, sizeof(trailer));
    __builtin_memcpy(header, fp + sizeof(struct FPFXSContext), sizeof(header));
    if (trailer != LinuxMagic2 || header[1] != 0 ||
        (header[0] & ~envelope.features) != 0)
        return 0;

    *features = envelope.features;
    return envelope.stateSize;
}

static void linux_FPProbeHandler(int signal, siginfo_t *info, void *context)
{
    const regs_t *sc = context;
    (void)signal;
    (void)info;
    frameSize = linux_FPFrameSize((const UBYTE *)sc->uc_mcontext.fpregs,
                                 &frameFeatures);
}

BOOL LinuxProbeFPState(struct KernelInterface *iface)
{
    struct sigaction probe = { .sa_sigaction = linux_FPProbeHandler, .sa_flags = SA_SIGINFO };
    struct sigaction previous;
    int raised, restored;

    iface->SigEmptySet(&probe.sa_mask);
    if (iface->sigaction(SIGUSR1, &probe, &previous) != 0)
        return FALSE;
    raised = iface->raise(SIGUSR1);
    restored = iface->sigaction(SIGUSR1, &previous, NULL);
    return raised == 0 && restored == 0 && frameSize != 0;
}

static void linux_InvalidFPFrame(void)
{
    bug("[Kernel] Unsupported or changed Linux signal FP state\n");
    /* A partial restore cannot safely resume a different task. */
    asm volatile("syscall" :: "a"((long)SYS_exit_group), "D"(1L)
                 : "rcx", "r11", "memory");
    __builtin_trap();
}

void linux_TransferFPState(struct ExceptionContext *ctx, regs_t *sc, BOOL save)
{
    UBYTE *fp = (UBYTE *)sc->uc_mcontext.fpregs;
    UBYTE *task = (UBYTE *)ctx->FXSData;
    UQUAD features;
    ULONG size;

    /* Trap forwarding uses a scratch context without an FP buffer. */
    if (!task)
        return;

    size = linux_FPFrameSize(fp, &features);
    if (!size || size > ctx->FPUCtxSize ||
        size != (ULONG)frameSize || features != frameFeatures)
        linux_InvalidFPFrame();

    CopyMemQuick(save ? fp : task, save ? task : fp, LinuxLegacyPayload);
    if (size > sizeof(struct FPFXSContext))
    {
        const ULONG offset = sizeof(struct FPFXSContext);
        /* Keep the live frame's software-reserved bytes and trailer. */
        CopyMem(save ? fp + offset : task + offset,
                save ? task + offset : fp + offset, size - offset);
    }
}

#endif
