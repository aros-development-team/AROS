/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2025 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#include <aros/macros.h>
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#include <string.h>

#include "ntfs_fs.h"
#include "charset.h"
#include "ntfs_protos.h"
#include "support.h"

#include "debug.h"

#if DEBUG == 0
#define DumpLocks(fs_data)
#else
void DumpLocks(struct FSData *fs_data)
{
    struct GlobalLock *gl;
    ULONG count;

    bug("[NTFS] %s: global locks-:\n", __func__);

    ListLength(&fs_data->info->root_lock.locks, count);
    bug("[NTFS] %s:\troot: %ld references\n", __func__, count);

    ForeachNode(&fs_data->info->locks, gl) {
        ListLength(&gl->locks, count);
        bug("[NTFS] %s:\t    (%ld/%ld) ", __func__, (IPTR)(gl->dir_cluster / glob->data->mft_size), gl->dir_entry);
        RawPutChars(gl->name, strlen(gl->name));
        bug(": %ld references\n",  count);
    }
}
#endif

LONG TestLock(struct ExtFileLock *fl)
{
    if (fl == 0 && glob->data == NULL) {
        if (glob->disk_inserted == FALSE)
            return ERROR_NO_DISK;
        else
            return ERROR_NOT_A_DOS_DISK;
    }

    if (glob->data == NULL || glob->disk_inhibited || (fl && fl->fl_Volume != MKBADDR(glob->data->doslist)))
        return ERROR_DEVICE_NOT_MOUNTED;

    if (fl && fl->magic != ID_NTFS_DISK)
        return ERROR_OBJECT_WRONG_TYPE;

    if (glob->data->journal_failed)
        return ERROR_OBJECT_IN_USE;

    return 0;
}

static LONG InitPathHandle(const struct ExtFileLock *base, struct DirHandle *dir)
{
    dir->ioh.mft.buf = NULL;
    if (!base) {
        dir->ioh.mft.mftrec_no = FILE_ROOT;
    } else {
        UQUAD location = base->gl->attr & ATTR_DIRECTORY ? base->gl->first_cluster : base->gl->dir_cluster;

        dir->ioh.mft.mftrec_no = location / glob->data->mft_size;
    }
    return InitDirHandle(glob->data, dir, FALSE);
}

LONG ReadLinkByName(struct ExtFileLock *base, CONST_STRPTR name, STRPTR buffer, ULONG size, LONG *length)
{
    struct DirHandle dir;
    ULONG skip = 0;
    LONG err;

    if (base && !(base->gl->attr & ATTR_DIRECTORY)) {
        if (name[0] != '/')
            return ERROR_OBJECT_WRONG_TYPE;
        skip = 1;
    }
    err = InitPathHandle(base, &dir);
    if (!err) {
        err = ReadDirEntryLink(&dir, name, skip, buffer, size, length);
        ReleaseDirHandle(&dir);
    }
    return err;
}

LONG LockFileByName(struct ExtFileLock *fl, UBYTE *name, LONG namelen, LONG access,
                    BOOL follow_final_link, struct ExtFileLock **lock)
{
    LONG err = ERROR_OBJECT_NOT_FOUND;
    struct DirHandle dirh;
    struct DirHandle *dh = &dirh;
    struct DirEntry de;

    D(bug("[NTFS] %s('", __func__); RawPutChars(name, namelen); bug("')\n"));

    D(bug("[NTFS] %s: fs_data @ 0x%p\n", __func__, glob->data));

    /* if the name is empty, just duplicate the base lock */
    if (namelen == 0)
        return CopyLock(fl, lock);

    /* if the base lock is a file, the name must either be empty (handled
     * above) or start with '/' (handled here) */
    if (fl != NULL && !(fl->gl->attr & ATTR_DIRECTORY)) {
        if (name[0] == '/') {
            if (namelen == 1)
                return OpLockParent(fl, lock);
            else {
                name++;
                namelen--;
            }
        } else
            return ERROR_OBJECT_WRONG_TYPE;
    }

    err = InitPathHandle(fl, dh);
    if (err != 0)
        return err;

    D(bug("[NTFS] %s: looking in directory MFT #%u\n", __func__, (IPTR)dh->ioh.mft.mftrec_no));

    memset(&de, 0, sizeof(struct DirEntry));

    err = GetDirEntryByPath(dh, name, namelen, &de, follow_final_link);
    if (!err) {
        if ((de.entrytype & ATTR_DIRECTORY) && !de.entry)
            err = LockRoot(access, lock);
        else
            err = LockFile(&de, access, lock);
    }
    ReleaseDirEntry(dh, &de);
    ReleaseDirHandle(dh);

    return err;
}

