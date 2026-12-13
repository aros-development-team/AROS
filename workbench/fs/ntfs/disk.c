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

#define USE_INLINE_STDARG

#include <exec/types.h>
#include <exec/errors.h>

#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <devices/newstyle.h>
#include <devices/trackdisk.h>
#include <devices/inputevent.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/alib.h>

#include <stdlib.h>
#include "ntfs_log_memory.h"
#include <string.h>     /* for memset() */

#include "ntfs_fs.h"
#include "ntfs_protos.h"
#include "journal.h"
#include "ntfs_format.h"
#include "ntfs_log_image.h"
#include "ntfs_log_write.h"
#include "ntfs_record.h"
#include "cache.h"
#include "support.h"

#include "debug.h"

#ifndef ID_BUSY
#define ID_BUSY 0x42555359
#endif

/* TD64 commands */
#ifndef TD_READ64
#define TD_READ64  24
#define TD_WRITE64 25
#endif

void FillDiskInfo (struct InfoData *id)
{
    struct DosEnvec *de = BADDR(glob->fssm->fssm_Environ);

    D(bug("[NTFS]: %s()\n", __func__));

    id->id_NumSoftErrors = 0;
    id->id_UnitNumber = glob->fssm->fssm_Unit;
    id->id_DiskState = ID_VALIDATED;

    if (glob->data) {
        id->id_NumBlocks = glob->data->total_sectors;
        id->id_NumBlocksUsed = glob->data->used_sectors;
        id->id_BytesPerBlock = glob->data->sectorsize;

        id->id_DiskType = ID_NTFS_DISK;

        if (!glob->data->overwrite)
            id->id_DiskState = ID_WRITE_PROTECTED;

        id->id_VolumeNode = MKBADDR(glob->data->doslist);
        id->id_InUse = (IsListEmpty(&glob->data->info->locks)
                        && IsListEmpty(&glob->data->info->notifies)) ? DOSFALSE : DOSTRUE;
    }

    else {
        id->id_NumBlocks = de->de_Surfaces * de->de_BlocksPerTrack * (de->de_HighCyl+1 - de->de_LowCyl) / de->de_SectorPerBlock;
        id->id_NumBlocksUsed = id->id_NumBlocks;
        id->id_BytesPerBlock = de->de_SizeBlock << 2;

        id->id_DiskState = ID_VALIDATED;

        if (glob->disk_inhibited)
            id->id_DiskType = ID_BUSY;
        else if (glob->disk_inserted)
            id->id_DiskType = ID_NOT_REALLY_DOS; //ID_UNREADABLE_DISK;
        else
            id->id_DiskType = ID_NO_DISK_PRESENT;

        id->id_VolumeNode = BNULL;
        id->id_InUse = DOSFALSE;
    }
}

void SendVolumePacket(struct DosList *vol, ULONG action)
{
    struct DosPacket *dospacket;

    D(bug("[NTFS]: %s()\n", __func__));

    dospacket = AllocDosObject(DOS_STDPKT, TAG_DONE);
    dospacket->dp_Type = ACTION_DISK_CHANGE;
    dospacket->dp_Arg1 = ID_NTFS_DISK;
    dospacket->dp_Arg2 = (IPTR)vol;
    dospacket->dp_Arg3 = action;
    dospacket->dp_Port = NULL;

    PutMsg(glob->ourport, dospacket->dp_Link);
}

/* Adopt only a volume retained by this handler on the same device. */
static struct FSData *FindOfflineVolume(const struct FSData *volume)
{
    struct FSData *old;

    ForeachNode(&glob->sblist, old) {
        if (old->serial == volume->serial &&
            !stricmp(old->volume.name + 1, volume->volume.name + 1) &&
            old->first_device_sector == volume->first_device_sector &&
            old->total_sectors == volume->total_sectors &&
            old->mft_size == volume->mft_size && old->idx_size == volume->idx_size &&
            old->cluster_sectors == volume->cluster_sectors &&
            old->write_media_checked == volume->write_media_checked &&
            (!volume->write_media_checked || old->media_change == volume->media_change))
            return old;
    }
    return NULL;
}

static void AdoptMFTEntry(struct NTFSMFTEntry *entry, struct FSData *volume)
{
    if (entry->cblock)
        Cache_FreeBlock(entry->data->cache, entry->cblock);
    entry->cblock = NULL;
    entry->cbuf = NULL;
    entry->data = volume;
}

static void AdoptFileLock(struct ExtFileLock *lock, struct FSData *volume)
{
    lock->fl_Task = glob->ourport;
    lock->data = volume;
    lock->recheck_overwrite = lock->can_overwrite;
    AdoptMFTEntry(&lock->dir->ioh.mft, volume);
    lock->dir->ioh.data = volume;
    if (lock->entry) {
        lock->entry->data = volume;
        if (lock->entry->entry)
            AdoptMFTEntry(lock->entry->entry, volume);
    }
}

