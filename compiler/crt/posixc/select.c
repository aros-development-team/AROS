/*
    Copyright (C) 2023-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function select()
*/

#include <errno.h>
#include <time.h>

/*****************************************************************************

    NAME */
#include <sys/select.h>

        int select(

/*  SYNOPSIS */
        int nfds,
        fd_set *restrict readfds,
        fd_set *restrict writefds,
        fd_set *restrict exceptfds,
        struct timeval *restrict timeout)

/*  FUNCTION
        Waits until one of the given descriptors is ready, or until the
        time limit has passed.

    INPUTS
        nfds      - Highest descriptor number in the sets, plus one.
        readfds   - Descriptors to watch for input, or NULL.
        writefds  - Descriptors to watch for output, or NULL.
        exceptfds - Descriptors to watch for exceptional conditions, or NULL.
        timeout   - Longest time to wait. NULL waits without a limit, a zero
                    time only examines the descriptors. The structure is
                    not changed.

    RESULT
        The number of ready descriptors, with the sets changed to hold only
        those. 0 when the time limit passed first. -1 on error, with errno
        set and the sets unchanged. See pselect() for the error codes.

    NOTES
        See pselect() for the descriptors that can be watched.

    EXAMPLE

    BUGS
        See pselect().

    SEE ALSO
        pselect()

    INTERNALS
        Converts the time limit and calls pselect().

******************************************************************************/
{
    struct timespec ts;

    if (timeout == NULL)
        return pselect(nfds, readfds, writefds, exceptfds, NULL, NULL);

    if (timeout->tv_sec < 0 ||
        timeout->tv_usec < 0 || timeout->tv_usec > 999999)
    {
        errno = EINVAL;
        return -1;
    }

    ts.tv_sec  = timeout->tv_sec;
    ts.tv_nsec = timeout->tv_usec * 1000;

    return pselect(nfds, readfds, writefds, exceptfds, &ts, NULL);
} /* select() */
