/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    A path that goes on through a file names nothing. stat() and lstat()
    must then fail with the errno open() gives for the same path, and that
    is ENOTDIR wherever the file system reports ERROR_OBJECT_WRONG_TYPE for
    it (SFS does; the RAM disk reports ERROR_OBJECT_NOT_FOUND, giving
    ENOENT). The file is made in the program's drawer and in T:, so a
    test run from the system disk covers both cases.
*/

#include <dos/dos.h>
#include <proto/dos.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "test.h"

static const char *files[] = { "PROGDIR:stat_notdir_file", "T:stat_notdir_file" };
static int made[2];

static int check_dir(int i)
{
    char path[64];
    struct stat st;
    BPTR lock;
    LONG ioerr;
    int fd, open_errno;

    fd = open(files[i], O_CREAT | O_WRONLY | O_TRUNC, 0644);
    TEST((fd != -1));
    made[i] = 1;
    TEST((write(fd, "x", 1) == 1));
    TEST((close(fd) == 0));

    snprintf(path, sizeof(path), "%s/below", files[i]);

    lock = Lock((CONST_STRPTR)path, SHARED_LOCK);
    ioerr = IoErr();
    if (lock)
        UnLock(lock);
    TEST((lock == BNULL));

    errno = 0;
    fd = open(path, O_RDONLY);
    open_errno = errno;
    TEST((fd == -1));

    errno = 0;
    TEST((stat(path, &st) == -1));
    TEST((errno == open_errno));
    errno = 0;
    TEST((lstat(path, &st) == -1));
    TEST((errno == open_errno));

    if (ioerr == ERROR_OBJECT_WRONG_TYPE)
    {
        TEST((open_errno == ENOTDIR));
    }
    else
    {
        TEST((open_errno == ENOTDIR || open_errno == ENOENT));
    }

    printf("%s: IoErr %ld, errno %d\n", path, (long)ioerr, open_errno);

    unlink(files[i]);
    made[i] = 0;
    return OK;
}

int main(void)
{
    int i, result;

    for (i = 0; i < 2; i++)
        if ((result = check_dir(i)) != OK)
            return result;
    cleanup();
    return OK;
}

void cleanup(void)
{
    int i;
    for (i = 0; i < 2; i++)
        if (made[i])
        {
            made[i] = 0;
            unlink(files[i]);
        }
}