void DoDiskInsert(void)
{
    struct FSData *fs_data;
    ULONG err;
    struct FSData *old;
    struct VolumeInfo *vol_info = NULL;
    struct GlobalLock *global_lock;
    struct MinNode *lock_node;
    APTR pool;
    struct NotifyNode *nn;
    struct DosList *newvol = NULL;

    D(bug("[NTFS]: %s()\n", __func__));

    if (glob->data == NULL && (fs_data = _AllocVecPooled(glob->mempool, sizeof(struct FSData)))) {
        memset(fs_data, 0, sizeof(struct FSData));

        err = ReadBootSector(fs_data);
        if (err == 0) {

            old = FindOfflineVolume(fs_data);
            if (old) {
                vol_info = old->info;
                fs_data->doslist = old->doslist;
                fs_data->doslist->dol_Task = glob->ourport;

                /* Held root locks are also linked in the volume's lock list. */
                ForeachNode(&vol_info->locks, global_lock) {
                    ForeachNode(&global_lock->locks, lock_node)
                        AdoptFileLock(LOCKFROMNODE(lock_node), fs_data);
                }
                ForeachNode(&vol_info->notifies, nn)
                    nn->nr->nr_Handler = glob->ourport;

                fs_data->needs_update = old->needs_update;
            } else {
                D(bug("[NTFS] %s: Creating new volume.\n", __func__));

                /* create transferable core volume info */
                pool = CreatePool(MEMF_PUBLIC, DEF_POOL_SIZE, DEF_POOL_THRESHOLD);
                if (pool != NULL) {
                    vol_info = _AllocVecPooled(pool, sizeof(struct VolumeInfo));
                    if (vol_info != NULL) {
                        vol_info->mem_pool = pool;
                        NEWLIST(&vol_info->locks);
                        NEWLIST(&vol_info->notifies);

                        vol_info->root_lock.dir_cluster = FILE_ROOT * fs_data->mft_size;
                        vol_info->root_lock.dir_entry = -1;
                        vol_info->root_lock.access = SHARED_LOCK;
                        vol_info->root_lock.first_cluster = FILE_ROOT * fs_data->mft_size;
                        vol_info->root_lock.attr = ATTR_DIRECTORY;
                        vol_info->root_lock.size = 0;
                        CopyMem(fs_data->volume.name + 1, vol_info->root_lock.name,
                                fs_data->volume.name[0] + 1);
                        NEWLIST(&vol_info->root_lock.locks);
                    }

                    if ((newvol = _AllocVecPooled(pool, sizeof(struct DosList)))) {
                        newvol->dol_Next = BNULL;
                        newvol->dol_Type = DLT_VOLUME;
                        newvol->dol_Task = glob->ourport;
                        newvol->dol_Lock = BNULL;

                        CopyMem(&fs_data->volume.create_time, &newvol->dol_misc.dol_volume.dol_VolumeDate, sizeof(struct DateStamp));

                        newvol->dol_misc.dol_volume.dol_LockList = MKBADDR(&vol_info->locks);

                        newvol->dol_misc.dol_volume.dol_DiskType = ID_NTFS_DISK;

                        ULONG name_length = fs_data->volume.name[0];

                        newvol->dol_Name = MKBADDR(_AllocVecPooled(pool, AROS_BSTR_MEMSIZE4LEN(name_length)));
                        if (newvol->dol_Name) {
                            CopyMem(fs_data->volume.name + 1, AROS_BSTR_ADDR(newvol->dol_Name), name_length);
                            AROS_BSTR_setstrlen(newvol->dol_Name, name_length);
                            fs_data->doslist = newvol;
                        }
                    }
                    if (vol_info == NULL || newvol == NULL)
                        DeletePool(pool);
                }
            }

            fs_data->info = vol_info;
            glob->data = fs_data;
            glob->last_num = -1;

            if (old) {
                Remove((struct Node *)old);
                FreeBootSector(old);
                _FreeVecPooled(glob->mempool, old);
                SendEvent(IECLASS_DISKINSERTED);
            } else
                SendVolumePacket(newvol, ACTION_VOLUME_ADD);

            D(bug("[NTFS] %s: Disk successfully initialised\n", __func__));

            return;
        } else if (err == IOERR_BADADDRESS) {
            ErrorMessage("Your device does not support 64-bit\n"
                         "access to the disk while it is needed!\n"
                         "In order to prevent data damage access to\n"
                         "this disk was blocked.\n"
                         "Please upgrade your device driver.");
        }

        _FreeVecPooled(glob->mempool, fs_data);
    }

    SendEvent(IECLASS_DISKINSERTED);

    return;
}

BOOL AttemptDestroyVolume(struct FSData *fs_data)
{
    BOOL destroyed = FALSE;

    D(bug("[NTFS]: %s()\n", __func__));

    /* check if the volume can be removed */
    if (IsListEmpty(&fs_data->info->locks) && IsListEmpty(&fs_data->info->notifies)) {
        D(bug("[NTFS] %s: Removing volume completely\n", __func__));

        if (fs_data == glob->data)
            glob->data = NULL;
        else
            Remove((struct Node *)fs_data);

        SendVolumePacket(fs_data->doslist, ACTION_VOLUME_REMOVE);

        FreeBootSector(fs_data);
        _FreeVecPooled(glob->mempool, fs_data);
        destroyed = TRUE;
    }

    return destroyed;
}

void DoDiskRemove(void)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (glob->data) {
        struct FSData *fs_data = glob->data;

        if(!AttemptDestroyVolume(fs_data)) {
            fs_data->doslist->dol_Task = NULL;
            glob->data = NULL;
            D(bug("\tMoved in-memory super block to spare list. "
                  "Waiting for locks and notifications to be freed\n"));
            AddTail((struct List *)&glob->sblist, (struct Node *)fs_data);
            SendEvent(IECLASS_DISKREMOVED);
        }
    }
}

void ProcessDiskChange(void)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (glob->disk_inhibited) {
        D(bug("[NTFS] %s: Disk is inhibited, ignoring disk change\n", __func__));
        return;
    }

    glob->diskioreq->iotd_Req.io_Command = TD_CHANGESTATE;
    glob->diskioreq->iotd_Req.io_Data = NULL;
    glob->diskioreq->iotd_Req.io_Length = 0;
    glob->diskioreq->iotd_Req.io_Flags = IOF_QUICK;
    DoIO((struct IORequest*) glob->diskioreq);

    if (glob->diskioreq->iotd_Req.io_Error == 0 && glob->diskioreq->iotd_Req.io_Actual == 0) {
        /* Disk has been inserted. */
        D(bug("[NTFS] %s: Disk INSERTED\n", __func__));
        glob->disk_inserted = TRUE;
        DoDiskInsert();
    } else {
        /* Disk has been removed. */
        D(bug("[NTFS] %s: Disk REMOVED\n", __func__));
        glob->disk_inserted = FALSE;
        DoDiskRemove();
    }

    D(bug("[NTFS] %s: Done\n", __func__));
}

BOOL NTFSReadChangeNumber(ULONG *number)
{
    struct IOStdReq *io = &glob->diskioreq->iotd_Req;

    io->io_Command = TD_CHANGENUM;
    io->io_Length = 0;
    io->io_Data = NULL;
    io->io_Actual = 0;
    if (DoIO((struct IORequest *)io) != 0)
        return FALSE;
    *number = io->io_Actual;
    return TRUE;
}

BOOL MountControlIs(const char *option)
{
    struct DosEnvec *env = BADDR(glob->fssm->fssm_Environ);
    ULONG length = strlen(option);
    BSTR control;

    if (env->de_TableSize < DE_CONTROL || !env->de_Control)
        return FALSE;
    control = (BSTR)env->de_Control;
    return AROS_BSTR_strlen(control) == length &&
        memcmp(AROS_BSTR_ADDR(control), option, length) == 0;
}

static BOOL ProbeFixedWriteMedia(struct FSData *volume, ULONG *device_sectors)
{
    struct IOStdReq *io = &glob->diskioreq->iotd_Req;
    struct DriveGeometry geometry = {0};

    /* The prototype uses normal writes, without an atomic media-change check.
     * Restrict it to fixed disks with working media and protection queries. */
    io->io_Command = TD_GETGEOMETRY;
    io->io_Length = sizeof(geometry);
    io->io_Data = &geometry;
    io->io_Actual = 0;
    if (DoIO((struct IORequest *)io) != 0 ||
        geometry.dg_SectorSize != (1UL << SECTORSIZE_SHIFT) ||
        geometry.dg_DeviceType != DG_DIRECT_ACCESS ||
        (geometry.dg_Flags & DGF_REMOVABLE))
        return FALSE;

    io->io_Command = TD_PROTSTATUS;
    io->io_Length = 0;
    io->io_Data = NULL;
    io->io_Actual = 1;
    if (DoIO((struct IORequest *)io) != 0 || io->io_Actual != 0)
        return FALSE;

    if (device_sectors)
        *device_sectors = geometry.dg_TotalSectors;
    volume->write_media_checked = NTFSReadChangeNumber(&volume->media_change);
    return volume->write_media_checked;
}

BOOL ProbeWriteMedia(struct FSData *volume)
{
    return ProbeFixedWriteMedia(volume, NULL);
}

static BOOL SameWriteMedia(struct FSData *volume)
{
    ULONG current;

    return glob->disk_inserted && NTFSReadChangeNumber(&current) &&
        current == volume->media_change;
}

