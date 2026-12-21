/*
 * fat-handler - FAT12/16/32 filesystem handler
 *
 * Copyright (C) 2007-2026 The AROS Development Team
 * Copyright (C) 2006 Marek Szyprowski
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id$
 */

#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/dos.h>
#include <proto/timer.h>

#include <exec/types.h>
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <dos/filesystemids.h>
#include <dos/dosextens.h>

#include <clib/alib_protos.h>

#include <clib/macros.h>

#include <ctype.h>
#include <string.h>

#include <linklibs/fatbpb.h>
#include "fat_fs.h"
#include "fat_protos.h"

#define DEBUG DEBUG_MISC
#include "debug.h"

static const UBYTE default_oem_name[] = "MSWIN4.1";
static const UBYTE default_filsystype[] = "FAT16   ";

static const ULONG fat16_cluster_thresholds[] =
{
    8400,
    32680,
    262144,
    524288,
    1048576,
    0xFFFFFFFF
};

static const ULONG fat32_cluster_thresholds[] =
{
    16777216,
    33554432,
    67108864,
    0xFFFFFFFF
};

/* 01-01-1981 */
static const struct DateStamp unset_date_limit =
{
    1096,
    0,
    0
};

#ifndef ID_BUSY
#define ID_BUSY 0x42555359
#endif

static LONG GetVolumeIdentity(struct FSSuper *sb,
    struct VolumeIdentity *volume);
static void FreeFATSuper(struct FSSuper *s);

