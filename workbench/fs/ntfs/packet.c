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

#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dosextens.h>
#include <dos/dos64.h>
#include <dos/filehandler.h>
#include <dos/notify.h>
#include <devices/inputevent.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "ntfs_fs.h"
#include "ntfs_constants.h"
#include "ntfs_protos.h"
#include "support.h"

#include "debug.h"

static LONG FileControl64(BPTR handle, LONG action, QUAD offset, LONG mode, QUAD *result)
{
    struct ExtFileLock *lock = BADDR(handle);
    UQUAD value;
    LONG err;

    if (!lock)
        return ERROR_REQUIRED_ARG_MISSING;
    if ((err = TestLock(lock)))
        return err;
    switch (action) {
    case ACTION_GET_FILE_POSITION64:
        value = lock->pos;
        break;
    case ACTION_GET_FILE_SIZE64:
        value = lock->gl->size;
        break;
    case ACTION_CHANGE_FILE_POSITION64:
        err = OpSeek(lock, offset, mode, &value);
        break;
    case ACTION_CHANGE_FILE_SIZE64:
        err = OpSetFileSize(lock, offset, mode, &value);
        break;
    default:
        return ERROR_ACTION_NOT_KNOWN;
    }

    if (!err) {
        if (action == ACTION_CHANGE_FILE_POSITION64 || action == ACTION_CHANGE_FILE_SIZE64)
            *result = DOSTRUE;
        else if (value <= INT64_MAX)
            *result = value;
        else
            return ERROR_OBJECT_TOO_LARGE;
    }
    return err;
}