BOOL CheckWriteMedia(struct FSData *volume)
{
    if (volume->overwrite && !SameWriteMedia(volume)) {
        volume->native_write_state.log_size = 0;
        volume->overwrite = FALSE;
    }
    return volume->overwrite;
}

LONG FlushVolume(BOOL discard_stale)
{
    struct FSData *volume = glob->data;
    struct IOStdReq *io = &glob->diskioreq->iotd_Req;

    if (!volume)
        return 0;
    if (!Cache_Flush(volume->cache))
        return ERROR_UNKNOWN;
    if (volume->needs_update) {
        if (!CheckWriteMedia(volume)) {
            /* This pending update belongs to media we can no longer flush. */
            volume->needs_update = FALSE;
            return discard_stale ? 0 : ERROR_DEVICE_NOT_MOUNTED;
        }
        io->io_Command = CMD_UPDATE;
        io->io_Length = 0;
        io->io_Data = NULL;
        if (DoIO((struct IORequest *)io) != 0)
            return ERROR_UNKNOWN;
        volume->needs_update = FALSE;
    }
    return 0;
}

void UpdateDisk(void)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (glob->data)
        FlushVolume(FALSE);

    /* Turn off motor (where applicable) if nothing has happened during the
     * last timer period */
    if (!glob->restart_timer) {
        D(bug("[NTFS] %s: Stopping drive motor\n", __func__));
        glob->diskioreq->iotd_Req.io_Command = TD_MOTOR;
        glob->diskioreq->iotd_Req.io_Length = 0;
        DoIO((struct IORequest *)glob->diskioreq);
    }
}

/* probe the device to determine 64-bit support */
void Probe_64bit_support(void)
{
    struct NSDeviceQueryResult nsd_query;
    UWORD *nsd_cmd;

    D(bug("[NTFS]: %s()\n", __func__));

    glob->readcmd = CMD_READ;
    glob->writecmd = CMD_WRITE;

    /* probe TD64 */
    glob->diskioreq->iotd_Req.io_Command = TD_READ64;
    glob->diskioreq->iotd_Req.io_Offset = 0;
    glob->diskioreq->iotd_Req.io_Length = 0;
    glob->diskioreq->iotd_Req.io_Actual = 0;
    glob->diskioreq->iotd_Req.io_Data = 0;

    if (DoIO((struct IORequest *) glob->diskioreq) != IOERR_NOCMD) {
        D(bug("[NTFS] %s: 64-bit trackdisk extensions supported\n", __func__));
        glob->readcmd = TD_READ64;
        glob->writecmd = TD_WRITE64;
    }

    /* probe NSD */
    glob->diskioreq->iotd_Req.io_Command = NSCMD_DEVICEQUERY;
    glob->diskioreq->iotd_Req.io_Length = sizeof(struct NSDeviceQueryResult);
    glob->diskioreq->iotd_Req.io_Data = (APTR) &nsd_query;

    if (DoIO((struct IORequest *)glob->diskioreq) == 0 && nsd_query.SupportedCommands) {
        for (nsd_cmd = nsd_query.SupportedCommands; *nsd_cmd != 0; nsd_cmd++) {
            if (*nsd_cmd == NSCMD_TD_READ64)
                glob->readcmd = NSCMD_TD_READ64;
            else if (*nsd_cmd == NSCMD_TD_WRITE64)
                glob->writecmd = NSCMD_TD_WRITE64;
        }
    }
}

/* Callers validate the complete range and media state before transfer. */
static ULONG TransferDisk(struct FSData *volume, BOOL do_write, UQUAD sector, ULONG nblocks, UBYTE *data)
{
    struct IOStdReq *io = &glob->diskioreq->iotd_Req;
    UWORD command = do_write ? glob->writecmd : glob->readcmd;
    UQUAD offset;
    ULONG bytes;
    LONG error;

    /* NTFSPartitionRange() validates the partition byte address range. */
    offset = (volume->first_device_sector + sector) << SECTORSIZE_SHIFT;
    bytes = nblocks << SECTORSIZE_SHIFT;
    if (command == CMD_READ || command == CMD_WRITE) {
        if (offset > 0xffffffffULL || bytes - 1 > 0xffffffffULL - offset)
            return IOERR_BADADDRESS;
    }

    io->io_Offset = (ULONG)offset;
    io->io_Actual = offset >> 32;
    io->io_Length = bytes;
    io->io_Data = data;
    io->io_Command = command;
    error = DoIO((struct IORequest *)io);
    if (error != 0)
        return error;
    return io->io_Actual == bytes ? 0 : IOERR_BADLENGTH;
}

static int ReadNativeVolume(void *context, uint64_t at, void *data, uint32_t bytes)
{
    struct FSData *volume = context;
    ULONG sector_bytes = 1u << SECTORSIZE_SHIFT;

    return !((at | bytes) & (sector_bytes - 1)) && SameWriteMedia(volume) &&
        !TransferDisk(volume, FALSE, at >> SECTORSIZE_SHIFT, bytes >> SECTORSIZE_SHIFT, data);
}

/* Allow a full pass plus restart probes and checks of each log replica. */
#define NATIVE_LOG_READ_BYTES (NTFS_NATIVE_LOG_BYTES + 96u * 1024)
#define NATIVE_METADATA_READ_BYTES (32u * 1024 * 1024)

struct NativeWrite {
    struct FSData *volume;
    ULONG metadata_left, log_left, calls_left;
    BOOL attempted, scanning_floor;
};

static int ReadNativePreflight(struct NativeWrite *write, ULONG *budget,
                               uint64_t at, void *data, uint32_t bytes)
{
    /* After publication the writer only rereads the pending restarts. */
    if (!write->attempted) {
        if (bytes > *budget || !write->calls_left)
            return 0;
        *budget -= bytes;
        --write->calls_left;
    }
    return ReadNativeVolume(write->volume, at, data, bytes);
}

static int ReadForNativeWrite(void *context, uint64_t at, void *data, uint32_t bytes)
{
    struct NativeWrite *write = context;

    if (write->scanning_floor)
        return ReadNativeVolume(write->volume, at, data, bytes);
    return ReadNativePreflight(write, &write->metadata_left, at, data, bytes);
}

static int ReadForNativeLog(void *context, uint64_t at, void *data, uint32_t bytes)
{
    struct NativeWrite *write = context;

    return ReadNativePreflight(write, &write->log_left, at, data, bytes);
}

static int WriteForNativeWrite(void *context, uint64_t at, const void *data, uint32_t bytes)
{
    struct NativeWrite *write = context;
    struct FSData *volume = write->volume;
    UQUAD sector = at >> SECTORSIZE_SHIFT;
    ULONG count = bytes >> SECTORSIZE_SHIFT;

    if (((at | bytes) & ((1u << SECTORSIZE_SHIFT) - 1)) || !count ||
        sector >= volume->total_sectors || count > volume->total_sectors - sector ||
        !CheckWriteMedia(volume))
        return 0;
    write->attempted = TRUE;
    if (TransferDisk(volume, TRUE, sector, count, (UBYTE *)data))
        return 0;
    if (volume->cache)
        Cache_RefreshSectors(volume->cache, sector, count, data);
    return 1;
}