LONG ReadFATSuper(struct FSSuper *sb)
{
    struct Globals *glob = sb->glob;
    struct DosEnvec *de = BADDR(glob->fssm->fssm_Environ);
    LONG err = 0, td_err;
    ULONG bsize = de->de_SizeBlock * 4, id, ranges, range_shift;
    struct FATBootSector *boot;
    struct FATBPBInfo bpb;
    struct FATEBPB *ebpb;
    struct FATFSInfo *fsinfo;
    ULONG end;
    LONG i;
    struct DirHandle dh;
    struct DirEntry dir_entry;
    APTR block_ref;
    UBYTE *fat_block;
    BOOL validated_changes = FALSE, validated_ok = FALSE;

    D(bug("[fat] reading boot sector\n"));

    boot = AllocMem(bsize, MEMF_ANY);
    if (!boot)
        return ERROR_NO_FREE_STORE;

    sb->first_device_sector =
        de->de_BlocksPerTrack * de->de_Surfaces * de->de_LowCyl;

    /* Get a preliminary total-sectors value so we don't risk going outside
     * partition limits */
    sb->total_sectors =
        de->de_BlocksPerTrack * de->de_Surfaces * (de->de_HighCyl + 1)
        - sb->first_device_sector;

    D(bug("[fat] boot sector at sector %ld\n", sb->first_device_sector));

    /*
     * Read the boot sector. We go direct because we don't have a cache yet,
     * and can't create one until we know the sector size, which is held in
     * the boot sector. In practice it doesn't matter - we're going to use
     * this once and once only.
     */
    if ((td_err = AccessDisk(FALSE, sb->first_device_sector, 1, bsize,
        (UBYTE *) boot, glob)) != 0)
    {
        D(bug("[fat] couldn't read boot block (%ld)\n", td_err));
        FreeMem(boot, bsize);
        return ERROR_UNKNOWN;
    }

    D(bug("\tBoot sector:\n"));

    if (!FAT_ParseBPB((const UBYTE *)boot, bsize,
        (UQUAD)sb->total_sectors * bsize, &bpb))
    {
        D(bug("\tInvalid FAT Boot Sector\n"));
        FreeMem(boot, bsize);
        return ERROR_NOT_A_DOS_DISK;
    }

    /* Device and FAT sector numbers must use the same unit here. */
    if (bpb.sector_size != bsize)
    {
        FreeMem(boot, bsize);
        return ERROR_NOT_A_DOS_DISK;
    }

    sb->sectorsize = bpb.sector_size;
    sb->sectorsize_bits = log2(sb->sectorsize);
    D(bug("\tSectorSize = %ld\n", sb->sectorsize));
    D(bug("\tSectorSize Bits = %ld\n", sb->sectorsize_bits));

    sb->cluster_sectors = bpb.sectors_per_cluster;
    sb->clustersize = bpb.cluster_size;
    sb->clustersize_bits = log2(sb->clustersize);
    sb->cluster_sectors_bits = sb->clustersize_bits - sb->sectorsize_bits;

    D(bug("\tSectorsPerCluster = %ld\n", sb->cluster_sectors));
    D(bug("\tClusterSize = %ld\n", sb->clustersize));
    D(bug("\tClusterSize Bits = %ld\n", sb->clustersize_bits));
    D(bug("\tCluster Sectors Bits = %ld\n", sb->cluster_sectors_bits));

    sb->first_fat_sector = bpb.reserved_sectors;
    D(bug("\tFirst FAT Sector = %ld\n", sb->first_fat_sector));

    sb->fat_count = bpb.fat_count;
    D(bug("\tNumber of FATs = %d\n", sb->fat_count));

    sb->fat_size = bpb.fat_size;
    D(bug("\tFAT Size = %ld\n", sb->fat_size));
    D(bug("\tTotal Sectors = %ld\n", sb->total_sectors));

    sb->rootdir_sectors = bpb.root_dir_sectors;
    D(bug("\tRootDir Sectors = %ld\n", sb->rootdir_sectors));

    sb->data_sectors = bpb.data_sectors;
    D(bug("\tData Sectors = %ld\n", sb->data_sectors));

    sb->clusters_count = bpb.cluster_count;
    D(bug("\tClusters Count = %ld\n", sb->clusters_count));

    sb->first_rootdir_sector = bpb.first_root_dir_sector;
    D(bug("\tFirst RootDir Sector = %ld\n", sb->first_rootdir_sector));

    sb->first_data_sector = bpb.first_data_sector;
    D(bug("\tFirst Data Sector = %ld\n", sb->first_data_sector));

    end = 0xFFFFFFFF / sb->sectorsize;
    if ((sb->first_device_sector + sb->total_sectors - 1 > end)
        && (glob->readcmd == CMD_READ))
    {
        D(bug("\tDevice is too large\n"));
        ErrorMessage("Your device driver does not support 64-bit\n"
            "disk addressing, but it is needed to access\n"
            "the volume in device %s.\n\n"
            "In order to prevent data damage, access to\n"
            "this volume was blocked. Please upgrade\n"
            "your device driver.", "OK",
            (IPTR)(AROS_BSTR_ADDR(glob->devnode->dol_Name)));
        FreeMem(boot, bsize);
        return ERROR_UNKNOWN;
    }

    /* Scaled with the volume: a big directory written file by file spreads
     * over many ranges, and a lookup misses on every one of them once they
     * do not all fit (LRU against a sequential scan) */
    ranges = Cache_RangeCount((UQUAD)sb->total_sectors * bsize,
        sb->sectorsize, &range_shift);
    sb->cache = Cache_CreateCache(glob, ranges, ranges, sb->sectorsize,
        range_shift, SysBase, DOSBase);
    if (sb->cache == NULL)
    {
        err = IoErr();
        FreeMem(boot, bsize);
        return err;
    }

    if (bpb.dos_type == ID_FAT12_DISK)
    {
        D(bug("\tFAT12 filesystem detected\n"));
        sb->type = 12;
        sb->eoc_mark = 0x0FFF;
        sb->func_get_fat_entry = GetFat12Entry;
        sb->func_set_fat_entry = SetFat12Entry;
    }
    else if (bpb.dos_type == ID_FAT16_DISK)
    {
        D(bug("\tFAT16 filesystem detected\n"));
        sb->type = 16;
        sb->eoc_mark = 0xFFFF;
        sb->func_get_fat_entry = GetFat16Entry;
        sb->func_set_fat_entry = SetFat16Entry;
    }
    else
    {
        D(bug("\tFAT32 filesystem detected\n"));
        sb->type = 32;
        sb->eoc_mark = 0x0FFFFFFF;
        sb->func_get_fat_entry = GetFat32Entry;
        sb->func_set_fat_entry = SetFat32Entry;
    }

    /* Set up the FAT cache and load the first blocks */
    sb->fat_cachesize = 4096;
    sb->fat_cachesize_bits = log2(sb->fat_cachesize);
    sb->fat_cache_block = 0xffffffff;

    sb->fat_blocks_count =
        MIN(sb->fat_size, sb->fat_cachesize >> sb->sectorsize_bits);
    sb->fat_blocks = AllocVecPooled(glob->mempool,
        sizeof(APTR) * sb->fat_blocks_count);
    sb->fat_buffers = AllocVecPooled(glob->mempool,
        sizeof(APTR) * sb->fat_blocks_count);
    if (sb->fat_blocks == NULL || sb->fat_buffers == NULL)
    {
        err = ERROR_NO_FREE_STORE;
        FreeVecPooled(glob->mempool, sb->fat_blocks);
        FreeVecPooled(glob->mempool, sb->fat_buffers);
        FreeMem(boot, bsize);
        return err;
    }
    glob->sb = sb;

    if (sb->type != 32)
    {
        /* Set up volume ID */
        sb->volume_id = AROS_LE2LONG(boot->ebpbs.ebpb.bs_volid);

        /* Location of root directory */
        sb->rootdir_cluster = 0;
        sb->rootdir_sector = sb->first_rootdir_sector;
        ebpb = &boot->ebpbs.ebpb;
    }
    else
    {
        /* Set up volume ID */
        sb->volume_id = AROS_LE2LONG(boot->ebpbs.ebpb32.ebpb.bs_volid);

        /* Location of root directory */
        sb->rootdir_cluster =
            AROS_LE2LONG(boot->ebpbs.ebpb32.bpb_root_cluster);
        sb->rootdir_sector = 0;
        ebpb = &boot->ebpbs.ebpb32.ebpb;
    }

    D(bug("[fat] rootdir at cluster %ld sector %ld\n", sb->rootdir_cluster,
        sb->rootdir_sector));

    /* Initialise the root directory if this is a newly formatted volume */
    if (glob->formatting)
    {
        /* Clear all FAT sectors */
        for (i = 0; err == 0 && i < sb->fat_size * 2; i++)
        {
            block_ref = Cache_GetBlock(sb->cache,
                sb->first_device_sector + sb->first_fat_sector + i,
                &fat_block);
            if (block_ref != NULL)
            {
                /* FIXME: Handle IO errors on cache read! */
                SetMem(fat_block, 0, bsize);
                if (i == 0 || i == sb->fat_size)
                {
                    /* Initialise the reserved entries in both FAT copies. */
                    if (sb->type == 32)
                        *(UQUAD *) fat_block =
                            AROS_QUAD2LE(0x0FFFFFFF0FFFFFF8);
                    else if (sb->type == 16)
                        *(ULONG *) fat_block = AROS_LONG2LE(0xFFFFFFF8);
                    else
                        *(ULONG *) fat_block = AROS_LONG2LE(0x00FFFFF8);
                }
                Cache_MarkBlockDirty(sb->cache, block_ref);
                Cache_FreeBlock(sb->cache, block_ref);
            }
            else
                err = IoErr();
        }

        if (err == 0)
        {
            /* Allocate first cluster of the root directory */
            if (sb->type == 32)
                AllocCluster(sb, sb->rootdir_cluster);

            /* Get a handle on the root directory */
            InitDirHandle(sb, 0, &dh, FALSE, glob);
        }

        /* Clear all entries in the root directory */
        for (i = 0; err == 0 && GetDirEntry(&dh, i, &dir_entry, glob) == 0;
            i++)
        {
            SetMem(&dir_entry.e.entry, 0, sizeof(struct FATDirEntry));
            err = UpdateDirEntry(&dir_entry, glob);
        }

        if (err == 0)
        {
            err = SetVolumeName(sb, ebpb->bs_vollab, FAT_MAX_SHORT_NAME);

            ReleaseDirHandle(&dh, glob);
            glob->formatting = FALSE;
            D(bug("\tRoot dir created.\n"));
        }

        if (err == 0)
        {
            /* Check everything is really written to disk before we proceed */
            if (!Cache_Flush(sb->cache))
                err = IoErr();
            else if (MarkVolumeClean(glob) && !Cache_Flush(sb->cache))
                err = IoErr();
        }
    }

    /* A volume that was not cleanly written the last time it was mounted
     * is checked and repaired before anything follows a cluster chain.
     * A write protected medium cannot be repaired: its repairs would stay
     * dirty in the cache, so it is mounted as it is. */
    if (err == 0 && !IsVolumeClean(sb) && glob->disk_writeprotected)
    {
        D(bug("[fat] volume not cleanly unmounted, but write protected\n"));
    }
    else if (err == 0 && !IsVolumeClean(sb))
    {
        BOOL complete = FALSE;
        LONG verr;

        D(bug("[fat] volume was not cleanly unmounted, validating\n"));

        verr = ValidateVolume(sb, &validated_changes, &complete);
        if (verr == ERROR_NOT_A_DOS_DISK)
        {
            D(bug("[fat] root directory unusable\n"));
            FreeMem(boot, bsize);
            FreeFATSuper(sb);
            return verr;
        }

        if (complete)
            validated_ok = TRUE;
        else
        {
            /* Leave the bit clear so the next mount tries again */
            D(bug("[fat] validation incomplete (%ld)\n", verr));
            sb->needs_validation = TRUE;
        }
    }

    if (GetVolumeIdentity(sb, &(sb->volume)) != 0)
    {
        LONG i;
        UBYTE *uu = (void *)&sb->volume_id;

        /* No volume name entry, so construct name from serial number */
        for (i = 1; i < 10;)
        {
            int d;

            if (i == 5)
                sb->volume.name[i++] = '-';

            d = (*uu) & 0x0f;
            sb->volume.name[i++] = (d < 10) ? '0' + d : 'A' - 10 + d;
            d = ((*uu) & 0xf0) >> 4;
            sb->volume.name[i++] = (d < 10) ? '0' + d : 'A' - 10 + d;

            uu++;
        }

        sb->volume.name[i] = '\0';
        sb->volume.name[0] = 9;
    }

    /* Many FAT volumes do not have a creation date set, with the result
     * that two volumes with the same name are likely to be indistinguishable
     * on the DOS list. To work around this problem, we set the ds_Tick field
     * of such volumes' dol_VolumeDate timestamp to a pseudo-random value based
     * on the serial number. Since there are 3000 ticks in a minute, we use an
     * 11-bit hash value in the range 0 to 2047.
     */
    if (CompareDates(&sb->volume.create_time, &unset_date_limit) > 0)
    {
        id = sb->volume_id;
        sb->volume.create_time.ds_Days = 0;
        sb->volume.create_time.ds_Minute = 0;
        sb->volume.create_time.ds_Tick = (id >> 22 ^ id >> 11 ^ id) & 0x7FF;
        D(bug("[fat] Set hash time to %ld ticks\n",
            sb->volume.create_time.ds_Tick));
    }

    /* Get initial number of free clusters */
    sb->free_clusters = -1;
    sb->next_cluster = -1;
    if (sb->type == 32)
    {
        sb->fsinfo_block = Cache_GetBlock(sb->cache, sb->first_device_sector
            + AROS_LE2WORD(boot->ebpbs.ebpb32.bpb_fs_info),
            (UBYTE **) &fsinfo);
        if (sb->fsinfo_block != NULL)
        {
            if (fsinfo->lead_sig == AROS_LONG2LE(FSI_LEAD_SIG)
                && fsinfo->struct_sig == AROS_LONG2LE(FSI_STRUCT_SIG)
                && fsinfo->trail_sig == AROS_LONG2LE(FSI_TRAIL_SIG))
            {
                sb->free_clusters = AROS_LE2LONG(fsinfo->free_count);
                sb->next_cluster = AROS_LE2LONG(fsinfo->next_free);
                D(bug("[fat] valid FATFSInfo block found\n"));
                sb->fsinfo_buffer = fsinfo;
            }
            else
                Cache_FreeBlock(sb->cache, sb->fsinfo_block);
        }
    }
    /* Don't trust a stored free count after the FAT was repaired */
    if (validated_changes)
    {
        sb->free_clusters = -1;
        sb->next_cluster = -1;
    }
    if (sb->free_clusters == -1)
        CountFreeClusters(sb);
    if (sb->next_cluster == -1)
        sb->next_cluster = 2;
    if (validated_changes && sb->fsinfo_buffer != NULL)
    {
        sb->fsinfo_buffer->free_count = AROS_LONG2LE(sb->free_clusters);
        sb->fsinfo_buffer->next_free = AROS_LONG2LE(sb->next_cluster);
        Cache_MarkBlockDirty(sb->cache, sb->fsinfo_block);
    }

    /* Everything is consistent now: get it on disk and say so */
    if (validated_ok && err == 0)
    {
        if (!Cache_Flush(sb->cache))
            sb->needs_validation = TRUE;
        else
        {
            sb->volume_dirty = TRUE;
            if (MarkVolumeClean(glob) && !Cache_Flush(sb->cache))
                sb->needs_validation = TRUE;
        }
    }

    FreeMem(boot, bsize);
    if (err != 0)
        FreeFATSuper(sb);
    else
    {
        D(bug("\tFAT Filesystem successfully detected.\n"));
        D(bug("\tFree Clusters = %ld\n", sb->free_clusters));
        D(bug("\tNext Free Cluster = %ld\n", sb->next_cluster));
    }

    return err;
}

