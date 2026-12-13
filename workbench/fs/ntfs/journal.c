/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 *
 * Bounded redo log for an explicitly provisioned volume. Version 4 reserves
 * one old/new image pair for each metadata page. A shared descriptor and
 * token publish the whole transaction. Version 3 uses one pair. Version 5
 * addresses pages within validated metadata streams, with a kind per entry.
 * If the owned layout changes, a clear token permits a read-only mount.
 */

#include <dos/dos.h>
#include <proto/exec.h>
#include <string.h>

#include "ntfs_fs.h"
#include "ntfs_protos.h"
#include "ntfs_record.h"
#include "ntfs_constants.h"
#include "journal.h"

#define JOURNAL_V3_DESCRIPTOR "AROSTXN3"
#define JOURNAL_V4_DESCRIPTOR "AROSTXN4"
#define JOURNAL_DESCRIPTOR "AROSTXN5"
#define JOURNAL_TOKEN 0xa5
#define JOURNAL_RELEASES_OFFSET (JOURNAL_DESCRIPTOR_CRC + 4u)
#define JOURNAL_RELEASE_BYTES 8u
#define JOURNAL_RELEASE_CRC (NTFS_JOURNAL_BYTES - 4u)
#define JOURNAL_BITMAP_BITS (NTFS_JOURNAL_BYTES * 8u)

/* The descriptor has the same volume identity prefix as the owner unit. */
#define JOURNAL_MASK_OFFSET 32u
#define JOURNAL_ENTRIES_OFFSET 40u
#define JOURNAL_V4_ENTRY_BYTES 16u
#define JOURNAL_ENTRY_BYTES 24u
#define JOURNAL_KIND_OFFSET 16u
#define JOURNAL_V4_DESCRIPTOR_CRC (JOURNAL_ENTRIES_OFFSET + JOURNAL_PAGES * JOURNAL_V4_ENTRY_BYTES)
#define JOURNAL_DESCRIPTOR_CRC (JOURNAL_ENTRIES_OFFSET + NTFS_JOURNAL_SLOTS * JOURNAL_ENTRY_BYTES)

_Static_assert(NTFS_JOURNAL_V4_UNITS == 3 + 2 * JOURNAL_PAGES, "v4 journal storage layout");
_Static_assert(NTFS_JOURNAL_SLOTS < 32, "journal slot mask");
_Static_assert(JOURNAL_RELEASES_OFFSET + JOURNAL_RELEASE_LIMIT * JOURNAL_RELEASE_BYTES <=
    JOURNAL_RELEASE_CRC, "journal descriptor size");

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

static ULONG JournalSlots(const struct FSData *volume)
{
    return volume->journal_units ? (volume->journal_units - 3) / 2 : 0;
}

static ULONG PageMask(const struct FSData *volume)
{
    return (1u << JournalSlots(volume)) - 1u;
}

BOOL JournalPageFits(const struct FSData *volume, ULONG kind, UQUAD sector)
{
    UQUAD first;

    if (!sector || (sector & (NTFS_JOURNAL_SECTORS - 1)))
        return FALSE;
    if (kind >= JOURNAL_PAGES) {
        if (volume->journal_units != NTFS_JOURNAL_UNITS)
            return FALSE;
        if (kind == JOURNAL_ROOT_RECORD) {
            first = JournalMFTRecordSector(volume, MFT_REC_ROOT);
            return sector == (first & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1));
        }
        if (kind == JOURNAL_MFT_HEADER || kind == JOURNAL_MFT_MIRROR)
            return volume->mft_mirror_sector &&
                volume->mft_mirror_sector == volume->journal_mirror * NTFS_JOURNAL_SECTORS &&
                sector == (kind == JOURNAL_MFT_HEADER ? volume->mft_start : volume->mft_mirror_sector);
        return kind == JOURNAL_INDEX_BLOCK && (sector == volume->journal_root_reserved ||
            sector == volume->journal_home[JOURNAL_ROOT_INDEX] ||
            JournalDataCluster(volume, sector / NTFS_JOURNAL_SECTORS));
    }
    if (kind == JOURNAL_MFT && volume->journal_units == NTFS_JOURNAL_UNITS)
        return JournalMFTPage(volume, sector, NULL);
    first = volume->journal_home[kind];
    return first && (sector == first || (sector > first && sector < volume->journal_limit[kind]));
}

