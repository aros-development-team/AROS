/*
    Copyright (C) 2023-2026, The AROS Development Team. All rights reserved.
*/

/*****************************************************************************

    NAME */
#include <sys/select.h>
#include <stdarg.h>

        int pselect(

/*  SYNOPSIS */
        int nfds,
		fd_set *restrict readfds,
        fd_set *restrict writefds,
		fd_set *restrict exceptfds,
        const struct timespec *restrict timeout,
        const sigset_t *restrict sigmask)

/*  FUNCTION

    INPUTS

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO

    INTERNALS

******************************************************************************/
{
    struct timeval tv, *tvp = NULL;

    /* The signal mask is not applied: signals are not delivered while a
       program waits here. */
    if (timeout != NULL)
    {
        tv.tv_sec = timeout->tv_sec;
        tv.tv_usec = timeout->tv_nsec / 1000;
        tvp = &tv;
    }

    return select(nfds, readfds, writefds, exceptfds, tvp);
}
