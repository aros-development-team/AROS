/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Entropy back-end for AROS hosted on UNIX: the host's getentropy().
*/

#define DEBUG 0
#include <aros/debug.h>

#include <exec/types.h>
#include <proto/exec.h>
#include <proto/hostlib.h>

#include "entropy_intern.h"

#ifdef HOST_OS_linux
#ifndef HOST_OS_android
#define LIBC_NAME "libc.so.6"
#endif
#endif

#ifdef HOST_OS_darwin
#define LIBC_NAME "libSystem.dylib"
#endif

#ifndef LIBC_NAME
#define LIBC_NAME "libc.so"
#endif

/* The most getentropy() gives at once. */
#define HOST_MAX 256

typedef int (*host_getentropy)(void *buffer, __SIZE_TYPE__ length);

APTR HostLibBase;

static ULONG unix_gather(struct EntropyBase *EntropyBase,
                         UBYTE *buffer, ULONG length, ULONG *bits)
{
    host_getentropy get = (host_getentropy)EntropyBase->eb_HWData;
    int r;

    if (length > HOST_MAX)
        length = HOST_MAX;

    HostLib_Lock();
    r = get(buffer, length);
    AROS_HOST_BARRIER
    HostLib_Unlock();

    if (r != 0)
        return 0;

    *bits = length * 8;         /* the host's generator, seeded */
    return length;
}

void Entropy_HW_Init(struct EntropyBase *EntropyBase)
{
    APTR libc;
    UBYTE probe[4];
    ULONG bits;

    EntropyBase->eb_HWGather = NULL;
    EntropyBase->eb_HWData   = NULL;
    EntropyBase->eb_Flags   |= EIF_SOFTWARE;

    HostLibBase = OpenResource("hostlib.resource");
    if (HostLibBase == NULL)
        return;

    libc = HostLib_Open(LIBC_NAME, NULL);
    if (libc == NULL)
        return;

    /* An old host has none: software only, as without this back-end. */
    EntropyBase->eb_HWData = HostLib_GetPointer(libc, "getentropy", NULL);
    if (EntropyBase->eb_HWData == NULL ||
        unix_gather(EntropyBase, probe, sizeof(probe), &bits) == 0)
    {
        D(bug("[entropy] the host has no getentropy()\n"));
        EntropyBase->eb_HWData = NULL;
        HostLib_Close(libc, NULL);
        return;
    }
    Entropy_Wipe(probe, sizeof(probe));

    EntropyBase->eb_HWGather = unix_gather;
    EntropyBase->eb_Flags   |= EIF_HARDWARE;
}