static LONG GetVolumeIdentity(struct FSSuper *sb,
    struct VolumeIdentity *volume)
{
    struct Globals *glob = sb->glob;
    struct DirHandle dh;
    struct DirEntry de;
    LONG err;
    int i;

    D(bug("[fat] searching root directory for volume name\n"));

    /* Search the directory for the volume ID entry. It would've been nice to
     * just use GetNextDirEntry but I didn't want a flag or something to tell
     * it not to skip the volume name */
    InitDirHandle(sb, sb->rootdir_cluster, &dh, FALSE, glob);

    while ((err = GetDirEntry(&dh, dh.cur_index + 1, &de, glob)) == 0)
    {

        /* Match the volume ID entry */
        if ((de.e.entry.attr & ATTR_VOLUME_ID_MASK) == ATTR_VOLUME_ID
            && de.e.entry.name[0] != 0xe5)
        {
            D(bug("[fat] found volume id entry %ld\n", dh.cur_index));

            /* Copy the name in. 'volume->name' is a BSTR */
            volume->name[1] = de.e.entry.name[0];
            for (i = 1; i < FAT_MAX_SHORT_NAME; i++)
            {
                if (volume->name[i] == ' ')
                    volume->name[i + 1] = de.e.entry.name[i];
                else
                    volume->name[i + 1] = tolower(de.e.entry.name[i]);
            }

            for (i = 10; volume->name[i + 1] == ' '; i--);
            volume->name[i + 2] = '\0';
            volume->name[0] = strlen(&(volume->name[1]));

            /* Get the volume creation date too */
            ConvertFATDate(de.e.entry.create_date, de.e.entry.create_time,
                &volume->create_time, glob);

            D(bug("[fat] volume name is '%s'\n", &(volume->name[1])));

            break;
        }

        /* Bail out if we hit the end of the dir */
        if (de.e.entry.name[0] == 0x00)
        {
            D(bug("[fat] found end-of-directory marker,"
                " volume name entry not found\n"));
            err = ERROR_OBJECT_NOT_FOUND;
            break;
        }
    }

