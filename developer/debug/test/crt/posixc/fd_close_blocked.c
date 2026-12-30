/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The last descriptor of a pipe is closed while another thread waits in a
    read on it. The close has to wait for that read, and meanwhile

    - the descriptor being closed must be gone: a dup() of it would give a
      descriptor for a file that is about to be freed;
    - the other descriptors must work. The byte the read waits for has to be
      written through one of them.

    close() and a dup2() onto the descriptor are both checked. If the byte
    cannot be written, a helper thread writes it with dos.library after two
    seconds, so that the test ends and reports the failure.
*/

#include <proto/dos.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include "test.h"

#define POLL_TICKS   5
#define RESCUE_POLLS 20     /* of POLL_TICKS: two seconds */

static int fds[2] = { -1, -1 };
static int nil = -1;
static BPTR writer_fh;
static pthread_t threads[3];
static int started;

/* Set by one thread and polled by another across a Delay() */
static volatile int reading, closing, written, rescued;
static int use_dup2;
static int read_result, close_result;
static char byte;

static void *reader(void *arg)
{
    reading = 1;
    read_result = read(fds[0], &byte, 1);
    return NULL;
}

static void *closer(void *arg)
{
    closing = 1;
    close_result = use_dup2 ? dup2(nil, fds[0]) : close(fds[0]);
    return NULL;
}

static void *rescue(void *arg)
{
    int i;

    for (i = 0; i < RESCUE_POLLS && !written; i++)
        Delay(POLL_TICKS);
    if (!written)
    {
        rescued = 1;
        Write(writer_fh, "R", 1);
    }
    return NULL;
}

static int start(void *(*entry)(void *))
{
    if (pthread_create(&threads[started], NULL, entry, NULL) != 0)
        return 0;
    started++;
    return 1;
}

/* Wait until the thread that sets the flag is inside the call after it */
static int entered(volatile int *flag)
{
    int i;

    for (i = 0; i < RESCUE_POLLS && !*flag; i++)
        Delay(POLL_TICKS);
    Delay(POLL_TICKS);
    return *flag;
}

static void join_all(void)
{
    while (started > 0)
        pthread_join(threads[--started], NULL);
}

void cleanup(void)
{
    /* Let a reader that still waits go */
    if (started > 0 && !written && !rescued && fds[1] != -1)
    {
        written = 1;
        write(fds[1], "C", 1);
    }
    join_all();
    if (fds[1] != -1)
        close(fds[1]);
    if (nil != -1)
        close(nil);
    fds[1] = nil = -1;
}

static int check(int with_dup2)
{
    int copy, copy_errno, count;
    long handle;

    use_dup2 = with_dup2;
    reading = closing = written = rescued = 0;
    read_result = close_result = -2;
    byte = 0;

    printf("%s\n", with_dup2 ? "dup2() onto the descriptor" : "close()");

    nil = open("NIL:", O_RDONLY);
    TEST(nil != -1);
    TEST(pipe(fds) == 0);
    TEST(__get_default_file(fds[1], &handle) == 0);
    writer_fh = (BPTR)handle;

    TEST(start(reader));
    TEST(entered(&reading));
    TEST(start(rescue));
    TEST(start(closer));
    TEST(entered(&closing));

    errno = 0;
    copy = dup(fds[0]);
    copy_errno = errno;

    count = write(fds[1], "W", 1);
    written = 1;
    join_all();

    printf("dup %d errno %d, write %d, read %d byte %c, close %d, rescued %d\n",
           copy, copy_errno, count, read_result, byte ? byte : '-',
           close_result, rescued);

    TEST(!rescued);
    TEST(copy == -1 && copy_errno == EBADF);
    TEST(count == 1);
    TEST(read_result == 1 && byte == 'W');
    if (with_dup2)
    {
        /* The number now stands for NIL: */
        TEST(close_result == fds[0]);
        TEST(read(fds[0], &byte, 1) == 0);
        TEST(close(fds[0]) == 0);
    }
    else
        TEST(close_result == 0);

    errno = 0;
    TEST(close(fds[0]) == -1 && errno == EBADF);

    cleanup();
    return OK;
}

int main(void)
{
    int result = check(0);

    if (check(1) != OK)
        result = FAIL;

    return result;
}