static ULONG DescriptorCRC(const struct FSData *volume)
{
    switch (volume->journal_units) {
    case NTFS_JOURNAL_V3_UNITS: return NTFS_JOURNAL_HEADER_CRC_OFFSET;
    case NTFS_JOURNAL_V4_UNITS: return JOURNAL_V4_DESCRIPTOR_CRC;
    default: return JOURNAL_DESCRIPTOR_CRC;
    }
}

static const char *DescriptorMagic(const struct FSData *volume)
{
    switch (volume->journal_units) {
    case NTFS_JOURNAL_V3_UNITS: return JOURNAL_V3_DESCRIPTOR;
    case NTFS_JOURNAL_V4_UNITS: return JOURNAL_V4_DESCRIPTOR;
    default: return JOURNAL_DESCRIPTOR;
    }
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

static LONG MountWithoutJournal(struct FSData *volume, BOOL known_owner, UBYTE *block)
{
    ULONG units = volume->journal_units;

    if (units && ReadJournalTail(volume, units - 1, block))
        return ERROR_UNKNOWN;
    if (units && JournalPending(block) != 0) {
        /* All journal layouts end with the descriptor and the token. */
        if (known_owner || ReadJournalTail(volume, units - 2, block))
            return ERROR_UNKNOWN;
        if (JournalMatchesVolume(volume, block) &&
            ((!memcmp(block, JOURNAL_V3_DESCRIPTOR, 8) &&
              ValidChecksum(block, NTFS_JOURNAL_HEADER_CRC_OFFSET)) ||
             (!memcmp(block, JOURNAL_V4_DESCRIPTOR, 8) &&
              ValidChecksum(block, JOURNAL_V4_DESCRIPTOR_CRC)) ||
             (!memcmp(block, JOURNAL_DESCRIPTOR, 8) &&
              ValidChecksum(block, JOURNAL_DESCRIPTOR_CRC))))
            return ERROR_UNKNOWN;
    }
    volume->timestamps = FALSE;
    return 0;
}

static LONG OpenOwner(struct FSData *volume, UQUAD partition_sectors, UBYTE *owner)
{
    static const struct {
        ULONG units, tail;
        const char *magic;
    } layouts[] = {
        { NTFS_JOURNAL_UNITS, NTFS_JOURNAL_TAIL_UNITS, NTFS_JOURNAL_OWNER },
        { NTFS_JOURNAL_V4_UNITS, NTFS_JOURNAL_V4_UNITS, NTFS_JOURNAL_V4_OWNER },
        { NTFS_JOURNAL_V3_UNITS, NTFS_JOURNAL_V3_UNITS, NTFS_JOURNAL_V3_OWNER }
    };
    ULONG i;

    for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        ULONG units = layouts[i].units;
        UQUAD sectors = layouts[i].tail * NTFS_JOURNAL_SECTORS;
        const char *magic = layouts[i].magic;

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
                    NTFSGet64(owner + NTFS_JOURNAL_BEFORE_CRC_OFFSET))
                    return ERROR_NOT_A_DOS_DISK;
                if (!JournalHomePages(volume, NTFSGet64(owner + NTFS_JOURNAL_HOME_OFFSET)))
                    return MountWithoutJournal(volume, TRUE, owner);
                return 0;
            }
        }
    }
    return MountWithoutJournal(volume, FALSE, owner);
}

static BOOL MatchesImages(const UBYTE *current, const UBYTE *before, const UBYTE *after)
{
    ULONG i;

    for (i = 0; i < NTFS_JOURNAL_BYTES; ++i)
        if (current[i] != before[i] && current[i] != after[i])
            return FALSE;
    return TRUE;
}