    ReleaseDirHandle(&dh, glob);
    return err;
}

LONG FormatFATVolume(const UBYTE *name, UWORD len, ULONG dostype, struct Globals *glob)
{
    struct DosEnvec *de = BADDR(glob->fssm->fssm_Environ);
    LONG td_err;
    ULONG bsize = de->de_SizeBlock * 4;
    struct FATBootSector *boot;
    struct FATEBPB *ebpb;
    struct FATFSInfo *fsinfo;
    UWORD type, i, root_entries_count;
    struct EClockVal eclock;
    ULONG sectors_per_cluster = 0, sector_count, first_fat_sector,
        fat_size, root_dir_sectors, first_device_sector, temp1, temp2;

    /* Decide on FAT type based on number of sectors */
    sector_count = (de->de_HighCyl - de->de_LowCyl + 1)
        * de->de_Surfaces * de->de_BlocksPerTrack;
    if (dostype == ID_FAT32_DISK)
        type = 32;
    else if (sector_count < 4085)
        type = 12;
    else if (sector_count < 1024 * 1024)
        type = 16;
    else
        type = 32;

    D(bug("[fat] writing boot sector\n"));

    /* Decide on cluster size and root dir entries */
    first_fat_sector = 1;
    if (type == 12)
    {
        if (sector_count == 1440)
        {
            sectors_per_cluster = 2;
            root_entries_count = 112;
        }
        else if (sector_count == 2880)
        {
            sectors_per_cluster = 1;
            root_entries_count = 224;
        }
        else if (sector_count == 5760)
        {
            sectors_per_cluster = 2;
            root_entries_count = 240;
        }
        else
        {
            /* We only support some common 3.5" floppy formats */
            return ERROR_NOT_IMPLEMENTED;
        }
    }
    else if (type == 16)
    {
        for (i = 0; fat16_cluster_thresholds[i] < sector_count; i++);
        sectors_per_cluster = 1 << i;
        root_entries_count = 512;
    }
    else
    {
        for (i = 0; fat32_cluster_thresholds[i] < sector_count; i++);
        sectors_per_cluster = 8 << i;
        root_entries_count = 0;
        first_fat_sector = 32;
    }

    D(bug("\tFirst FAT Sector = %ld\n", first_fat_sector));

    /* Determine FAT size */
    root_dir_sectors = (root_entries_count * 32 + (bsize - 1)) / bsize;
    if (type == 32)
    {
        if (sector_count <= first_fat_sector || bsize < 512)
            return ERROR_DISK_FULL;
        while ((UQUAD)sectors_per_cluster * bsize > 64 * 1024 && sectors_per_cluster > 1)
            sectors_per_cluster >>= 1;
        /* FAT type is determined by the data-cluster count, not the label
         * in the BPB. Small ESPs need smaller clusters than our large-volume
         * defaults. Include both FATs and the two reserved FAT entries. */
        for (;;)
        {
            UQUAD numerator = (UQUAD)(sector_count - first_fat_sector) * 4 +
                8 * sectors_per_cluster;
            UQUAD denominator = (UQUAD)bsize * sectors_per_cluster + 8;
            fat_size = (numerator + denominator - 1) / denominator;
            if (2 * fat_size < sector_count - first_fat_sector &&
                (sector_count - first_fat_sector - 2 * fat_size) /
                    sectors_per_cluster >= 65525)
                break;
            if (sectors_per_cluster == 1)
                return ERROR_DISK_FULL;
            sectors_per_cluster >>= 1;
        }
        if ((sector_count - first_fat_sector - 2 * fat_size) /
                sectors_per_cluster > 0x0ffffff5UL)
            return ERROR_DISK_FULL;
    }
    else
    {
        temp1 = sector_count - (first_fat_sector + root_dir_sectors);
        temp2 = 256 * sectors_per_cluster + 2;
        fat_size = (temp1 + temp2 - 1) / temp2;
    }

    boot = AllocMem(bsize, MEMF_CLEAR);
    if (!boot)
        return ERROR_NO_FREE_STORE;

    /* Install x86 infinite loop boot code to keep major OSes happy */
    boot->bs_jmp_boot[0] = 0xEB;
    boot->bs_jmp_boot[1] = 0xFE;
    boot->bs_jmp_boot[2] = 0x90;

    CopyMem(default_oem_name, boot->bs_oem_name, 8);

    boot->bpb_bytes_per_sect = AROS_WORD2LE(bsize);
    boot->bpb_sect_per_clust = sectors_per_cluster;

    boot->bpb_rsvd_sect_count = AROS_WORD2LE(first_fat_sector);

    boot->bpb_num_fats = 2;

    boot->bpb_root_entries_count = AROS_WORD2LE(root_entries_count);

    if (sector_count < 0x10000 && type != 32)
        boot->bpb_total_sectors_16 = AROS_WORD2LE(sector_count);
    else
        boot->bpb_total_sectors_32 = AROS_LONG2LE(sector_count);

    boot->bpb_media = 0xF8;

    boot->bpb_sect_per_track = AROS_WORD2LE(de->de_BlocksPerTrack);
    boot->bpb_num_heads = AROS_WORD2LE(de->de_Surfaces);
    first_device_sector =
        de->de_BlocksPerTrack * de->de_Surfaces * de->de_LowCyl;
    boot->bpb_hidden_sect = AROS_LONG2LE(first_device_sector);

    if (type == 32)
    {
        boot->ebpbs.ebpb32.bpb_fat_size_32 = AROS_LONG2LE(fat_size);
        boot->ebpbs.ebpb32.bpb_root_cluster = AROS_LONG2LE(2);
        boot->ebpbs.ebpb32.bpb_fs_info = AROS_WORD2LE(1);
        boot->ebpbs.ebpb32.bpb_back_bootsec = AROS_WORD2LE(6);
        ebpb = &boot->ebpbs.ebpb32.ebpb;
    }
    else
    {
        boot->bpb_fat_size_16 = AROS_WORD2LE(fat_size);
        ebpb = &boot->ebpbs.ebpb;
    }

    ebpb->bs_drvnum = 0x80;
    ebpb->bs_bootsig = 0x29;

    /* Generate a pseudo-random serial number. Not the original algorithm,
     * but it shouldn't matter */
    ReadEClock(&eclock);
    ebpb->bs_volid = AROS_LONG2LE(FastRand(eclock.ev_lo ^ eclock.ev_hi));

    /* Copy volume name in */
    for (i = 0; i < FAT_MAX_SHORT_NAME; i++)
        if (i < len)
            ebpb->bs_vollab[i] = toupper(name[i]);
        else
            ebpb->bs_vollab[i] = ' ';

    CopyMem(default_filsystype, ebpb->bs_filsystype, 8);
    if (type != 16)
    {
        if (type == 32)
            ebpb->bs_filsystype[3] = '3';
        ebpb->bs_filsystype[4] = '2';
    }

    boot->bpb_signature[0] = 0x55;
    boot->bpb_signature[1] = 0xaa;

    /* Write the boot sector */

    D(bug("[fat] boot sector at sector %ld\n", first_device_sector));

    if ((td_err = AccessDisk(TRUE, first_device_sector, 1, bsize,
        (UBYTE *) boot, glob)) != 0)
    {
        D(bug("[fat] couldn't write boot block (%ld)\n", td_err));
        FreeMem(boot, bsize);
        return ERROR_UNKNOWN;
    }

    /* Write back-up boot sector and FS info sector */
    if (type == 32)
    {
        if ((td_err = AccessDisk(TRUE, first_device_sector + 6, 1, bsize,
            (UBYTE *) boot, glob)) != 0)
        {
            D(bug("[fat] couldn't write back-up boot block (%ld)\n", td_err));
            FreeMem(boot, bsize);
            return ERROR_UNKNOWN;
        }

        fsinfo = (APTR) boot;
        SetMem(fsinfo, 0, bsize);

        fsinfo->lead_sig = AROS_LONG2LE(FSI_LEAD_SIG);
        fsinfo->struct_sig = AROS_LONG2LE(FSI_STRUCT_SIG);
        fsinfo->trail_sig = AROS_LONG2LE(FSI_TRAIL_SIG);
        fsinfo->free_count = AROS_LONG2LE(0xFFFFFFFF);
        fsinfo->next_free = AROS_LONG2LE(0xFFFFFFFF);

        if ((td_err = AccessDisk(TRUE, first_device_sector + 1, 1, bsize,
            (UBYTE *) fsinfo, glob)) != 0)
        {
            D(bug("[fat] couldn't write back-up boot block (%ld)\n", td_err));
            FreeMem(boot, bsize);
            return ERROR_UNKNOWN;
        }
    }

    FreeMem(boot, bsize);

    glob->formatting = TRUE;

    return 0;
}

