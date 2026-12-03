/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 *
 * Bounded redo log for an explicitly provisioned volume. Version 4 reserves
 * one old/new image pair for each metadata page. A shared descriptor and
 * token publish the whole transaction. Version 3 uses one pair.
 * A v4 owner requires the formatter's fixed runs and single-leaf root index.
 * Expanding the root from another OS can take it outside this write profile.
 */

#include <dos/dos.h>
#include <proto/exec.h>
#include <string.h>

#include "ntfs_fs.h"
#include "ntfs_protos.h"
#include "ntfs_record.h"
#include "journal.h"

#define JOURNAL_V3_DESCRIPTOR "AROSTXN3"
#define JOURNAL_DESCRIPTOR "AROSTXN4"
#define JOURNAL_TOKEN 0xa5

/* The descriptor has the same volume identity prefix as the owner unit. */
#define JOURNAL_MASK_OFFSET 32u
#define JOURNAL_ENTRIES_OFFSET 40u
#define JOURNAL_ENTRY_BYTES 16u
#define JOURNAL_DESCRIPTOR_CRC (JOURNAL_ENTRIES_OFFSET + JOURNAL_PAGES * JOURNAL_ENTRY_BYTES)
#define JOURNAL_PAGE_MASK ((1u << JOURNAL_PAGES) - 1u)

_Static_assert(NTFS_JOURNAL_UNITS == 3 + 2 * JOURNAL_PAGES, "journal storage layout");

static UQUAD JournalSector(const struct FSData *volume, ULONG unit)
{
    return volume->journal_sector + unit * NTFS_JOURNAL_SECTORS;
}

static UQUAD DescriptorSector(const struct FSData *volume)
{
    return JournalSector(volume, volume->journal_units - 2);
}

static UQUAD TokenSector(const struct FSData *volume)
{
    return JournalSector(volume, volume->journal_units - 1);
}

static ULONG PageMask(const struct FSData *volume)
{
    return volume->journal_units == NTFS_JOURNAL_V3_UNITS ? 1u << JOURNAL_MFT : JOURNAL_PAGE_MASK;
}

static BOOL ValidChecksum(const UBYTE *record, ULONG crc_offset)
{
    return NTFSGet32(record + crc_offset) == NTFSJournalCRC(record, crc_offset);
}

static BOOL JournalMatchesVolume(const struct FSData *volume, const UBYTE *record)
{
    return NTFSGet64(record + NTFS_JOURNAL_SERIAL_OFFSET) == volume->journal_serial &&
        NTFSGet64(record + NTFS_JOURNAL_SECTORS_OFFSET) == volume->total_sectors;
}

static BOOL ValidHeader(const struct FSData *volume, const UBYTE *record, ULONG crc_offset)
{
    return JournalMatchesVolume(volume, record) &&
        NTFSGet64(record + NTFS_JOURNAL_PARTITION_OFFSET) == volume->first_device_sector &&
        ValidChecksum(record, crc_offset);
}

/* A torn token made of old/new bytes still describes a committed transaction.
 * Publication starts after the staged images are durable. Clearing starts
 * after all home pages are durable.
 */
static LONG JournalPending(const UBYTE *block)
{
    LONG pending = 0;
    ULONG i;

    for (i = 0; i < NTFS_JOURNAL_BYTES; ++i) {
        if (block[i] == JOURNAL_TOKEN)
            pending = 1;
        else if (block[i] != 0)
            return -1;
    }
    return pending;
}

static LONG MountWithoutJournal(struct FSData *volume, BOOL stale_owner, UBYTE *block)
{
    ULONG units = volume->journal_units;

    if (units && ReadJournalTail(volume, units - 1, block))
        return ERROR_UNKNOWN;
    if (units && JournalPending(block) != 0) {
        /* Both journal layouts end with the descriptor and the token. */
        if (stale_owner || ReadJournalTail(volume, units - 2, block))
            return ERROR_UNKNOWN;
        if (JournalMatchesVolume(volume, block) &&
            ((!memcmp(block, JOURNAL_V3_DESCRIPTOR, 8) &&
              ValidChecksum(block, NTFS_JOURNAL_HEADER_CRC_OFFSET)) ||
             (!memcmp(block, JOURNAL_DESCRIPTOR, 8) &&
              ValidChecksum(block, JOURNAL_DESCRIPTOR_CRC))))
            return ERROR_UNKNOWN;
    }
    volume->timestamps = FALSE;
    return 0;
}