static int FlushForNativeWrite(void *context)
{
    struct NativeWrite *write = context;

    return FlushJournalDevice(write->volume);
}

static int ScanNativeWriteFloor(void *context, const struct NTFSLogImage *image, uint64_t *floor)
{
    struct NativeWrite *write = context;
    int ok;

    /* The first metadata write sees every initialized record once.
     * Keep its batched scan outside the per-packet planning budget. */
    write->scanning_floor = TRUE;
    ok = NTFSLogImageWriteLSN(image, floor);
    write->scanning_floor = FALSE;
    return ok;
}

static struct NTFSNativeIO NativeWriteIO(struct FSData *volume, struct NativeWrite *write)
{
    *write = (struct NativeWrite){
        .volume = volume, .metadata_left = NATIVE_METADATA_READ_BYTES,
        .log_left = NATIVE_LOG_READ_BYTES, .calls_left = 8192
    };
    return (struct NTFSNativeIO){
        .image = {
            .volume = { write, (volume->total_sectors + 1) << SECTORSIZE_SHIFT, ReadForNativeWrite },
            .write = WriteForNativeWrite,
            .flush = FlushForNativeWrite
        },
        .read_log = ReadForNativeLog,
        .scan_floor = ScanNativeWriteFloor,
        .state = &volume->native_write_state
    };
}

struct NativeOverwrite {
    struct FSData *volume;
    UBYTE *data;
    ULONG *written;
    LONG error;
};

static int WriteNativeOverwrite(void *context, uint64_t at, uint32_t bytes)
{
    struct NativeOverwrite *overwrite = context;

    overwrite->error = Cache_Overwrite(overwrite->volume->cache, at >> SECTORSIZE_SHIFT,
        at & ((1u << SECTORSIZE_SHIFT) - 1), overwrite->data, bytes, overwrite->written);
    if (overwrite->error)
        return 0;
    overwrite->data += bytes;
    return 1;
}

LONG OverwriteNativeExtents(struct NTFSMFTEntry *mft, UQUAD pos, UBYTE *data, ULONG bytes, ULONG *written)
{
    struct FSData *volume = mft->data;
    struct NativeWrite read;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &read);
    struct NativeOverwrite overwrite = { volume, data, written, 0 };
    UQUAD reference = (UQUAD)mft->indexed_sequence << 48 | mft->mftrec_no;
    struct NTFSLogImage *image;
    int ok;

    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    image = NTFSOpenNativeLogImage(&io);
    ok = image && NTFSLogImageOverwriteRanges(image, reference, mft->size, pos, bytes,
                                              WriteNativeOverwrite, &overwrite);
    NTFSCloseLogImage(image);
    if (ok || overwrite.error)
        return overwrite.error;
    return CheckWriteMedia(volume) ? ERROR_NOT_IMPLEMENTED : ERROR_DEVICE_NOT_MOUNTED;
}

BOOL CheckNativeLogClean(struct FSData *volume, const struct NTFSLogSource *source, BOOL windows_flags)
{
    struct NativeWrite write;
    struct NTFSLogImage *image = NULL;
    UBYTE header[NTFS_LOG_SECTOR_BYTES];
    ULONG bytes;
    void *scratch;
    BOOL clean = FALSE;

    if (!source) {
        /* Use the writer's mapping for logs outside a single base run. */
        if (!volume->native_logging || volume->native_replay)
            return FALSE;
        const struct NTFSNativeIO io = NativeWriteIO(volume, &write);

        image = NTFSOpenNativeLogImage(&io);
        if (!image || !NTFSLogImageNativePlacement(image))
            goto done;
        source = NTFSLogImageSource(image);
    }
    if (source->size < sizeof(header) || !source->read(source->context, 0, header, sizeof(header)))
        goto done;
    bytes = NTFSLogScratchBytes(header);
    if (!bytes || !(scratch = AllocVec(bytes, MEMF_ANY)))
        goto done;
    if ((volume->native_logging || source->size > NTFS_MOUNT_LOG_BYTES) && !memcmp(header, "RSTR", 4)) {
        struct NTFSLogRestart restart;

        clean = NTFSSelectLogRestart(source, header, scratch, bytes, &restart) == 1 && restart.clean &&
            (!volume->native_logging || (!windows_flags && !restart.ntfs_client) ||
             NTFSValidateCleanWriteLog(source, &restart));
    } else {
        clean = NTFSInspectLog(source, header, scratch, bytes) == NTFS_LOG_CLEAN;
    }
    FreeVec(scratch);
done:
    NTFSCloseLogImage(image);
    return clean;
}

static LONG NativeWriteError(const struct NativeWrite *write)
{
    struct FSData *volume = write->volume;

    if (write->attempted) {
        /* Media may contain a published commit or a partial home write.
         * A remount has to recover it before any further access. */
        volume->overwrite = FALSE;
        volume->journal_failed = TRUE;
        return ERROR_UNKNOWN;
    }
    return CheckWriteMedia(volume) ? ERROR_NOT_IMPLEMENTED : ERROR_DEVICE_NOT_MOUNTED;
}

static void AccountNativeClusters(struct FSData *volume, int64_t delta)
{
    if (delta > 0) {
        UQUAD sectors = (UQUAD)delta * volume->cluster_sectors;

        if (volume->used_sectors <= volume->total_sectors &&
            sectors <= volume->total_sectors - volume->used_sectors)
            volume->used_sectors += sectors;
    } else if (delta < 0) {
        UQUAD sectors = (UQUAD)-delta * volume->cluster_sectors;

        if (sectors <= volume->used_sectors)
            volume->used_sectors -= sectors;
    }
}

static LONG GrowNativeMFT(struct NativeWrite *write, const struct NTFSNativeIO *io)
{
    struct FSData *volume = write->volume;
    int64_t clusters;
    enum NTFSNativeCreate result = NTFSCommitMFTGrowth(io, &clusters);
    LONG err;

    if (result != NTFS_NATIVE_CREATE_COMPLETE) {
        if (result == NTFS_NATIVE_CREATE_NO_SPACE || result == NTFS_NATIVE_CREATE_MFT_FULL ||
            (result == NTFS_NATIVE_CREATE_UNSUPPORTED && !write->attempted && CheckWriteMedia(volume)))
            return ERROR_DISK_FULL;
        return NativeWriteError(write);
    }
    err = CheckWriteMedia(volume) ? RefreshMFT(volume, FALSE) : ERROR_DEVICE_NOT_MOUNTED;
    if (err) {
        volume->journal_failed = TRUE;
        volume->overwrite = FALSE;
        return err;
    }
    AccountNativeClusters(volume, clusters);
    NativeWriteIO(volume, write);
    return 0;
}