LONG SetVolumeName(struct FSSuper *sb, UBYTE *name, UWORD len)
{
    struct Globals *glob = sb->glob;
    struct DirHandle dh;
    struct DirEntry de;
    LONG err, td_err;
    int i;
    struct DosEnvec *dosenv = BADDR(glob->fssm->fssm_Environ);
    ULONG bsize = dosenv->de_SizeBlock * 4;
    struct FATBootSector *boot;

    /* Truncate name if necessary */
    if (len > FAT_MAX_SHORT_NAME)
        len = FAT_MAX_SHORT_NAME;

    /* Read boot block */
    boot = AllocMem(bsize, MEMF_ANY);
    if (!boot)
        return ERROR_NO_FREE_STORE;

    if ((td_err = AccessDisk(FALSE, sb->first_device_sector, 1, bsize,
        (UBYTE *) boot, glob)) != 0)
    {
        D(bug("[fat] couldn't read boot block (%ld)\n", td_err));
        FreeMem(boot, bsize);
        return ERROR_UNKNOWN;
    }

    D(bug("[fat] searching root directory for volume name\n"));

    /* Search the directory for the volume ID entry. It would've been nice to
     * just use GetNextDirEntry but I didn't want a flag or something to tell
     * it not to skip the volume name */
    InitDirHandle(sb, 0, &dh, FALSE, glob);

    while ((err = GetDirEntry(&dh, dh.cur_index + 1, &de, glob)) == 0)
    {

        /* Match the volume ID entry */
        if ((de.e.entry.attr & ATTR_VOLUME_ID_MASK) == ATTR_VOLUME_ID
            && de.e.entry.name[0] != 0xe5)
        {
            D(bug("[fat] found volume id entry %ld\n", dh.cur_index));
            err = 0;
            break;
        }

        /* Bail out if we hit the end of the dir */
        if (de.e.entry.name[0] == 0x00)
        {
            D(bug("[fat] found end-of-directory marker,"
                " volume name entry not found\n"));
            err = ERROR_OBJECT_NOT_FOUND;
            break;
        }
    }

    /* Create a new volume ID entry if there wasn't one */
    if (err == ERROR_OBJECT_NOT_FOUND)
    {
        err = AllocDirEntry(&dh, 0, &de, glob);
        if (err == 0)
            FillDirEntry(&de, ATTR_VOLUME_ID, 0, glob);
    }

    /* Copy the name in */
    if (err == 0)
    {
        for (i = 0; i < FAT_MAX_SHORT_NAME; i++)
            if (i < len)
                de.e.entry.name[i] = toupper(name[i]);
            else
                de.e.entry.name[i] = ' ';

        if ((err = UpdateDirEntry(&de, glob)) != 0)
        {
            D(bug("[fat] couldn't change volume name\n"));
            goto rename_cleanup;
        }
    }

    if (err != 0)
        goto rename_cleanup;

    /* Copy name to boot block as well, and save */
    if (sb->type == 32)
        CopyMem(de.e.entry.name, boot->ebpbs.ebpb32.ebpb.bs_vollab,
            FAT_MAX_SHORT_NAME);
    else
        CopyMem(de.e.entry.name, boot->ebpbs.ebpb.bs_vollab,
            FAT_MAX_SHORT_NAME);

    /* The root entry has already changed, even if the boot write fails. */
    sb->volume.name[0] = len;
    if (len != 0)
        sb->volume.name[1] = toupper(name[0]);
    for (i = 1; i < len; i++)
        sb->volume.name[i + 1] = tolower(name[i]);
    sb->volume.name[len + 1] = '\0';

    if ((td_err = AccessDisk(TRUE, sb->first_device_sector, 1, bsize,
        (UBYTE *) boot, glob)) != 0)
    {
        err = ERROR_UNKNOWN;
        goto rename_cleanup;
    }

    D(bug("[fat] new volume name is '%s'\n", &(sb->volume.name[1])));

rename_cleanup:
    FreeMem(boot, bsize);
    ReleaseDirHandle(&dh, glob);
    return err;
}

