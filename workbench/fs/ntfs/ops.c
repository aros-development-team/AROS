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
        return LockFileByName(dirlock, name, namelen, access, TRUE, filelock);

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
    return LockFileByName(relative, path, prefix, SHARED_LOCK, TRUE, parent);
}

static LONG CreateByPath(struct ExtFileLock *relative, UBYTE *path, ULONG length,
                         BOOL is_directory, struct ExtFileLock **created)
{
    struct ExtFileLock *parent;
    ULONG component;
    BOOL journal = glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS;
    LONG err;

    if (!journal && (!glob->data->native_logging || !glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    err = ResolveWriteParent(relative, path, length, &component, &parent);
    if (err)
        return err;
    if (journal)
        err = CreateJournalEntry(parent, path + component, length - component, is_directory, created);
    else
        err = CreateNativeEntry(parent, path + component, length - component, is_directory, created);
    if (component)
        FreeLock(parent);
    return err;
}

LONG OpOpenFile(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, LONG action, struct ExtFileLock **filelock)
{
    LONG err;
    struct ExtFileLock *lock;
    BOOL journal = glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS;
    BOOL exclusive = action == ACTION_FINDOUTPUT || (action == ACTION_FINDUPDATE && !journal);

    D(bug("[NTFS]: %s('", __func__); RawPutChars(name, namelen); bug("')\n"));
    D(bug("[NTFS] %s: action = %s\n", __func__,
          action == ACTION_FINDINPUT  ? "FINDINPUT"  :
          action == ACTION_FINDOUTPUT ? "FINDOUTPUT" :
          action == ACTION_FINDUPDATE ? "FINDUPDATE" : "[unknown]"));

    if (filelock == NULL) {
        D(bug("[NTFS] %s: NULL filelock pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    if (action == ACTION_FINDOUTPUT && !journal && (!glob->data->native_logging || !glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;

    if (!namelen) {
        if (exclusive)
            return ERROR_OBJECT_IN_USE;
        if (!dirlock || (dirlock->gl->attr & ATTR_DIRECTORY))
            return ERROR_OBJECT_WRONG_TYPE;
        err = CopyLock(dirlock, filelock);
        if (!err && journal)
            (*filelock)->can_overwrite = TRUE;
        return err;
    }

    err = LockFileByName(dirlock, name, namelen, exclusive ? EXCLUSIVE_LOCK : SHARED_LOCK, TRUE, &lock);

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
            if (lock->gl->protection & FIBF_DELETE)
                err = ERROR_DELETE_PROTECTED;
            else if (journal)
                err = UpdateJournalFile(lock, NULL, 0, 0, TRUE);
            else if (lock->gl->attr & ATTR_READ_ONLY)
                err = ERROR_WRITE_PROTECTED;
            else {
                err = ResizeNativeData(lock->entry->entry, 0);
                if (!err) {
                    lock->do_notify = lock->gl->size != 0;
                    lock->gl->size = 0;
                }
            }
            if (err) {
                FreeLock(lock);
                return err;
            }
        }
        lock->can_overwrite = journal || (action != ACTION_FINDINPUT && lock->data->overwrite);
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

    if (journal || (glob->data->native_logging && glob->data->overwrite)) {
        err = CreateByPath(dirlock, name, namelen, FALSE, filelock);
        if (!err && !exclusive) {
            (*filelock)->fl_Access = SHARED_LOCK;
            (*filelock)->gl->access = SHARED_LOCK;
        }
    }
    return err;
}

/* find the named file in the directory referenced by dirlock, and delete it.
 * if the file is a directory, it will only be deleted if it's empty */
LONG OpDeleteFile(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen)
{
    struct ExtFileLock *lock;
    LONG err;
    BOOL journal = glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS;

    if (!journal && (!glob->data->native_logging || !glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!namelen)
        return ERROR_DELETE_PROTECTED;
    err = LockFileByName(dirlock, name, namelen, EXCLUSIVE_LOCK, FALSE, &lock);
    if (err)
        return err;
    err = journal ? DeleteJournalEntry(lock) : DeleteNativeEntry(lock);
    FreeLock(lock);
    return err;
}

LONG OpRenameFile(struct ExtFileLock *sdirlock, UBYTE *sname, ULONG snamelen,
                  struct ExtFileLock *ddirlock, UBYTE *dname, ULONG dnamelen)
{
    struct ExtFileLock *source, *destination;
    ULONG component;
    LONG err;
    BOOL journal = glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS;

    if (!journal && (!glob->data->native_logging || !glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!snamelen || !dnamelen)
        return ERROR_INVALID_COMPONENT_NAME;
    err = ResolveWriteParent(ddirlock, dname, dnamelen, &component, &destination);
    if (err)
        return err;
    err = LockFileByName(sdirlock, sname, snamelen, EXCLUSIVE_LOCK, FALSE, &source);
    if (!err) {
        if (journal)
            err = RenameJournalEntry(source, destination, dname + component, dnamelen - component);
        else
            err = RenameNativeEntry(source, destination, dname + component, dnamelen - component);
        FreeLock(source);
    }
    if (component)
        FreeLock(destination);
    return err;
}

LONG OpMakeHardLink(struct ExtFileLock *relative, UBYTE *path, ULONG length,
                    struct ExtFileLock *target)
{
    struct ExtFileLock *parent;
    ULONG component;
    LONG err;
    BOOL journal = glob->data->timestamps && glob->data->journal_units == NTFS_JOURNAL_UNITS;

    if (!journal && (!glob->data->native_logging || !glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!length)
        return ERROR_INVALID_COMPONENT_NAME;
    err = ResolveWriteParent(relative, path, length, &component, &parent);
    if (err)
        return err;
    err = journal ? LinkJournalEntry(parent, path + component, length - component, target) :
                    LinkNativeEntry(parent, path + component, length - component, target);
    if (component)
        FreeLock(parent);
    return err;
}

LONG OpCreateDir(struct ExtFileLock *dirlock, UBYTE *name, ULONG namelen, struct ExtFileLock **newdirlock)
{
    return CreateByPath(dirlock, name, namelen, TRUE, newdirlock);
}

LONG OpRead(struct ExtFileLock *lock, UBYTE *data, UQUAD want, UQUAD *read)
{
    LONG err = 0;
    struct NTFSMFTAttr data_attr = {0};
    const struct MFTAttr *attr;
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

    attr = MapMFTAttrib(&data_attr, lock->entry->entry, AT_DATA);
    if (attr && (AROS_LE2WORD(attr->attrflags) & FLAG_ENCRYPTED)) {
        err = ERROR_READ_PROTECTED;
    } else if (attr) {
        UQUAD initialized = want;

        /* Only the base extent supplies the initialized length of a stream. */
        if (attr->residentflag == ATTR_NONRESIDENT_FORM && !attr->data.non_resident.lowest_vcn) {
            UQUAD valid = AROS_LE2QUAD(attr->data.non_resident.valid_size);

            if (lock->pos >= valid)
                initialized = 0;
            else if (initialized > valid - lock->pos)
                initialized = valid - lock->pos;
        }
        if (initialized)
            err = ReadMFTAttrib(&data_attr, data, lock->pos, initialized, 0);
        if (err < 0)
            err = ERROR_OBJECT_WRONG_TYPE;
        if (err == 0) {
            if (initialized < want)
                memset(data + initialized, 0, want - initialized);
            *read = want;
            lock->pos = lock->pos + want;
            D(bug("[NTFS] %s: read %u bytes, new file pos is %u\n", __func__, (IPTR)want, (IPTR)lock->pos));
        }
    } else {
        err = ERROR_OBJECT_WRONG_TYPE;
    }
    FreeMFTAttrib(&data_attr);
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
    if ((lock->gl->attr & ATTR_READ_ONLY) ||
        (lock->data->native_logging && (lock->gl->protection & FIBF_WRITE)))
        return ERROR_WRITE_PROTECTED;

    if (lock->recheck_overwrite) {
        err = RecheckOverwriteMFT(lock->entry->entry);
        if (err)
            return err;
        lock->recheck_overwrite = FALSE;
    }
    if (lock->data->native_logging) {
        if (lock->pos > lock->gl->size)
            return ERROR_SEEK_ERROR;
        if (lock->gl->attr & ATTR_COMPRESSED) {
            err = WriteNativeCompressed(lock->entry->entry, lock->pos, data, want, written);
            lock->gl->size = lock->entry->entry->size;
        } else {
            /* Resident data lives in the MFT and goes through the log. */
            err = ERROR_NOT_IMPLEMENTED;
            if (want <= lock->gl->size - lock->pos)
                err = OverwriteMFTData(lock->entry->entry, lock->pos, data, want, written);
            if (err == ERROR_NOT_IMPLEMENTED && !*written) {
                err = WriteNativeData(lock->entry->entry, lock->pos, data, want);
                if (!err) {
                    lock->gl->size = lock->entry->entry->size;
                    *written = want;
                }
            }
        }
    } else {
        err = OverwriteMFTData(lock->entry->entry, lock->pos, data, want, written);
    }
    lock->pos += *written;
    if (*written)
        lock->do_notify = TRUE;
    return err;
}

static LONG FileOffset(const struct ExtFileLock *lock, QUAD offset, LONG mode, UQUAD *result)
{
    UQUAD base;

    switch (mode) {
    case OFFSET_BEGINNING: base = 0; break;
    case OFFSET_CURRENT: base = lock->pos; break;
    case OFFSET_END: base = lock->gl->size; break;
    default: return ERROR_SEEK_ERROR;
    }

    if (offset < 0) {
        UQUAD distance = 0 - (UQUAD)offset;

        if (distance > base)
            return ERROR_SEEK_ERROR;
        *result = base - distance;
    } else {
        if ((UQUAD)offset > ~(UQUAD)0 - base)
            return ERROR_SEEK_ERROR;
        *result = base + offset;
    }
    return 0;
}

LONG OpSeek(struct ExtFileLock *lock, QUAD offset, LONG mode, UQUAD *previous)
{
    UQUAD pos;
    LONG err = FileOffset(lock, offset, mode, &pos);

    if (err)
        return err;
    if (pos > lock->gl->size || pos > INT64_MAX || lock->pos > INT64_MAX)
        return ERROR_SEEK_ERROR;
    *previous = lock->pos;
    lock->pos = pos;
    return 0;
}

LONG OpSetFileSize(struct ExtFileLock *lock, QUAD offset, LONG offsetfrom, UQUAD *newsize)
{
    UQUAD size;
    LONG err;
    BOOL journal;

    if (!lock || !lock->can_overwrite)
        return ERROR_DISK_WRITE_PROTECTED;
    journal = lock->data->timestamps && lock->data->journal_units == NTFS_JOURNAL_UNITS;
    if (!journal && (!lock->data->native_logging || !lock->data->overwrite ||
                     lock->fl_Access != EXCLUSIVE_LOCK))
        return ERROR_DISK_WRITE_PROTECTED;
    err = FileOffset(lock, offset, offsetfrom, &size);
    if (err)
        return err;
    if (!journal) {
        if ((lock->gl->attr & ATTR_READ_ONLY) ||
            (lock->data->native_logging && (lock->gl->protection & FIBF_WRITE)))
            return ERROR_WRITE_PROTECTED;
        if (size != lock->gl->size) {
            if (lock->recheck_overwrite) {
                err = RecheckOverwriteMFT(lock->entry->entry);
                if (err)
                    return err;
                lock->recheck_overwrite = FALSE;
            }
            err = ResizeNativeData(lock->entry->entry, size);
            if (err)
                return err;
            lock->gl->size = size;
            if (lock->pos > size)
                lock->pos = size;
            lock->do_notify = TRUE;
        }
        *newsize = size;
        return 0;
    }
    if (size < lock->gl->size && lock->fl_Access == SHARED_LOCK) {
        struct GlobalLock *file;

        /* DOS keeps other open file positions valid when a shared handle shrinks a file. */
        ForeachNode(&lock->data->info->locks, file) {
            struct MinNode *node;

            if (file->first_cluster != lock->gl->first_cluster)
                continue;
            ForeachNode(&file->locks, node) {
                struct ExtFileLock *peer = LOCKFROMNODE(node);

                if (peer != lock && peer->pos > size)
                    size = peer->pos;
            }
        }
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

    if ((!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS) &&
        !(glob->data->native_logging && glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (namelen) {
        err = LockFileByName(dirlock, name, namelen, SHARED_LOCK, FALSE, &lock);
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

    if ((!glob->data->timestamps || glob->data->journal_units != NTFS_JOURNAL_UNITS) &&
        !(glob->data->native_logging && glob->data->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    err = LockFileByName(relative, name, namelen, SHARED_LOCK, FALSE, &lock);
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
        err = LockFileByName(dirlock, name, namelen, SHARED_LOCK, FALSE, &lock);
        if (err)
            return err;
    }
    if (!lock || !lock->entry || !lock->entry->entry)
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
        err = GetDirEntryByPath(&dh, nr->nr_FullName, length, &de, FALSE);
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