static LONG OpenOwner(struct FSData *volume, UQUAD partition_sectors, UBYTE *owner)
{
    ULONG units;

    for (units = NTFS_JOURNAL_UNITS; ; units = NTFS_JOURNAL_V3_UNITS) {
        UQUAD sectors = units * NTFS_JOURNAL_SECTORS;
        const char *magic = units == NTFS_JOURNAL_UNITS ? NTFS_JOURNAL_OWNER : NTFS_JOURNAL_V3_OWNER;

        if (partition_sectors > sectors && partition_sectors - sectors > volume->total_sectors) {
            volume->journal_sector = partition_sectors - sectors;
            volume->journal_units = units;
            if (ReadJournalTail(volume, 0, owner))
                return ERROR_UNKNOWN;
            if (!memcmp(owner, magic, 8)) {
                if (!ValidChecksum(owner, NTFS_JOURNAL_HEADER_CRC_OFFSET) ||
                    NTFSGet64(owner + NTFS_JOURNAL_BEFORE_CRC_OFFSET))
                    return ERROR_NOT_A_DOS_DISK;
                if (!JournalMatchesVolume(volume, owner) ||
                    NTFSGet64(owner + NTFS_JOURNAL_PARTITION_OFFSET) != volume->first_device_sector)
                    return MountWithoutJournal(volume, TRUE, owner);

                if (volume->mft_size != 2 || volume->cluster_sectors != NTFS_JOURNAL_SECTORS ||
                    ((volume->first_device_sector | partition_sectors) & (NTFS_JOURNAL_SECTORS - 1)))
                    return ERROR_NOT_A_DOS_DISK;
                if (!ProbeWriteMedia(volume))
                    return ERROR_DISK_WRITE_PROTECTED;
                if (AccessJournalBlock(volume, FALSE, volume->journal_sector, owner) ||
                    memcmp(owner, magic, 8) || !ValidHeader(volume, owner, NTFS_JOURNAL_HEADER_CRC_OFFSET) ||
                    NTFSGet64(owner + NTFS_JOURNAL_BEFORE_CRC_OFFSET) ||
                    !JournalHomePages(volume, NTFSGet64(owner + NTFS_JOURNAL_HOME_OFFSET)))
                    return ERROR_NOT_A_DOS_DISK;
                return 0;
            }
        }
        if (units == NTFS_JOURNAL_V3_UNITS)
            return MountWithoutJournal(volume, FALSE, owner);
    }
}

static BOOL MatchesImages(const UBYTE *current, const UBYTE *before, const UBYTE *after)
{
    ULONG i;

    for (i = 0; i < NTFS_JOURNAL_BYTES; ++i)
        if (current[i] != before[i] && current[i] != after[i])
            return FALSE;
    return TRUE;
}

static BOOL ValidImages(struct FSData *volume, ULONG page, const UBYTE *before,
                        const UBYTE *after, UBYTE *scratch)
{
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;
    ULONG offset, changed = 0;

    if (memcmp(before, after, NTFS_JOURNAL_BYTES) == 0)
        return FALSE;
    if (page == JOURNAL_ROOT_INDEX) {
        memcpy(scratch, after, NTFS_JOURNAL_BYTES);
        return !NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX") &&
            NTFSGet64(scratch + 16) == 0;
    }
    if (page != JOURNAL_MFT)
        return TRUE;

    for (offset = 0; offset < NTFS_JOURNAL_BYTES; offset += bytes) {
        if (memcmp(before + offset, after + offset, bytes) == 0)
            continue;
        memcpy(scratch, after + offset, bytes);
        if (NTFSRestoreRecord(scratch, bytes, "FILE"))
            return FALSE;
        ++changed;
    }
    return changed && (volume->journal_units != NTFS_JOURNAL_V3_UNITS || changed == 1);
}