static void FreeFATSuper(struct FSSuper *sb)
{
    struct Globals *glob = sb->glob;
    D(bug("\tRemoving Super Block from memory\n"));
    Cache_DestroyCache(sb->cache);
    FreeVecPooled(glob->mempool, sb->fat_buffers);
    sb->fat_buffers = NULL;
    FreeVecPooled(glob->mempool, sb->fat_blocks);
    sb->fat_blocks = NULL;
}

void FillDiskInfo(struct InfoData *id, struct Globals *glob)
{
    struct DosEnvec *de = BADDR(glob->fssm->fssm_Environ);

    id->id_NumSoftErrors = 0;
    id->id_UnitNumber = glob->fssm->fssm_Unit;
    id->id_DiskState = glob->disk_writeprotected
        ? ID_WRITE_PROTECTED : ID_VALIDATED;

    if (glob->sb)
    {
        id->id_NumBlocks = glob->sb->total_sectors;
        id->id_NumBlocksUsed = glob->sb->total_sectors
            - (glob->sb->free_clusters << glob->sb->cluster_sectors_bits);
        id->id_BytesPerBlock = glob->sb->sectorsize;

        id->id_DiskType = ID_DOS_DISK;

        id->id_VolumeNode = MKBADDR(glob->sb->doslist);
        id->id_InUse = (IsListEmpty(&glob->sb->info->locks)
            && IsListEmpty(&glob->sb->info->notifies)) ? DOSFALSE : DOSTRUE;
    }

    else
    {
        id->id_NumBlocks = de->de_Surfaces * de->de_BlocksPerTrack
            * (de->de_HighCyl + 1 - de->de_LowCyl) / de->de_SectorPerBlock;
        id->id_NumBlocksUsed = id->id_NumBlocks;
        id->id_BytesPerBlock = de->de_SizeBlock << 2;

        if (glob->disk_inhibited != 0)
            id->id_DiskType = ID_BUSY;
        else if (glob->disk_inserted)
            id->id_DiskType = ID_NOT_REALLY_DOS;        //ID_UNREADABLE_DISK;
        else
            id->id_DiskType = ID_NO_DISK_PRESENT;

        id->id_VolumeNode = BNULL;
        id->id_InUse = DOSFALSE;
    }
}

