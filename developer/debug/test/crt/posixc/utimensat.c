/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    utimensat() and futimens() must set the modification time that stat()
    reads back, take the current time for UTIME_NOW and for a NULL times
    argument, and leave the time alone for UTIME_OMIT.
*/

#include <sys/stat.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <utime.h>
#include <errno.h>
#include <stdio.h>
#include "test.h"

#define TESTDIR  "T:"
#define TESTNAME "utimensat_file"
#define TESTFILE TESTDIR TESTNAME

/* 2001-09-09 01:46:40 UTC and 2017-07-14 02:40:00 UTC */
#define TIME_A ((time_t)1000000000)
#define TIME_B ((time_t)1500000000)

static int made;
static int fd = -1, dirfd = -1;

/* The file's date is the current time, give or take the tick it took */
static int is_now(time_t before)
{
    struct stat st;
    time_t after = time(NULL);

    if (stat(TESTFILE, &st) != 0)
        return 0;
    return st.st_mtime >= before - 1 && st.st_mtime <= after + 1;
}

int main(void)
{
    struct timespec ts[2];
    struct timeval tv[2];
    struct utimbuf ut;
    struct stat st;
    time_t before;

    fd = open(TESTFILE, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    TEST((fd != -1));
    made = 1;
    TEST((write(fd, "x", 1) == 1));
    TEST((close(fd) == 0));
    fd = -1;

    /* utimensat() by name: stat() reads the modification time back */
    ts[0].tv_sec = TIME_B; ts[0].tv_nsec = 0;
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    /* a fraction of a second does not change the second */
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = 999999999L;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));

    /* AT_SYMLINK_NOFOLLOW on a plain file sets the file's date */
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, AT_SYMLINK_NOFOLLOW) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    /* UTIME_OMIT for the modification time leaves it alone */
    ts[0].tv_sec = TIME_B; ts[0].tv_nsec = 0;
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = UTIME_OMIT;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));
    ts[0].tv_nsec = UTIME_OMIT;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    /* UTIME_OMIT for the access time only: the modification time is set */
    ts[0].tv_sec = 0;      ts[0].tv_nsec = UTIME_OMIT;
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));

    /* UTIME_NOW takes the current time whatever tv_sec holds */
    ts[0].tv_sec = TIME_A; ts[0].tv_nsec = UTIME_NOW;
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = UTIME_NOW;
    before = time(NULL);
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((is_now(before)));

    /* so does a NULL times argument */
    ts[0].tv_sec = TIME_A; ts[0].tv_nsec = 0;
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    before = time(NULL);
    TEST((utimensat(AT_FDCWD, TESTFILE, NULL, 0) == 0));
    TEST((is_now(before)));

    /* a relative name is looked up in the directory of the descriptor */
    dirfd = open(TESTDIR, O_RDONLY | O_DIRECTORY);
    TEST((dirfd != -1));
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((utimensat(dirfd, TESTNAME, ts, 0) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));
    TEST((close(dirfd) == 0));
    dirfd = -1;

    /* futimens() on an open file, read back by name and by descriptor */
    fd = open(TESTFILE, O_RDONLY);
    TEST((fd != -1));
    ts[0].tv_sec = TIME_A; ts[0].tv_nsec = 0;
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = 0;
    TEST((futimens(fd, ts) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));
    TEST((fstat(fd, &st) == 0));
    TEST((st.st_mtime == TIME_B));

    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = UTIME_OMIT;
    TEST((futimens(fd, ts) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));

    ts[1].tv_nsec = UTIME_NOW;
    before = time(NULL);
    TEST((futimens(fd, ts) == 0));
    TEST((is_now(before)));

    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((futimens(fd, ts) == 0));
    before = time(NULL);
    TEST((futimens(fd, NULL) == 0));
    TEST((is_now(before)));

    /* the date set through the descriptor stays after close() */
    TEST((futimens(fd, ts) == 0));
    TEST((close(fd) == 0));
    fd = -1;
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    /* a date set while the file is open for writing stays after close(),
       although DOS gives a written file the date of its close */
    fd = open(TESTFILE, O_WRONLY | O_APPEND);
    TEST((fd != -1));
    TEST((write(fd, "y", 1) == 1));
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = 0;
    TEST((futimens(fd, ts) == 0));
    TEST((close(fd) == 0));
    fd = -1;
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));

    fd = open(TESTFILE, O_WRONLY | O_APPEND);
    TEST((fd != -1));
    TEST((write(fd, "z", 1) == 1));
    ts[1].tv_sec = TIME_A; ts[1].tv_nsec = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == 0));
    TEST((close(fd) == 0));
    fd = -1;
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    /* utimes() and utime() set the same time that stat() reads back */
    tv[0].tv_sec = TIME_A; tv[0].tv_usec = 0;
    tv[1].tv_sec = TIME_B; tv[1].tv_usec = 999999;
    TEST((utimes(TESTFILE, tv) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_B));
    ut.actime = TIME_B; ut.modtime = TIME_A;
    TEST((utime(TESTFILE, &ut) == 0));
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));
    tv[1].tv_usec = 1000000;
    errno = 0;
    TEST((utimes(TESTFILE, tv) == -1 && errno == EINVAL));

    /* argument checking */
    ts[1].tv_sec = TIME_B; ts[1].tv_nsec = 1000000000L;
    errno = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == -1 && errno == EINVAL));
    ts[1].tv_nsec = -1;
    errno = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, 0) == -1 && errno == EINVAL));
    ts[1].tv_nsec = 0;
    errno = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE, ts, ~AT_SYMLINK_NOFOLLOW) == -1 && errno == EINVAL));
    errno = 0;
    TEST((utimensat(AT_FDCWD, TESTFILE "_missing", ts, 0) == -1 && errno == ENOENT));
    errno = 0;
    TEST((utimensat(AT_FDCWD, "", ts, 0) == -1 && errno == ENOENT));
    errno = 0;
    TEST((futimens(-1, ts) == -1 && errno == EBADF));

    /* none of the failures touched the file */
    TEST((stat(TESTFILE, &st) == 0));
    TEST((st.st_mtime == TIME_A));

    cleanup();
    return OK;
}

void cleanup(void)
{
    if (fd != -1)
        close(fd);
    if (dirfd != -1)
        close(dirfd);
    fd = dirfd = -1;
    if (made)
    {
        made = 0;
        unlink(TESTFILE);
    }
}
