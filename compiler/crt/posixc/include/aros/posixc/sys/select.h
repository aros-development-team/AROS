#ifndef _POSIXC_SYS_SELECT_H_
#define _POSIXC_SYS_SELECT_H_

/*
    Copyright © 2010-2012, The AROS Development Team. All rights reserved.
    $Id$

    Desc: POSIX.1-2008 header file sys/select.h
*/

#include <aros/system.h>
#include <aros/cpu.h>

#include <aros/types/timeval_s.h> /* get struct timeval */
#include <aros/types/time_t.h>
#include <aros/types/suseconds_t.h>
#include <aros/types/sigset_t.h>
#include <aros/types/timespec_s.h>

#include <string.h>

#define NBBY            8

#ifndef FD_SETSIZE
#define FD_SETSIZE      64
#endif

typedef signed AROS_32BIT_TYPE
                        fd_mask;
#define NFDBITS         (sizeof(fd_mask) * NBBY)

#ifndef howmany
#define howmany(x, y)   (((x) + ((y) - 1)) / (y))
#endif

typedef struct fd_set {
    fd_mask fds_bits[howmany(FD_SETSIZE, NFDBITS)];
} fd_set;

#define FD_SET(n, p)    ((p)->fds_bits[(n)/NFDBITS] |=  (1 << ((n) % NFDBITS)))
#define FD_CLR(n, p)    ((p)->fds_bits[(n)/NFDBITS] &= ~(1 << ((n) % NFDBITS)))
#define FD_ISSET(n, p)  ((p)->fds_bits[(n)/NFDBITS] &   (1 << ((n) % NFDBITS)))
#define	FD_COPY(f, t)   memcpy(t, f, sizeof(*(f)))
#define	FD_ZERO(p)      memset(p, 0, sizeof(*(p)))

__BEGIN_DECLS

/*
    select() and pselect() are not provided. Sockets are waited for with
    WaitSelect() of bsdsocket.library, which also takes the Exec signals that
    end the wait. __posixc_waitselect() does the same for descriptors of the
    C library - files, pipes and interactive streams.
*/
int  __posixc_waitselect(int, fd_set *__restrict, fd_set *__restrict,
   fd_set *__restrict, struct timeval *__restrict,
   unsigned AROS_32BIT_TYPE *);

/*
    Code that uses select() on descriptors of the C library only, and is not
    worth changing, is built with __POSIXC_SELECT_WRAPPERS defined: it then
    gets the two functions as wrappers of __posixc_waitselect(). They do not
    wait for sockets.
*/
#ifdef __POSIXC_SELECT_WRAPPERS
static __inline__ int select(int __nfds, fd_set *__restrict __r,
    fd_set *__restrict __w, fd_set *__restrict __e,
    struct timeval *__restrict __t)
{
    return __posixc_waitselect(__nfds, __r, __w, __e, __t, 0);
}

/* The signal mask is not applied: signals are not delivered during the wait */
static __inline__ int pselect(int __nfds, fd_set *__restrict __r,
    fd_set *__restrict __w, fd_set *__restrict __e,
    const struct timespec *__restrict __t, const sigset_t *__restrict __m)
{
    struct timeval __tv;

    (void)__m;
    if (__t)
    {
        __tv.tv_sec = __t->tv_sec;
        __tv.tv_usec = __t->tv_nsec / 1000;
    }
    return __posixc_waitselect(__nfds, __r, __w, __e, __t ? &__tv : 0, 0);
}
#endif /* __POSIXC_SELECT_WRAPPERS */

__END_DECLS

#endif /* _POSIXC_SYS_SELECT_H_ */