static ULONG DescriptorMask(const struct FSData *volume, const UBYTE *record)
{
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS)
        return !memcmp(record, JOURNAL_V3_DESCRIPTOR, 8) &&
            ValidHeader(volume, record, NTFS_JOURNAL_HEADER_CRC_OFFSET) ? 1u << JOURNAL_MFT : 0;

    if (memcmp(record, JOURNAL_DESCRIPTOR, 8) || !ValidHeader(volume, record, JOURNAL_DESCRIPTOR_CRC) ||
        NTFSGet32(record + JOURNAL_MASK_OFFSET) & ~JOURNAL_PAGE_MASK ||
        NTFSGet32(record + JOURNAL_MASK_OFFSET + 4))
        return 0;
    return NTFSGet32(record + JOURNAL_MASK_OFFSET);
}

static ULONG EntryOffset(const struct FSData *volume, ULONG page)
{
    return volume->journal_units == NTFS_JOURNAL_V3_UNITS ? NTFS_JOURNAL_HOME_OFFSET :
        JOURNAL_ENTRIES_OFFSET + JOURNAL_ENTRY_BYTES * page;
}

/* Pin a complete, validated committed view for the ordinary mount checks.
 * Failure drops the cache and performs no replay writes.
 */
LONG StartJournal(struct FSData *volume, UQUAD partition_sectors, UQUAD serial,
                  struct JournalReplay *replay)
{
    UBYTE *block, *before, *after, *scratch;
    LONG err, pending;
    ULONG page;
    const UQUAD min_tail = NTFS_JOURNAL_V3_UNITS * NTFS_JOURNAL_SECTORS;

    if (partition_sectors <= min_tail || partition_sectors - min_tail <= volume->total_sectors) {
        volume->timestamps = FALSE;
        return 0;
    }

    block = AllocVec(4 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!block)
        return ERROR_NO_FREE_STORE;
    before = block + NTFS_JOURNAL_BYTES;
    after = before + NTFS_JOURNAL_BYTES;
    scratch = after + NTFS_JOURNAL_BYTES;
    volume->journal_serial = serial;

    err = OpenOwner(volume, partition_sectors, block);
    if (err || !volume->timestamps)
        goto done;
    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, TokenSector(volume), block))
        goto done;
    pending = JournalPending(block);
    if (pending < 0)
        goto done;
    if (!pending) {
        err = 0;
        goto done;
    }
    if (AccessJournalBlock(volume, FALSE, DescriptorSector(volume), block))
        goto done;
    replay->mask = DescriptorMask(volume, block);
    if (!replay->mask)
        goto done;

    for (page = 0; page < JOURNAL_PAGES; ++page) {
        const UBYTE *entry;
        UQUAD home;
        if (!(replay->mask & (1u << page)))
            continue;
        entry = block + EntryOffset(volume, page);
        home = volume->journal_home[page];
        if (!home || NTFSGet64(entry) != home ||
            AccessJournalBlock(volume, FALSE, JournalSector(volume, 1 + 2 * page), before) ||
            NTFSGet32(entry + 8) != NTFSJournalCRC(before, NTFS_JOURNAL_BYTES) ||
            AccessJournalBlock(volume, FALSE, JournalSector(volume, 2 + 2 * page), after) ||
            NTFSGet32(entry + 12) != NTFSJournalCRC(after, NTFS_JOURNAL_BYTES) ||
            !ValidImages(volume, page, before, after, scratch))
            goto done;
        replay->pin[page] = Cache_GetBlock(volume->cache, home, &replay->image[page]);
        if (!replay->pin[page] || !MatchesImages(replay->image[page], before, after))
            goto done;
        memcpy(replay->image[page], after, NTFS_JOURNAL_BYTES);
    }
    err = 0;

done:
    FreeVec(block);
    return err;
}

static BOOL ApplyJournal(struct FSData *volume, UBYTE *const *images, ULONG mask, UBYTE *token)
{
    ULONG page;

    for (page = 0; page < JOURNAL_PAGES; ++page)
        if ((mask & (1u << page)) &&
            AccessJournalBlock(volume, TRUE, volume->journal_home[page], images[page]))
            return FALSE;

    if (!FlushJournalDevice(volume))
        return FALSE;

    memset(token, 0, NTFS_JOURNAL_BYTES);
    return !AccessJournalBlock(volume, TRUE, TokenSector(volume), token) && FlushJournalDevice(volume);
}

