/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Checks for signals in a mask.
*/
#include <exec/tasks.h>
#include <proto/exec.h>
#include "dos_intern.h"

/*****************************************************************************

    NAME */
#include <proto/dos.h>

        AROS_LH1(LONG, CheckSignal,

/*  SYNOPSIS */
        AROS_LHA(LONG, mask, D1),

/*  LOCATION */
        struct DosLibrary *, DOSBase, 132, Dos)

/*  FUNCTION
        Checks the current task to see if any of the signals specified in
        the mask have been set. The mask of all signals which were set is
        returned. The signals specified in the mask will be cleared.

    INPUTS
        mask - The signal mask to check.

    RESULT
        The mask of all signals which were set.

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

    /*
     * Get the active signals in mask and clear them in one step. On SMP
     * Signal() on another CPU sets bits in tc_SigRecvd at any time, and
     * Disable() does not stop it; SetSignal() replaces the word
     * atomically, so no signal outside mask is lost.
     */
    return (LONG)(SetSignal(0, mask) & mask);

    AROS_LIBFUNC_EXIT
} /* CheckSignal */