static BOOL ValidImages(struct FSData *volume, ULONG kind, ULONG directory, UQUAD sector,
                        const UBYTE *before, const UBYTE *after, UBYTE *scratch)
{
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;
    ULONG offset, changed = 0;
    UQUAD first_record = 0;
    ULONG root_offset = (JournalMFTRecordSector(volume, MFT_REC_ROOT) &
                         (NTFS_JOURNAL_SECTORS - 1)) << SECTORSIZE_SHIFT;

    if ((kind != JOURNAL_INDEX_BLOCK && directory) || memcmp(before, after, NTFS_JOURNAL_BYTES) == 0)
        return FALSE;
    if (kind == JOURNAL_INDEX_BLOCK) {
        UQUAD vcn, home;

        memcpy(scratch, before, NTFS_JOURNAL_BYTES);
        if (NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX"))
            return FALSE;
        vcn = NTFSGet64(scratch + 16);
        memcpy(scratch, after, NTFS_JOURNAL_BYTES);
        return !NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX") &&
            NTFSGet64(scratch + 16) == vcn &&
            JournalIndexSector(volume, directory, vcn, &home, NULL) && home == sector;
    }
    if (kind == JOURNAL_ROOT_INDEX) {
        memcpy(scratch, after, NTFS_JOURNAL_BYTES);
        return !NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX") &&
            NTFSGet64(scratch + 16) == 0;
    }
    if (kind == JOURNAL_MFT_HEADER || kind == JOURNAL_MFT_MIRROR) {
        if (memcmp(before + bytes, after + bytes, NTFS_JOURNAL_BYTES - bytes))
            return FALSE;
        memcpy(scratch, before, bytes);
        if (NTFSRestoreRecord(scratch, bytes, "FILE") || NTFSGet32(scratch + 44) ||
            NTFSGet16(scratch + 22) != FILERECORD_SEGMENT_IN_USE)
            return FALSE;
        memcpy(scratch, after, bytes);
        return !NTFSRestoreRecord(scratch, bytes, "FILE") && !NTFSGet32(scratch + 44) &&
            NTFSGet16(scratch + 22) == FILERECORD_SEGMENT_IN_USE;
    }
    if (kind != JOURNAL_MFT && kind != JOURNAL_ROOT_RECORD)
        return TRUE;

    if (kind == JOURNAL_MFT && volume->journal_units == NTFS_JOURNAL_UNITS &&
        !JournalMFTPage(volume, sector, &first_record))
        return FALSE;

    for (offset = 0; offset < NTFS_JOURNAL_BYTES; offset += bytes) {
        if (memcmp(before + offset, after + offset, bytes) == 0)
            continue;
        if (kind == JOURNAL_ROOT_RECORD && offset != root_offset)
            return FALSE;
        memcpy(scratch, after + offset, bytes);
        if (NTFSRestoreRecord(scratch, bytes, "FILE") ||
            (kind == JOURNAL_ROOT_RECORD && NTFSGet32(scratch + 44) != MFT_REC_ROOT) ||
            (first_record && NTFSGet32(scratch + 44) != first_record + offset / bytes))
            return FALSE;
        ++changed;
    }
    return changed && (volume->journal_units != NTFS_JOURNAL_V3_UNITS || changed == 1);
}

static UQUAD BitmapSector(const struct FSData *volume, UQUAD lcn)
{
    return volume->journal_home[JOURNAL_VOLUME_BITMAP] +
        lcn / JOURNAL_BITMAP_BITS * NTFS_JOURNAL_SECTORS;
}

static BOOL ValidReleases(const struct FSData *volume, const struct JournalRelease *runs, ULONG count)
{
    UQUAD end = 0, root = volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS;
    ULONG i;

    if (count > JOURNAL_RELEASE_LIMIT || (count && volume->journal_units != NTFS_JOURNAL_UNITS))
        return FALSE;
    for (i = 0; i < count; ++i) {
        UQUAD first = runs[i].first, length = runs[i].count;

        if (!length || first < end || !JournalDataCluster(volume, first))
            return FALSE;
        end = first + length;
        if (!JournalDataCluster(volume, end - 1) ||
            (first < volume->journal_data_first && length != 1) ||
            (root >= first && root < end) ||
            (volume->journal_mirror >= first && volume->journal_mirror < end) ||
            JournalMFTExtentOverlap(volume, first, length) ||
            !JournalPageFits(volume, JOURNAL_VOLUME_BITMAP, BitmapSector(volume, first)) ||
            !JournalPageFits(volume, JOURNAL_VOLUME_BITMAP, BitmapSector(volume, end - 1)))
            return FALSE;
    }
    return TRUE;
}

static void ClearBitmapBits(UBYTE *page, ULONG first, ULONG end)
{
    while (first < end && (first & 7)) {
        page[first / 8] &= ~(1u << (first & 7));
        ++first;
    }
    if (first + 8 <= end) {
        memset(page + first / 8, 0, (end - first) / 8);
        first = end & ~7u;
    }
    while (first < end) {
        page[first / 8] &= ~(1u << (first & 7));
        ++first;
    }
}

/* Ordinary after-images already include releases on the pages they cover. */
static void FoldReleases(const struct FSData *volume, UQUAD sector, UBYTE *after,
                         const struct JournalRelease *runs, ULONG count)
{
    UQUAD page = (sector - volume->journal_home[JOURNAL_VOLUME_BITMAP]) /
        NTFS_JOURNAL_SECTORS * JOURNAL_BITMAP_BITS;
    ULONG i;

    for (i = 0; i < count && runs[i].first < page + JOURNAL_BITMAP_BITS; ++i) {
        UQUAD end = (UQUAD)runs[i].first + runs[i].count;

        if (end > page)
            ClearBitmapBits(after, runs[i].first > page ? runs[i].first - page : 0,
                            end < page + JOURNAL_BITMAP_BITS ? end - page : JOURNAL_BITMAP_BITS);
    }
}

static ULONG DescriptorMask(const struct FSData *volume, const UBYTE *record)
{
    if (memcmp(record, DescriptorMagic(volume), 8) || !ValidHeader(volume, record, DescriptorCRC(volume)))
        return 0;
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS)
        return 1u << JOURNAL_MFT;

    if (NTFSGet32(record + JOURNAL_MASK_OFFSET) & ~PageMask(volume) ||
        (NTFSGet32(record + JOURNAL_MASK_OFFSET + 4) &&
         volume->journal_units != NTFS_JOURNAL_UNITS))
        return 0;
    return NTFSGet32(record + JOURNAL_MASK_OFFSET);
}