static LONG UpdateNativeData(struct NTFSMFTEntry *mft, UQUAD offset, const UBYTE *data,
                             ULONG bytes, BOOL resize)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    UBYTE committed[NTFS_NATIVE_FILE_BYTES];
    UQUAD size;
    int64_t cluster_delta = 0;
    int ok;

    if (!mft->buf || volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT ||
        offset > INT64_MAX || bytes > INT64_MAX - offset)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    size = offset + bytes;
    resize = resize || size > mft->size;
    if (resize && !data && size > mft->size && NTFSLogImageCanFillSparse(mft->buf)) {
        ok = NTFSCommitNativeSparseGrowth(&io, mft->mftrec_no, mft->indexed_sequence, size, committed) ==
            NTFS_NATIVE_RESIZE_COMPLETE;
    } else if (resize) {
        enum NTFSNativeResize result = NTFSCommitNativeResize(&io, mft->mftrec_no, mft->indexed_sequence,
                                                               size, offset, data, committed, &cluster_delta);

        if (result == NTFS_NATIVE_RESIZE_MFT_FULL) {
            LONG err = GrowNativeMFT(&write, &io);

            if (err)
                return err;
            result = NTFSCommitNativeResize(&io, mft->mftrec_no, mft->indexed_sequence,
                                            size, offset, data, committed, &cluster_delta);
        }
        if (result == NTFS_NATIVE_RESIZE_NO_SPACE || result == NTFS_NATIVE_RESIZE_MFT_FULL)
            return ERROR_DISK_FULL;
        ok = result == NTFS_NATIVE_RESIZE_COMPLETE;
    } else {
        ok = size <= NTFS_NATIVE_FILE_BYTES &&
            NTFSCommitResidentWrite(&io, mft->mftrec_no, mft->indexed_sequence, offset, data, bytes, committed);
        if (!ok && !write.attempted && NTFSLogImageCanFillSparse(mft->buf)) {
            enum NTFSNativeResize result = NTFSCommitNativeSparseFill(&io, mft->mftrec_no, mft->indexed_sequence,
                                                                       offset, data, bytes, committed, &cluster_delta);

            /* Allocated clusters above the valid length either take the
             * data, or are zeroed in a transaction of their own before the
             * hole at offset is filled. */
            if (result == NTFS_NATIVE_RESIZE_UNSUPPORTED && !write.attempted && data)
                result = NTFSCommitNativeSparseValid(&io, mft->mftrec_no, mft->indexed_sequence,
                                                     size, offset, data, bytes, committed);
            if (result == NTFS_NATIVE_RESIZE_UNSUPPORTED && !write.attempted && data &&
                NTFSCommitNativeSparseValid(&io, mft->mftrec_no, mft->indexed_sequence,
                                            offset, 0, NULL, 0, committed) == NTFS_NATIVE_RESIZE_COMPLETE) {
                if (!CheckWriteMedia(volume) ||
                    NTFSDecodeRecord(committed, NTFS_NATIVE_FILE_BYTES, "FILE") != NTFS_RECORD_OK)
                    return NativeWriteError(&write);
                memcpy(mft->buf, committed, NTFS_NATIVE_FILE_BYTES);
                NativeWriteIO(volume, &write);
                result = NTFSCommitNativeSparseFill(&io, mft->mftrec_no, mft->indexed_sequence,
                                                    offset, data, bytes, committed, &cluster_delta);
            }
            if (result == NTFS_NATIVE_RESIZE_NO_SPACE)
                return ERROR_DISK_FULL;
            ok = result == NTFS_NATIVE_RESIZE_COMPLETE;
        } else if (!ok && !write.attempted && data) {
            /* The write ends above the valid length of a plain stream. */
            ok = NTFSCommitNativeValidWrite(&io, mft->mftrec_no, mft->indexed_sequence, mft->size,
                                            offset, data, bytes, committed) == NTFS_NATIVE_RESIZE_COMPLETE;
        }
    }
    if (ok && CheckWriteMedia(volume) &&
        NTFSDecodeRecord(committed, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK) {
        memcpy(mft->buf, committed, NTFS_NATIVE_FILE_BYTES);
        if (resize)
            mft->size = size;
        AccountNativeClusters(volume, cluster_delta);
        return 0;
    }
    return NativeWriteError(&write);
}

LONG CommitNativeCompressed(struct NTFSMFTEntry *mft, const struct NTFSNativeCompressedChange *change,
                                 const UBYTE *data)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    UBYTE committed[NTFS_NATIVE_FILE_BYTES];
    int64_t delta;
    enum NTFSNativeResize result;

    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    result = NTFSCommitNativeCompressedEdit(&io, mft->mftrec_no, mft->indexed_sequence,
                                            change, data, committed, &delta);
    if (result == NTFS_NATIVE_RESIZE_NO_SPACE)
        return ERROR_DISK_FULL;
    if (result != NTFS_NATIVE_RESIZE_COMPLETE || !CheckWriteMedia(volume) ||
        NTFSDecodeRecord(committed, sizeof(committed), "FILE") != NTFS_RECORD_OK)
        return NativeWriteError(&write);
    memcpy(mft->buf, committed, sizeof(committed));
    if (change->offset == UINT64_MAX || change->end > mft->size)
        mft->size = change->end;
    if (volume->compressed)
        volume->compressed->valid = FALSE;
    AccountNativeClusters(volume, delta);
    return 0;
}

LONG WriteNativeData(struct NTFSMFTEntry *mft, UQUAD offset, const UBYTE *data, ULONG bytes)
{
    return UpdateNativeData(mft, offset, data, bytes, FALSE);
}

LONG ResizeNativeData(struct NTFSMFTEntry *mft, UQUAD size)
{
    if (mft->buf && NTFSLogImageIsCompressed(mft->buf))
        return size == mft->size ? 0 : ResizeNativeCompressed(mft, size);
    return UpdateNativeData(mft, size, NULL, 0, TRUE);
}

LONG SetNativeDOSMetadata(struct NTFSMFTEntry *mft, const UBYTE *comment, ULONG length,
                          ULONG owner, UBYTE *record, BOOL *changed)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    enum NTFSNativeResize result;
    int edited = 0;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    result = NTFSCommitDOSMetadata(&io, mft->mftrec_no, mft->indexed_sequence, comment, length, owner,
                                    record, &edited);
    if (result == NTFS_NATIVE_RESIZE_NO_SPACE)
        return ERROR_DISK_FULL;
    if (result == NTFS_NATIVE_RESIZE_COMPLETE && CheckWriteMedia(volume) &&
        (!edited || NTFSDecodeRecord(record, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK)) {
        *changed = edited;
        return 0;
    }
    return NativeWriteError(&write);
}

LONG SetNativeProtection(struct NTFSMFTEntry *mft, ULONG protection, UBYTE *record, BOOL *changed)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    enum NTFSNativeResize result;
    int edited = 0;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    result = NTFSCommitNativeProtection(&io, mft->mftrec_no, mft->indexed_sequence, protection, record, &edited);
    if (result == NTFS_NATIVE_RESIZE_NO_SPACE)
        return ERROR_DISK_FULL;
    if (result == NTFS_NATIVE_RESIZE_COMPLETE && CheckWriteMedia(volume) &&
        (!edited || NTFSDecodeRecord(record, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK)) {
        *changed = edited;
        return 0;
    }
    return NativeWriteError(&write);
}