void ProcessPackets(void)
{
    struct Message *msg;
    struct DosPacket *pkt;

    D(bug("[NTFS]: %s()\n", __func__));

    if (glob == NULL || glob->ourport == NULL) {
        D(bug("[NTFS] %s: invalid globals\n", __func__));
        return;
    }

    while ((msg = GetMsg(glob->ourport)) != NULL) {
        IPTR res = DOSFALSE;
        LONG err = 0;

        pkt = (struct DosPacket *) msg->mn_Node.ln_Name;

        switch(pkt->dp_Type) {
        case ACTION_LOCATE_OBJECT: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1), *lock = NULL;
            UBYTE *path = BADDR(pkt->dp_Arg2);
            LONG access = pkt->dp_Arg3;

            if (path == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            D(bug("[NTFS] %s: ** LOCATE_OBJECT: lock 0x%08x (dir %ld/%d) name '", __func__, pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
              RawPutChars(AROS_BSTR_ADDR(path), AROS_BSTR_strlen(path)); bug("' type %s\n",
                      pkt->dp_Arg3 == EXCLUSIVE_LOCK ? "EXCLUSIVE" : "SHARED"));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpLockFile(fl, AROS_BSTR_ADDR(path), AROS_BSTR_strlen(path), access, &lock)) == 0)
                res = (IPTR)MKBADDR(lock);

            break;
        }

        case ACTION_FREE_LOCK: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);

            D(bug("[NTFS] %s: ** FREE_LOCK: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            OpUnlockFile(fl);

            res = DOSTRUE;
            break;
        }

        case ACTION_COPY_DIR:
        case ACTION_COPY_DIR_FH: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1), *lock = NULL;

            D(bug("[NTFS] %s: ** COPY_DIR: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpCopyLock(fl, &lock)) == 0)
                res = (IPTR)MKBADDR(lock);

            break;
        }

        case ACTION_PARENT:
        case ACTION_PARENT_FH: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1), *lock = NULL;

            D(bug("[NTFS] %s: ** PARENT: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpLockParent(fl, &lock)) == 0)
                res = (IPTR)MKBADDR(lock);

            break;
        }

        case ACTION_SAME_LOCK: {
            struct ExtFileLock *fl1 = BADDR(pkt->dp_Arg1);
            struct ExtFileLock *fl2 = BADDR(pkt->dp_Arg2);

            D(bug("[NTFS] %s: ** SAME_LOCK: lock #1 0x%08x (dir %ld/%d) lock #2 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  fl1 != NULL ? fl1->dir->ioh.mft.mftrec_no : 0, fl1 != NULL ? fl1->dir->cur_no : -1,
                  pkt->dp_Arg2,
                  fl2 != NULL ? fl2->dir->ioh.mft.mftrec_no : 0, fl2 != NULL ? fl2->dir->cur_no : -1));

            err = 0;

            if (fl1 == fl2 || (fl1 && fl2 && fl1->data == fl2->data &&
                fl1->gl->first_cluster == fl2->gl->first_cluster))
                res = DOSTRUE;

            break;
        }

        case ACTION_CHANGE_MODE: {
            struct ExtFileLock *lock;

            if (!pkt->dp_Arg2) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if (pkt->dp_Arg1 == CHANGE_LOCK) {
                lock = BADDR(pkt->dp_Arg2);
            } else if (pkt->dp_Arg1 == CHANGE_FH) {
                const struct FileHandle *fh = BADDR(pkt->dp_Arg2);

                lock = BADDR(fh->fh_Arg1);
            } else {
                err = ERROR_BAD_NUMBER;
                break;
            }
            if (!lock) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if (!(err = TestLock(lock)) && !(err = ChangeLockMode(lock, pkt->dp_Arg3)))
                res = DOSTRUE;
            break;
        }

        case ACTION_EXAMINE_OBJECT:
        case ACTION_EXAMINE_FH: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            struct FileInfoBlock *fib = BADDR(pkt->dp_Arg2);

            D(bug("[NTFS] %s: ** EXAMINE_OBJECT: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            if ((err = TestLock(fl)))
                break;

            if ((err = FillFIB(fl, fib)) == 0) {
                if (fl && (fl->gl->attr & ATTR_DIRECTORY)) {
                    FreeLockEntry(fl);
                    fl->dir->ioh.mft.mftrec_no = fl->gl->first_cluster / glob->data->mft_size;
                    ReleaseDirHandle(fl->dir);
                    InitDirHandle(glob->data, fl->dir, FALSE);
                }
                res = DOSTRUE;
            }

            break;
        }

        case ACTION_EXAMINE_NEXT: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            struct FileInfoBlock *fib = BADDR(pkt->dp_Arg2);
            struct DirEntry de;

            D(bug("[NTFS] %s: ** EXAMINE_NEXT: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            if ((err = TestLock(fl)))
                break;

            memset(&de, 0, sizeof(struct DirEntry));
            if ((err = GetNextDirEntry(fl->dir, &de, TRUE)) != 0) {
                ReleaseDirEntry(fl->dir, &de);
                if (err == ERROR_OBJECT_NOT_FOUND)
                    err = ERROR_NO_MORE_ENTRIES;
                D(bug("[NTFS] %s: ** EXAMINE_NEXT: no more entries..\n", __func__));
                break;
            }

            err = FillDirEntryFIB(&de, fib);
            ReleaseDirEntry(fl->dir, &de);
            if (!err)
                res = DOSTRUE;

            break;
        }

        case ACTION_FH_FROM_LOCK: {
            struct FileHandle *fh = BADDR(pkt->dp_Arg1);
            struct ExtFileLock *lock = BADDR(pkt->dp_Arg2);

            if (!fh || !lock) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if ((err = TestLock(lock)))
                break;
            if (lock->gl->attr & ATTR_DIRECTORY) {
                err = ERROR_OBJECT_WRONG_TYPE;
                break;
            }

            lock->can_overwrite = (lock->data->timestamps && lock->data->journal_units == NTFS_JOURNAL_UNITS) ||
                (lock->data->overwrite && lock->fl_Access == EXCLUSIVE_LOCK);
            fh->fh_Arg1 = pkt->dp_Arg2;
            fh->fh_Port = DOSFALSE;
            res = DOSTRUE;
            break;
        }

        case ACTION_FINDINPUT:
        case ACTION_FINDOUTPUT:
        case ACTION_FINDUPDATE: {
            struct FileHandle *fh = BADDR(pkt->dp_Arg1);
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg2);
            UBYTE *path = BADDR(pkt->dp_Arg3);
            struct ExtFileLock *lock;

            if (fh == NULL || path == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(bug("[NTFS] %s: ** %s: lock 0x%08x (dir %ld/%d) path '", __func__,
                  pkt->dp_Type == ACTION_FINDINPUT  ? "FINDINPUT"  :
                  pkt->dp_Type == ACTION_FINDOUTPUT ? "FINDOUTPUT" :
                  "FINDUPDATE",
                  pkt->dp_Arg2,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
              RawPutChars(AROS_BSTR_ADDR(path), AROS_BSTR_strlen(path)); bug("'\n"));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpOpenFile(fl, AROS_BSTR_ADDR(path), AROS_BSTR_strlen(path), pkt->dp_Type, &lock)) != 0)
                break;

            fh->fh_Arg1 = (IPTR)MKBADDR(lock);
            fh->fh_Port = DOSFALSE;

            res = DOSTRUE;

            break;
        }

        case ACTION_READ: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            APTR buffer = (APTR)pkt->dp_Arg2;
            ULONG want = pkt->dp_Arg3;
            UQUAD read;

            if (buffer == NULL) {
                res = -1;
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(
                bug("[NTFS] %s: ** READ: lock 0x%08x (dir %ld/%ld)\n", __func__,
                    pkt->dp_Arg1,
                    (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
                bug("[NTFS] %s: ** READ: want %u @ pos %u\n", __func__, want, fl->pos);
            );

            if ((err = TestLock(fl))) {
                res = -1;
                break;
            }

            if ((err = OpRead(fl, buffer, (UQUAD)want, &read)) != 0)
                res = -1;
            else {
                if (read > 0x7FFFFFFF)
                    res = 0x7FFFFFFF;
                else
                    res = (ULONG)read;
            }

            break;
        }

        case ACTION_WRITE: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            UBYTE *buffer = (UBYTE *)pkt->dp_Arg2;
            SIPTR want = pkt->dp_Arg3;
            ULONG written;

            res = -1;
            if (!fl || (!buffer && want != 0)) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if (want < 0 || want > 0x7fffffffL) {
                err = ERROR_BAD_NUMBER;
                break;
            }
            if ((err = TestLock(fl)) != 0)
                break;
            err = OpWrite(fl, buffer, (ULONG)want, &written);
            if (err == 0 || written != 0)
                res = written;
            break;
        }

        case ACTION_SEEK:
        case ACTION_SET_FILE_SIZE: {
            struct ExtFileLock *lock = BADDR(pkt->dp_Arg1);
            UQUAD value;

            res = -1;
            if (!lock) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if ((err = TestLock(lock)))
                break;
            if (pkt->dp_Type == ACTION_SEEK)
                err = OpSeek(lock, (LONG)pkt->dp_Arg2, (LONG)pkt->dp_Arg3, &value);
            else
                err = OpSetFileSize(lock, (LONG)pkt->dp_Arg2, (LONG)pkt->dp_Arg3, &value);
            if (!err)
                res = value;
            break;
        }

        case ACTION_SEEK64:
        case ACTION_SET_FILE_SIZE64: {
            struct ExtFileLock *lock = BADDR(pkt->dp_Arg1);
            const QUAD *input = (const QUAD *)pkt->dp_Arg2;
            QUAD *output = (QUAD *)pkt->dp_Arg4;
            UQUAD value;

            if (!lock || !input || !output) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if ((err = TestLock(lock)))
                break;
            if (pkt->dp_Type == ACTION_SEEK64)
                err = OpSeek(lock, *input, (LONG)pkt->dp_Arg3, &value);
            else
                err = OpSetFileSize(lock, *input, (LONG)pkt->dp_Arg3, &value);
            if (!err) {
                *output = value;
                res = DOSTRUE;
            }
            break;
        }

        case ACTION_CHANGE_FILE_POSITION64:
        case ACTION_GET_FILE_POSITION64:
        case ACTION_CHANGE_FILE_SIZE64:
        case ACTION_GET_FILE_SIZE64: {
            QUAD value = pkt->dp_Type == ACTION_GET_FILE_POSITION64 ||
                pkt->dp_Type == ACTION_GET_FILE_SIZE64 ? -1 : DOSFALSE;

#if (__WORDSIZE == 64)
            err = FileControl64((BPTR)pkt->dp_Arg1, pkt->dp_Type, pkt->dp_Arg2, pkt->dp_Arg3, &value);
            res = value;
#else
            struct DosPacket64 *wide = (struct DosPacket64 *)pkt;

            if (pkt->dp_Res1 != DP64_INIT || msg->mn_Length < sizeof(*wide)) {
                res = value;
                err = ERROR_ACTION_NOT_KNOWN;
                break;
            }
            err = FileControl64((BPTR)(IPTR)wide->dp_Arg1, pkt->dp_Type, wide->dp_Arg2, wide->dp_Arg3, &value);
            /* Preserve dp_Res0, which overlays the legacy dp_Res1. */
            wide->dp_Res1 = value;
            wide->dp_Res2 = err;
            ReplyPacket(pkt);
            RestartTimer();
            continue;
#endif
            break;
        }

        case ACTION_END: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);

            D(bug("[NTFS] %s: ** END: lock 0x%08x (dir %ld/%ld)\n", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1));

            err = TestLock(fl);
            if (err) {
                /* A stopped journal must still let callers release files. */
                if (err != ERROR_OBJECT_IN_USE || !fl || !glob->data || !glob->data->journal_failed)
                    break;
                err = 0;
            }

            FreeLock(fl);

            res = DOSTRUE;
            break;
        }

        case ACTION_IS_FILESYSTEM:
            D(bug("[NTFS] %s: ** IS_FILESYSTEM\n", __func__));

            res = DOSTRUE;
            break;

        case ACTION_CURRENT_VOLUME: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);

            D(bug("[NTFS] %s: ** CURRENT_VOLUME: lock 0x%08x\n", __func__,
                  pkt->dp_Arg1));

            res = (IPTR)((fl) ? fl->fl_Volume : ((glob->data != NULL) ? MKBADDR(glob->data->doslist) : BNULL));
            break;
        }

        case ACTION_INFO:
        case ACTION_DISK_INFO: {
            struct InfoData *id;

            if (pkt->dp_Arg1 == 0 && pkt->dp_Type == ACTION_INFO) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            if (pkt->dp_Type == ACTION_INFO) {
                struct FileLock *fl = BADDR(pkt->dp_Arg1);

                D(bug("[NTFS] %s: ** INFO: lock 0x%08x\n", __func__,
                      pkt->dp_Arg1));

                if (fl && (glob->data == NULL || fl->fl_Volume != MKBADDR(glob->data->doslist))) {
                    err = ERROR_DEVICE_NOT_MOUNTED;
                    break;
                }

                id = BADDR(pkt->dp_Arg2);
            } else {
                D(bug("[NTFS] %s: ** DISK_INFO\n", __func__));

                id = BADDR(pkt->dp_Arg1);
            }

            FillDiskInfo(id);

            res = DOSTRUE;
            break;
        }

        case ACTION_FORMAT:
            if (!pkt->dp_Arg1)
                err = ERROR_REQUIRED_ARG_MISSING;
            else if (pkt->dp_Arg2 != ID_NTFS_DISK && pkt->dp_Arg2 != ID_AROS_NTFS_DISK)
                err = ERROR_BAD_NUMBER;
            else if (!(err = FormatPartitionNTFS(AROS_BSTR_ADDR(pkt->dp_Arg1),
                                                 AROS_BSTR_strlen(pkt->dp_Arg1))))
                res = DOSTRUE;
            break;

        case ACTION_FLUSH:
            err = glob->data && glob->data->journal_failed ? ERROR_UNKNOWN : FlushVolume(FALSE);
            if (err == 0)
                res = DOSTRUE;
            break;

        case ACTION_INHIBIT: {
            LONG inhibit = pkt->dp_Arg1;

            D(bug("[NTFS] %s: ** INHIBIT: %sinhibit\n", __func__,
                  inhibit == DOSTRUE ? "" : "un"));

            if (inhibit == DOSTRUE) {
                struct FSData *volume = glob->data;

                if (volume && volume->journal_failed &&
                    !(IsListEmpty(&volume->info->locks) && IsListEmpty(&volume->info->notifies))) {
                    err = ERROR_OBJECT_IN_USE;
                    break;
                }
                if (glob->disk_inhibited == 0 && volume && !volume->journal_failed &&
                    (err = FlushVolume(TRUE)) != 0)
                    break;
                glob->disk_inhibited++;
                if (glob->disk_inhibited == 1)
                    DoDiskRemove();
            } else if (glob->disk_inhibited) {
                glob->disk_inhibited--;
                if (glob->disk_inhibited == 0)
                    ProcessDiskChange();
            }

            res = DOSTRUE;
            break;
        }

        case ACTION_DIE: {
            struct FSData *fs_data;
            struct NotifyNode *nn;

            D(bug("[NTFS] %s: ** DIE\n", __func__));

            if ((glob->data != NULL
                    && !(IsListEmpty(&glob->data->info->locks)
                         && IsListEmpty(&glob->data->info->notifies)))) {

                D(bug("[NTFS] %s:\tThere are remaining locks or notification "
                      "requests. Shutting down is not possible\n", __func__));

                err = ERROR_OBJECT_IN_USE;
                break;
            }

            if (glob->data && !glob->data->journal_failed && (err = FlushVolume(TRUE)) != 0)
                break;

            /* clear our message port from notification requests so DOS won't send
             * notification-end packets to us after we're gone */
            ForeachNode(&glob->sblist, fs_data) {
                ForeachNode(&fs_data->info->notifies, nn) {
                    nn->nr->nr_Handler = NULL;
                }
            }

            D(bug("[NTFS] %s:\tNothing pending. Shutting down the handler\n", __func__));

            DoDiskRemove(); /* risky, because of async. volume remove, but works */

            glob->quit = TRUE;
            glob->death_packet = pkt;
            glob->devnode->dol_Task = NULL;

            res = DOSTRUE;
            break;
        }