LONG LockFile(struct DirEntry *de, LONG access, struct ExtFileLock **lock)
{
    struct GlobalLock *node, *gl;
    struct ExtFileLock *fl;
    UQUAD record = de->entry ? de->entry->mftrec_no * glob->data->mft_size : 0;
    LONG err;

    D(bug("[NTFS]: %s(entry @ 0x%p) (%s)\n", __func__, de, access == SHARED_LOCK ? "shared" : "exclusive"));

    /* Keep each directory entry's path, but share exclusive access across its hard links. */
    gl = NULL;
    ForeachNode(&glob->data->info->locks, node) {
        BOOL same_entry = node->dir_cluster == de->cluster && node->dir_entry == de->no;

        if ((same_entry || (record && node->first_cluster == record)) &&
            (access == EXCLUSIVE_LOCK || node->access == EXCLUSIVE_LOCK))
            return ERROR_OBJECT_IN_USE;
        if (same_entry) {
            gl = node;
            break;
        }
    }

    /* allocate space for the lock. we do this first so that we don't go to
     * all the effort of setting up the global lock only to have to discard it
     * if the filelock allocation fails */
    if ((fl = _AllocVecPooled(glob->data->info->mem_pool,
                              sizeof(struct ExtFileLock))) == NULL)
        return ERROR_NO_FREE_STORE;

    if ((fl->dir = _AllocVecPooled(glob->data->info->mem_pool,
                                   sizeof(struct DirHandle))) == NULL) {
        _FreeVecPooled(glob->data->info->mem_pool, fl);
        return ERROR_NO_FREE_STORE;
    }

    memset(fl->dir, 0, sizeof(struct DirHandle));

    if ((fl->entry = _AllocVecPooled(glob->data->info->mem_pool,
                                     sizeof(struct DirEntry))) == NULL) {
        _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
        _FreeVecPooled(glob->data->info->mem_pool, fl);
        return ERROR_NO_FREE_STORE;
    }

    memset(fl->entry, 0, sizeof(struct DirEntry));

    fl->data = glob->data;

    fl->dir->ioh.mft.mftrec_no = de->cluster / glob->data->mft_size;
    if ((err = InitDirHandle(glob->data, fl->dir, FALSE)) != 0) {
        _FreeVecPooled(glob->data->info->mem_pool, fl->entry);
        _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
        _FreeVecPooled(glob->data->info->mem_pool, fl);
        return err;
    }

    fl->entry->data = de->data;		/* filesystem data */
    if (de->entryname) {
        fl->entry->entryname = AllocVec(strlen(de->entryname) + 1, MEMF_ANY|MEMF_CLEAR);
        if (!fl->entry->entryname) {
            FreeLockEntry(fl);
            ReleaseDirHandle(fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl);
            return ERROR_NO_FREE_STORE;
        }
        CopyMem(de->entryname, fl->entry->entryname, strlen(de->entryname));
    }
    fl->entry->entrytype = de->entrytype;

    fl->entry->no = de->no;

    if ((fl->entry->entry = de->entry) == NULL) {
        err = GetDirEntry(fl->dir, de->no, fl->entry);
        if (err != 0) {
            FreeVec(fl->entry->entryname);
            ReleaseDirHandle(fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl->entry);
            _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl);
            return err;
        }
    }
    de->entry = NULL;

    fl->entry->cluster = de->cluster;

    /* if we don't have a global lock we need to build one */
    if (gl == NULL) {
        if ((gl = _AllocVecPooled(glob->data->info->mem_pool,
                                  sizeof(struct GlobalLock))) == NULL) {
            FreeLockEntry(fl);
            ReleaseDirHandle(fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
            _FreeVecPooled(glob->data->info->mem_pool, fl);
            return ERROR_NO_FREE_STORE;
        }

        gl->dir_cluster = fl->entry->cluster;
        gl->dir_entry = fl->entry->no;
        gl->access = access;

        gl->first_cluster = fl->entry->entry->mftrec_no * glob->data->mft_size;

        gl->attr = fl->entry->entrytype;
        gl->protection = NTFSProtection(fl->entry->entry, gl->attr);
        if (fl->entry->entry)
            gl->size = fl->entry->entry->size;

        gl->name[0] = '\0';
        if (fl->entry->entryname) {
            ULONG length = NTFSNamePrefix(fl->data, fl->entry->entryname, strlen(fl->entry->entryname),
                                          sizeof(gl->name) - 1);

            memcpy(gl->name, fl->entry->entryname, length);
            gl->name[length] = '\0';
        }

        NEWLIST(&gl->locks);

        ADDTAIL(&glob->data->info->locks, gl);

        D(bug("[NTFS] %s: created new global lock for '%s'\n", __func__, gl->name));

        /* TODO : look through the notify list. if there's any in there that aren't
         * currently attached to a global lock, expand them and if they are
         * for this file, fill them in */
    }

    /* now setup the file lock */
    fl->fl_Link = BNULL;
    fl->fl_Access = access;
    fl->fl_Task = glob->ourport;
    fl->fl_Volume = MKBADDR(glob->data->doslist);

    fl->magic = ID_NTFS_DISK;

    fl->pos = 0;

    fl->can_overwrite = FALSE;
    fl->recheck_overwrite = FALSE;
    fl->do_notify = FALSE;

    fl->gl = gl;
    ADDTAIL(&gl->locks, &fl->node);

    D(bug("[NTFS] %s: created file lock @ 0x%08x\n", __func__, fl));

    DumpLocks(glob->data);

    *lock = fl;
    return 0;
}

