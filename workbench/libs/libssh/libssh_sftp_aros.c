/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    AmigaDOS file metadata operations take a lock and a relative name.
    With the open object's lock as CurrentDir, the empty DOS name denotes
    that object even if the name used to open it has since been reused.
*/
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <proto/dos.h>

#include "libssh_sftp_aros.h"

static BPTR lock_fd(int fd, int directory)
{
    long native;
    BPTR lock;

    if (__get_default_file(fd, &native) != 0) {
        errno = EBADF;
        return BNULL;
    }
    lock = directory ? DupLock((BPTR)native) : DupLockFromFH((BPTR)native);
    if (!lock)
        errno = __stdc_ioerr2errno(IoErr());
    return lock;
}

/* Inverse of the encodings used by AROS fstat for special owner IDs. */
static UWORD dos_id(uint32_t id)
{
    switch (id) {
    case 0: return UINT16_MAX;
    case UINT16_MAX: return UINT16_MAX - 1;
    case UINT16_MAX - 1: return 0;
    default: return (UWORD)id;
    }
}

static int set_owner(int fd, uint32_t uid, uint32_t gid)
{
    struct stat st;

    if (uid > UINT16_MAX || gid > UINT16_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (fstat(fd, &st) < 0)
        return -1;
    if (st.st_uid == uid && st.st_gid == gid)
        return 0;
    if (!SetOwner("", ((ULONG)dos_id(uid) << 16) | dos_id(gid))) {
        LONG error = IoErr();
        errno = error == ERROR_ACTION_NOT_KNOWN ? ENOSYS : __stdc_ioerr2errno(error);
        return -1;
    }
    return 0;
}

static int set_metadata(int fd, const struct sftp_attributes_struct *attr)
{
    if ((attr->flags & SSH_FILEXFER_ATTR_PERMISSIONS) &&
        chmod("", attr->permissions & 07777) < 0)
        return -1;
    if ((attr->flags & SSH_FILEXFER_ATTR_UIDGID) &&
        set_owner(fd, attr->uid, attr->gid) < 0)
        return -1;
    if (attr->flags & SSH_FILEXFER_ATTR_ACMODTIME) {
        struct timeval times[2] = {{attr->atime, 0}, {attr->mtime, 0}};
        return utimes("", times);
    }
    return 0;
}

int aros_sftp_fsetstat(int fd, int directory, const struct sftp_attributes_struct *attr)
{
    BPTR lock, previous;
    int result;

    if (attr->flags & SSH_FILEXFER_ATTR_SIZE) {
        off_t size = (off_t)attr->size;
        if (size < 0 || (uint64_t)size != attr->size) {
            errno = EFBIG;
            return -1;
        }
        if (ftruncate(fd, size) < 0)
            return -1;
    }
    if (!(attr->flags & (SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_UIDGID |
                         SSH_FILEXFER_ATTR_ACMODTIME)))
        return 0;

    lock = lock_fd(fd, directory);
    if (!lock)
        return -1;
    previous = CurrentDir(lock);
    result = set_metadata(fd, attr);
    CurrentDir(previous);
    UnLock(lock);
    return result;
}

static int get_date(BPTR lock, struct DateStamp *date)
{
    struct FileInfoBlock *info = AllocDosObject(DOS_FIB, NULL);
    int result = -1;

    if (!info) {
        errno = ENOMEM;
        return -1;
    }
    if (Examine(lock, info)) {
        *date = info->fib_Date;
        result = 0;
    } else {
        errno = __stdc_ioerr2errno(IoErr());
    }
    FreeDosObject(DOS_FIB, info);
    return result;
}

int aros_sftp_close(int fd, int restore_time)
{
    struct DateStamp date;
    BPTR lock, previous;
    int result, saved_errno;

    if (!restore_time)
        return close(fd);

    /* A handler can stamp a written file on close. Hold its identity
       across close before restoring the mtime supplied by the client.
       The data is complete once close() succeeds, so restoring the date
       is best effort: a failure is logged, never reported to the client. */
    lock = lock_fd(fd, 0);
    if (lock && get_date(lock, &date) < 0) {
        UnLock(lock);
        lock = BNULL;
    }
    if (!lock)
        _ssh_log(SSH_LOG_WARNING, __func__,
                 "cannot keep the file's date across close: %s",
                 strerror(errno));

    result = close(fd);
    saved_errno = errno;
    if (lock) {
        if (result == 0) {
            previous = CurrentDir(lock);
            /* Preserve the current date, including subsequent changes made
               through another handle to the same file. */
            if (!SetFileDate("", &date))
                _ssh_log(SSH_LOG_WARNING, __func__,
                         "cannot restore the file's date: %s",
                         strerror(__stdc_ioerr2errno(IoErr())));
            CurrentDir(previous);
        }
        UnLock(lock);
    }
    errno = saved_errno;
    return result;
}