LONG SetNativeFileDate(struct NTFSMFTEntry *mft, UQUAD time, UBYTE *record, BOOL *changed)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    int edited = 0;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    if (NTFSCommitNativeDate(&io, mft->mftrec_no, mft->indexed_sequence, time, record, &edited) &&
        CheckWriteMedia(volume) &&
        (!edited || NTFSDecodeRecord(record, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK)) {
        *changed = edited;
        return 0;
    }
    return NativeWriteError(&write);
}

LONG RenameNativeFileRecord(struct NTFSMFTEntry *mft, unsigned instance, UQUAD parent, const UBYTE *name, ULONG units,
                           unsigned *ordinal, BOOL *changed, unsigned *old_pivot, unsigned *new_pivot, struct NTFSNativeIndexPositions **positions,
                           struct NTFSNativeIndexPositions **target_positions, struct NTFSNativeIndexPositions **own_positions)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    enum NTFSNativeRename result;
    uint64_t vcn;
    int64_t cluster_delta;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    result = NTFSCommitRename(&io, mft->mftrec_no, mft->indexed_sequence, instance, parent, name, units, ordinal, &vcn,
                              old_pivot, new_pivot, &cluster_delta, positions, target_positions, own_positions);
    if ((result == NTFS_NATIVE_RENAME_COMPLETE || result == NTFS_NATIVE_RENAME_UNCHANGED) &&
        CheckWriteMedia(volume)) {
        *changed = result == NTFS_NATIVE_RENAME_COMPLETE;
        if (*changed) {
            mft->index_vcn = vcn;
            AccountNativeClusters(volume, cluster_delta);
        }
        return 0;
    }
    free(*positions);
    *positions = NULL;
    free(*target_positions);
    *target_positions = NULL;
    free(*own_positions);
    *own_positions = NULL;
    if (result == NTFS_NATIVE_RENAME_EXISTS)
        return ERROR_OBJECT_EXISTS;
    if (result == NTFS_NATIVE_RENAME_NO_SPACE)
        return ERROR_DISK_FULL;
    if (result == NTFS_NATIVE_RENAME_LOOP)
        return ERROR_OBJECT_IN_USE;
    if (result == NTFS_NATIVE_RENAME_STALE)
        return ERROR_DEVICE_NOT_MOUNTED;
    return NativeWriteError(&write);
}

struct NativeCreateLock {
    struct FSData *volume;
    struct ExtFileLock *lock;
    const char *name;
    UQUAD parent;
    unsigned ordinal;
    BOOL directory;
    LONG error;
};

/* Reserve all DOS lock resources before the new name becomes durable. */
static int ReserveNativeCreateLock(void *context, uint64_t id, unsigned ordinal, uint64_t vcn,
                                   const uint8_t *record)
{
    struct NativeCreateLock *create = context;
    struct DirEntry entry = { .data = create->volume, .cluster = create->parent * create->volume->mft_size,
        .no = 0xfffffffeUL, .entrytype = create->directory ? ATTR_DIRECTORY : ATTR_ARCHIVE,
        .entryname = (char *)create->name };
    struct NTFSMFTEntry *mft;

    create->ordinal = ordinal;
    create->error = ERROR_NO_FREE_STORE;
    mft = AllocMem(sizeof(*mft), MEMF_ANY | MEMF_CLEAR);
    if (!mft)
        return 0;
    mft->data = create->volume;
    mft->mftrec_no = id;
    mft->indexed_sequence = NTFSGet16(record + 16);
    mft->index_vcn = vcn;
    mft->buf = AllocMem(NTFS_NATIVE_FILE_BYTES, MEMF_ANY);
    entry.entry = mft;
    if (mft->buf) {
        memcpy(mft->buf, record, NTFS_NATIVE_FILE_BYTES);
        create->error = LockFile(&entry, create->directory ? SHARED_LOCK : EXCLUSIVE_LOCK, &create->lock);
    }
    if (entry.entry) {
        if (entry.entry->buf)
            FreeMem(entry.entry->buf, NTFS_NATIVE_FILE_BYTES);
        FreeMem(entry.entry, sizeof(*entry.entry));
    }
    return create->error == 0;
}

