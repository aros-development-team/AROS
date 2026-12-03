/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2026 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#include <aros/macros.h>
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/notify.h>
#include <proto/exec.h>

#include <dos/dosextens.h>
#include <dos/filehandler.h>

#include <string.h>

#include "ntfs_fs.h"
#include "ntfs_constants.h"
#include "ntfs_protos.h"
#include "support.h"

#include "debug.h"

LONG OpLockFile(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, LONG access, struct ExtFileLock **filelock)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (filelock == NULL) {
        D(bug("[NTFS] %s: NULL filelock pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    // if they passed in a name, go searching for it
    if (namelen != 0)
        return LockFileByName(dirlock, name, namelen, access, filelock);

    // otherwise the empty filename, just make a copy
    else if (dirlock != NULL)
        return CopyLock(dirlock, filelock);

    // null dir lock means they want the root
    else
        return LockRoot(access, filelock);
}

void OpUnlockFile(struct ExtFileLock *lock)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (lock != NULL)
        FreeLock(lock);
}

LONG OpCopyLock(struct ExtFileLock *lock, struct ExtFileLock **copy)
{
    D(bug("[NTFS]: %s(lock @ 0x%p)\n", __func__, lock));

    if (copy == NULL) {
        D(bug("[NTFS] %s: NULL copy pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    if (lock != NULL)
        return CopyLock(lock, copy);
    else
        return LockRoot(SHARED_LOCK, copy);
}

LONG OpLockParent(struct ExtFileLock *lock, struct ExtFileLock **parent)
{
    struct DirEntry entry = {0};
    struct FSData *volume = glob->data;
    LONG err;

    if (parent == NULL)
        return ERROR_REQUIRED_ARG_MISSING;

    if (lock == NULL || lock->gl == &volume->info->root_lock) {
        *parent = NULL;
        return 0;
    }

    if (lock->gl->dir_cluster == volume->info->root_lock.dir_cluster)
        return LockRoot(SHARED_LOCK, parent);

    err = GetDirectoryEntry(volume, lock->gl->dir_cluster / volume->mft_size, &entry);
    if (!err)
        err = LockFile(&entry, SHARED_LOCK, parent);
    ReleaseDirEntry(lock->dir, &entry);
    return err;
}

/*
 * obtains a lock on the named file under the given dir. this is the service
 * routine for DOS Open() (ie FINDINPUT/FINDOUTPUT/FINDUPDATE) and as such may
 * only return a lock on a file, never on a dir.
 */
static LONG ResolveWriteParent(struct ExtFileLock *relative, UBYTE *path, ULONG length,
                               ULONG *component, struct ExtFileLock **parent)
{
    ULONG prefix;

    *parent = relative;
    *component = length;
    while (*component && path[*component - 1] != '/' && path[*component - 1] != ':')
        --*component;
    if (!*component)
        return 0;
    prefix = *component;
    if (path[prefix - 1] == '/' && prefix > 1 && path[prefix - 2] != '/')
        --prefix;
    return LockFileByName(relative, path, prefix, SHARED_LOCK, parent);
}

static LONG CreateByPath(struct ExtFileLock *relative, UBYTE *path, ULONG length,
                         BOOL is_directory, struct ExtFileLock **created)
{
    struct ExtFileLock *parent;
    ULONG component;
    LONG err;

    if (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    err = ResolveWriteParent(relative, path, length, &component, &parent);
    if (err)
        return err;
    err = CreateJournalEntry(parent, path + component, length - component, is_directory, created);
    if (component)
        FreeLock(parent);
    return err;
}

LONG OpOpenFile(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, LONG action, struct ExtFileLock **filelock)
{
    LONG err;
    struct ExtFileLock *lock;

    D(bug("[NTFS]: %s('", __func__); RawPutChars(name, namelen); bug("')\n"));
    D(bug("[NTFS] %s: action = %s\n", __func__,
          action == ACTION_FINDINPUT  ? "FINDINPUT"  :
          action == ACTION_FINDOUTPUT ? "FINDOUTPUT" :
          action == ACTION_FINDUPDATE ? "FINDUPDATE" : "[unknown]"));

    if (filelock == NULL) {
        D(bug("[NTFS] %s: NULL filelock pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    if (action == ACTION_FINDOUTPUT &&
        (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS))
        return ERROR_DISK_WRITE_PROTECTED;

    // no filename means they're trying to open whatever dirlock is (which
    // despite the name may not actually be a dir). since there's already an
    // extant lock, it's never going to be possible to get an exclusive lock,
    // so this will only work for FINDINPUT (read-only)
    if (namelen == 0) {
        D(bug("[NTFS] %s: trying to copy passed dir lock\n", __func__));

        if (action != ACTION_FINDINPUT) {
            D(bug("[NTFS] %s: can't copy lock for write (exclusive)\n", __func__));
            return ERROR_OBJECT_IN_USE;
        }

        // dirs can't be opened
        if (dirlock == NULL || dirlock->gl->attr & ATTR_DIRECTORY) {
            D(bug("[NTFS] %s: dir lock is a directory, which can't be opened\n", __func__));
            return ERROR_OBJECT_WRONG_TYPE;
        }

        // it's a file, just copy the lock
        return CopyLock(dirlock, filelock);
    }

    // lock the file
    err = LockFileByName(dirlock, name, namelen, action == ACTION_FINDINPUT ? SHARED_LOCK : EXCLUSIVE_LOCK, &lock);

    // found it
    if (err == 0) {
        D(bug("[NTFS] %s: found existing file\n", __func__));

        // can't open directories
        if (lock->gl->attr & ATTR_DIRECTORY) {
            D(bug("[NTFS] %s: it's a directory, can't open it\n", __func__));
            FreeLock(lock);
            return ERROR_OBJECT_WRONG_TYPE;
        }

        if (action == ACTION_FINDOUTPUT) {
            err = (lock->gl->protection & FIBF_DELETE) ?
                ERROR_DELETE_PROTECTED : UpdateJournalFile(lock, NULL, 0, 0, TRUE);
            if (err) {
                FreeLock(lock);
                return err;
            }
        }
        lock->can_overwrite = action != ACTION_FINDINPUT &&
            (lock->data->overwrite ||
             (lock->data->timestamps && lock->data->journal_units == NTFS_JOURNAL_UNITS));
        *filelock = lock;
        return 0;
    }

    // any error other than "not found" should be taken as-is
    if (err != ERROR_OBJECT_NOT_FOUND)
        return err;

    // not found. for INPUT we bail out
    if (action == ACTION_FINDINPUT) {
        D(bug("[NTFS] %s: file not found, and not creating it\n", __func__));
        return ERROR_OBJECT_NOT_FOUND;
    }

    if (glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS)
        return CreateByPath(dirlock, name, namelen, FALSE, filelock);
    return err;
}

/* find the named file in the directory referenced by dirlock, and delete it.
 * if the file is a directory, it will only be deleted if it's empty */
LONG OpDeleteFile(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen)
{
    struct ExtFileLock *lock;
    LONG err;

    if (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!namelen)
        return ERROR_DELETE_PROTECTED;
    err = LockFileByName(dirlock, name, namelen, EXCLUSIVE_LOCK, &lock);
    if (err)
        return err;
    err = DeleteJournalEntry(lock);
    FreeLock(lock);
    return err;
}

LONG OpRenameFile(struct ExtFileLock *sdirlock, UBYTE *sname, ULONG snamelen,
                  struct ExtFileLock *ddirlock, UBYTE *dname, ULONG dnamelen)
{
    struct ExtFileLock *source, *destination;
    ULONG component;
    LONG err;

    if (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!snamelen || !dnamelen)
        return ERROR_INVALID_COMPONENT_NAME;
    err = ResolveWriteParent(ddirlock, dname, dnamelen, &component, &destination);
    if (err)
        return err;
    err = LockFileByName(sdirlock, sname, snamelen, EXCLUSIVE_LOCK, &source);
    if (!err) {
        err = RenameJournalEntry(source, destination, dname + component, dnamelen - component);
        FreeLock(source);
    }
    if (component)
        FreeLock(destination);
    return err;
}

LONG OpCreateDir(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, struct ExtFileLock **newdirlock)
{
    return CreateByPath(dirlock, name, namelen, TRUE, newdirlock);
}

LONG OpRead(struct ExtFileLock *lock, UBYTE *data, UQUAD want, UQUAD *read)
{
    LONG err = 0;
    struct NTFSMFTAttr dataatrr;
    D(bug("[NTFS]: %s()\n", __func__));
    D(bug("[NTFS] %s: %u bytes, pos %u\n", __func__, (IPTR)want, (IPTR)lock->pos));

    if (lock == NULL || data == NULL || read == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    *read = 0;
    if (lock->gl->protection & FIBF_READ)
        return ERROR_READ_PROTECTED;
    if (want == 0 || lock->pos >= lock->gl->size)
        return 0;

    if (want > lock->gl->size - lock->pos) {
        want = lock->gl->size - lock->pos;
        D(bug("[NTFS] %s: full read would take us past end-of-file, adjusted want to %u bytes\n", __func__, (IPTR)want));
    }

    INIT_MFTATTRIB(&dataatrr, lock->entry->entry);
    if (MapMFTAttrib (&dataatrr, lock->entry->entry, AT_DATA)) {
        err = ReadMFTAttrib(&dataatrr, data, lock->pos, want, 0);
        if (err < 0)
            err = ERROR_OBJECT_WRONG_TYPE;
        if (err == 0) {
            *read = want;
            lock->pos = lock->pos + want;
            D(bug("[NTFS] %s: read %u bytes, new file pos is %u\n", __func__, (IPTR)want, (IPTR)lock->pos));
        }
    } else {
        err = ERROR_OBJECT_WRONG_TYPE;
    }
    FreeMFTAttrib(&dataatrr);
    return err;
}

LONG OpWrite(struct ExtFileLock *lock, UBYTE *data, ULONG want, ULONG *written)
{
    LONG err;

    *written = 0;
    if (lock->data != glob->data)
        return ERROR_DEVICE_NOT_MOUNTED;
    if (lock->can_overwrite && lock->data->timestamps &&
        lock->data->journal_units == NTFS_JOURNAL_UNITS) {
        UQUAD end;

        if (!want)
            return 0;
        if (want > ~(UQUAD)0 - lock->pos)
            return ERROR_SEEK_ERROR;
        end = lock->pos + want;
        err = UpdateJournalFile(lock, data, want, end > lock->gl->size ? end : lock->gl->size, FALSE);
        if (!err) {
            lock->pos = end;
            *written = want;
        }
        return err;
    }
    if (!lock->data->overwrite || !lock->can_overwrite || lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_DISK_WRITE_PROTECTED;
    if (want == 0)
        return 0;
    if (lock->gl->attr & ATTR_READ_ONLY)
        return ERROR_WRITE_PROTECTED;

    if (lock->recheck_overwrite) {
        err = RecheckOverwriteMFT(lock->entry->entry);
        if (err)
            return err;
        lock->recheck_overwrite = FALSE;
    }
    err = OverwriteMFTData(lock->entry->entry, lock->pos, data, want, written);
    lock->pos += *written;
    if (*written)
        lock->do_notify = TRUE;
    return err;
}

LONG OpSetFileSize(struct ExtFileLock *lock, QUAD offset, LONG offsetfrom, UQUAD *newsize)
{
    UQUAD base, size;
    LONG err;

    if (!lock || !lock->can_overwrite || !lock->data->timestamps ||
        lock->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    switch (offsetfrom) {
    case OFFSET_BEGINNING: base = 0; break;
    case OFFSET_CURRENT: base = lock->pos; break;
    case OFFSET_END: base = lock->gl->size; break;
    default: return ERROR_SEEK_ERROR;
    }

    if (offset < 0) {
        UQUAD distance = 0 - (UQUAD)offset;

        if (distance > base)
            return ERROR_SEEK_ERROR;
        size = base - distance;
    } else {
        if ((UQUAD)offset > ~(UQUAD)0 - base)
            return ERROR_SEEK_ERROR;
        size = base + offset;
    }

    err = UpdateJournalFile(lock, NULL, 0, size, FALSE);
    if (!err)
        *newsize = size;
    return err;
}

LONG OpSetProtect(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, ULONG prot)
{
    struct ExtFileLock *lock = dirlock;
    LONG err;

    if (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (namelen) {
        err = LockFileByName(dirlock, name, namelen, SHARED_LOCK, &lock);
        if (err)
            return err;
    }
    if (!lock)
        return ERROR_OBJECT_WRONG_TYPE;
    err = SetJournalProtection(lock, prot);
    if (namelen)
        FreeLock(lock);
    return err;
}

LONG OpSetMetadata(struct ExtFileLock *relative, UBYTE *name, ULONG namelen,
                   const UBYTE *comment, ULONG comment_length, ULONG owner)
{
    struct ExtFileLock *lock;
    LONG err;

    if (!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    err = LockFileByName(relative, name, namelen, SHARED_LOCK, &lock);
    if (err)
        return err;
    err = SetJournalMetadata(lock, comment, comment_length, owner);
    FreeLock(lock);
    return err;
}

LONG OpSetDate(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, struct DateStamp *ds)
{
    struct ExtFileLock *lock = dirlock;
    BOOL changed = FALSE;
    LONG err;

    if (namelen) {
        err = LockFileByName(dirlock, name, namelen, SHARED_LOCK, &lock);
        if (err)
            return err;
    }
    if (!lock || !lock->entry || !lock->entry->entry || (lock->gl->attr & ATTR_DIRECTORY))
        err = ERROR_OBJECT_WRONG_TYPE;
    else
        err = SetMFTDate(lock, ds, &changed);
    if (!err && changed)
        SendNotifyForDate(lock);
    if (namelen)
        FreeLock(lock);
    return err;
}

LONG OpAddNotify(struct NotifyRequest *nr)
{
    LONG err;
    struct DirHandle dh;
    struct DirEntry de;
    struct GlobalLock *gl = NULL, *tmp;
    struct NotifyNode *nn;
    BOOL exists = FALSE;
    UQUAD record = ~(UQUAD)0;
    ULONG length;

    if (nr == NULL || nr->nr_FullName == NULL || !nr->nr_FullName[0]) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    length = strlen(nr->nr_FullName);

    // if the request is for the volume root, then we just link to the root lock
    if (nr->nr_FullName[length - 1] == ':') {
        D(bug("[NTFS] %s: adding notify for root dir\n", __func__));
        gl = &glob->data->info->root_lock;
        record = FILE_ROOT;
        exists = TRUE;
    } else {
        dh.ioh.mft.mftrec_no = FILE_ROOT;
        dh.ioh.mft.buf = NULL;
        if ((err = InitDirHandle(glob->data, &dh, FALSE)) != 0)
            return err;

        memset(&de, 0, sizeof(struct DirEntry));

        // look for the entry
        err = GetDirEntryByPath(&dh, nr->nr_FullName, length, &de);
        // if it was found, then it might be open. try to find the global lock
        if (err == 0) {
            exists = TRUE;
            if (de.entry)
                record = de.entry->mftrec_no;

            D(bug("[NTFS] %s: file exists (%ld/%ld), looking for global lock\n", __func__, de.cluster, de.no));

            ForeachNode(&glob->data->info->locks, tmp)
            if (tmp->dir_cluster == de.cluster && tmp->dir_entry == de.no) {
                gl = tmp;

                D(bug("[NTFS] %s: global lock 0x%0x\n", __func__, gl));

                break;
            }

        } else {
            exists = FALSE;

            D(bug("[NTFS] %s: file doesn't exist\n", __func__));
        }

        ReleaseDirEntry(&dh, &de);
        ReleaseDirHandle(&dh);
        if (err && err != ERROR_OBJECT_NOT_FOUND)
            return err;
    }

    if (gl == NULL) {
        D(bug("[NTFS] %s: file not currently locked\n", __func__));
    }

    // allocate space for the notify node
    if ((nn = _AllocVecPooled(glob->data->info->mem_pool,
                              sizeof(struct NotifyNode))) == NULL)
        return ERROR_NO_FREE_STORE;

    // plug the bits in
    nn->gl = gl;
    nn->record = record;
    nn->nr = nr;

    // add to the list
    ADDTAIL(&glob->data->info->notifies, nn);

    // tell them that the file exists if they wanted to know
    if (exists && nr->nr_Flags & NRF_NOTIFY_INITIAL)
        SendNotify(nr);

    D(bug("[NTFS] %s: notifying for '%s'\n", __func__, nr->nr_FullName));

    return 0;
}

LONG OpRemoveNotify(struct NotifyRequest *nr)
{
    struct FSData *fs_data;
    struct NotifyNode *nn, *nn2;

    D(bug("[NTFS]: %s('%s')\n", __func__, nr->nr_FullName));

    if (nr == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    /* search inserted volume for the request */
    if (glob->data != NULL) {
        ForeachNodeSafe(&glob->data->info->notifies, nn, nn2) {
            if (nn->nr == nr) {
                D(bug("[NTFS] %s: found notify request in list, removing it\n", __func__));
                REMOVE(nn);
                _FreeVecPooled(glob->data->info->mem_pool, nn);
                return 0;
            }
        }
    }

    /* search offline volumes for the request */
    ForeachNode(&glob->sblist, fs_data) {
        ForeachNodeSafe(&fs_data->info->notifies, nn, nn2) {
            if (nn->nr == nr) {
                D(bug("[NTFS] %s: found notify request in list, removing it\n", __func__));
                REMOVE(nn);
                _FreeVecPooled(fs_data->info->mem_pool, nn);
                AttemptDestroyVolume(fs_data);
                return 0;
            }
        }
    }

    D(bug("[NTFS] %s: not found, doing nothing\n", __func__));

    return 0;
}