LONG LockRoot(LONG access, struct ExtFileLock **lock)
{
    struct ExtFileLock *fl;
    LONG err;

    D(bug("[NTFS]: %s()\n", __func__));

    if (access == EXCLUSIVE_LOCK) {
        D(bug("[NTFS] %s: EXCLUSIVE_LOCK\n", __func__));
        return ERROR_OBJECT_IN_USE;
    }

    if ((fl = _AllocVecPooled(glob->data->info->mem_pool,
                              sizeof(struct ExtFileLock))) == NULL)
        return ERROR_NO_FREE_STORE;

    if ((fl->dir = _AllocVecPooled(glob->data->info->mem_pool,
                                   sizeof(struct DirHandle))) == NULL)
        return ERROR_NO_FREE_STORE;

    memset(fl->dir, 0, sizeof(struct DirHandle));

    if ((fl->entry = _AllocVecPooled(glob->data->info->mem_pool,
                                     sizeof(struct DirEntry))) == NULL)
        return ERROR_NO_FREE_STORE;

    memset(fl->entry, 0, sizeof(struct DirEntry));

    fl->fl_Link = BNULL;
    fl->fl_Key = 0;
    fl->fl_Access = SHARED_LOCK;
    fl->fl_Task = glob->ourport;
    fl->fl_Volume = MKBADDR(glob->data->doslist);

    fl->magic = ID_NTFS_DISK;

    fl->dir->ioh.mft.data = glob->data;

    fl->dir->ioh.mft.mftrec_no = FILE_ROOT;
    if ((err = InitDirHandle(glob->data, fl->dir, FALSE)) != 0) {
        _FreeVecPooled(glob->data->info->mem_pool, fl->entry);
        _FreeVecPooled(glob->data->info->mem_pool, fl->dir);
        _FreeVecPooled(glob->data->info->mem_pool, fl);
        return err;
    }

    fl->pos = 0;

    fl->can_overwrite = FALSE;
    fl->recheck_overwrite = FALSE;
    fl->do_notify = FALSE;

    if (IsListEmpty(&glob->data->info->root_lock.locks))
        ADDTAIL(&glob->data->info->locks, &glob->data->info->root_lock);
    fl->gl = &glob->data->info->root_lock;
    fl->data = glob->data;
    ADDTAIL(&glob->data->info->root_lock.locks, &fl->node);

    D(bug("[NTFS] %s: created root lock 0x%08x\n", __func__, fl));

    DumpLocks(glob->data);

    *lock = fl;
    return 0;
}

void FreeLockEntry(struct ExtFileLock *fl)
{
    struct DirEntry *entry = fl->entry;
    struct FSData *volume = fl->data;

    if (entry == NULL)
        return;

    FreeVec(entry->entryname);
    if (entry->entry != NULL) {
        struct NTFSMFTEntry *mft = entry->entry;

        if (mft->cblock != NULL)
            Cache_FreeBlock(volume->cache, mft->cblock);
        FreeMFTAttrib(&mft->attr);
        if (mft->buf != NULL)
            FreeMem(mft->buf, volume->mft_size << SECTORSIZE_SHIFT);
        FreeMem(mft, sizeof(*mft));
    }
    if (entry->key != NULL) {
        if (entry->key->indx != NULL && entry->key->indx != fl->dir->ioh.mft.buf)
            FreeMem(entry->key->indx, volume->idx_size << SECTORSIZE_SHIFT);
        FreeMem(entry->key, sizeof(*entry->key));
    }
    _FreeVecPooled(volume->info->mem_pool, entry);
    fl->entry = NULL;
}