LONG CreateNativeFileRecord(struct FSData *volume, UQUAD parent, const UBYTE *encoded, ULONG units,
                            const char *name, BOOL directory, struct ExtFileLock **lock, unsigned *ordinal, BOOL *promoted,
                            unsigned *pivot_ordinal, struct NTFSNativeIndexPositions **positions)
{
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    struct NativeCreateLock create = { .volume = volume, .parent = parent & 0xffffffffffffULL,
        .name = name, .directory = directory };
    /* A single POSIX name needs no paired DOS alias. */
    struct NTFSNativeNewFile file = {
        .name = { .parent = parent, .text = encoded, .units = units, .name_space = NTFS_NAME_POSIX },
        .directory = directory
    };
    UBYTE committed[2 * NTFS_NATIVE_FILE_BYTES];
    struct DateStamp date;
    UQUAD now;
    enum NTFSNativeCreate result;
    int64_t index_clusters = 0, clusters = 0;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    DateStamp(&date);
    if (!DateStampToNTFS(&date, &now))
        return ERROR_BAD_NUMBER;
    file.time = AROS_LE2QUAD(now);
    result = NTFSCommitCreate(&io, &file, ReserveNativeCreateLock, &create, committed, &index_clusters, &clusters,
                              pivot_ordinal, positions);
    if (result == NTFS_NATIVE_CREATE_MFT_FULL) {
        LONG err = GrowNativeMFT(&write, &io);

        if (err)
            return err;
        result = NTFSCommitCreate(&io, &file, ReserveNativeCreateLock, &create, committed,
                                  &index_clusters, &clusters, pivot_ordinal, positions);
    }
    if (result == NTFS_NATIVE_CREATE_COMPLETE && CheckWriteMedia(volume) &&
        NTFSDecodeRecord(committed, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK) {
        memcpy(create.lock->entry->entry->buf, committed, NTFS_NATIVE_FILE_BYTES);
        *lock = create.lock;
        *ordinal = create.ordinal;
        *promoted = index_clusters != 0;
        AccountNativeClusters(volume, clusters);
        return 0;
    }
    free(*positions);
    *positions = NULL;
    if (create.lock)
        FreeLock(create.lock);
    if (result == NTFS_NATIVE_CREATE_EXISTS)
        return ERROR_OBJECT_EXISTS;
    if (result == NTFS_NATIVE_CREATE_NO_SPACE || result == NTFS_NATIVE_CREATE_MFT_FULL)
        return ERROR_DISK_FULL;
    if (result == NTFS_NATIVE_CREATE_CANCELLED)
        return create.error;
    return NativeWriteError(&write);
}

LONG LinkNativeFileRecord(struct NTFSMFTEntry *mft, UQUAD parent, const UBYTE *name, ULONG units,
                          UBYTE *committed, unsigned *ordinal, struct NTFSNativeIndexPositions **positions)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    struct NTFSNativeNewFile link = {
        .name = { .parent = parent, .text = name, .units = units, .name_space = NTFS_NAME_POSIX }
    };
    struct DateStamp date;
    UQUAD now;
    int64_t delta = 0;
    enum NTFSNativeCreate result;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    DateStamp(&date);
    if (!DateStampToNTFS(&date, &now))
        return ERROR_BAD_NUMBER;
    link.time = AROS_LE2QUAD(now);
    result = NTFSCommitLink(&io, &link, mft->mftrec_no, mft->indexed_sequence, committed, ordinal, &delta, positions);
    if (result == NTFS_NATIVE_CREATE_COMPLETE && CheckWriteMedia(volume) &&
        NTFSDecodeRecord(committed, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK) {
        AccountNativeClusters(volume, delta);
        return 0;
    }
    free(*positions);
    *positions = NULL;
    if (result == NTFS_NATIVE_CREATE_EXISTS)
        return ERROR_OBJECT_EXISTS;
    if (result == NTFS_NATIVE_CREATE_NO_SPACE)
        return ERROR_DISK_FULL;
    if (result == NTFS_NATIVE_CREATE_STALE)
        return ERROR_DEVICE_NOT_MOUNTED;
    return NativeWriteError(&write);
}

LONG DeleteNativeFileRecord(struct NTFSMFTEntry *mft, unsigned instance, unsigned *old_pivot, unsigned *new_pivot,
                           struct NTFSNativeIndexPositions **positions)
{
    struct FSData *volume = mft->data;
    struct NativeWrite write;
    const struct NTFSNativeIO io = NativeWriteIO(volume, &write);
    enum NTFSNativeDelete result;
    int64_t cluster_delta = 0;

    if (volume->mft_size != NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT)
        return ERROR_NOT_IMPLEMENTED;
    if (!CheckWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    result = NTFSCommitDelete(&io, mft->mftrec_no, mft->indexed_sequence, instance, &cluster_delta, old_pivot, new_pivot, positions);
    if (result == NTFS_NATIVE_DELETE_COMPLETE && CheckWriteMedia(volume)) {
        AccountNativeClusters(volume, cluster_delta);
        return 0;
    }
    free(*positions);
    *positions = NULL;
    if (result == NTFS_NATIVE_DELETE_NOT_EMPTY)
        return ERROR_DIRECTORY_NOT_EMPTY;
    if (result == NTFS_NATIVE_DELETE_STALE)
        return ERROR_DEVICE_NOT_MOUNTED;
    return NativeWriteError(&write);
}

LONG MountNativeLogRecovery(struct FSData *volume, UQUAD partition_sectors, ULONG initial_change)
{
    enum NTFSMountReplayStatus status;
    struct NativeWrite write;
    struct NTFSNativeIO writable;
    struct NTFSImageIO io = { .volume = {
        volume, partition_sectors << SECTORSIZE_SHIFT, ReadNativeVolume
    } };
    const struct NTFSImageIO *replay_io = &io;

    if (partition_sectors != volume->total_sectors + 1)
        return 0;
    if (volume->native_logging && volume->media_change != initial_change)
        volume->overwrite = FALSE;
    volume->media_change = initial_change;
    if (!SameWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    if (volume->native_logging && volume->overwrite) {
        enum NTFSResidentRecovery result;

        writable = NativeWriteIO(volume, &write);
        result = NTFSRecoverResidentWrite(&writable);

        if (!SameWriteMedia(volume))
            return ERROR_DEVICE_NOT_MOUNTED;
        if (result == NTFS_RESIDENT_RECOVERY_IO_ERROR)
            return ERROR_UNKNOWN;
        if (result == NTFS_RESIDENT_RECOVERY_COMPLETE)
            return 0;
        if (result == NTFS_RESIDENT_RECOVERY_REJECTED) {
            volume->overwrite = volume->timestamps = FALSE;
            bug("[NTFS] Interrupted AROS log could not be verified, using the unreplayed read-only volume.\n");
            return 0;
        }
        /* ProbeFixedWriteMedia verified that a device sector is 512 bytes. */
        replay_io = &writable.image;
    }

    /* Recovery writes only home updates that can be safely repeated. */
    volume->native_replay = NTFSPrepareMountLogRecovery(replay_io, &status);
    if (!SameWriteMedia(volume))
        return ERROR_DEVICE_NOT_MOUNTED;
    if (status != NTFS_MOUNT_REPLAY_NONE)
        volume->overwrite = volume->timestamps = FALSE;
    if (volume->native_replay)
        volume->write_media_checked = TRUE;
    if (status == NTFS_MOUNT_REPLAY_SKIPPED)
        bug("[NTFS] Windows log replay unavailable, using the unreplayed read-only volume.\n");
    if (status == NTFS_MOUNT_REPLAY_CLOSE_FAILED)
        bug("[NTFS] Windows log close failed, using read-only replay.\n");
    return 0;
}

ULONG AccessDisk(struct FSData *volume, BOOL do_write, UQUAD sector, ULONG nblocks, UBYTE *data)
{
    ULONG error;

    if (nblocks == 0)
        return 0;
    if (sector >= volume->total_sectors || nblocks > volume->total_sectors - sector ||
        nblocks > (0xffffffffUL >> SECTORSIZE_SHIFT))
        return IOERR_BADADDRESS;

    if (do_write) {
        if (volume->native_replay)
            return TDERR_WriteProt;
        if (volume != glob->data || !CheckWriteMedia(volume))
            return TDERR_DiskChanged;
        /* An incomplete transfer may also have changed the device cache. */
        volume->needs_update = TRUE;
    }
    error = TransferDisk(volume, do_write, sector, nblocks, data);
    if (!error && !do_write && volume->native_replay) {
        if (!SameWriteMedia(volume))
            return TDERR_DiskChanged;
        NTFSOverlayLogRecovery(volume->native_replay, sector << SECTORSIZE_SHIFT,
                               data, nblocks << SECTORSIZE_SHIFT);
    }
    return error;
}

/* Used before enabling writes, after mount geometry has bounded the tail. */
ULONG ReadJournalTail(struct FSData *volume, ULONG unit, UBYTE *data)
{
    if (!volume->journal_sector || unit >= volume->journal_units)
        return IOERR_BADADDRESS;
    if (!glob->disk_inserted)
        return TDERR_DiskChanged;
    return TransferDisk(volume, FALSE, volume->journal_sector + unit * NTFS_JOURNAL_SECTORS,
                        NTFS_JOURNAL_SECTORS, data);
}

ULONG AccessJournalBlock(struct FSData *volume, BOOL write, UQUAD sector, UBYTE *data)
{
    UQUAD start = volume->journal_sector;

    BOOL journal = sector >= start && sector - start < volume->journal_units * NTFS_JOURNAL_SECTORS &&
        !(sector & (NTFS_JOURNAL_SECTORS - 1)) && (!write || sector != start);
    BOOL home = FALSE;
    ULONG page;

    for (page = 0; !journal && page < JOURNAL_PAGES; ++page) {
        if (JournalPageFits(volume, page, sector)) {
            home = TRUE;
            break;
        }
    }

    if (!journal && !home)
        home = JournalPageFits(volume, JOURNAL_ROOT_RECORD, sector);
    if (!start || !(home || journal))
        return IOERR_BADADDRESS;
    if (!SameWriteMedia(volume))
        return TDERR_DiskChanged;
    return TransferDisk(volume, write, sector, NTFS_JOURNAL_SECTORS, data);
}

/* The journal has validated every address and before/after image before
 * it asks to publish any home page.
 */
ULONG WriteValidatedJournalHome(struct FSData *volume, UQUAD sector, UBYTE *data)
{
    if (sector >= volume->total_sectors || NTFS_JOURNAL_SECTORS > volume->total_sectors - sector)
        return IOERR_BADADDRESS;
    if (!SameWriteMedia(volume))
        return TDERR_DiskChanged;
    return TransferDisk(volume, TRUE, sector, NTFS_JOURNAL_SECTORS, data);
}

BOOL JournalDataCluster(const struct FSData *volume, UQUAD lcn)
{
    return volume->journal_data_first &&
        (lcn >= volume->journal_data_first || (lcn && lcn == volume->journal_reclaimed_bitmap)) &&
        lcn < volume->total_sectors / NTFS_JOURNAL_SECTORS &&
        lcn != volume->journal_mirror && lcn != volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS &&
        ((volume->journal_mft_run_count <= 1 &&
          volume->journal_limit[JOURNAL_MFT_BITMAP] / NTFS_JOURNAL_SECTORS <= volume->journal_data_first) ||
         !JournalMFTExtentOverlap(volume, lcn, 1));
}

ULONG WriteJournalDataCluster(struct FSData *volume, UQUAD lcn, UBYTE *data)
{
    UQUAD sector;
    ULONG error;

    if (volume != glob->data || !volume->timestamps ||
        volume->journal_units != NTFS_JOURNAL_UNITS || !SameWriteMedia(volume))
        return TDERR_DiskChanged;
    if (!JournalDataCluster(volume, lcn))
        return IOERR_BADADDRESS;
    sector = lcn * NTFS_JOURNAL_SECTORS;
    error = TransferDisk(volume, TRUE, sector, NTFS_JOURNAL_SECTORS, data);
    if (!error)
        Cache_RefreshSectors(volume->cache, sector, NTFS_JOURNAL_SECTORS, data);
    return error;
}

BOOL FlushJournalDevice(struct FSData *volume)
{
    struct IOStdReq *io = &glob->diskioreq->iotd_Req;

    if (!SameWriteMedia(volume))
        return FALSE;
    io->io_Command = CMD_UPDATE;
    io->io_Length = 0;
    io->io_Data = NULL;
    return DoIO((struct IORequest *)io) == 0;
}


struct DeviceFormat {
    struct FSData volume;
    ULONG sectors;
    LONG error;
    UBYTE scratch[1u << SECTORSIZE_SHIFT];
};

static int WriteFormatDevice(void *context, uint64_t offset, const void *data, uint32_t size)
{
    struct DeviceFormat *format = context;
    struct FSData *volume = &format->volume;
    ULONG block_size = sizeof(format->scratch);
    UQUAD sector = offset / block_size, limit = (UQUAD)format->sectors * block_size;
    ULONG within = offset % block_size;
    const UBYTE *source = data;

    if (!size || offset >= limit || size > limit - offset) {
        format->error = ERROR_SEEK_ERROR;
        return 0;
    }
    while (size) {
        ULONG bytes, blocks;
        UBYTE *buffer;

        if (!SameWriteMedia(volume)) {
            format->error = ERROR_DEVICE_NOT_MOUNTED;
            return 0;
        }
        if (!within && size >= block_size) {
            blocks = size / block_size;
            bytes = blocks * block_size;
            buffer = (UBYTE *)source;
        } else {
            blocks = 1;
            bytes = block_size - within;
            if (bytes > size)
                bytes = size;
            buffer = format->scratch;
            if (TransferDisk(volume, FALSE, sector, 1, buffer))
                return 0;
            memcpy(buffer + within, source, bytes);
        }
        if (TransferDisk(volume, TRUE, sector, blocks, buffer))
            return 0;
        source += bytes;
        size -= bytes;
        sector += blocks;
        within = 0;
    }
    return 1;
}

static int FlushFormatDevice(void *context)
{
    struct DeviceFormat *format = context;

    return FlushJournalDevice(&format->volume);
}

static int CheckFormatExtent(void *context, uint64_t bytes)
{
    const struct DeviceFormat *format = context;

    return bytes == ((uint64_t)format->sectors << SECTORSIZE_SHIFT);
}

LONG FormatPartitionNTFS(const UBYTE *label, ULONG length)
{
    const UQUAD tail = NTFS_JOURNAL_TAIL_UNITS * NTFS_JOURNAL_SECTORS;
    const UQUAD max = NTFS_FORMAT_MAX_PARTITION_BYTES >> SECTORSIZE_SHIFT;
    struct DeviceFormat format = { .error = ERROR_UNKNOWN };
    struct NTFSFormatOutput output = {
        .context = &format, .write = WriteFormatDevice, .flush = FlushFormatDevice, .extend = CheckFormatExtent
    };
    struct DateStamp date;
    UQUAD when;
    char name[NTFS_FORMAT_MAX_LABEL + 1];
    UQUAD total, region, end;
    ULONG device_sectors;
    LONG err;

    if (!glob->disk_inhibited || glob->data || !IsListEmpty(&glob->sblist))
        return ERROR_OBJECT_IN_USE;
    if (!glob->disk_inserted)
        return ERROR_NO_DISK;
    if (!length || length > NTFS_FORMAT_MAX_LABEL || memchr(label, 0, length))
        return ERROR_INVALID_COMPONENT_NAME;
    memcpy(name, label, length);
    name[length] = 0;
    if (!NTFSFormatLabel(name))
        return ERROR_INVALID_COMPONENT_NAME;
    err = NTFSPartitionRange(&format.volume, &total);
    if (err)
        return err;
    if (total < (NTFS_FORMAT_MIN_BYTES >> SECTORSIZE_SHIFT) + tail)
        return ERROR_DISK_FULL;
    if ((format.volume.first_device_sector | total) & (NTFS_JOURNAL_SECTORS - 1))
        return ERROR_BAD_NUMBER;
    if (total > max)
        return ERROR_OBJECT_TOO_LARGE;
    region = total - tail;
    if (!ProbeFixedWriteMedia(&format.volume, &device_sectors))
        return ERROR_DISK_WRITE_PROTECTED;
    end = format.volume.first_device_sector + total;
    if (end > device_sectors ||
        ((glob->writecmd == CMD_WRITE || glob->readcmd == CMD_READ) &&
         end > (1ULL << (32 - SECTORSIZE_SHIFT))))
        return ERROR_SEEK_ERROR;

    DateStamp(&date);
    if (!DateStampToNTFS(&date, &when))
        return ERROR_BAD_NUMBER;
    output.time = AROS_LE2QUAD(when);
    output.serial = output.time ^ format.volume.first_device_sector ^ (IPTR)FindTask(NULL);
    output.buffer = AllocVec(NTFS_FORMAT_BUFFER_BYTES, MEMF_ANY);
    if (!output.buffer)
        return ERROR_NO_FREE_STORE;

    format.sectors = region + tail;
    err = FormatNTFS(&output, region << SECTORSIZE_SHIFT, name, format.volume.first_device_sector) ?
        0 : format.error;
    FreeVec(output.buffer);
    return err;
}
