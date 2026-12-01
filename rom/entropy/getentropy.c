/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GetEntropy() function.
*/

#include <exec/types.h>
#include <exec/semaphores.h>
#include <proto/exec.h>

#include "entropy_intern.h"

/*****************************************************************************

    NAME */
#include <proto/entropy.h>

        AROS_LH2(LONG, GetEntropy,

/*  SYNOPSIS */
        AROS_LHA(APTR,  buffer, A0),
        AROS_LHA(ULONG, length, D0),

/*  LOCATION */
        struct EntropyBase *, EntropyBase, 1, Entropy)

/*  FUNCTION
        Fill a buffer with random bytes, as good as the system can give now.

        The bytes are produced by the resource's ChaCha20 CSPRNG, which is
        reseeded on every call from the generic software collector and, on
        platforms that provide one, a CPU/board hardware entropy source (for
        example the x86 RDRAND/RDSEED instructions).  Hardware output is only
        ever mixed into the CSPRNG, never returned verbatim, so a weak or
        compromised hardware source cannot weaken the result.

    INPUTS
        buffer - where to store the random data.
        length - the number of bytes wanted.

    RESULT
        The number of bytes written to buffer (always equal to length on
        success), or -1 if buffer is NULL.

    NOTES
        Best effort: it always delivers, also when the resource has not been
        seeded yet and the bytes may be guessed. For keys and the like use
        GetSeededEntropy().

        This function is safe to call from multiple tasks; access to the pool
        is serialised internally.  It must not be called from interrupts (it
        obtains a semaphore).

    EXAMPLE
        UBYTE key[32];
        struct Library *EntropyBase = OpenResource("entropy.resource");
        if (EntropyBase)
            GetEntropy(key, sizeof(key));

    BUGS

    SEE ALSO
        GetSeededEntropy(), AddEntropy(), GetEntropyInfo()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    if (buffer == NULL)
        return -1;
    if (length == 0)
        return 0;

    ObtainSemaphore(&EntropyBase->eb_Lock);

    Entropy_Deliver(EntropyBase, (UBYTE *)buffer, length);

    ReleaseSemaphore(&EntropyBase->eb_Lock);

    return (LONG)length;

    AROS_LIBFUNC_EXIT
} /* GetEntropy */