LONG ReplayJournal(struct FSData *volume, const struct JournalReplay *replay)
{
    UBYTE *token = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    BOOL ok;

    if (!token)
        return ERROR_NO_FREE_STORE;
    ok = ApplyJournal(volume, replay->image, replay->mask, token);
    FreeVec(token);
    return ok ? 0 : ERROR_UNKNOWN;
}

void ReleaseJournalReplay(struct FSData *volume, struct JournalReplay *replay)
{
    ULONG page;

    for (page = 0; page < JOURNAL_PAGES; ++page) {
        if (replay->pin[page])
            Cache_FreeBlock(volume->cache, replay->pin[page]);
        replay->pin[page] = NULL;
        replay->image[page] = NULL;
    }
    replay->mask = 0;
}

LONG CommitJournal(struct FSData *volume, const struct JournalImages *images, ULONG mask)
{
    UBYTE *block, *after[JOURNAL_PAGES] = {0};
    ULONG page, crc_offset;
    LONG err = ERROR_UNKNOWN;

    if (!mask)
        return 0;
    if (!volume->timestamps || (mask & ~PageMask(volume)))
        return ERROR_DISK_WRITE_PROTECTED;
    for (page = 0; page < JOURNAL_PAGES; ++page)
        if ((mask & (1u << page)) &&
            (!volume->journal_home[page] || !images[page].before || !images[page].after))
            return ERROR_BAD_NUMBER;

    block = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!block)
        return ERROR_NO_FREE_STORE;
    /* Never publish an image that the replay path would refuse. */
    for (page = 0; page < JOURNAL_PAGES; ++page)
        if ((mask & (1u << page)) &&
            !ValidImages(volume, page, images[page].before, images[page].after, block)) {
            FreeVec(block);
            return ERROR_OBJECT_WRONG_TYPE;
        }
    memset(block, 0, NTFS_JOURNAL_BYTES);
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS) {
        memcpy(block, JOURNAL_V3_DESCRIPTOR, 8);
        crc_offset = NTFS_JOURNAL_HEADER_CRC_OFFSET;
    } else {
        memcpy(block, JOURNAL_DESCRIPTOR, 8);
        NTFSPut32(block + JOURNAL_MASK_OFFSET, mask);
        crc_offset = JOURNAL_DESCRIPTOR_CRC;
    }
    NTFSPut64(block + NTFS_JOURNAL_SERIAL_OFFSET, volume->journal_serial);
    NTFSPut64(block + NTFS_JOURNAL_PARTITION_OFFSET, volume->first_device_sector);
    NTFSPut64(block + NTFS_JOURNAL_SECTORS_OFFSET, volume->total_sectors);

    for (page = 0; page < JOURNAL_PAGES; ++page) {
        UBYTE *entry;
        if (!(mask & (1u << page)))
            continue;
        entry = block + EntryOffset(volume, page);
        after[page] = images[page].after;
        NTFSPut64(entry, volume->journal_home[page]);
        NTFSPut32(entry + 8, NTFSJournalCRC(images[page].before, NTFS_JOURNAL_BYTES));
        NTFSPut32(entry + 12, NTFSJournalCRC(after[page], NTFS_JOURNAL_BYTES));
        if (AccessJournalBlock(volume, TRUE, JournalSector(volume, 1 + 2 * page), images[page].before) ||
            AccessJournalBlock(volume, TRUE, JournalSector(volume, 2 + 2 * page), after[page]))
            goto done;
    }

    NTFSPut32(block + crc_offset, NTFSJournalCRC(block, crc_offset));
    if (AccessJournalBlock(volume, TRUE, DescriptorSector(volume), block) || !FlushJournalDevice(volume))
        goto done;

    memset(block, JOURNAL_TOKEN, NTFS_JOURNAL_BYTES);
    if (!AccessJournalBlock(volume, TRUE, TokenSector(volume), block) && FlushJournalDevice(volume) &&
        ApplyJournal(volume, after, mask, block)) {
        for (page = 0; page < JOURNAL_PAGES; ++page)
            if (mask & (1u << page))
                Cache_RefreshSectors(volume->cache, volume->journal_home[page], NTFS_JOURNAL_SECTORS, after[page]);
        err = 0;
    }

done:
    if (err) {
        /* TestLock rejects further data and metadata access until remount. */
        volume->journal_failed = TRUE;
        volume->timestamps = FALSE;
    }
    FreeVec(block);
    return err;
}