static ULONG EntryOffset(const struct FSData *volume, ULONG page)
{
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS)
        return NTFS_JOURNAL_HOME_OFFSET;
    return JOURNAL_ENTRIES_OFFSET + page *
        (volume->journal_units == NTFS_JOURNAL_V4_UNITS ? JOURNAL_V4_ENTRY_BYTES : JOURNAL_ENTRY_BYTES);
}

static BOOL MFTCopiesMatch(const struct FSData *volume, UBYTE *const *images,
                           const UQUAD *sectors, ULONG mask, BOOL *growth)
{
    const UBYTE *primary = NULL, *mirror = NULL;
    ULONG page;

    *growth = FALSE;
    if (volume->journal_units != NTFS_JOURNAL_UNITS || !volume->mft_mirror_sector)
        return TRUE;
    for (page = 0; page < NTFS_JOURNAL_SLOTS; ++page) {
        if (!(mask & (1u << page)))
            continue;
        if (sectors[page] == volume->mft_start)
            primary = images[page];
        if (sectors[page] == volume->mft_mirror_sector)
            mirror = images[page];
    }
    if (!primary && !mirror)
        return TRUE;
    *growth = primary && mirror && !memcmp(primary, mirror, volume->mft_size << SECTORSIZE_SHIFT);
    return *growth;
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
    /* A published token always requires a recognized descriptor. */
    if (!replay->mask)
        goto done;

    if (volume->journal_units == NTFS_JOURNAL_UNITS) {
        ULONG count = NTFSGet32(block + JOURNAL_MASK_OFFSET + 4);

        if (count) {
            if (count > JOURNAL_RELEASE_LIMIT || !ValidChecksum(block, JOURNAL_RELEASE_CRC))
                goto done;
            replay->releases = AllocVec(count * sizeof(*replay->releases), MEMF_ANY);
            if (!replay->releases) {
                err = ERROR_NO_FREE_STORE;
                goto done;
            }
            for (page = 0; page < count; ++page) {
                const UBYTE *run = block + JOURNAL_RELEASES_OFFSET + page * JOURNAL_RELEASE_BYTES;

                replay->releases[page] = (struct JournalRelease){NTFSGet32(run), NTFSGet32(run + 4)};
            }
            if (!ValidReleases(volume, replay->releases, count))
                goto done;
            replay->release_count = count;
        }
    }

    for (page = 0; page < JournalSlots(volume); ++page) {
        const UBYTE *entry;
        ULONG kind, directory = 0, previous;
        UQUAD home;
        if (!(replay->mask & (1u << page)))
            continue;
        entry = block + EntryOffset(volume, page);
        home = NTFSGet64(entry);
        kind = page;
        if (volume->journal_units == NTFS_JOURNAL_UNITS) {
            kind = NTFSGet32(entry + JOURNAL_KIND_OFFSET);
            directory = NTFSGet32(entry + JOURNAL_KIND_OFFSET + 4);
        }
        for (previous = 0; previous < page; ++previous)
            if (replay->sector[previous] == home)
                goto done;
        if (!JournalPageFits(volume, kind, home) ||
            AccessJournalBlock(volume, FALSE, JournalSector(volume, 1 + 2 * page), before) ||
            NTFSGet32(entry + 8) != NTFSJournalCRC(before, NTFS_JOURNAL_BYTES) ||
            AccessJournalBlock(volume, FALSE, JournalSector(volume, 2 + 2 * page), after) ||
            NTFSGet32(entry + 12) != NTFSJournalCRC(after, NTFS_JOURNAL_BYTES) ||
            !ValidImages(volume, kind, directory, home, before, after, scratch))
            goto done;
        if (kind == JOURNAL_VOLUME_BITMAP && replay->release_count) {
            memcpy(scratch, after, NTFS_JOURNAL_BYTES);
            FoldReleases(volume, home, scratch, replay->releases, replay->release_count);
            if (memcmp(scratch, after, NTFS_JOURNAL_BYTES))
                goto done;
        }
        replay->sector[page] = home;
        replay->pin[page] = Cache_GetBlock(volume->cache, home, &replay->image[page]);
        if (!replay->pin[page] || !MatchesImages(replay->image[page], before, after))
            goto done;
    }
    /* Directory ownership lookups above must see the current mounted image.
     * Overlay the replay pages only after all ownership and image checks pass.
     */
    for (page = 0; page < JournalSlots(volume); ++page) {
        const UBYTE *entry;

        if (!(replay->mask & (1u << page)))
            continue;
        entry = block + EntryOffset(volume, page);
        if (AccessJournalBlock(volume, FALSE, JournalSector(volume, 2 + 2 * page), after) ||
            NTFSGet32(entry + 12) != NTFSJournalCRC(after, NTFS_JOURNAL_BYTES))
            goto done;
        memcpy(replay->image[page], after, NTFS_JOURNAL_BYTES);
    }
    if (!MFTCopiesMatch(volume, replay->image, replay->sector, replay->mask, &replay->grows_mft))
        goto done;
    err = 0;

done:
    FreeVec(block);
    return err;
}