#if 0
        /* XXX AROS needs these ACTION_ headers defined in dos/dosextens.h */

        case ACTION_GET_DISK_FSSM: {
            D(bug("[NTFS] %s: ** ACTION_GET_DISK_FSSM\n", __func__));

            res = (ULONG) glob->fssm;
            break;
        }

        case ACTION_FREE_DISK_FSSM: {
            D(bug("[NTFS] %s: ** ACTION_FREE_DISK_FSSM\n", __func__));

            res = DOSTRUE;
            break;

        }
#endif

        case ACTION_DISK_CHANGE: { /* internal */
            struct DosList *vol = (struct DosList *)pkt->dp_Arg2;
            struct VolumeInfo *vol_info = BADDR(vol->dol_misc.dol_volume.dol_LockList);
            ULONG type = pkt->dp_Arg3;

            D(bug("[NTFS] %s: ** DISK_CHANGE [INTERNAL]\n", __func__));

            if (pkt->dp_Arg1 == ID_NTFS_DISK) { /* security check */

                if (AttemptLockDosList(LDF_VOLUMES|LDF_WRITE)) {

                    if (type == ACTION_VOLUME_ADD) {
                        AddDosEntry(vol);
                        UnLockDosList(LDF_VOLUMES|LDF_WRITE);

                        SendEvent(IECLASS_DISKINSERTED);

                        D(bug("[NTFS] %s: \tVolume added successfully\n", __func__));
                    } else if (type == ACTION_VOLUME_REMOVE) {
                        RemDosEntry(vol);
                        DeletePool(vol_info->mem_pool);
                        UnLockDosList(LDF_VOLUMES|LDF_WRITE);

                        SendEvent(IECLASS_DISKREMOVED);

                        D(bug("[NTFS] %s: \tVolume removed successfully.\n", __func__));
                    }

                    FreeDosObject(DOS_STDPKT, pkt); /* cleanup */

                    pkt = NULL;
                    D(bug("[NTFS] %s: Packet destroyed\n", __func__));
                }

                else {
                    D(bug("[NTFS] %s:\tDosList is locked\n", __func__));
                    Delay(5);
                    PutMsg(glob->ourport, pkt->dp_Link);
                    pkt = NULL;
                    D(bug("[NTFS] %s: Message moved to the end of the queue\n", __func__));
                }
            } else
                err = ERROR_OBJECT_WRONG_TYPE;

            break;
        }

        case ACTION_RENAME_DISK: {
            UBYTE *name = BADDR(pkt->dp_Arg1);

            if (name == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(bug("[NTFS] %s: ** RENAME_DISK: name '", __func__); RawPutChars(AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name)); bug("'\n"));

#if defined(NTFS_NO_METADATA_WRITES)
            err = ERROR_DISK_WRITE_PROTECTED;
            (void)name; // unused
#else
            if (glob->data->doslist == NULL) {
                err = glob->disk_inserted ? ERROR_NOT_A_DOS_DISK : ERROR_NO_DISK;
                break;
            }

            while (! AttemptLockDosList(LDF_VOLUMES | LDF_WRITE))
                ProcessPackets();

//                err = SetVolumeName(glob->data, name);
            UnLockDosList(LDF_VOLUMES | LDF_WRITE);
            if (err != 0)
                break;

            CopyMem(glob->data->volume.name + 1, AROS_BSTR_ADDR(glob->data->doslist->dol_Name),
                    glob->data->volume.name[0]);
            AROS_BSTR_setstrlen(glob->data->doslist->dol_Name, glob->data->volume.name[0]);

            SendEvent(IECLASS_DISKINSERTED);

            res = DOSTRUE;
#endif
            break;
        }

        case ACTION_DELETE_OBJECT: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            UBYTE *name = BADDR(pkt->dp_Arg2);

            if (name == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(bug("[NTFS] %s: ** DELETE_OBJECT: lock 0x%08x (dir %ld/%d) path '", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
              RawPutChars(AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name)); bug("'\n"));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpDeleteFile(fl, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name))) == 0)
                res = DOSTRUE;
            break;
        }

        case ACTION_RENAME_OBJECT: {
            struct ExtFileLock *sfl = BADDR(pkt->dp_Arg1), *dfl = BADDR(pkt->dp_Arg3);
            UBYTE *sname = BADDR(pkt->dp_Arg2), *dname = BADDR(pkt->dp_Arg4);

            if (sname == NULL || dname == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(bug("[NTFS] %s: ** RENAME_OBJECT: srclock 0x%08x (dir %ld/%d) name '", __func__,
                  pkt->dp_Arg1,
                  sfl != NULL ? sfl->dir->ioh.mft.mftrec_no : 0, sfl != NULL ? sfl->dir->cur_no : -1);
              RawPutChars(AROS_BSTR_ADDR(sname), AROS_BSTR_strlen(sname)); bug("' destlock 0x%08x (dir %ld/%d) name '",
                      pkt->dp_Arg3,
                      dfl != NULL ? dfl->dir->ioh.mft.mftrec_no : 0, dfl != NULL ? dfl->dir->cur_no : -1);
              RawPutChars(AROS_BSTR_ADDR(dname), AROS_BSTR_strlen(dname)); bug("'\n"));

            if ((err = TestLock(sfl)) != 0 || (err = TestLock(dfl)) != 0)
                break;

            if ((err = OpRenameFile(sfl, AROS_BSTR_ADDR(sname), AROS_BSTR_strlen(sname),
                                    dfl, AROS_BSTR_ADDR(dname), AROS_BSTR_strlen(dname))) == 0)
                res = DOSTRUE;
            break;
        }

        case ACTION_READ_LINK: {
            struct ExtFileLock *base = BADDR(pkt->dp_Arg1);
            CONST_STRPTR name = (CONST_STRPTR)pkt->dp_Arg2;
            STRPTR buffer = (STRPTR)pkt->dp_Arg3;
            LONG length = -1;

            if (!name || !buffer)
                err = ERROR_REQUIRED_ARG_MISSING;
            else if (!(err = TestLock(base)))
                err = ReadLinkByName(base, name, buffer, pkt->dp_Arg4, &length);
            res = err == ERROR_BUFFER_OVERFLOW ? -2 : length;
            break;
        }

        case ACTION_MAKE_LINK: {
            struct ExtFileLock *relative = BADDR(pkt->dp_Arg1);
            UBYTE *name = BADDR(pkt->dp_Arg2);
            struct ExtFileLock *target;

            if (pkt->dp_Arg4 != LINK_HARD) {
                err = ERROR_ACTION_NOT_KNOWN;
                break;
            }
            target = BADDR(pkt->dp_Arg3);
            if (!name || !target) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if (target->fl_Task != glob->ourport) {
                err = ERROR_RENAME_ACROSS_DEVICES;
                break;
            }
            if ((err = TestLock(relative)) || (err = TestLock(target)))
                break;
            err = OpMakeHardLink(relative, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name), target);
            if (!err)
                res = DOSTRUE;
            break;
        }

        case ACTION_CREATE_DIR: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg1);
            UBYTE *name = BADDR(pkt->dp_Arg2);
            struct ExtFileLock *nl;
            if (name == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            D(bug("[NTFS] %s: ** CREATE_DIR: lock 0x%08x (dir %ld/%d) name '", __func__,
                  pkt->dp_Arg1,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
              RawPutChars(AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name)); bug("'\n"));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpCreateDir(fl, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name), &nl)) == 0)
                res = (IPTR)MKBADDR(nl);
            break;
        }

        case ACTION_SET_PROTECT: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg2);
            UBYTE *name = BADDR(pkt->dp_Arg3);
            ULONG prot = pkt->dp_Arg4;

            if (name == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            D(bug("[NTFS] %s: ** SET_PROTECT: lock 0x%08x (dir %ld/%d) name '", __func__, pkt->dp_Arg2,
                  (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
              RawPutChars(AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name)); bug("' prot 0x%08x\n", prot));

            if ((err = TestLock(fl)))
                break;

            if ((err = OpSetProtect(fl, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name), prot)) == 0)
                res = DOSTRUE;
            break;
        }

        case ACTION_SET_COMMENT:
        case ACTION_SET_OWNER: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg2);
            BSTR name = (BSTR)pkt->dp_Arg3;
            const UBYTE *comment = NULL;
            ULONG length = 0, owner = 0;

            if (!name) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }
            if (pkt->dp_Type == ACTION_SET_COMMENT) {
                BSTR value = (BSTR)pkt->dp_Arg4;

                if (!value) {
                    err = ERROR_REQUIRED_ARG_MISSING;
                    break;
                }
                comment = AROS_BSTR_ADDR(value);
                length = AROS_BSTR_strlen(value);
            } else {
                owner = pkt->dp_Arg4;
            }
            if ((err = TestLock(fl)))
                break;
            err = OpSetMetadata(fl, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name), comment, length, owner);
            if (!err)
                res = DOSTRUE;
            break;
        }

        case ACTION_SET_DATE: {
            struct ExtFileLock *fl = BADDR(pkt->dp_Arg2);
            UBYTE *name = BADDR(pkt->dp_Arg3);
            struct DateStamp *ds = (struct DateStamp *)pkt->dp_Arg4;

            if (name == NULL || ds == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

#if defined(DEBUG) && DEBUG != 0
            {
                struct DateTime dt;
                char datestr[LEN_DATSTRING];

                dt.dat_Stamp = *ds;
                dt.dat_Format = FORMAT_DOS;
                dt.dat_Flags = 0;
                dt.dat_StrDay = NULL;
                dt.dat_StrDate = datestr;
                dt.dat_StrTime = NULL;
                DateToStr(&dt);

                D(bug("[NTFS] %s: ** SET_DATE: lock 0x%08x (dir %ld/%d) name '", __func__,
                      pkt->dp_Arg2,
                      (fl != NULL && fl->dir != NULL) ? fl->dir->ioh.mft.mftrec_no : FILE_ROOT, (fl != NULL && fl->entry != NULL) ? fl->entry->no : -1);
                  RawPutChars(AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name)); bug("' ds '%s'\n", datestr));
            }
#endif

            if (!glob->data || (!glob->data->timestamps &&
                !(glob->data->native_logging && glob->data->overwrite))) {
                err = ERROR_DISK_WRITE_PROTECTED;
                break;
            }
            if ((err = TestLock(fl)))
                break;
            if (!(err = OpSetDate(fl, AROS_BSTR_ADDR(name), AROS_BSTR_strlen(name), ds)))
                res = DOSTRUE;
            break;
        }

        case ACTION_ADD_NOTIFY: {
            struct NotifyRequest *nr = (struct NotifyRequest *)pkt->dp_Arg1;

            if (nr == NULL) {
                err = ERROR_REQUIRED_ARG_MISSING;
                break;
            }

            if ((err = TestLock(NULL)))
                break;

            D(bug("[NTFS] %s: ** ADD_NOTIFY: nr 0x%08x name '%s'\n", __func__, nr, nr->nr_FullName));

            err = OpAddNotify(nr);

            break;
        }

        case ACTION_REMOVE_NOTIFY: {
            struct NotifyRequest *nr = (struct NotifyRequest *)pkt->dp_Arg1;

            D(bug("[NTFS] %s: ** REMOVE_NOTIFY: nr 0x%08x name '%s'\n", __func__, nr, nr->nr_FullName));

            err = OpRemoveNotify(nr);

            break;
        }

        default:
            D(bug("[NTFS] %s: got unknown packet type %ld\n", __func__, pkt->dp_Type));

            err = ERROR_ACTION_NOT_KNOWN;
        }

        if (pkt != NULL) {
            pkt->dp_Res1 = res;
            pkt->dp_Res2 = err;
            if (!glob->quit) {
                D(bug("[NTFS] %s: replying to packet [result 0x%x, error 0x%x]\n", __func__,
                      res, err));
                ReplyPacket(pkt);
            }
        }

        RestartTimer();
    }
}

void ReplyPacket(struct DosPacket *pkt)
{
    struct MsgPort *rp;

    D(bug("[NTFS]: %s()\n", __func__));

    if (pkt == NULL) {
        D(bug("[NTFS] %s: NULL packet\n", __func__));
        return;
    }

    rp = pkt->dp_Port;

    pkt->dp_Port = glob->ourport;

    PutMsg(rp, pkt->dp_Link);
}