static void SendVolumePacket(struct DosList *vol, ULONG action,
    struct Globals *glob)
{
    struct DosPacket *dospacket;

    dospacket = AllocDosObject(DOS_STDPKT, TAG_DONE);
    dospacket->dp_Type = ACTION_DISK_CHANGE;
    dospacket->dp_Arg1 = ID_FAT_DISK;
    dospacket->dp_Arg2 = (IPTR) vol;
    dospacket->dp_Arg3 = action;
    dospacket->dp_Port = NULL;

    PutMsg(glob->ourport, dospacket->dp_Link);
}

void DoDiskInsert(struct Globals *glob)
{
    struct FSSuper *sb;
    ULONG err;
    struct DosList *dl;
    struct VolumeInfo *vol_info = NULL;
    struct GlobalLock *global_lock;
    struct ExtFileLock *ext_lock;
    struct MinNode *lock_node;
    APTR pool;
    struct NotifyNode *nn;
    struct DosList *newvol = NULL;

    if (glob->sb == NULL
        && (sb = AllocVecPooled(glob->mempool, sizeof(struct FSSuper))))
    {
        SetMem(sb, 0, sizeof(struct FSSuper));

        sb->glob = glob;
        err = ReadFATSuper(sb);
        if (err == 0)
        {

            /* Scan volume list for a matching volume (would be better to
             * match by serial number) */
            /* This is only a lookup. A desktop scanner may hold a shared
             * DosList lock while waiting for our disk-info reply; taking
             * an exclusive lock here would deadlock that scan. */
            dl = LockDosList(LDF_VOLUMES | LDF_READ);
            dl = FindDosEntry(dl, sb->volume.name + 1, LDF_VOLUMES);
            UnLockDosList(LDF_VOLUMES | LDF_READ);

            if (dl != NULL &&
                CompareDates(&dl->dol_misc.dol_volume.dol_VolumeDate,
                    &sb->volume.create_time) != 0)
                dl = NULL;

            if (dl != NULL)
            {
                dl->dol_Task = glob->ourport;
                sb->doslist = dl;

                D(bug("\tFound old volume.\n"));

                vol_info = BADDR(dl->dol_misc.dol_volume.dol_LockList);

#if 0    /* No point until we match volumes by serial number */
                /* Update name */
#ifdef AROS_FAST_BPTR
                /* ReadFATSuper() sets a null byte after the
                 * string, so this should be fine */
                CopyMem(sb->volume.name + 1, dl->dol_Name,
                    sb->volume.name[0] + 1);
#else
                CopyMem(sb->volume.name, dl->dol_Name,
                    sb->volume.name[0] + 2);
#endif
#endif

                /* Patch locks and notifications to match this handler
                 * instance */
                ForeachNode(&vol_info->locks, global_lock)
                {
                    ForeachNode(&global_lock->locks, lock_node)
                    {
                        ext_lock = LOCKFROMNODE(lock_node);
                        D(bug("[fat] Patching adopted lock %p. old port = %p,"
                            " new port = %p\n", ext_lock,
                            ext_lock->fl_Task, glob->ourport));
                        ext_lock->fl_Task = glob->ourport;
                        ext_lock->sb = sb;
                        ext_lock->ioh.sb = sb;
                    }
                }

                ForeachNode(&vol_info->root_lock.locks, lock_node)
                {
                    ext_lock = LOCKFROMNODE(lock_node);
                    D(bug("[fat] Patching adopted ROOT lock %p. old port = %p,"
                        " new port = %p\n", ext_lock, ext_lock->fl_Task,
                        glob->ourport));
                    ext_lock->fl_Task = glob->ourport;
                    ext_lock->sb = sb;
                    ext_lock->ioh.sb = sb;
                }

                ForeachNode(&vol_info->notifies, nn)
                    nn->nr->nr_Handler = glob->ourport;
            }
            else
            {
                D(bug("\tCreating new volume.\n"));

                /* Create transferable core volume info */
                pool =
                    CreatePool(MEMF_PUBLIC, DEF_POOL_SIZE,
                    DEF_POOL_THRESHOLD);
                if (pool != NULL)
                {
                    vol_info =
                        AllocVecPooled(pool, sizeof(struct VolumeInfo));
                    if (vol_info != NULL)
                    {
                        vol_info->mem_pool = pool;
                        vol_info->id = sb->volume_id;
                        NEWLIST(&vol_info->locks);
                        NEWLIST(&vol_info->notifies);

                        vol_info->root_lock.dir_cluster = FAT_ROOTDIR_MARK;
                        vol_info->root_lock.dir_entry = FAT_ROOTDIR_MARK;
                        vol_info->root_lock.access = SHARED_LOCK;
                        vol_info->root_lock.first_cluster = 0;
                        vol_info->root_lock.attr = ATTR_DIRECTORY;
                        vol_info->root_lock.size = 0;
                        CopyMem(sb->volume.name, vol_info->root_lock.name,
                            sb->volume.name[0] + 1);
                        NEWLIST(&vol_info->root_lock.locks);
                    }

                    if ((newvol =
                        AllocVecPooled(pool, sizeof(struct DosList))))
                    {
                        newvol->dol_Next = BNULL;
                        newvol->dol_Type = DLT_VOLUME;
                        newvol->dol_Task = glob->ourport;
                        newvol->dol_Lock = BNULL;

                        CopyMem(&sb->volume.create_time,
                            &newvol->dol_misc.dol_volume.dol_VolumeDate,
                            sizeof(struct DateStamp));

                        newvol->dol_misc.dol_volume.dol_LockList =
                            MKBADDR(vol_info);

                        newvol->dol_misc.dol_volume.dol_DiskType =
                            (sb->type == 12) ? ID_FAT12_DISK :
                            (sb->type == 16) ? ID_FAT16_DISK :
                            (sb->type == 32) ? ID_FAT32_DISK :
                            ID_FAT12_DISK;

                        if ((newvol->dol_Name = MKBADDR(
                            AllocVecPooled(pool, FAT_MAX_SHORT_NAME + 2))))
                        {
#ifdef AROS_FAST_BPTR
                            /* ReadFATSuper() sets a null byte after the
                             * string, so this should be fine */
                            CopyMem(sb->volume.name + 1, newvol->dol_Name,
                                sb->volume.name[0] + 1);
#else
                            CopyMem(sb->volume.name,
                                BADDR(newvol->dol_Name),
                                sb->volume.name[0] + 2);
#endif

                            sb->doslist = newvol;
                        }
                    }
                    if (vol_info == NULL || newvol == NULL || sb->doslist == NULL)
                    {
                        DeletePool(pool);
                        vol_info = NULL;
                        newvol = NULL;
                        sb->doslist = NULL;
                    }
                }
            }

            if (vol_info == NULL || sb->doslist == NULL)
            {
                glob->sb = NULL;
                FreeFATSuper(sb);
                FreeVecPooled(glob->mempool, sb);
                SendEvent(IECLASS_DISKINSERTED, glob);
                return;
            }
            sb->info = vol_info;
            glob->last_num = -1;

            if (dl != NULL)
                SendEvent(IECLASS_DISKINSERTED, glob);
            else
                SendVolumePacket(newvol, ACTION_VOLUME_ADD, glob);

            D(bug("\tDisk successfully initialised\n"));

            return;
        }

        if (glob->sb == sb)
            glob->sb = NULL;
        FreeVecPooled(glob->mempool, sb);
    }

    SendEvent(IECLASS_DISKINSERTED, glob);

    return;
}

