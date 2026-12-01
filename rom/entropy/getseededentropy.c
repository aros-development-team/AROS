/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GetSeededEntropy() function.
*/

#include <exec/types.h>
#include <exec/semaphores.h>
#include <proto/exec.h>

#include "entropy_intern.h"

/*****************************************************************************

    NAME */
#include <proto/entropy.h>

        AROS_LH2(LONG, GetSeededEntropy,

/*  SYNOPSIS */
        AROS_LHA(APTR,  buffer, A0),
        AROS_LHA(ULONG, length, D0),

/*  LOCATION */
        struct EntropyBase *, EntropyBase, 4, Entropy)

/*  FUNCTION
        Fill a buffer with random bytes that cannot be guessed, or refuse.

        The bytes are GetEntropy()'s, given only once the resource has been
        seeded: once its own sources have brought as many bits of entropy,
        estimated low, as its key has.

    INPUTS
        buffer - where to store the random data.
        length - the number of bytes wanted.

    RESULT
        ENTROPYERR_OK        - all the bytes were written.
        ENTROPYERR_PARAM     - buffer is NULL.
        ENTROPYERR_NOTSEEDED - not seeded yet: there is a source, but it has
                               not brought enough. It may later: try again,
                               not for ever, for it may never.
        ENTROPYERR_NOSOURCE  - not seeded, and there is no source that could:
                               none was found when the system started, and it
                               stays so until the next start.

        With any but ENTROPYERR_OK nothing has been written to buffer.

        Once ENTROPYERR_OK has been returned, or EIF_SEEDED seen, the call
        does not refuse any more, also if the source is gone: the generator
        goes on from its seed, of which no output tells.

    NOTES
        Version 2 of the resource has it. OpenResource() takes no version:
        check lib_Version against ENTROPY_SEEDED_VERSION first.

        It does not wait for a source to have something: while not seeded it
        asks the source at most eight times, for 64 bytes each, and stops when
        that has nothing.  It may wait for the resource's semaphore, which any
        call holds while it works.  What was brought is kept for the next call.
        Safe to call from multiple tasks; it must not be called from
        interrupts, nor where a task may not wait for a semaphore.

    EXAMPLE
        UBYTE key[32];
        struct Library *EntropyBase = OpenResource("entropy.resource");
        if (EntropyBase &&
            EntropyBase->lib_Version >= ENTROPY_SEEDED_VERSION &&
            GetSeededEntropy(key, sizeof(key)) == ENTROPYERR_OK)
            ; // key[] is a key

    BUGS

    SEE ALSO
        GetEntropy(), GetEntropyInfo()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG result;

    ObtainSemaphore(&EntropyBase->eb_Lock);
    result = Entropy_DeliverSeeded(EntropyBase, (UBYTE *)buffer, length);
    ReleaseSemaphore(&EntropyBase->eb_Lock);

    return result;

    AROS_LIBFUNC_EXIT
} /* GetSeededEntropy */
