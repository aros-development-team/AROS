/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GetEntropyInfo() function.
*/

#include <exec/types.h>
#include <proto/exec.h>

#include "entropy_intern.h"

/*****************************************************************************

    NAME */
#include <proto/entropy.h>

        AROS_LH0(ULONG, GetEntropyInfo,

/*  SYNOPSIS */
        /* void */

/*  LOCATION */
        struct EntropyBase *, EntropyBase, 3, Entropy)

/*  FUNCTION
        Report which entropy sources the running resource is drawing on.

    INPUTS
        None.

    RESULT
        A mask of EIF_* flags (see <resources/entropy.h>):

        EIF_SOFTWARE - the generic software collector is active (always set).
        EIF_HARDWARE - a dedicated CPU/board hardware entropy source is in use.
        EIF_SEEDED   - the resource has had a seed of credited entropy, and
                       GetSeededEntropy() delivers. Never set by a resource
                       older than version 2.

        The identity of any hardware source (for example which x86 instruction
        is used) is an architecture-specific implementation detail and is
        deliberately not reported here.

    NOTES
        EIF_SEEDED may come up later than initialisation, and does not go
        again; the other flags do not change.  No locking is required to read
        them.  EIF_SEEDED is information, not synchronisation: it may be seen
        late on another processor, and to see it orders nothing else in memory.
        It is never seen early: after it has been seen GetSeededEntropy() does
        not refuse, for that takes the lock the flag was set under.  To decide
        whether to make a key, call GetSeededEntropy() and look at its result.

    EXAMPLE
        if (GetEntropyInfo() & EIF_HARDWARE)
            ; // a hardware entropy source is in use

    BUGS

    SEE ALSO
        GetEntropy(), GetSeededEntropy(), AddEntropy()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    return EntropyBase->eb_Flags | (ENTROPY_ISSEEDED(EntropyBase) ? EIF_SEEDED : 0);

    AROS_LIBFUNC_EXIT
} /* GetEntropyInfo */