BOOL AttemptDestroyVolume(struct FSSuper *sb)
{
    struct Globals *glob = sb->glob;
    BOOL destroyed = FALSE;

    D(bug("[fat] Attempting to destroy volume\n"));

    /* Check if the volume can be removed */
    if (IsListEmpty(&sb->info->locks) && IsListEmpty(&sb->info->notifies))
    {
        D(bug("\tRemoving volume completely\n"));

        if (sb == glob->sb)
            glob->sb = NULL;
        else
            Remove((struct Node *)sb);

        SendVolumePacket(sb->doslist, ACTION_VOLUME_REMOVE, glob);

        FreeFATSuper(sb);
        FreeVecPooled(glob->mempool, sb);
        destroyed = TRUE;
    }

    return destroyed;
}

void DoDiskRemove(struct Globals *glob)
{

    if (glob->sb)
    {
        struct FSSuper *sb = glob->sb;

        if (!AttemptDestroyVolume(sb))
        {
            sb->doslist->dol_Task = NULL;
            glob->sb = NULL;
            D(bug("\tMoved in-memory super block to spare list. "
                "Waiting for locks and notifications to be freed\n"));
            AddTail((struct List *)&glob->sblist, (struct Node *)sb);
            SendEvent(IECLASS_DISKREMOVED, glob);
        }
    }
}
