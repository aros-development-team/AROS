/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    POSIX.1-2008 function dup2().
*/

#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <libraries/fd.h>
#include "__fdesc.h"

static int duplicate_fd(int oldfd, int newfd, int first_free, int fdflags);

/*****************************************************************************

    NAME */
#include <unistd.h>

        int dup2(

/*  SYNOPSIS */
        int oldfd,
        int newfd
        )

/*  FUNCTION
        Duplicates a file descriptor.

        The object referenced by the descriptor does not distinguish between
        oldfd and newfd in any way. Thus if newfd and oldfd are duplicate
        references to an open file, read(), write() and lseek() calls all
        move a single pointer into the file, and append mode, non-blocking
        I/O and asynchronous I/O options are shared between the references.
        If a separate pointer into the file is desired, a different object
        reference to the file must be obtained by issuing an additional
        open(2) call.

        The close-on-exec flag on the new file descriptor is unset.

        If oldfd is valid and has the same integer value as newfd, nothing is
        done, and newfd is returned unchanged.

        If newfd is already valid when this function is called, its old
        descriptor is deallocated before this function returns.

        This function fails gracefully if oldfd is invalid.

    INPUTS
        oldfd - The file descriptor to be duplicated
        newfd - The value of the new descriptor we want the old one to be
            duplicated in

    RESULT
        -1 for error or newfd on success

    NOTES
        This function must not be used in a shared library or
        in a threaded application.

    EXAMPLE

    BUGS

    SEE ALSO
        bsdsocket.library/accept(),  open(),  close(),  fcntl(),  pipe()
        bsdsocket.library/socket()

    INTERNALS

******************************************************************************/
{
    return duplicate_fd(oldfd, newfd, 0, 0);
}

int __dupfd_from(int oldfd, int minimum, int fdflags)
{
    int result;

    if (minimum < 0 || minimum == INT_MAX)
    {
        errno = EINVAL;
        return -1;
    }
    do
    {
        result = duplicate_fd(oldfd, minimum, 1, fdflags);
    } while (result < 0 && errno == EBUSY);
    return result;
}

static int duplicate_fd(int oldfd, int newfd, int first_free, int fdflags)
{
    fdesc *oldfdesc, *newfdesc;

    /* Pin the source before concurrent close can remove it. */
    __lock_fdtable();
    /* Fail if old FD is invalid */
    oldfdesc = __getfdesc(oldfd);
    if (!oldfdesc)
    {
        /* oldfd may be owned by another subsystem (e.g. a bsdsocket socket).
           Duplicate it through the owner's hook, which installs the same
           object at newfd and reserves newfd in fd.library. */
        APTR data;
        __unlock_fdtable();
        const struct fd_hooks *hooks = __getfdhooks(oldfd, &data);
        if (hooks && hooks->fdh_dup)
        {
            LONG err = 0;
            if (first_free)
                newfd = __getfirstfd(newfd);
            if (oldfd == newfd)
                return newfd;
            /* Vacate newfd first (close a posixc file or free a reservation). */
            if (!first_free && __getfdesc(newfd))
                close(newfd);
            if (hooks->fdh_dup(data, oldfd, newfd, &err) < 0)
            {
                errno = err;
                return -1;
            }
            return newfd;
        }
        errno = EBADF;
        return -1;
    }

    /* Do nothing if FDs are identical */
    if (!first_free && oldfd == newfd) {
        __unlock_fdtable();
        return newfd;
    }

    /* Allocate new FD or fail */
    newfdesc = __alloc_fdesc();
    if (!newfdesc)
    {
        __unlock_fdtable();
        errno = ENOMEM;
        return -1;
    }

    /* Initialise new FD */
    newfdesc->fdflags = fdflags;
    newfdesc->fcb = oldfdesc->fcb;
    __fcb_addref(newfdesc->fcb);
    __unlock_fdtable();

    /* Put new FD into its slot (and deallocate any FD previously there) */
    int gotfd = first_free ? __getfreefdslot(newfd) : __getfdslot(newfd);
    if (gotfd == -1)
    {
        /* Reservation failed: release the descriptor we just allocated so it
           is not leaked. errno was set by __getfdslot(). */
        __fcb_release(newfdesc->fcb);
        __free_fdesc(newfdesc);
        return -1;
    }

    __setfdesc(gotfd, newfdesc);

    return gotfd;
}

