/* Copyright (C) 2026, The AROS Development Team. All rights reserved. */
/* select() and pselect(): the time limit is waited for, files are ready,
   wrong arguments are refused. */
#include <sys/select.h>
#include <sys/time.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TESTFILE "T:select_wait.tmp"

static long elapsed_ms(const struct timeval *start)
{
    struct timeval now;

    gettimeofday(&now, NULL);
    return (now.tv_sec - start->tv_sec) * 1000L +
           (now.tv_usec - start->tv_usec) / 1000L;
}

int main(void)
{
    struct timeval start, tv;
    struct timespec ts;
    fd_set rset, wset, eset, saved;
    long ms = 0;
    int failed = 0, error = 0, fd = -1, closedfd, rc;

#define CHECK(x) do { if (!(x)) { failed = __LINE__; error = errno; goto done; } } while (0)

    /* A call without descriptors is a pause. */
    tv.tv_sec = 0; tv.tv_usec = 300000;
    gettimeofday(&start, NULL);
    rc = select(0, NULL, NULL, NULL, &tv);
    ms = elapsed_ms(&start);
    CHECK(rc == 0);
    CHECK(ms >= 250 && ms < 2000);
    CHECK(tv.tv_sec == 0 && tv.tv_usec == 300000);

    ts.tv_sec = 0; ts.tv_nsec = 200000000;
    gettimeofday(&start, NULL);
    rc = pselect(0, NULL, NULL, NULL, &ts, NULL);
    ms = elapsed_ms(&start);
    CHECK(rc == 0);
    CHECK(ms >= 150 && ms < 2000);

    /* Empty sets are the same as no sets. */
    FD_ZERO(&rset);
    tv.tv_sec = 0; tv.tv_usec = 200000;
    gettimeofday(&start, NULL);
    rc = select(8, &rset, NULL, NULL, &tv);
    ms = elapsed_ms(&start);
    CHECK(rc == 0);
    CHECK(ms >= 150 && ms < 2000);

    /* A zero time limit does not wait. */
    tv.tv_sec = 0; tv.tv_usec = 0;
    gettimeofday(&start, NULL);
    rc = select(0, NULL, NULL, NULL, &tv);
    ms = elapsed_ms(&start);
    CHECK(rc == 0);
    CHECK(ms < 100);

    /* A file is ready for input and output at once, also with a long
       time limit, and has no exceptional condition. */
    fd = open(TESTFILE, O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && fd < FD_SETSIZE);
    CHECK(write(fd, "x", 1) == 1);

    FD_ZERO(&rset); FD_ZERO(&wset); FD_ZERO(&eset);
    FD_SET(fd, &rset); FD_SET(fd, &wset); FD_SET(fd, &eset);
    tv.tv_sec = 5; tv.tv_usec = 0;
    gettimeofday(&start, NULL);
    rc = select(fd + 1, &rset, &wset, &eset, &tv);
    ms = elapsed_ms(&start);
    CHECK(rc == 2);
    CHECK(ms < 1000);
    CHECK(FD_ISSET(fd, &rset) && FD_ISSET(fd, &wset) && !FD_ISSET(fd, &eset));

    FD_ZERO(&rset);
    FD_SET(fd, &rset);
    ts.tv_sec = 5; ts.tv_nsec = 0;
    rc = pselect(fd + 1, &rset, NULL, NULL, &ts, NULL);
    CHECK(rc == 1 && FD_ISSET(fd, &rset));

    /* A descriptor that is not open: EBADF, sets unchanged. */
    closedfd = fd;
    CHECK(close(fd) == 0);
    fd = -1;
    FD_ZERO(&rset);
    FD_SET(closedfd, &rset);
    saved = rset;
    tv.tv_sec = 0; tv.tv_usec = 0;
    errno = 0;
    rc = select(closedfd + 1, &rset, NULL, NULL, &tv);
    CHECK(rc == -1 && errno == EBADF);
    CHECK(memcmp(&rset, &saved, sizeof(rset)) == 0);

    /* Wrong arguments. */
    errno = 0;
    CHECK(select(-1, NULL, NULL, NULL, &tv) == -1 && errno == EINVAL);
    errno = 0;
    CHECK(select(FD_SETSIZE + 1, NULL, NULL, NULL, &tv) == -1 && errno == EINVAL);
    tv.tv_sec = -1; tv.tv_usec = 0;
    errno = 0;
    CHECK(select(0, NULL, NULL, NULL, &tv) == -1 && errno == EINVAL);
    ts.tv_sec = 0; ts.tv_nsec = 1000000000;
    errno = 0;
    CHECK(pselect(0, NULL, NULL, NULL, &ts, NULL) == -1 && errno == EINVAL);

done:
    if (fd >= 0)
        close(fd);
    remove(TESTFILE);

    if (failed)
        printf("SELECT WAIT FAIL line=%d errno=%d ms=%ld\n", failed, error, ms);
    else
        printf("SELECT WAIT PASS\n");
    return failed ? 1 : 0;
}
