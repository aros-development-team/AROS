/*
    Copyright 2026, The AROS Development Team. All rights reserved.

    poll() for Mesa's util/libsync.h: there are no sync file descriptors
    on AROS, so nothing is ever polled; the declaration lets the header
    compile.
*/
#ifndef RADV_AROS_POLL_H
#define RADV_AROS_POLL_H

#include <errno.h>

struct pollfd
{
    int   fd;
    short events;
    short revents;
};

typedef unsigned int nfds_t;

#define POLLIN      0x0001
#define POLLPRI     0x0002
#define POLLOUT     0x0004
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020

static inline int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    (void)fds; (void)nfds; (void)timeout;
    errno = ENOSYS;
    return -1;
}

#endif /* RADV_AROS_POLL_H */
