/*
    Copyright (C) 2023-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function pselect()
*/

#include <proto/dos.h>
#include <proto/exec.h>
#include <dos/dos.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

#include "__fdesc.h"

/* Longest single wait on one console, and the wait per console when
   several are watched in turn (microseconds). */
#define SELECT_SLICE_ONE    1000000
#define SELECT_SLICE_MANY     20000

static int __select_isset(int fd, fd_set *set)
{
    return set != NULL && FD_ISSET(fd, set);
}

/* Ask the handler of an interactive stream whether a character can be read
   within the given time. */
static int __select_waitchar(fdesc *desc, LONG micros)
{
    int ready;

    __fcb_lock(desc->fcb);
    ready = WaitForChar(desc->fcb->handle, micros) ? 1 : 0;
    __fcb_unlock(desc->fcb);

    return ready;
}

/*****************************************************************************

    NAME */
#include <sys/select.h>

        int pselect(

/*  SYNOPSIS */
        int nfds,
        fd_set *restrict readfds,
        fd_set *restrict writefds,
        fd_set *restrict exceptfds,
        const struct timespec *restrict timeout,
        const sigset_t *restrict sigmask)

/*  FUNCTION
        Waits until one of the given descriptors is ready, or until the
        time limit has passed.

    INPUTS
        nfds      - Highest descriptor number in the sets, plus one.
        readfds   - Descriptors to watch for input, or NULL.
        writefds  - Descriptors to watch for output, or NULL.
        exceptfds - Descriptors to watch for exceptional conditions, or NULL.
        timeout   - Longest time to wait. NULL waits without a limit, a zero
                    time only examines the descriptors.
        sigmask   - Signal mask that replaces the current one for the time
                    of the call, or NULL.

    RESULT
        The number of ready descriptors, with the sets changed to hold only
        those. 0 when the time limit passed first. -1 on error, with errno
        set and the sets unchanged:

        EBADF  - A descriptor in the sets is not open.
        EINTR  - A call without descriptors and without a time limit was
                 ended by a break (CTRL-C).
        EINVAL - nfds is negative or larger than FD_SETSIZE, or the timeout
                 is not a valid time.
        ENOSYS - A descriptor in the sets belongs to another subsystem (see
                 BUGS).

    NOTES
        A call without descriptors is a pause of the given length.

        A descriptor of an interactive stream (a console) is ready for
        input when its handler reports a character within the time limit.
        All other files are ready for input at once. Every descriptor is
        ready for output. No descriptor reports an exceptional condition.

    EXAMPLE

    BUGS
        Descriptors that belong to another subsystem, such as sockets of
        bsdsocket.library, cannot be watched. Use the call of that subsystem
        (WaitSelect() for sockets).

        A pipe is treated as a file: it is reported as ready for input even
        when no data has arrived yet.

        Several consoles are examined in turn, so input on one of them is
        noticed with a short delay.

    SEE ALSO
        select(), nanosleep()

    INTERNALS

******************************************************************************/
{
    fd_set rout, wout, eout;
    fdesc *pending[FD_SETSIZE];
    int pendingfd[FD_SETSIZE];
    int npending = 0;
    int count = 0;
    int forever = (timeout == NULL);
    int interrupted = 0;
    QUAD remaining = 0;         /* microseconds */
    sigset_t oldmask;
    int fd, i;

    if (nfds < 0 || nfds > FD_SETSIZE)
    {
        errno = EINVAL;
        return -1;
    }

    if (timeout != NULL)
    {
        if (timeout->tv_sec < 0 ||
            timeout->tv_nsec < 0 || timeout->tv_nsec > 999999999)
        {
            errno = EINVAL;
            return -1;
        }
        remaining = (QUAD)timeout->tv_sec * 1000000 +
                    (timeout->tv_nsec + 999) / 1000;
    }

    FD_ZERO(&rout);
    FD_ZERO(&wout);
    FD_ZERO(&eout);

    /* First pass: check every descriptor, collect those that are ready
       without waiting and the consoles that have to be asked. */
    for (fd = 0; fd < nfds; fd++)
    {
        int wantread  = __select_isset(fd, readfds);
        int wantwrite = __select_isset(fd, writefds);
        fdesc *desc;

        if (!wantread && !wantwrite && !__select_isset(fd, exceptfds))
            continue;

        desc = __getfdesc(fd);
        if (desc == NULL)
        {
            errno = __getfdhooks(fd, NULL) ? ENOSYS : EBADF;
            return -1;
        }

        if (wantwrite)
        {
            FD_SET(fd, &wout);
            count++;
        }

        if (wantread)
        {
            if (!(desc->fcb->privflags & _FCB_ISDIR) &&
                IsInteractive(desc->fcb->handle))
            {
                pending[npending] = desc;
                pendingfd[npending] = fd;
                npending++;
            }
            else
            {
                FD_SET(fd, &rout);
                count++;
            }
        }
    }

    if (sigmask != NULL)
        sigprocmask(SIG_SETMASK, sigmask, &oldmask);

    /* Consoles: one look without waiting. */
    for (i = 0; i < npending; i++)
    {
        if (__select_waitchar(pending[i], 0))
        {
            FD_SET(pendingfd[i], &rout);
            count++;
        }
    }

    if (count == 0 && npending == 0)
    {
        /* Nothing to watch: the call is a pause. */
        if (forever)
        {
            /* Only a break ends the wait. The signal stays set for the
               caller's own break handling. */
            Wait(SIGBREAKF_CTRL_C);
            SetSignal(SIGBREAKF_CTRL_C, SIGBREAKF_CTRL_C);
            interrupted = 1;
        }
        else if (remaining > 0)
        {
            struct timespec req = *timeout;

            nanosleep(&req, NULL);
        }
    }
    else if (count == 0)
    {
        while (forever || remaining > 0)
        {
            QUAD slice = (npending == 1) ? SELECT_SLICE_ONE : SELECT_SLICE_MANY;

            if (!forever && slice > remaining)
                slice = remaining;

            for (i = 0; i < npending; i++)
            {
                if (__select_waitchar(pending[i], (LONG)slice))
                {
                    FD_SET(pendingfd[i], &rout);
                    count++;
                }
                else if (!forever)
                {
                    remaining -= slice;
                    if (remaining <= 0)
                        break;
                    if (slice > remaining)
                        slice = remaining;
                }
            }

            if (count > 0)
                break;
        }
    }

    if (sigmask != NULL)
        sigprocmask(SIG_SETMASK, &oldmask, NULL);

    if (interrupted)
    {
        errno = EINTR;
        return -1;
    }

    if (readfds != NULL)
        *readfds = rout;
    if (writefds != NULL)
        *writefds = wout;
    if (exceptfds != NULL)
        *exceptfds = eout;

    return count;
} /* pselect() */