LONG ChangeLockMode(struct ExtFileLock *lock, LONG mode)
{
    if (mode != SHARED_LOCK && mode != EXCLUSIVE_LOCK)
        return ERROR_BAD_NUMBER;
    if (mode == lock->fl_Access)
        return 0;
    if (mode == EXCLUSIVE_LOCK) {
        struct GlobalLock *file;
        struct MinNode *node;

        if (lock->gl == &lock->data->info->root_lock)
            return ERROR_OBJECT_IN_USE;
        ForeachNode(&lock->data->info->locks, file) {
            if (file->first_cluster != lock->gl->first_cluster)
                continue;
            ForeachNode(&file->locks, node)
                if (node != &lock->node)
                    return ERROR_OBJECT_IN_USE;
        }
    }
    lock->fl_Access = mode;
    lock->gl->access = mode;
    return 0;
}

LONG CopyLock(struct ExtFileLock *fl, struct ExtFileLock **lock)
{
    struct DirEntry de;
    LONG ret;

    D(bug("[NTFS]: %s()\n", __func__));

    if (fl == NULL ||  (fl->gl == &glob->data->info->root_lock))
        return LockRoot(SHARED_LOCK, lock);

    if (fl->fl_Access == EXCLUSIVE_LOCK) {
        D(bug("[NTFS] %s: EXCLUSIVE_LOCK\n", __func__));
        return ERROR_OBJECT_IN_USE;
    }

    D(bug("[NTFS] %s: copying lock (dir %ld; entry %ld)\n", __func__, (IPTR)(fl->gl->dir_cluster / glob->data->mft_size), fl->gl->dir_entry));

    memset(&de, 0, sizeof(struct DirEntry));

    if (fl->entry) {
        de.cluster = fl->dir->ioh.first_cluster;
        de.no = fl->entry->no;
    } else {
        struct DirHandle dh;
        dh.ioh.mft.mftrec_no = fl->gl->dir_cluster / glob->data->mft_size;
        dh.ioh.mft.buf = NULL;
        if ((ret = InitDirHandle(glob->data, &dh, FALSE)) != 0)
            return ret;
        ret = GetDirEntry(&dh, fl->gl->dir_entry, &de);
        ReleaseDirHandle(&dh);
        if (ret != 0)
            return ret;
    }
    if ((ret = LockFile(&de, SHARED_LOCK, lock)) == 0) {
        fl = *lock;
        if (fl->gl->attr & ATTR_DIRECTORY) {
            FreeLockEntry(fl);
            fl->dir->ioh.mft.mftrec_no = fl->gl->first_cluster / glob->data->mft_size;
            ReleaseDirHandle(fl->dir);
            ret = InitDirHandle(glob->data, fl->dir, FALSE);
            if (ret != 0) {
                FreeLock(fl);
                *lock = NULL;
                return ret;
            }
        }
    }
    return ret;
}

void FreeLock(struct ExtFileLock *fl)
{
    struct NotifyNode *nn;
    struct FSData *volume;

    D(bug("[NTFS]: %s()\n", __func__));

    if (fl == NULL)
        return;

    D(bug("[NTFS] %s: lock @ 0x%08x\n", __func__, fl));

    volume = fl->data;
    if (fl->do_notify) {
        if (volume->journal_units == NTFS_JOURNAL_UNITS && fl->entry && fl->entry->entry)
            SendNotifyForDate(fl);
        else
            SendNotifyByLock(fl->dir->ioh.data, fl->gl);
    }

    REMOVE(&fl->node);

    if (IsListEmpty(&fl->gl->locks)) {
        REMOVE(fl->gl);

        ForeachNode(&fl->data->info->notifies, nn)
        if(nn->gl == fl->gl)
            nn->gl = NULL;

        if (fl->gl != &fl->data->info->root_lock)
            _FreeVecPooled(volume->info->mem_pool, fl->gl);

        D(bug("[NTFS] %s: freed associated global lock\n", __func__));
    }

    DumpLocks(fl->data);

    FreeLockEntry(fl);

    if (fl->dir) {
        ReleaseDirHandle(fl->dir);
        _FreeVecPooled(volume->info->mem_pool, fl->dir);
        fl->dir = NULL;
    }

    _FreeVecPooled(volume->info->mem_pool, fl);

    if (volume != glob->data)
        AttemptDestroyVolume(volume);
}