/* Skip a copy already on disk. During replay it may be the only valid
 * copy if the other write was interrupted.
 */
static BOOL ApplyMFTCopy(struct FSData *volume, UQUAD sector, UBYTE *after, UBYTE *scratch)
{
    if (!AccessDisk(volume, FALSE, sector, NTFS_JOURNAL_SECTORS, scratch) &&
        !memcmp(after, scratch, NTFS_JOURNAL_BYTES))
        return TRUE;
    return !WriteValidatedJournalHome(volume, sector, after);
}

static BOOL ApplyReleases(struct FSData *volume, const struct JournalRelease *runs, ULONG count,
                          const UQUAD *sectors, ULONG mask, UBYTE *buffer)
{
    ULONG i = 0;
    UQUAD first = count ? runs[0].first : 0;

    while (i < count) {
        UQUAD start = first / JOURNAL_BITMAP_BITS * JOURNAL_BITMAP_BITS;
        UQUAD limit = start + JOURNAL_BITMAP_BITS;
        UQUAD sector = BitmapSector(volume, first);
        ULONG slot;
        BOOL covered = FALSE;

        for (slot = 0; slot < JournalSlots(volume); ++slot)
            if ((mask & (1u << slot)) && sectors[slot] == sector) {
                covered = TRUE;
                break;
            }
        if (!JournalPageFits(volume, JOURNAL_VOLUME_BITMAP, sector) ||
            (!covered && AccessJournalBlock(volume, FALSE, sector, buffer)))
            return FALSE;
        do {
            UQUAD end = (UQUAD)runs[i].first + runs[i].count;

            if (!covered)
                ClearBitmapBits(buffer, first - start, end < limit ? end - start : JOURNAL_BITMAP_BITS);
            if (end > limit) {
                first = limit;
                break;
            }
            if (++i < count)
                first = runs[i].first;
        } while (i < count && first < limit);
        if (!covered) {
            if (WriteValidatedJournalHome(volume, sector, buffer))
                return FALSE;
            Cache_RefreshSectors(volume->cache, sector, NTFS_JOURNAL_SECTORS, buffer);
        }
    }
    return TRUE;
}

