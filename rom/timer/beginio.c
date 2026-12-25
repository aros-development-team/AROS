/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: BeginIO - Start up a timer.device request, generic version for software timer emulation
*/

#include <aros/libcall.h>

#include "timer_intern.h"

/*****************************************************************************

    NAME */
#include <devices/timer.h>
#include <proto/timer.h>
        AROS_LH1(void, BeginIO,

/*  SYNOPSIS */
        AROS_LHA(struct timerequest *, timereq, A1),

/*  LOCATION */
        struct TimerBase *, TimerBase, 5, Timer)

/*  FUNCTION
        BeginIO() will perform a timer.device command. It is normally
        called from within DoIO() and SendIO().

        For TR_ADDREQUEST on UNIT_ECLOCK, specify the number of EClock
        ticks to wait from BeginIO(). Setting the system time does not
        change the delay. A zero delay completes at once. If adding
        the count to the elapsed tick count exceeds 64 bits, the
        request stays pending until aborted.

        On UNIT_WAITECLOCK, specify the absolute EClock target.
        The request completes when ReadEClock() reaches or exceeds
        the target, immediately if already reached. The target stays
        fixed even on systems where setting the system time moves
        the EClock forward or backward.

    INPUT
        timereq         - The request to process.
                          For both EClock units, tr_time.tv_secs holds
                          the high 32 bits and tr_time.tv_micro the low
                          32 bits. ReadEClock() returns ticks per second.

    RESULT
        The requested message will be processed.
        tr_time is cleared when a TR_ADDREQUEST completes. An unsupported
        unit returns IOERR_NOCMD in io_Error.

    NOTES
        This function is safe to call from interrupts.

    EXAMPLE

    BUGS

    SEE ALSO
        ReadEClock(), exec.library/AbortIO(), exec.library/SendIO(),
        exec.library/DoIO()

    INTERNALS

    HISTORY
        23-01-1998  iaint       Implemented again.

******************************************************************************/

{
    AROS_LIBFUNC_INIT

    /*
     * common_BeginIO() is called in the middle of BeginIO() implementation
     * to provide support for time base correction.
     * If we query TBC hardware before starting doing anything here, we can
     * calculate how much time it took to do all processing and take this
     * into account when programming hardware.
     * See PowerPC native versions for working example.
     */

    common_BeginIO(timereq, TimerBase);

    /*
     * common_BeginIO() returns TRUE if it wants us to re-adjust
     * our hardware (if the request was added to the head of a queue
     * and elapsed time changes).
     * Real hardware version of timer.device needs to do this here.
     */

    AROS_LIBFUNC_EXIT
}
