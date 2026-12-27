/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    POSIX.1-2001 function clock_getres().
*/

#include <errno.h>

/*****************************************************************************
    NAME */
#include <time.h>

    int clock_getres (

/*  SYNOPSIS */
    clockid_t clk_id,
    struct timespec *res)

/*  FUNCTION
        retrieve the resolution of the specified clock clk_id.

    INPUTS
        clk_id - identifier of the particular clock on which to act; the
                clocks clock_gettime() supports.
        res - structure to hold the resolution, or NULL to only check
                clk_id.

    RESULT
        0 on success, -1 on error

    NOTES
        clock_gettime() reads its clocks through struct timeval, so every
        supported clock reports a resolution of one microsecond.

    EXAMPLE

    BUGS

    SEE ALSO
        clock_gettime()

    INTERNALS

******************************************************************************/
{
    switch(clk_id)
    {
        case CLOCK_REALTIME:
        case CLOCK_MONOTONIC:
        case CLOCK_THREAD_CPUTIME_ID:
            if (res)
            {
                res->tv_sec  = 0;
                res->tv_nsec = 1000;
            }
            return 0;

        default:
            errno = EINVAL;
            return -1;
    }
} /* clock_getres() */