static BOOL ApplyJournal(struct FSData *volume, UBYTE *const *images, const UQUAD *sectors,
                         ULONG mask, BOOL grows_mft, const struct JournalRelease *releases,
                         ULONG release_count, UBYTE *token)
{
    UBYTE *mirror = NULL;
    ULONG page;

    for (page = 0; page < JournalSlots(volume); ++page) {
        if (!(mask & (1u << page)))
            continue;
        if (grows_mft && sectors[page] == volume->mft_mirror_sector)
            mirror = images[page];
        else if (grows_mft && sectors[page] == volume->mft_start) {
            if (!ApplyMFTCopy(volume, sectors[page], images[page], token))
                return FALSE;
        } else if (WriteValidatedJournalHome(volume, sectors[page], images[page])) {
            return FALSE;
        }
    }

    /* The descriptor remains published until all bitmap releases and
     * metadata pages are durable. Reapplying a clear is idempotent. */
    if (!ApplyReleases(volume, releases, release_count, sectors, mask, token) ||
        !FlushJournalDevice(volume))
        return FALSE;
    if (mirror && (!ApplyMFTCopy(volume, volume->mft_mirror_sector, mirror, token) ||
                   !FlushJournalDevice(volume)))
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
    ok = ApplyJournal(volume, replay->image, replay->sector, replay->mask, replay->grows_mft,
                      replay->releases, replay->release_count, token);
    FreeVec(token);
    return ok ? 0 : ERROR_UNKNOWN;
}

void ReleaseJournalReplay(struct FSData *volume, struct JournalReplay *replay)
{
    ULONG page;

    for (page = 0; page < JournalSlots(volume); ++page) {
        if (replay->pin[page])
            Cache_FreeBlock(volume->cache, replay->pin[page]);
        replay->pin[page] = NULL;
        replay->image[page] = NULL;
    }
    replay->mask = 0;
    FreeVec(replay->releases);
    replay->releases = NULL;
    replay->release_count = 0;
}

