/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Entropy back-end for AROS hosted on UNIX: the host's getrandom(),
          asked not to wait, where it is Linux; else its getentropy().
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

/*
 * getentropy() may wait for the host's generator to be ready, early in the
 * host's start, and AROS would stand still meanwhile. Linux's getrandom() can
 * be told not to; for the other hosts it is getentropy() as it is.
 */
#ifdef HOST_OS_linux
typedef __PTRDIFF_TYPE__ (*host_getrandom)(void *buffer, __SIZE_TYPE__ length,
                                           unsigned int flags);
#define HOST_GRND_NONBLOCK 1
#define HOST_SYMBOL "getrandom"
#else
#define HOST_SYMBOL "getentropy"
#endif

APTR HostLibBase;

static BOOL host_fill(struct EntropyBase *EntropyBase, UBYTE *buffer, ULONG length)
{
#ifdef HOST_OS_linux
    host_getrandom get = (host_getrandom)EntropyBase->eb_HWData;

    return get(buffer, length, HOST_GRND_NONBLOCK) == (__PTRDIFF_TYPE__)length;
#else
    host_getentropy get = (host_getentropy)EntropyBase->eb_HWData;

    return get(buffer, length) == 0;
#endif
}

static ULONG unix_gather(struct EntropyBase *EntropyBase,
                         UBYTE *buffer, ULONG length)
{
    BOOL ok;

    if (length > HOST_MAX)
        length = HOST_MAX;

    HostLib_Lock();
    ok = host_fill(EntropyBase, buffer, length);
    AROS_HOST_BARRIER
    HostLib_Unlock();

    return ok ? length : 0;
}

void Entropy_HW_Init(struct EntropyBase *EntropyBase)
{
    APTR libc;

    EntropyBase->eb_HWGather = NULL;
    EntropyBase->eb_HWData   = NULL;
    EntropyBase->eb_Flags   |= EIF_SOFTWARE;

    HostLibBase = OpenResource("hostlib.resource");
    if (HostLibBase == NULL)
        return;

    libc = HostLib_Open(LIBC_NAME, NULL);
    if (libc == NULL)
        return;

    /* An old host has none: software only, as without this back-end. One
       that has it and fails is asked again, every time. */
    EntropyBase->eb_HWData = HostLib_GetPointer(libc, HOST_SYMBOL, NULL);
    if (EntropyBase->eb_HWData == NULL)
    {
        D(bug("[entropy] the host has no " HOST_SYMBOL "()\n"));
        HostLib_Close(libc, NULL);
        return;
    }

    EntropyBase->eb_HWGather = unix_gather;
    EntropyBase->eb_HWBits   = 8;       /* the host's generator, seeded */
    EntropyBase->eb_Flags   |= EIF_HARDWARE;
}
