/*
    Copyright (C) 2026-2027, The AROS Development Team. All rights reserved.

    fcntl(F_DUPFD_CLOEXEC) must never show a descriptor without FD_CLOEXEC:
    a program that another thread starts at that moment would inherit it. One
    thread makes and closes such descriptors, another one calls vfork(). Each
    child looks at the flags of the number in its own copy of the table.

    The flags after F_DUPFD and F_DUPFD_CLOEXEC, the lowest number and the
    errors for wrong arguments are checked first.
*/

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "test.h"

#define MINIMUM 40
#define CHILDREN 100

static int nil = -1, copy = -1;
/* Written by the main thread while the other one reads it */
static int stop;
/* The thread's own until it is joined */
static int made, failed;

static void *maker(void *arg)
{
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED))
    {
        int fd = fcntl(nil, F_DUPFD_CLOEXEC, MINIMUM);

        if (fd != MINIMUM || close(fd) != 0)
            failed++;
        made++;
    }
    return NULL;
}

void cleanup(void)
{
    if (copy != -1)
        close(copy);
    if (nil != -1)
        close(nil);
    copy = nil = -1;
}

int main(void)
{
    pthread_t thread;
    volatile int i, seen = 0, bare = 0, lost = 0;

    nil = open("NIL:", O_RDONLY);
    TEST(nil != -1);

    copy = fcntl(nil, F_DUPFD, MINIMUM);
    TEST(copy == MINIMUM);
    TEST(fcntl(copy, F_GETFD) == 0);
    TEST(close(copy) == 0);

    copy = fcntl(nil, F_DUPFD_CLOEXEC, MINIMUM);
    TEST(copy == MINIMUM);
    TEST(fcntl(copy, F_GETFD) == FD_CLOEXEC);
    TEST(fcntl(nil, F_GETFD) == 0);
    TEST(close(copy) == 0);
    copy = -1;

    errno = 0;
    TEST(fcntl(nil, F_DUPFD_CLOEXEC, -1) == -1 && errno == EINVAL);
    errno = 0;
    TEST(fcntl(-1, F_DUPFD_CLOEXEC, 0) == -1 && errno == EBADF);

    TEST(pthread_create(&thread, NULL, maker, NULL) == 0);
    for (i = 0; i < CHILDREN; i++)
    {
        int status = -1;
        pid_t child = vfork();

        if (child == 0)
        {
            int flags = fcntl(MINIMUM, F_GETFD);

            _exit(flags == -1 ? 0 : (flags & FD_CLOEXEC) ? 1 : 2);
        }
        if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status))
            lost++;
        else if (WEXITSTATUS(status) != 0)
        {
            seen++;
            if (WEXITSTATUS(status) == 2)
                bare++;
        }
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    TEST(pthread_join(thread, NULL) == 0);

    printf("%d descriptors made, %d failed; %d children, %d lost, %d had the descriptor, %d without FD_CLOEXEC\n",
           made, failed, CHILDREN, lost, seen, bare);
    TEST(lost == 0);
    TEST(made > 0 && failed == 0);
    TEST(seen > 0);
    TEST(bare == 0);

    cleanup();
    return OK;
}