LONG CommitJournalWithReleases(struct FSData *volume, const struct JournalImages *images,
                               ULONG mask, const struct JournalRelease *releases, ULONG release_count)
{
    UBYTE *block, *after[NTFS_JOURNAL_SLOTS] = {0};
    UQUAD sectors[NTFS_JOURNAL_SLOTS] = {0};
    ULONG page, crc_offset, previous;
    BOOL variable = volume->journal_units == NTFS_JOURNAL_UNITS, grows_mft;
    LONG err = ERROR_UNKNOWN;

    if (!mask)
        return release_count ? ERROR_BAD_NUMBER : 0;
    if (!volume->timestamps || (mask & ~PageMask(volume)))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!ValidReleases(volume, releases, release_count))
        return ERROR_OBJECT_WRONG_TYPE;
    for (page = 0; page < JournalSlots(volume); ++page) {
        if (!(mask & (1u << page)))
            continue;
        sectors[page] = variable ? images[page].sector : volume->journal_home[page];
        if (!images[page].before || !images[page].after ||
            !JournalPageFits(volume, variable ? images[page].kind : page, sectors[page]))
            return ERROR_BAD_NUMBER;
        after[page] = images[page].after;
        for (previous = 0; previous < page; ++previous)
            if (sectors[previous] == sectors[page])
                return ERROR_BAD_NUMBER;
    }

    if (!MFTCopiesMatch(volume, after, sectors, mask, &grows_mft))
        return ERROR_OBJECT_WRONG_TYPE;
    block = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!block)
        return ERROR_NO_FREE_STORE;
    /* Never publish an image that the replay path would refuse. */
    for (page = 0; page < JournalSlots(volume); ++page) {
        ULONG kind = variable ? images[page].kind : page;

        if (!(mask & (1u << page)))
            continue;
        if (release_count && kind == JOURNAL_VOLUME_BITMAP)
            FoldReleases(volume, sectors[page], after[page], releases, release_count);
        if (!ValidImages(volume, kind, variable ? images[page].directory : 0, sectors[page],
                         images[page].before, images[page].after, block)) {
            FreeVec(block);
            return ERROR_OBJECT_WRONG_TYPE;
        }
    }
    if (volume->compressed)
        volume->compressed->valid = FALSE;
    memset(block, 0, NTFS_JOURNAL_BYTES);
    memcpy(block, DescriptorMagic(volume), 8);
    crc_offset = DescriptorCRC(volume);
    if (volume->journal_units != NTFS_JOURNAL_V3_UNITS)
        NTFSPut32(block + JOURNAL_MASK_OFFSET, mask);
    NTFSPut64(block + NTFS_JOURNAL_SERIAL_OFFSET, volume->journal_serial);
    NTFSPut64(block + NTFS_JOURNAL_PARTITION_OFFSET, volume->first_device_sector);
    NTFSPut64(block + NTFS_JOURNAL_SECTORS_OFFSET, volume->total_sectors);

    for (page = 0; page < JournalSlots(volume); ++page) {
        UBYTE *entry;
        if (!(mask & (1u << page)))
            continue;
        entry = block + EntryOffset(volume, page);
        NTFSPut64(entry, sectors[page]);
        if (variable) {
            NTFSPut32(entry + JOURNAL_KIND_OFFSET, images[page].kind);
            NTFSPut32(entry + JOURNAL_KIND_OFFSET + 4, images[page].directory);
        }
        NTFSPut32(entry + 8, NTFSJournalCRC(images[page].before, NTFS_JOURNAL_BYTES));
        NTFSPut32(entry + 12, NTFSJournalCRC(after[page], NTFS_JOURNAL_BYTES));
        if (AccessJournalBlock(volume, TRUE, JournalSector(volume, 1 + 2 * page), images[page].before) ||
            AccessJournalBlock(volume, TRUE, JournalSector(volume, 2 + 2 * page), after[page]))
            goto done;
    }

    if (release_count) {
        NTFSPut32(block + JOURNAL_MASK_OFFSET + 4, release_count);
        for (page = 0; page < release_count; ++page) {
            UBYTE *run = block + JOURNAL_RELEASES_OFFSET + page * JOURNAL_RELEASE_BYTES;

            NTFSPut32(run, releases[page].first);
            NTFSPut32(run + 4, releases[page].count);
        }
    }
    NTFSPut32(block + crc_offset, NTFSJournalCRC(block, crc_offset));
    if (release_count)
        NTFSPut32(block + JOURNAL_RELEASE_CRC, NTFSJournalCRC(block, JOURNAL_RELEASE_CRC));
    if (AccessJournalBlock(volume, TRUE, DescriptorSector(volume), block) || !FlushJournalDevice(volume))
        goto done;

    memset(block, JOURNAL_TOKEN, NTFS_JOURNAL_BYTES);
    if (!AccessJournalBlock(volume, TRUE, TokenSector(volume), block) && FlushJournalDevice(volume) &&
        ApplyJournal(volume, after, sectors, mask, grows_mft, releases, release_count, block)) {
        for (page = 0; page < JournalSlots(volume); ++page)
            if (mask & (1u << page))
                Cache_RefreshSectors(volume->cache, sectors[page], NTFS_JOURNAL_SECTORS, after[page]);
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


LONG CommitJournal(struct FSData *volume, const struct JournalImages *images, ULONG mask)
{
    return CommitJournalWithReleases(volume, images, mask, NULL, 0);
}
