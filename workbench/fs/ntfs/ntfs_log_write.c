/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"

#include "ntfs_log_plan.h"
#include "ntfs_log_write.h"
#include "ntfs_record.h"

#define LOG_HEADER 48u
#define LOG_DATA 64u
#define LOG_RESTART_DATA 48u
#define LOG_CLIENT_DATA 64u
#define LOG_CLIENT_TX 24u
#define LOG_RECORD_END 1u
#define LOG_NOOP_FLAGS 6u
#define LOG_CHECKPOINT_BYTES 112u
#define LOG_OPEN_ATTRIBUTE_BYTES 80u
#define LOG_INDEX_NAME_BYTES 8u
#define LOG_INDEX_SLOT 64u
#define LOG_OPERATION_HEADER_BYTES 32u
#define LOG_OPERATION_BYTES (LOG_OPERATION_HEADER_BYTES + 8u)
#define LOG_RESTART_AREA_BYTES 44u
#define LOG_RESTART_CLIENT_BYTES 160u
#define LOG_CLEAN_DISMOUNT 2u
#define LOG_PREPARE_OFFSET 480u
#define LOG_PREPARE_BYTES 24u
#define LOG_PREPARE_MAGIC "AROSPREP"
#define LOG_BACKUP_ANCHOR "AROSBAK1"
#define LOG_BACKUP_PAGE "AROSCPY1"
#define LOG_INDEX_NAME_UNDO "AROSIDX1"
#define LOG_BACKUP_OFFSET (LOG_DATA + 2 * LOG_HEADER + LOG_CHECKPOINT_BYTES + 32u)
#define LOG_BACKUP_BYTES 3072u
/* A non-final INDX page includes two images and the padding record's
 * header. All three must fit inside the preceding-page backup. */
#define LOG_EARLY_INDEX_PREFIX ((LOG_BACKUP_BYTES - LOG_DATA - 3 * LOG_HEADER - \
    LOG_OPEN_ATTRIBUTE_BYTES - LOG_INDEX_NAME_BYTES - 2 * LOG_OPERATION_BYTES) / 2u & ~7u)
#define LOG_ROOT_FILE_RECORD 5u
#define LOG_FILE_SECTORS (NTFS_NATIVE_FILE_BYTES / NTFS_LOG_SECTOR_BYTES)
#define LOG_FILE_IN_USE 1u

struct LogPage {
    uint8_t *page;
    uint64_t sequence_base, home;
    uint64_t last;
    unsigned next;
    unsigned body_bytes;
    unsigned major;
    uint16_t update_tag;
};

#define ALIGNED(bytes) (((bytes) + 7u) & ~7u)

struct LogWriter {
    struct LogPage page;
    unsigned count, capacity;
    int raw_files, decoded_files, resident_edits, legacy_padding, legacy_named_open, legacy_tags, legacy_mirror;
    uint64_t bootstrap_lsn;
    uint64_t undo_head;
    uint64_t clean_lsn;
    uint8_t *home;
    struct NTFSNativeIndexEdit *indexes[NTFS_NATIVE_NAME_EDITS];
    unsigned index_count;
    unsigned bitmap_pages;
};

_Static_assert(LOG_DATA + 5 * LOG_HEADER + 2 * LOG_CHECKPOINT_BYTES + LOG_OPEN_ATTRIBUTE_BYTES +
               LOG_OPERATION_HEADER_BYTES + LOG_FILE_SECTORS * 8u + 2 * NTFS_NATIVE_FILE_BYTES +
               2 * LOG_OPERATION_BYTES <= NTFS_WRITE_LOG_PAGE, "resident transaction must fit in one log page");

/* The last FILE update starts a fresh page. Include the bitmap
 * operations even if each one needed its own open-attribute record. */
_Static_assert(LOG_DATA + LOG_HEADER + LOG_OPERATION_HEADER_BYTES + LOG_FILE_SECTORS * 8u +
               2 * NTFS_NATIVE_FILE_BYTES +
               NTFS_NATIVE_INLINE_BITMAPS * (2 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_OPERATION_BYTES + 16) +
               2 * LOG_HEADER + LOG_OPERATION_BYTES + LOG_CHECKPOINT_BYTES <= NTFS_WRITE_LOG_PAGE,
               "native allocation bitmap updates must fit on the last log page");

_Static_assert((LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES) % 8 == 0,
               "index log decoder expects an aligned open-attribute record");
_Static_assert(LOG_DATA + 4 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES +
               2 * LOG_OPERATION_BYTES + LOG_CHECKPOINT_BYTES + 2 * NTFS_NATIVE_INDEX_PREFIX +
               NTFS_NATIVE_INDEX_BITMAPS * (2 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_OPERATION_BYTES + 16) <=
               NTFS_WRITE_LOG_PAGE, "index and bitmap updates must fit on the final log page");

/* A final index page with separate bitmap pages has room for a larger
 * pair of images, including the LCN array for 512-byte clusters. */
_Static_assert(LOG_DATA + 4 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES +
               LOG_OPERATION_HEADER_BYTES + (NTFS_NATIVE_INDEX_BYTES / NTFS_LOG_SECTOR_BYTES) * 8 +
               LOG_OPERATION_BYTES + LOG_CHECKPOINT_BYTES + 2 * NTFS_NATIVE_FINAL_INDEX_PREFIX <=
               NTFS_WRITE_LOG_PAGE, "index images must fit on a separate final log page");

#define LOG_COMPACT_INDEX_BYTES (LOG_DATA + LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES + 16u + \
    NTFS_NATIVE_NAME_EDITS * (LOG_HEADER + LOG_OPERATION_BYTES + 2u * NTFS_NATIVE_NAME_DUP_BYTES))
_Static_assert(LOG_COMPACT_INDEX_BYTES + LOG_HEADER + LOG_OPERATION_BYTES <= LOG_BACKUP_BYTES,
               "compact index edits must fit inside a non-final page backup");
_Static_assert(LOG_COMPACT_INDEX_BYTES + 2 * LOG_HEADER + LOG_OPERATION_BYTES + LOG_CHECKPOINT_BYTES +
               NTFS_NATIVE_INDEX_BITMAPS * (2 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_OPERATION_BYTES + 16) <=
               NTFS_WRITE_LOG_PAGE, "compact index and bitmap changes must fit on the final page");

_Static_assert(LOG_DATA + LOG_HEADER + LOG_OPERATION_BYTES +
               NTFS_NATIVE_BITMAPS_PER_PAGE * (2 * LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_OPERATION_BYTES + 16) <=
               LOG_BACKUP_BYTES, "bitmap page must fit inside its backup");

_Static_assert(NTFS_NATIVE_TX_PAGES <= NTFS_STAGE_MAX_WRITES + 1, "native log writes must fit in the shared writer");

_Static_assert(NTFS_NATIVE_EARLY_INDEX_PREFIX == LOG_EARLY_INDEX_PREFIX,
               "early index edits must fit inside the backup");

_Static_assert(LOG_BACKUP_OFFSET + 8 + LOG_BACKUP_BYTES < NTFS_WRITE_LOG_PAGE,
               "native log backup must fit inside a no-op record");
_Static_assert(LOG_DATA + 4 * LOG_HEADER + LOG_CHECKPOINT_BYTES + LOG_OPEN_ATTRIBUTE_BYTES +
               LOG_OPERATION_HEADER_BYTES + LOG_FILE_SECTORS * 8u + 2 * NTFS_NATIVE_FILE_BYTES +
               LOG_OPERATION_BYTES <= LOG_BACKUP_BYTES,
               "an early native log page must fit inside its backup");

static unsigned LogOffsetBits(uint64_t size)
{
    unsigned bits = 0;

    for (size /= 8; size; size >>= 1)
        ++bits;
    return bits;
}

static uint8_t *AppendRecord(struct LogPage *log, unsigned type, unsigned transaction,
                              unsigned bytes, unsigned flags)
{
    uint8_t *header = log->page + log->next;
    uint64_t lsn = log->sequence_base | ((log->home + log->next) / 8u);

    NTFSPut64(header, lsn);
    NTFSPut64(header + 8, transaction ? log->last : 0);
    NTFSPut32(header + 24, bytes);
    NTFSPut32(header + 32, type);
    NTFSPut32(header + 36, transaction);
    NTFSPut16(header + 40, flags);
    log->last = lsn;
    log->next += ALIGNED(LOG_HEADER + bytes);
    log->body_bytes = bytes;
    return header + LOG_HEADER;
}

/* Store the page's sector trailers in its update sequence array. */
static void ProtectPage(uint8_t *page, unsigned fixups, uint16_t tag)
{
    unsigned i;

    NTFSPut16(page + 4, fixups);
    NTFSPut16(page + 6, 9);
    NTFSPut16(page + fixups, tag);
    for (i = 1; i < 9; ++i) {
        uint8_t *end = page + 512u * i - 2;

        NTFSPut16(page + fixups + 2u * i, NTFSGet16(end));
        NTFSPut16(end, tag);
    }
}

static void FinishLogPage(const struct LogPage *log)
{
    uint8_t *page = log->page;

    memcpy(page, "RCRD", 4);
    NTFSPut64(page + 8, log->last);
    NTFSPut32(page + 16, LOG_RECORD_END);
    NTFSPut16(page + 20, 1);
    NTFSPut16(page + 22, 1);
    NTFSPut16(page + 24, log->next);
    NTFSPut64(page + 32, log->last);
    if (log->major == 2)
        NTFSPut32(page + NTFS_LOG2_PAGE_FILE_OFFSET, (uint32_t)log->home);
    ProtectPage(page, 40, log->update_tag);
}

static int AdvanceLogPage(struct LogWriter *writer)
{
    struct LogPage *page = &writer->page;
    unsigned space = NTFS_WRITE_LOG_PAGE - page->next;

    if (writer->count == writer->capacity)
        return 0;
    if (space >= LOG_HEADER + LOG_OPERATION_BYTES) {
        unsigned flags = writer->legacy_padding ? 0 : LOG_NOOP_FLAGS;
        uint8_t *noop = AppendRecord(page, 1, LOG_CLIENT_TX, space - LOG_HEADER, flags);

        NTFSPut64(noop - LOG_HEADER + 16, writer->undo_head);
        NTFSPut16(noop + 4, LOG_OPERATION_BYTES);
        NTFSPut16(noop + 8, LOG_OPERATION_BYTES);
        if (!writer->legacy_padding) {
            /* Match the NTFS client's no-op for the open MFT stream.
             * Windows expects this form when walking to the next page. */
            NTFSPut16(noop + 12, 24);
            NTFSPut16(noop + 22, LOG_FILE_SECTORS);
            NTFSPut64(noop + 32, UINT64_MAX);
        }
    }
    FinishLogPage(page);
    ++writer->count;
    page->home += NTFS_WRITE_LOG_PAGE;
    page->page += NTFS_WRITE_LOG_PAGE;
    page->next = LOG_DATA;
    return 1;
}

/* The padding keeps the backwards walk able to find the next boundary. */
static uint8_t *NextRecord(struct LogWriter *writer, unsigned type, unsigned transaction,
                            unsigned bytes, unsigned flags)
{
    struct LogPage *page = &writer->page;
    unsigned needed = ALIGNED(LOG_HEADER + bytes);
    unsigned space = NTFS_WRITE_LOG_PAGE - page->next;
    const unsigned min_padding = LOG_HEADER + LOG_OPERATION_BYTES;

    if (needed > NTFS_WRITE_LOG_PAGE - LOG_DATA - min_padding)
        return NULL;
    if ((needed > space || (space - needed >= LOG_HEADER && space - needed < min_padding)) &&
        !AdvanceLogPage(writer))
        return NULL;
    return AppendRecord(page, type, transaction, bytes, flags);
}

static uint8_t *AppendOperation(struct LogWriter *writer, unsigned op, unsigned undo,
                                unsigned bytes, unsigned flags)
{
    uint8_t *body = NextRecord(writer, 1, LOG_CLIENT_TX, bytes, flags);

    if (!body)
        return NULL;
    NTFSPut16(body, op);
    NTFSPut16(body + 2, undo);
    NTFSPut16(body + 4, LOG_OPERATION_BYTES);
    NTFSPut16(body + 8, LOG_OPERATION_BYTES);
    NTFSPut16(body + 12, 24); /* first open-attribute slot */
    return body;
}

/* Seed the preceding page with an inactive checkpoint and a no-op that
 * consumes its remaining space. Readers walking back around the log
 * ring can resolve the record boundary at the first page. */
static void BuildPreviousPage(uint8_t *page, uint64_t home, uint64_t sequence, unsigned major,
                              uint16_t tag, const char *marker, const uint8_t *backup)
{
    struct LogPage log = {
        .page = page, .next = LOG_DATA, .home = home, .sequence_base = sequence,
        .major = major, .update_tag = tag
    };
    uint8_t *record;

    memset(page, 0, NTFS_WRITE_LOG_PAGE);
    record = AppendRecord(&log, 2, 0, LOG_CHECKPOINT_BYTES, 0);
    NTFSPut32(record, 1);
    record = AppendRecord(&log, 1, LOG_CLIENT_TX, NTFS_WRITE_LOG_PAGE - log.next - LOG_HEADER, 0);
    NTFSPut64(record - LOG_HEADER + 8, 0); /* no previous record in this transaction */
    NTFSPut16(record + 4, 32);
    NTFSPut16(record + 8, 32);
    if (marker)
        memcpy(page + LOG_BACKUP_OFFSET, marker, 8);
    if (backup)
        memcpy(page + LOG_BACKUP_OFFSET + 8, backup, LOG_BACKUP_BYTES);
    FinishLogPage(&log);
}

/* Reserve the preceding generation for the wrap anchor and backups.
 * The latter carry only the used prefix of each early record page. */
static uint64_t PreviousLogPage(uint64_t size, unsigned slot)
{
    return size - (slot + 1u) * NTFS_WRITE_LOG_PAGE;
}

static unsigned PrecedingLogPages(uint64_t size, unsigned count, unsigned major)
{
    return size >= NTFSNativeLogHome(major) + 2 * count * NTFS_WRITE_LOG_PAGE ? count : 1;
}

static int BuildLogBackup(uint8_t *page, uint64_t home, uint64_t sequence, unsigned major,
                          uint16_t tag, const uint8_t *source)
{
    unsigned at;

    /* Early pages end in no-op padding, apart from the sector tags.
     * Verify this representation before dropping any bytes. */
    for (at = LOG_BACKUP_BYTES; at < NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES) {
        static const uint8_t zero[NTFS_LOG_SECTOR_BYTES - 2];

        if (memcmp(source + at, zero, sizeof(zero)) || NTFSGet16(source + at + sizeof(zero)) != tag)
            return 0;
    }
    BuildPreviousPage(page, home, sequence, major, tag, LOG_BACKUP_PAGE, source);
    return 1;
}

/* Change only the tag on an already protected page. Its saved trailers
 * stay the same, so an old tag can also reconstruct the exact preimage. */
static void RetagPage(uint8_t *page, unsigned bytes, uint16_t tag)
{
    unsigned end;

    NTFSPut16(page + NTFSGet16(page + 4), tag);
    for (end = NTFS_LOG_SECTOR_BYTES; end <= bytes; end += NTFS_LOG_SECTOR_BYTES)
        NTFSPut16(page + end - 2, tag);
}

static int SameRestartTail(const uint8_t *a, const uint8_t *b)
{
    return !memcmp(a + NTFS_LOG_SECTOR_BYTES, b + NTFS_LOG_SECTOR_BYTES,
                   NTFS_WRITE_LOG_PAGE - NTFS_LOG_SECTOR_BYTES);
}

/* A one-sector restart write is possible only when the old tails
 * already match. Restore the new tag for a full-page replacement. */
static int RetainRestartTail(uint8_t *restart, const uint8_t *previous)
{
    unsigned usa = NTFSGet16(restart + 4);
    uint16_t tag = NTFSGet16(restart + usa);

    if (NTFSGet32(restart + 4) != NTFSGet32(previous + 4))
        return 0;
    RetagPage(restart, NTFS_WRITE_LOG_PAGE, NTFSGet16(previous + usa));
    if (SameRestartTail(restart, previous))
        return 1;
    RetagPage(restart, NTFS_WRITE_LOG_PAGE, tag);
    return 0;
}

/* The new slot can be inactive or uninitialized. A raw update
 * replaces the protected bytes directly, without opening the old FILE. */
static int EncodeFilePreimage(const uint8_t *before, uint8_t *decoded, uint8_t *original)
{
    static const uint8_t blank[NTFS_NATIVE_FILE_BYTES];
    unsigned tag;

    memcpy(decoded, before, NTFS_NATIVE_FILE_BYTES);
    if (!memcmp(decoded, blank, sizeof(blank))) {
        memset(original, 0, NTFS_NATIVE_FILE_BYTES);
        return 1;
    }
    if (NTFSEncodeRecord(decoded, original, NTFS_NATIVE_FILE_BYTES, "FILE") != NTFS_RECORD_OK)
        return 0;
    tag = NTFSGet16(before + NTFSGet16(before + 4));
    RetagPage(original, NTFS_NATIVE_FILE_BYTES, tag);
    return 1;
}

static int AppendResidentUpdate(struct LogWriter *writer, const struct NTFSResidentWrite *change, uint8_t *home)
{
    unsigned clusters = (change->sector_in_cluster + LOG_FILE_SECTORS +
        change->sectors_per_cluster - 1) / change->sectors_per_cluster;
    unsigned redo_offset = LOG_OPERATION_HEADER_BYTES + clusters * 8u;
    unsigned undo_offset = redo_offset + NTFS_NATIVE_FILE_BYTES;
    int raw_file = writer->raw_files || change->raw_file;
    unsigned op = raw_file ? NTFS_LOG_UPDATE_NONRESIDENT : NTFS_LOG_INITIALIZE_FILE;
    uint8_t *record, *redo;
    unsigned i;

    if (raw_file && !home)
        return 0;
    record = AppendOperation(writer, op, op, undo_offset + NTFS_NATIVE_FILE_BYTES, 0);
    if (!record)
        return 0;
    NTFSPut64(record - LOG_HEADER + 16, writer->undo_head);
    writer->undo_head = writer->page.last;
    NTFSPut16(record + 4, redo_offset);
    NTFSPut16(record + 6, NTFS_NATIVE_FILE_BYTES);
    NTFSPut16(record + 8, undo_offset);
    NTFSPut16(record + 10, NTFS_NATIVE_FILE_BYTES);
    NTFSPut16(record + 14, clusters);
    if (change->mft_mirror)
        NTFSPut16(record + 12, LOG_INDEX_SLOT);
    if (raw_file && (writer->raw_files || writer->indexes[0])) {
        /* Nonresident updates express their offset in bytes. Use that
         * field so readers place the image in the correct FILE slot. */
        NTFSPut16(record + 16, change->sector_in_cluster * NTFS_LOG_SECTOR_BYTES);
    } else {
        NTFSPut16(record + 20, change->sector_in_cluster);
    }
    NTFSPut16(record + 22, raw_file ? 0 : LOG_FILE_SECTORS);
    NTFSPut64(record + 24, change->vcn);
    for (i = 0; i < clusters; ++i)
        NTFSPut64(record + LOG_OPERATION_HEADER_BYTES + i * 8u, change->lcn + i);
    /* An existing FILE replacement uses an exact nonresident write to
     * $MFT. InitializeFileRecordSegment describes creation and readers
     * can skip it when it has another initializer as undo. */
    redo = record + redo_offset;
    if (change->after_record) {
        memcpy(redo, change->after_record, NTFS_NATIVE_FILE_BYTES);
    } else {
        memcpy(redo, change->before_record, NTFS_NATIVE_FILE_BYTES);
        memcpy(redo + change->value_offset, change->after, change->bytes);
    }
    memcpy(record + undo_offset, change->before_record, NTFS_NATIVE_FILE_BYTES);
    if (home) {
        /* Encode the exact image logged for redo, with the same FILE LSN
         * and update sequence that replay would put on disk. */
        if (writer->bootstrap_lsn && !change->mft_mirror)
            writer->bootstrap_lsn = writer->page.last;
        NTFSPut64(redo + 8, change->mft_mirror ? writer->bootstrap_lsn : writer->page.last);
        if (NTFSEncodeRecord(redo, home, NTFS_NATIVE_FILE_BYTES, "FILE") != NTFS_RECORD_OK)
            return 0;
        if (raw_file) {
            /* The raw redo and undo are exact sector images. Use the
             * redo area as temporary space while encoding the preimage. */
            uint8_t original[NTFS_NATIVE_FILE_BYTES];

            if (!EncodeFilePreimage(change->before_record, redo, original))
                return 0;
            /* The home's tail sectors reach disk before its first sector.
             * Keep an existing FILE on its old tag so the record stays
             * readable with either half old, and its LSN still selects
             * redo. Windows marks a FILE with mixed tags bad and does not
             * replay it. A blank slot has no tag to keep. */
            if (writer->bootstrap_lsn || (!writer->legacy_tags && !memcmp(original, "FILE", 4)))
                RetagPage(home, NTFS_NATIVE_FILE_BYTES, NTFSGet16(original + NTFSGet16(original + 4)));
            if (writer->bootstrap_lsn &&
                memcmp(home + NTFS_LOG_SECTOR_BYTES, original + NTFS_LOG_SECTOR_BYTES,
                       NTFS_NATIVE_FILE_BYTES - NTFS_LOG_SECTOR_BYTES))
                return 0;
            memcpy(redo, home, NTFS_NATIVE_FILE_BYTES);
            if (writer->decoded_files && !writer->bootstrap_lsn) {
                /* The FILE cache handles protection when replay flushes.
                 * Passing tags as payload would overwrite trailer data. */
                if (NTFSDecodeRecord(redo, NTFS_NATIVE_FILE_BYTES, "FILE") != NTFS_RECORD_OK ||
                    (!memcmp(original, "FILE", 4) &&
                     NTFSDecodeRecord(original, sizeof(original), "FILE") != NTFS_RECORD_OK))
                    return 0;
            }
            memcpy(record + undo_offset, original, sizeof(original));
        } else {
            /* Legacy initializer logs use decoded bytes and the old tag. */
            NTFSPut16(redo + NTFSGet16(redo + 4), NTFSGet16(change->before_record + NTFSGet16(redo + 4)));
        }
    }
    return 1;
}

/* The image tool replaces bytes in an existing value without changing
 * its length. Keep both payload offsets and the client record aligned. */
static int AppendResidentValue(struct LogWriter *writer, const struct NTFSResidentWrite *change)
{
    unsigned i, clusters = (change->sector_in_cluster + LOG_FILE_SECTORS +
        change->sectors_per_cluster - 1) / change->sectors_per_cluster;
    unsigned redo = LOG_OPERATION_HEADER_BYTES + clusters * 8u;
    unsigned undo = redo + ALIGNED(change->bytes);
    uint8_t *body = AppendOperation(writer, NTFS_LOG_UPDATE_RESIDENT, NTFS_LOG_UPDATE_RESIDENT,
                                    undo + ALIGNED(change->bytes), 0);

    if (!body)
        return 0;
    NTFSPut64(body - LOG_HEADER + 16, writer->undo_head);
    writer->undo_head = writer->page.last;
    NTFSPut16(body + 4, redo);
    NTFSPut16(body + 6, change->bytes);
    NTFSPut16(body + 8, undo);
    NTFSPut16(body + 10, change->bytes);
    NTFSPut16(body + 14, clusters);
    NTFSPut16(body + 16, change->attribute_offset);
    NTFSPut16(body + 18, change->value_offset - change->attribute_offset);
    NTFSPut16(body + 20, change->sector_in_cluster);
    NTFSPut16(body + 22, LOG_FILE_SECTORS);
    NTFSPut64(body + 24, change->vcn);
    for (i = 0; i < clusters; ++i)
        NTFSPut64(body + LOG_OPERATION_HEADER_BYTES + i * 8u, change->lcn + i);
    memcpy(body + redo, change->after, change->bytes);
    memcpy(body + undo, change->before_record + change->value_offset, change->bytes);
    return 1;
}

static void BuildLogRestart(uint8_t *restart, uint64_t size, uint64_t last,
                            unsigned last_bytes, uint64_t checkpoint, unsigned major)
{
    uint8_t *area, *client;

    memset(restart, 0, NTFS_WRITE_LOG_PAGE);
    memcpy(restart, "RSTR", 4);
    NTFSPut32(restart + 16, NTFS_WRITE_LOG_PAGE);
    NTFSPut32(restart + 20, NTFS_WRITE_LOG_PAGE);
    NTFSPut16(restart + 24, LOG_RESTART_DATA);
    NTFSPut16(restart + 26, major == 1);
    NTFSPut16(restart + 28, major);
    area = restart + LOG_RESTART_DATA;
    NTFSPut64(area, last);
    NTFSPut16(area + 8, 1);
    NTFSPut16(area + 10, UINT16_MAX); /* no free client */
    NTFSPut32(area + 16, 64 - LogOffsetBits(size));
    NTFSPut16(area + 20, LOG_CLIENT_DATA + 160);
    NTFSPut16(area + 22, LOG_CLIENT_DATA);
    NTFSPut64(area + 24, size);
    NTFSPut32(area + 32, last_bytes);
    NTFSPut16(area + 36, LOG_HEADER);
    NTFSPut16(area + 38, LOG_DATA);
    NTFSPut32(area + 40, 1);
    client = area + LOG_CLIENT_DATA;
    NTFSPut64(client, checkpoint);
    NTFSPut64(client + 8, checkpoint);
    NTFSPut16(client + 16, UINT16_MAX);
    NTFSPut16(client + 18, UINT16_MAX);
    NTFSPut32(client + 28, 8);
    memcpy(client + 32, "N\0T\0F\0S\0", 8);
    ProtectPage(restart, 30, 1);
}

static uint8_t *AppendOpenAttribute(struct LogWriter *writer, unsigned slot, uint32_t type,
                               uint64_t reference, unsigned sectors, uint64_t checkpoint, const uint8_t *name)
{
    unsigned bytes = name ? LOG_INDEX_NAME_BYTES : 0;
    /* The filename index name lives in the undo payload. Windows only
     * reads that payload when the flag used for unnamed streams is clear. */
    unsigned flags = bytes && !writer->legacy_named_open ? 0 : 4;
    uint8_t *record = AppendOperation(writer, NTFS_LOG_OPEN_ATTRIBUTE, NTFS_LOG_NOOP,
                                      LOG_OPEN_ATTRIBUTE_BYTES + bytes, flags);

    if (!record)
        return NULL;
    NTFSPut16(record + 6, LOG_OPEN_ATTRIBUTE_BYTES - LOG_OPERATION_BYTES);
    NTFSPut16(record + 8, LOG_OPEN_ATTRIBUTE_BYTES);
    NTFSPut16(record + 10, bytes);
    NTFSPut16(record + 12, slot);
    NTFSPut16(record + 20, sectors);
    NTFSPut64(record + 32, UINT64_MAX);
    NTFSPut32(record + 40, UINT32_MAX);
    NTFSPut32(record + 48, type);
    NTFSPut64(record + 56, reference);
    NTFSPut64(record + 64, checkpoint);
    if (name) {
        /* Replay must read and protect the whole INDX block even
         * when the nonresident update replaces only its used prefix. */
        NTFSPut32(record + 44, NTFS_NATIVE_INDEX_BYTES);
        memcpy(record + LOG_OPEN_ATTRIBUTE_BYTES, name, bytes);
    }
    return record;
}

/* Keep the original update sequence valid while publishing trailing
 * sectors. Until the first sector is written the old LSN requests redo. */
static int EncodeIndexHome(uint8_t *decoded, uint8_t *raw)
{
    uint16_t tag = NTFSGet16(decoded + 40);

    if (NTFSEncodeRecord(decoded, raw, NTFS_NATIVE_INDEX_BYTES, "INDX") != NTFS_RECORD_OK)
        return 0;
    NTFSPut16(decoded + 40, tag);
    RetagPage(raw, NTFS_NATIVE_INDEX_BYTES, tag);
    return 1;
}

static int AppendIndexNames(struct LogWriter *writer, struct NTFSNativeIndexEdit *index, unsigned slot,
                            unsigned cluster_sectors)
{
    const unsigned sectors = NTFS_NATIVE_INDEX_BYTES / NTFS_LOG_SECTOR_BYTES;
    const unsigned clusters = sectors / cluster_sectors;
    const unsigned redo = LOG_OPERATION_HEADER_BYTES + clusters * 8;
    const unsigned undo = redo + NTFS_NATIVE_NAME_DUP_BYTES;
    const uint64_t lcn = index->physical / (cluster_sectors * NTFS_LOG_SECTOR_BYTES);
    uint8_t *body;
    unsigned i, j;

    if (!index->name_count)
        return 0;
    for (i = 0; i < index->name_count; ++i) {
        const unsigned tail = undo + NTFS_NATIVE_NAME_DUP_BYTES;
        unsigned entry = index->name_offsets[i];

        body = AppendOperation(writer, NTFS_LOG_UPDATE_INDEX_NAME, NTFS_LOG_UPDATE_INDEX_NAME,
                               tail + (i ? 0 : 16), 0);
        if (!body)
            return 0;
        NTFSPut64(body - LOG_HEADER + 16, writer->undo_head);
        writer->undo_head = writer->page.last;
        NTFSPut16(body + 4, redo);
        NTFSPut16(body + 6, NTFS_NATIVE_NAME_DUP_BYTES);
        NTFSPut16(body + 8, undo);
        NTFSPut16(body + 10, NTFS_NATIVE_NAME_DUP_BYTES);
        NTFSPut16(body + 12, slot);
        NTFSPut16(body + 14, clusters);
        NTFSPut16(body + 18, entry);
        NTFSPut16(body + 22, sectors);
        NTFSPut64(body + 24, index->vcn);
        for (j = 0; j < clusters; ++j)
            NTFSPut64(body + LOG_OPERATION_HEADER_BYTES + j * 8, lcn + j);
        memcpy(body + redo, index->after + entry + 24, NTFS_NATIVE_NAME_DUP_BYTES);
        memcpy(body + undo, index->before + entry + 24, NTFS_NATIVE_NAME_DUP_BYTES);
        if (!i) {
            /* The native verifier also needs the original first-sector LSN.
             * The extra bytes are outside the redo and undo payloads. */
            memcpy(body + tail, LOG_INDEX_NAME_UNDO, 8);
            NTFSPut64(body + tail + 8, NTFSGet64(index->before + 8));
        }
    }
    NTFSPut64(index->after + 8, writer->page.last);
    return EncodeIndexHome(index->before, index->original) && EncodeIndexHome(index->after, index->home);
}

static int AppendIndexEdit(struct LogWriter *writer, struct NTFSNativeIndexEdit *index,
                           unsigned slot, uint64_t checkpoint, unsigned cluster_sectors)
{
    static const uint8_t name[] = { '$', 0, 'I', 0, '3', 0, '0', 0 };
    const unsigned sectors = NTFS_NATIVE_INDEX_BYTES / NTFS_LOG_SECTOR_BYTES;
    const unsigned clusters = sectors / cluster_sectors;
    const unsigned redo = LOG_OPERATION_HEADER_BYTES + clusters * 8;
    const unsigned bytes = index->bytes, undo = redo + bytes;
    const uint64_t lcn = index->physical / (cluster_sectors * NTFS_LOG_SECTOR_BYTES);
    uint8_t *record;
    unsigned i;

    if (!AdvanceLogPage(writer) ||
        !(record = AppendOpenAttribute(writer, slot, 0xa0, index->reference, sectors, checkpoint, name)))
        return 0;
    if (index->compact) {
        NTFSPut16(record + 20, 0);
        NTFSPut16(record + 22, sectors);
        return AppendIndexNames(writer, index, slot, cluster_sectors);
    }
    record = AppendOperation(writer, NTFS_LOG_UPDATE_NONRESIDENT, NTFS_LOG_UPDATE_NONRESIDENT, undo + bytes, 0);
    if (!record)
        return 0;
    NTFSPut64(record - LOG_HEADER + 16, writer->undo_head);
    writer->undo_head = writer->page.last;
    NTFSPut16(record + 4, redo);
    NTFSPut16(record + 6, bytes);
    NTFSPut16(record + 8, undo);
    NTFSPut16(record + 10, bytes);
    NTFSPut16(record + 12, slot);
    NTFSPut16(record + 14, clusters);
    /* Match the INDX block length in a native index update record. */
    NTFSPut16(record + 22, sectors);
    NTFSPut64(record + 24, index->vcn);
    for (i = 0; i < clusters; ++i)
        NTFSPut64(record + LOG_OPERATION_HEADER_BYTES + i * 8, lcn + i);
    NTFSPut64(index->after + 8, writer->page.last);
    memcpy(record + redo, index->after, bytes);
    memcpy(record + undo, index->before, bytes);
    return EncodeIndexHome(index->before, index->original) && EncodeIndexHome(index->after, index->home);
}

static int AppendBitmapUpdate(struct LogWriter *writer, const struct NTFSNativeBitmap *bitmap,
                              unsigned slot, uint64_t checkpoint, int open)
{
    uint8_t *record;

    if (open && !AppendOpenAttribute(writer, slot, bitmap->type, bitmap->reference, bitmap->sectors_per_cluster, checkpoint, NULL))
        return 0;
    record = AppendOperation(writer, bitmap->allocate ? NTFS_LOG_SET_BITS : NTFS_LOG_CLEAR_BITS,
                             bitmap->allocate ? NTFS_LOG_CLEAR_BITS : NTFS_LOG_SET_BITS, LOG_OPERATION_BYTES + 16, 0);
    if (!record)
        return 0;
    NTFSPut64(record - LOG_HEADER + 16, writer->undo_head);
    writer->undo_head = writer->page.last;
    NTFSPut16(record + 6, 8);
    NTFSPut16(record + 8, LOG_OPERATION_BYTES + 8);
    NTFSPut16(record + 10, 8);
    NTFSPut16(record + 12, slot);
    NTFSPut16(record + 14, 1);
    /* Bitmap operations leave the FILE/INDX record size field zero. */
    NTFSPut64(record + 24, bitmap->vcn);
    NTFSPut64(record + 32, bitmap->lcn);
    NTFSPut32(record + LOG_OPERATION_BYTES, bitmap->bit);
    NTFSPut32(record + LOG_OPERATION_BYTES + 4, bitmap->count);
    memcpy(record + LOG_OPERATION_BYTES + 8, record + LOG_OPERATION_BYTES, 8);
    return 1;
}

static unsigned BitmapAttributeSlot(const struct NTFSNativeBitmaps *bitmaps, unsigned index)
{
    unsigned i;

    for (i = 0; i < index; ++i)
        if (NTFSNativeBitmapAt(bitmaps, i)->reference == NTFSNativeBitmapAt(bitmaps, index)->reference &&
            NTFSNativeBitmapAt(bitmaps, i)->type == NTFSNativeBitmapAt(bitmaps, index)->type)
            break;
    return i;
}

static int AppendBitmapChanges(struct LogWriter *writer, const struct NTFSNativeBitmaps *bitmaps,
                               unsigned begin, unsigned end, unsigned indexes, uint64_t checkpoint)
{
    unsigned i;

    for (i = begin; i < end; ++i) {
        unsigned slot = BitmapAttributeSlot(bitmaps, i);

        if (!AppendBitmapUpdate(writer, NTFSNativeBitmapAt(bitmaps, i),
                                LOG_INDEX_SLOT + LOG_OPERATION_BYTES * (slot + indexes), checkpoint, slot == i))
            return 0;
    }
    return 1;
}

/* A run of backed-up bitmap pages can follow the first FILE page.
 * Keep the original inline layout when the bitmap edits fit there. */
static unsigned BitmapLogPages(const struct NTFSNativeBitmaps *bitmaps, const struct NTFSNativeIndexEdit *index)
{
    if (!bitmaps || (bitmaps->count <= NTFS_NATIVE_INLINE_BITMAPS &&
        (!index || index->bitmap_first || (bitmaps->count <= NTFS_NATIVE_INDEX_BITMAPS + 1 &&
         (index->compact || index->bytes <= NTFS_NATIVE_INDEX_PREFIX)))))
        return 0;
    return (bitmaps->count + NTFS_NATIVE_BITMAPS_PER_PAGE - 1) / NTFS_NATIVE_BITMAPS_PER_PAGE;
}

static int SplitBitmapPages(unsigned count, const struct NTFSNativeBitmaps *bitmaps,
                            const struct NTFSNativeIndexEdit *index)
{
    return count < NTFS_NATIVE_RESIZE_PAGES && index && !index->bitmap_first &&
        bitmaps && bitmaps->count > NTFS_NATIVE_INDEX_BITMAPS;
}

/* The NTFS client uses its 1.0 checkpoint and open-attribute format
 * under LFS 1.1. Keep one transaction across all record pages. */
static int BuildResidentWrites(struct LogWriter *writer, uint8_t *restart,
                               uint64_t size, uint64_t floor,
                               const struct NTFSResidentWrite *changes, unsigned count,
                               const struct NTFSNativeBitmaps *bitmaps)
{
    unsigned offset_bits = LogOffsetBits(size), i, last_bytes, forget_bytes, early = 0;
    unsigned maps = bitmaps ? bitmaps->count : 0;
    /* A growth transaction changes only record zero and its mirror, and
     * both homes agree byte for byte. Windows logs record zero alone and
     * refreshes the mirror itself. A replayed mirror redo is flushed on
     * its own and leaves the copies out of step. Older writers logged it. */
    int growing_mft = count == 2 && changes[1].mft_mirror;
    unsigned indexes = writer->index_count + (growing_mft && writer->legacy_mirror);
    int bitmap_first = writer->indexes[0] && writer->indexes[0]->bitmap_first;
    uint64_t checkpoint, step, last;
    struct LogPage *page = &writer->page;
    uint8_t *record;

    if (writer->index_count &&
        (!changes[0].sectors_per_cluster ||
         (NTFS_NATIVE_INDEX_BYTES / NTFS_LOG_SECTOR_BYTES) % changes[0].sectors_per_cluster))
        return 0;
    page->sequence_base = floor & ~(UINT64_MAX >> (64 - offset_bits));
    step = UINT64_C(1) << offset_bits;
    if (page->sequence_base > UINT64_MAX - 2 * step)
        return 0;
    page->sequence_base += 2 * step;
    record = NextRecord(writer, 2, 0, LOG_CHECKPOINT_BYTES, 0);
    if (!record)
        return 0;
    NTFSPut32(record, 1);
    checkpoint = page->last;
    if (!AppendOpenAttribute(writer, 24, 0x80, changes[0].reference, changes[0].sectors_per_cluster, checkpoint, NULL))
        return 0;
    writer->undo_head = page->last;
    writer->bootstrap_lsn = growing_mft ? page->last : 0;

    for (i = 0; i < count; ++i) {
        uint8_t *home = writer->home ? writer->home + i * NTFS_NATIVE_FILE_BYTES : NULL;

        if (changes[i].mft_mirror && !writer->legacy_mirror) {
            if (home)
                memcpy(home, writer->home, NTFS_NATIVE_FILE_BYTES);
            continue;
        }
        if (changes[i].mft_mirror &&
            (!AdvanceLogPage(writer) ||
             !AppendOpenAttribute(writer, LOG_INDEX_SLOT, 0x80, changes[i].reference,
                                  changes[i].sectors_per_cluster, checkpoint, NULL)))
            return 0;
        if (writer->resident_edits ? !AppendResidentValue(writer, &changes[i]) :
            !AppendResidentUpdate(writer, &changes[i], home))
            return 0;
        if (i == 0 && writer->bitmap_pages) {
            unsigned begin = 0;

            while (begin < maps) {
                unsigned end = begin + NTFS_NATIVE_BITMAPS_PER_PAGE;

                if (end > maps)
                    end = maps;
                if (!AdvanceLogPage(writer) ||
                    !AppendBitmapChanges(writer, bitmaps, begin, end, indexes, checkpoint))
                    return 0;
                begin = end;
            }
            if (count > 1 && !AdvanceLogPage(writer))
                return 0;
            maps = 0;
        }
    }

    if (!writer->bitmap_pages && SplitBitmapPages(count, bitmaps, writer->indexes[0])) {
        /* Keep the last FILE page inside its backup prefix. Use
         * any remaining room there before placing the INDX redo/undo.
         * The final INDX page holds at most two more bitmap operations. */
        const unsigned limit = LOG_BACKUP_BYTES - LOG_HEADER - LOG_OPERATION_BYTES;
        unsigned end = page->next;

        while (early < maps) {
            unsigned bytes = ALIGNED(LOG_HEADER + LOG_OPERATION_BYTES + 16);

            if (BitmapAttributeSlot(bitmaps, early) == early)
                bytes += ALIGNED(LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES);
            if (end > limit || bytes > limit - end)
                break;
            end += bytes;
            ++early;
        }
        if (maps - early > NTFS_NATIVE_INDEX_BITMAPS ||
            !AppendBitmapChanges(writer, bitmaps, 0, early, indexes, checkpoint) ||
            writer->count != count || page->next > limit)
            return 0;
    }
    if (!bitmap_first)
        for (i = 0; i < writer->index_count; ++i)
            if (!AppendIndexEdit(writer, writer->indexes[i], LOG_INDEX_SLOT + i * LOG_OPERATION_BYTES, checkpoint,
                                 changes[0].sectors_per_cluster))
                return 0;

    if (!AppendBitmapChanges(writer, bitmaps, early, maps, indexes, checkpoint))
        return 0;

    /* Retaining an index block can release several runs. Log the bitmap
     * changes with the parent so the final page can hold both INDX images. */
    if (bitmap_first) {
        if (page->next > LOG_BACKUP_BYTES - LOG_HEADER - LOG_OPERATION_BYTES ||
            !AppendIndexEdit(writer, writer->indexes[0], LOG_INDEX_SLOT, checkpoint, changes[0].sectors_per_cluster))
            return 0;
        if (writer->indexes[1] &&
            !AppendIndexEdit(writer, writer->indexes[1], LOG_INDEX_SLOT + LOG_OPERATION_BYTES, checkpoint,
                             changes[0].sectors_per_cluster))
            return 0;
    }

    forget_bytes = LOG_OPERATION_BYTES;
    if (writer->home) {
        /* The closing checkpoint ends the last page. If the gap after it
         * would be too small for padding, the forget record absorbs it. */
        const unsigned space = NTFS_WRITE_LOG_PAGE - page->next;
        const unsigned closing = ALIGNED(LOG_HEADER + LOG_OPERATION_BYTES) + ALIGNED(LOG_HEADER + LOG_CHECKPOINT_BYTES);

        if (space >= closing && space - closing >= LOG_HEADER &&
            space - closing < LOG_HEADER + LOG_OPERATION_BYTES)
            forget_bytes += space - closing;
    }
    record = AppendOperation(writer, NTFS_LOG_FORGET, NTFS_LOG_COMPENSATION, forget_bytes, 2);
    if (!record)
        return 0;
    NTFSPut16(record + 20, changes[0].sectors_per_cluster);
    NTFSPut64(record + 32, UINT64_MAX);
    last = page->last;
    last_bytes = page->body_bytes;
    if (writer->home) {
        /* Closing the log publishes a restart strictly newer than the
         * pending one, so a crash between the two copies is unambiguous. */
        record = NextRecord(writer, 2, 0, LOG_CHECKPOINT_BYTES, 0);
        if (!record)
            return 0;
        NTFSPut32(record, 1);
        NTFSPut64(record + 8, page->last);
        writer->clean_lsn = page->last;
    }
    FinishLogPage(page);

    BuildLogRestart(restart, size, last, last_bytes, checkpoint, page->major);
    return 1;
}


static int ErasedBytes(const uint8_t *page, unsigned bytes)
{
    unsigned i;

    for (i = 0; i < bytes; i += 4)
        if (NTFSGet32(page + i) != UINT32_MAX)
            return 0;
    return 1;
}

/* Batch device reads while validating each record page separately. A
 * missing restart means the caller must prove the whole body is erased. */
static int CheckLogBody(const struct NTFSLogSource *source, const struct NTFSLogRestart *restart,
                        uint64_t ceiling, unsigned native_pages, unsigned preceding_pages)
{
    const uint64_t first = 2 * NTFS_WRITE_LOG_PAGE;
    const unsigned major = restart ? restart->major : 1;
    const uint64_t home = NTFSNativeLogHome(major);
    const unsigned buffer_bytes = 8 * NTFS_WRITE_LOG_PAGE;
    uint8_t *buffer = malloc(buffer_bytes);
    uint64_t at;
    uint32_t bytes;
    int ok = 0;

    if (!buffer || source->size % NTFS_WRITE_LOG_PAGE)
        goto done;
    for (at = first; at < source->size; at += bytes) {
        unsigned pos;

        bytes = source->size - at < buffer_bytes ? (unsigned)(source->size - at) : buffer_bytes;
        if (!source->read(source->context, at, buffer, bytes))
            goto done;
        for (pos = 0; pos < bytes; pos += NTFS_WRITE_LOG_PAGE) {
            uint8_t *page = buffer + pos;
            const uint64_t offset = at + pos;
            uint64_t last;

            /* Recovery checks these slots separately, or discards them
             * when an incomplete preparation has no pending restart. */
            if (native_pages && (offset == NTFSNativeLogTail(major, 0) || offset == NTFSNativeLogTail(major, 1) ||
                (offset >= home && offset < home + native_pages * NTFS_WRITE_LOG_PAGE) ||
                offset >= source->size - preceding_pages * NTFS_WRITE_LOG_PAGE))
                continue;
            if (ErasedBytes(page, NTFS_WRITE_LOG_PAGE))
                continue;
            if (!restart || !NTFSDecodeLogPage(page, restart))
                goto done;
            last = major == 1 && offset < home ? NTFSGet64(page + 32) : NTFSGet64(page + 8);
            if (last > ceiling || NTFSGet64(page + 32) > ceiling)
                goto done;
            if (major == 2 && offset < home && last) {
                uint32_t destination = NTFSGet32(page + NTFS_LOG2_PAGE_FILE_OFFSET);

                if (destination < home || destination >= source->size || destination % NTFS_WRITE_LOG_PAGE)
                    goto done;
            }
        }
    }
    ok = 1;
done:
    free(buffer);
    return ok;
}

static int IsCleanNativeRestart(const struct NTFSLogRestart *restart, uint64_t size)
{
    return restart->clean && (restart->client == UINT16_MAX ||
        (restart->client == 0 && restart->ntfs_client && restart->client_count == 1 &&
         restart->free_client == UINT16_MAX && restart->checkpoint <= restart->lsn &&
         restart->oldest <= restart->lsn)) &&
        (restart->major == 1 || restart->major == 2) &&
        size >= NTFSNativeLogHome(restart->major) + 2 * NTFS_WRITE_LOG_PAGE &&
        restart->size == size && restart->system_page == NTFS_WRITE_LOG_PAGE &&
        restart->record_page == NTFS_WRITE_LOG_PAGE && restart->record_header == LOG_HEADER &&
        restart->page_data == LOG_DATA && restart->sequence_bits == 64 - LogOffsetBits(size);
}

int NTFSValidateCleanWriteLog(const struct NTFSLogSource *source, const struct NTFSLogRestart *restart)
{
    return source->size <= NTFS_NATIVE_LOG_BYTES && IsCleanNativeRestart(restart, source->size) &&
        CheckLogBody(source, restart, restart->lsn, 0, 0);
}

static int KnownClosedLog(const struct NTFSNativeWriteState *state, const struct NTFSLogSource *source,
                          uint64_t lsn, const uint8_t *header)
{
    return state && state->log_size == source->size &&
        state->closed_lsn == lsn && state->restart_tag == NTFSGet16(header + NTFSGet16(header + 4));
}

/* A clean restart can still coexist with a newer log page. Do
 * not discard that history when starting a new sequence on the copy. */
static int CleanWriteLogFloor(const struct NTFSLogSource *source, const uint8_t *header,
                              uint8_t *scratch, uint32_t scratch_bytes, uint64_t *floor, int durable,
                              const struct NTFSNativeWriteState *state)
{
    struct NTFSLogRestart restart;

    if (NTFSSelectLogRestart(source, header, scratch, scratch_bytes, &restart) != 1 ||
        restart.size != source->size || restart.size % NTFS_WRITE_LOG_PAGE ||
        restart.system_page != NTFS_WRITE_LOG_PAGE || restart.record_page != NTFS_WRITE_LOG_PAGE ||
        (durable && !IsCleanNativeRestart(&restart, source->size)))
        return 0;
    if (!KnownClosedLog(state, source, restart.lsn, header) && !CheckLogBody(source, &restart, restart.lsn, 0, 0))
        return 0;
    *floor = restart.lsn;
    return 1;
}

#if defined(NTFS_VOLUME_TOOL) || !defined(__AROS__)
static int VerifyOverwrite(const struct NTFSLogImage *image, const struct NTFSLogReplay *verify,
                            const struct NTFSResidentWrite *change, const uint8_t *original,
                            uint8_t *record)
{
    unsigned first = NTFSGet16(original + 20);
    unsigned start = change->value_offset, end = start + change->bytes;
    uint64_t at = (change->lcn * change->sectors_per_cluster + change->sector_in_cluster) *
        NTFS_LOG_SECTOR_BYTES;

    if (first > start || end > NTFS_NATIVE_FILE_BYTES ||
        !NTFSLogImageRead(image, at, record, NTFS_NATIVE_FILE_BYTES))
        return 0;
    NTFSOverlayLogRecovery(verify, at, record, NTFS_NATIVE_FILE_BYTES);
    return NTFSDecodeRecord(record, NTFS_NATIVE_FILE_BYTES, "FILE") == NTFS_RECORD_OK &&
        !memcmp(record + first, original + first, start - first) &&
        !memcmp(record + start, change->after, change->bytes) &&
        !memcmp(record + end, original + end, NTFS_NATIVE_FILE_BYTES - end);
}

/* The caller publishes its private image only after replay proves every
 * staged update. The home records on the image are still unchanged. */
int NTFSStageResidentWrites(const struct NTFSImageIO *io, const struct NTFSStagedWrite *writes, unsigned count)
{
    struct NTFSLogImage *image = NTFSOpenLogImage(io);
    struct NTFSLogReplay *verify = NULL;
    const struct NTFSLogSource *source;
    struct NTFSResidentWrite *changes = NULL;
    struct LogWriter writer = {
        .page = { .next = LOG_DATA, .major = 1, .update_tag = 1 },
        .count = 1, .resident_edits = 1
    };
    uint8_t header[NTFS_LOG_SECTOR_BYTES], *scratch = NULL, *pages = NULL, *originals = NULL;
    const uint32_t work_bytes = 2 * NTFS_WRITE_LOG_PAGE;
    uint32_t scratch_bytes;
    uint64_t log_lsn = 0, floor, available_pages;
    unsigned i, j;
    int reuse, ok = 0;

    if (!count || count > NTFS_STAGE_MAX_WRITES || !image || !NTFSLogImageCanRecover(image))
        goto done;
    source = NTFSLogImageSource(image);
    if (source->size < NTFS_WRITE_LOG_HOME + 2 * NTFS_WRITE_LOG_PAGE ||
        source->size > UINT32_MAX || source->size % NTFS_WRITE_LOG_PAGE ||
        !source->read(source->context, 0, header, sizeof(header)) ||
        !(scratch_bytes = NTFSLogScratchBytes(header)))
        goto done;
    if (scratch_bytes < work_bytes)
        scratch_bytes = work_bytes;
    scratch = malloc(scratch_bytes);
    if (!scratch || NTFSInspectLog(source, header, scratch, scratch_bytes) != NTFS_LOG_CLEAN)
        goto done;
    reuse = !memcmp(header, "RSTR", 4);
    if (reuse && !CleanWriteLogFloor(source, header, scratch, scratch_bytes, &log_lsn, 0, NULL))
        goto done;

    if (reuse)
        writer.page.major = NTFSGet16(header + 28);
    writer.page.home = NTFSNativeLogHome(writer.page.major);
    if (source->size < writer.page.home + 2 * NTFS_WRITE_LOG_PAGE)
        goto done;
    available_pages = (source->size - writer.page.home) / NTFS_WRITE_LOG_PAGE - 1;
    writer.capacity = available_pages < count + 1 ? available_pages : count + 1;
    pages = calloc(writer.capacity, NTFS_WRITE_LOG_PAGE);
    originals = malloc(count * NTFS_NATIVE_FILE_BYTES);
    changes = malloc(count * sizeof(*changes));
    if (!pages || !originals || !changes || !NTFSLogImageWriteLSN(image, &floor))
        goto done;
    if (floor < log_lsn)
        floor = log_lsn;
    writer.page.page = pages;

    for (i = 0; i < count; ++i) {
        uint8_t *original = originals + i * NTFS_NATIVE_FILE_BYTES;

        for (j = 0; j < i; ++j)
            if (writes[i].record == writes[j].record)
                goto done;
        if (!NTFSLogImageResidentWrite(image, &changes[i], original, writes[i].record,
                                       writes[i].offset, writes[i].data, writes[i].bytes) ||
            !memcmp(original + changes[i].value_offset,
                    changes[i].after, changes[i].bytes))
            goto done;
    }
    if (!BuildResidentWrites(&writer, scratch, source->size, floor, changes, count, NULL))
        goto done;
    BuildPreviousPage(scratch + NTFS_WRITE_LOG_PAGE, PreviousLogPage(source->size, 0),
                      writer.page.sequence_base - (UINT64_C(1) << LogOffsetBits(source->size)),
                      writer.page.major, writer.page.update_tag, NULL, NULL);
    if (!NTFSLogImageWriteLog(image, scratch, pages, writer.count, scratch + NTFS_WRITE_LOG_PAGE, 1,
                              NTFS_WRITE_LOG_PAGE, reuse))
        goto done;
    /* The batch contains exactly one overlay block per record. */
    verify = NTFSPrepareLogRecovery(io, NTFS_STAGE_MAX_WRITES, NULL);
    if (!verify)
        goto done;
    for (i = 0; i < count; ++i)
        if (!VerifyOverwrite(image, verify, &changes[i], originals + i * NTFS_NATIVE_FILE_BYTES, scratch))
            goto done;
    ok = 1;
done:
    NTFSFreeLogRecovery(verify);
    NTFSCloseLogImage(image);
    free(changes);
    free(originals);
    free(pages);
    free(scratch);
    return ok;
}

#endif

static uint64_t ResidentHome(const struct NTFSResidentWrite *change)
{
    return (change->lcn * change->sectors_per_cluster + change->sector_in_cluster) * NTFS_LOG_SECTOR_BYTES;
}

static int DisjointHomes(const struct NTFSLogImage *image, const uint64_t *sectors,
                          const struct NTFSResidentWrite *changes, unsigned count)
{
    unsigned i, j;

    for (i = 0; i < count; ++i) {
        if (changes[i].mft_mirror ? !NTFSLogImageMFTMirrorHome(image, sectors[i]) :
            !NTFSLogImageRange(image, sectors[i], NTFS_NATIVE_FILE_BYTES))
            return 0;
        for (j = 0; j < i; ++j) {
            uint64_t distance = sectors[i] < sectors[j] ? sectors[j] - sectors[i] : sectors[i] - sectors[j];

            if (distance < NTFS_NATIVE_FILE_BYTES)
                return 0;
        }
    }
    return 1;
}

/* Some replay implementations validate attributes before applying the
 * logged full FILE image. Keep a valid attribute prefix in the first
 * sector if changing the trailing sector could break the old list.
 * The old LSN still tells replay that the full record needs updating. */
static int BuildShortFileHeader(const struct NTFSResidentWrite *change, uint8_t *header)
{
    const uint8_t *old = change->before_record;
    const unsigned end = NTFS_LOG_SECTOR_BYTES - 8;
    unsigned at = NTFSGet16(old + 20), tag_at = NTFSGet16(old + 4);

    if (!change->after_record || change->raw_file || NTFSGet32(old + 24) <= NTFS_LOG_SECTOR_BYTES || at > end)
        return 0;
    while (at < end) {
        unsigned bytes = NTFSGet32(old + at + 4);

        if (NTFSGet32(old + at) == UINT32_MAX || bytes < 24 || (bytes & 7) || bytes > end - at)
            break;
        at += bytes;
    }
    memcpy(header, old, at);
    memset(header + at, 0, NTFS_LOG_SECTOR_BYTES - at);
    NTFSPut32(header + at, UINT32_MAX);
    NTFSPut32(header + 24, at + 8);
    /* Keep the old on-disk tag. The restored trailer is now padding. */
    NTFSPut16(header + tag_at + 2, 0);
    NTFSPut16(header + NTFS_LOG_SECTOR_BYTES - 2, NTFSGet16(old + tag_at));
    return 1;
}

/* NTFS readers can use the LSN in the first sector to skip redo. Make
 * all trailing sectors durable before publishing it on any FILE record. */
static int WriteResidentHomes(const struct NTFSLogImage *image, const uint64_t *sectors,
                              const uint8_t *records, unsigned count, unsigned changed,
                              const uint8_t *headers, unsigned shortened)
{
    unsigned i;

    shortened &= changed;
    for (i = 0; i < count; ++i)
        if ((shortened & (1u << i)) &&
            !NTFSLogImageWrite(image, sectors[i], headers + i * NTFS_LOG_SECTOR_BYTES, NTFS_LOG_SECTOR_BYTES))
            return 0;
    if (shortened && !NTFSLogImageFlush(image))
        return 0;
    for (i = 0; i < count; ++i)
        if ((changed & (1u << i)) &&
            !NTFSLogImageWrite(image, sectors[i] + NTFS_LOG_SECTOR_BYTES,
                               records + i * NTFS_NATIVE_FILE_BYTES + NTFS_LOG_SECTOR_BYTES,
                               NTFS_NATIVE_FILE_BYTES - NTFS_LOG_SECTOR_BYTES))
            return 0;
    if (!NTFSLogImageFlush(image))
        return 0;
    for (i = 0; i < count; ++i)
        if ((changed & (1u << i)) &&
            !NTFSLogImageWrite(image, sectors[i], records + i * NTFS_NATIVE_FILE_BYTES,
                               NTFS_LOG_SECTOR_BYTES))
            return 0;
    return 1;
}

struct BitmapWrite {
    uint8_t data[NTFS_WRITE_LOG_PAGE];
    uint64_t at;
    unsigned first, end;
};

static struct BitmapWrite *AllocateBitmapWrites(const struct NTFSNativeBitmaps *bitmaps)
{
    unsigned i, j, count = 0;

    for (i = 0; i < bitmaps->count; ++i) {
        for (j = 0; j < i && NTFSNativeBitmapAt(bitmaps, j)->at != NTFSNativeBitmapAt(bitmaps, i)->at; ++j)
            ;
        count += j == i;
    }
    return malloc(count * sizeof(struct BitmapWrite));
}

enum BitmapState { BITMAP_BEFORE, BITMAP_PENDING, BITMAP_AFTER };

/* Several ranges can share a sector. Build one image of each bitmap
 * cluster so publishing one range does not undo another range's bits.
 * Claims, if given, receive the same images with only the allocations. */
static int PrepareBitmapWrites(const struct NTFSLogImage *image, const struct NTFSNativeBitmaps *bitmaps,
                                enum BitmapState state, struct BitmapWrite *writes, struct BitmapWrite *claims,
                                unsigned *count)
{
    const unsigned sector_bits = NTFS_LOG_SECTOR_BYTES * 8;
    unsigned i, j;

    *count = 0;
    for (i = 0; i < bitmaps->count; ++i) {
        const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(bitmaps, i);
        unsigned bytes = map->sectors_per_cluster * NTFS_LOG_SECTOR_BYTES;
        unsigned bit_end, bit;
        struct BitmapWrite *write;

        if (!map->count || bytes > NTFS_WRITE_LOG_PAGE ||
            map->bit >= bytes * 8 || map->count > bytes * 8 - map->bit)
            return 0;
        bit_end = map->bit + map->count;
        for (j = 0; j < i; ++j) {
            const struct NTFSNativeBitmap *other = NTFSNativeBitmapAt(bitmaps, j);

            if (map->at == other->at &&
                (map->reference != other->reference || map->type != other->type || map->vcn != other->vcn ||
                 map->sectors_per_cluster != other->sectors_per_cluster ||
                 (map->bit < other->bit + other->count && other->bit < bit_end)))
                return 0;
        }
        for (j = 0; j < *count && writes[j].at != map->at; ++j)
            ;
        write = &writes[j];
        if (j == *count) {
            if (!NTFSLogImageRead(image, map->at, write->data, bytes))
                return 0;
            write->at = map->at;
            write->first = bytes;
            write->end = 0;
            if (claims)
                claims[j] = *write;
            ++*count;
        }
        for (bit = map->bit; bit < bit_end; ++bit) {
            unsigned mask = 1u << (bit & 7);
            uint8_t *byte = &write->data[bit / 8];
            int final = !!(*byte & mask) == map->allocate;

            if ((state == BITMAP_BEFORE && final) || (state == BITMAP_AFTER && !final))
                return 0;
            if (!final) {
                unsigned sector = bit / sector_bits * NTFS_LOG_SECTOR_BYTES;

                *byte ^= mask;
                if (write->first > sector)
                    write->first = sector;
                if (write->end <= sector)
                    write->end = sector + NTFS_LOG_SECTOR_BYTES;
                if (claims && map->allocate) {
                    struct BitmapWrite *claim = &claims[j];

                    claim->data[bit / 8] ^= mask;
                    if (claim->first > sector)
                        claim->first = sector;
                    if (claim->end <= sector)
                        claim->end = sector + NTFS_LOG_SECTOR_BYTES;
                }
            }
        }
    }
    return 1;
}

/* Releases wait until the homes are durable. Sectors that the claims
 * already wrote in their final form are skipped. */
static int WriteBitmaps(const struct NTFSLogImage *image, const struct BitmapWrite *writes,
                        const struct BitmapWrite *claims, unsigned count)
{
    unsigned i;

    if (!NTFSLogImageFlush(image))
        return 0;
    for (i = 0; i < count; ++i) {
        const unsigned first = writes[i].first, bytes = writes[i].end - first;

        if (writes[i].end && (!claims || !claims[i].end ||
                              memcmp(claims[i].data + first, writes[i].data + first, bytes)) &&
            !NTFSLogImageWrite(image, writes[i].at + first, writes[i].data + first, bytes))
            return 0;
    }
    return 1;
}

/* Claim new clusters and records before any home can name them. If the
 * log is then discarded without replay, the space only leaks; it cannot
 * be handed out twice. A pending restart accepts either bitmap state. */
static int WriteClaims(const struct NTFSLogImage *image, const struct BitmapWrite *claims, unsigned count)
{
    unsigned i;

    for (i = 0; i < count && !claims[i].end; ++i)
        ;
    return i == count || (WriteBitmaps(image, claims, NULL, count) && NTFSLogImageFlush(image));
}

/* Bootstrap only an erased log. Existing logs keep their dialect. */
static int BuildEmptyRestart(uint8_t *scratch, uint8_t *clean, uint64_t size)
{
    BuildLogRestart(scratch, size, 0, 0, 0, 1);
    return NTFSCloseLogRestartPage(scratch, clean, NTFS_WRITE_LOG_PAGE, size, 0, 0);
}

static unsigned PreparationArea(const uint8_t *sector)
{
    unsigned area = NTFSGet16(sector + 24);
    unsigned length, array, clients;

    if (area < LOG_RESTART_AREA_BYTES || area > LOG_PREPARE_OFFSET - LOG_RESTART_AREA_BYTES)
        return 0;
    length = NTFSGet16(sector + area + 20);
    array = NTFSGet16(sector + area + 22);
    clients = NTFSGet16(sector + area + 8);
    if (length > LOG_PREPARE_OFFSET - area || array < LOG_RESTART_AREA_BYTES ||
        array > length || clients > (length - array) / LOG_RESTART_CLIENT_BYTES)
        return 0;
    return area;
}

/* A clean LFS restart with an LSN below the first record page describes
 * an empty active log. Keep the preparation receipt outside the declared
 * restart area, in padding that LFS readers ignore. All changes fit in the
 * first sector and leave the update-sequence array and trailers alone. */
static int PrepareLogSector(uint8_t *sector, uint64_t prior, uint64_t empty, unsigned pages)
{
    unsigned area = PreparationArea(sector);

    if (!area ||
        memcmp(sector + LOG_PREPARE_OFFSET, (const uint8_t [LOG_PREPARE_BYTES]){0}, LOG_PREPARE_BYTES))
        return 0;
    /* Windows keeps its NTFS client registered after a clean dismount.
     * Both copies drop that checkpoint before any log-record writes. */
    if (NTFSGet16(sector + area + 12) != UINT16_MAX) {
        uint8_t *client = sector + area + NTFSGet16(sector + area + 22);

        if (NTFSGet16(sector + area + 8) != 1 || NTFSGet16(sector + area + 10) != UINT16_MAX ||
            NTFSGet16(sector + area + 12) != 0)
            return 0;
        NTFSPut16(sector + area + 10, 0);
        NTFSPut16(sector + area + 12, UINT16_MAX);
        NTFSPut64(client, 0);
        NTFSPut64(client + 8, 0);
    }
    NTFSPut64(sector + area, empty);
    NTFSPut16(sector + area + 14, NTFSGet16(sector + area + 14) | LOG_CLEAN_DISMOUNT);
    NTFSPut32(sector + area + 32, 0);
    memcpy(sector + LOG_PREPARE_OFFSET, LOG_PREPARE_MAGIC, 8);
    NTFSPut64(sector + LOG_PREPARE_OFFSET + 8, prior);
    NTFSPut32(sector + LOG_PREPARE_OFFSET + 16, pages);
    NTFSPut32(sector + LOG_PREPARE_OFFSET + 20, ~pages);
    return 1;
}

static int WriteLogSector(const struct NTFSLogImage *image, unsigned copy, const uint8_t *sector)
{
    return NTFSLogImageWriteLogSectors(image, copy * NTFS_WRITE_LOG_PAGE, sector, NTFS_LOG_SECTOR_BYTES);
}

static int PublishLogSectors(const struct NTFSLogImage *image, const uint8_t *sector)
{
    /* Both first sectors must be durable before the body is changed.
     * Until the flush, either copy can be the one that reaches disk. */
    return WriteLogSector(image, 1, sector) && WriteLogSector(image, 0, sector) && NTFSLogImageFlush(image);
}

struct ClosedRestartPair {
    const uint8_t *page;
    uint64_t lsn;
    unsigned peer;
    uint16_t peer_tag;
    int pending_peer;
};

/* All restart fields, including the LSN, must already agree.
 * Canonicalizing the update sequence tag can leave a sector mix. */
static int MatchesRestartTags(const uint8_t *closed, const uint8_t *peer)
{
    const unsigned usa = NTFSGet16(closed + 4);
    const unsigned trailer = NTFS_LOG_SECTOR_BYTES - 2;
    const uint16_t tag = NTFSGet16(closed + usa);
    uint16_t previous = NTFSGet16(peer + usa);
    int have_previous = previous != tag;
    unsigned at;

    if (memcmp(closed, peer, usa) ||
        memcmp(closed + usa + 2, peer + usa + 2, trailer - usa - 2) ||
        NTFSGet16(peer + trailer) != previous)
        return 0;
    for (at = NTFS_LOG_SECTOR_BYTES; at < NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES) {
        uint16_t actual = NTFSGet16(peer + at + trailer);

        if (memcmp(closed + at, peer + at, trailer))
            return 0;
        if (actual == tag)
            continue;
        if (!have_previous) {
            have_previous = 1;
            previous = actual;
        } else if (actual != previous) {
            return 0;
        }
    }
    return 1;
}

static int MatchesPendingPeer(const uint8_t *closed, const uint8_t *peer, uint64_t size,
                              const struct NTFSLogRestart *restart, uint8_t *scratch, uint8_t *encoded)
{
    unsigned usa = NTFSGet16(closed + 4);

    if (NTFSGet16(peer + 4) != usa)
        return 0;
    memcpy(scratch, peer, NTFS_WRITE_LOG_PAGE);
    if (!NTFSCloseLogRestartPage(scratch, encoded, NTFS_WRITE_LOG_PAGE, size,
                                 restart->lsn, restart->last_record_bytes))
        return 0;
    RetagPage(encoded, NTFS_WRITE_LOG_PAGE, NTFSGet16(closed + usa));
    if (memcmp(closed, encoded, NTFS_WRITE_LOG_PAGE))
        return 0;
    /* Windows recovery published its closure in the first sector. The
     * pending peer must already have the other sectors of that page. */
    RetagPage(encoded, NTFS_WRITE_LOG_PAGE, NTFSGet16(peer + usa));
    return !memcmp(encoded + NTFS_LOG_SECTOR_BYTES, peer + NTFS_LOG_SECTOR_BYTES,
                   NTFS_WRITE_LOG_PAGE - NTFS_LOG_SECTOR_BYTES);
}

static int PlanClosedRestartPair(const struct NTFSLogSource *source, const uint8_t *primary, const uint8_t *secondary,
                                 uint8_t *scratch, uint8_t *encoded, struct ClosedRestartPair *plan, int repair_only)
{
    const uint8_t *pages[] = {primary, secondary};
    unsigned copy;

    for (copy = 0; copy < 2; ++copy) {
        const uint8_t *closed = pages[copy];
        const uint8_t *peer = pages[copy ^ 1u];
        struct NTFSLogRestart restart = {0};
        int pending;

        memcpy(scratch, closed, NTFS_WRITE_LOG_PAGE);
        if (NTFSDecodeLogRestart(scratch, NTFS_WRITE_LOG_PAGE, source->size, &restart) != 1 ||
            !IsCleanNativeRestart(&restart, source->size) || !PreparationArea(closed) ||
            memcmp(closed + LOG_PREPARE_OFFSET, (const uint8_t [LOG_PREPARE_BYTES]){0}, LOG_PREPARE_BYTES))
            continue;
        pending = !MatchesRestartTags(closed, peer);
        if (pending && !MatchesPendingPeer(closed, peer, source->size, &restart, scratch, encoded))
            continue;
        if (repair_only && !pending && restart.ntfs_client) {
            struct NTFSLogRestart other = {0};

            /* Differing tags are normal for a healthy Windows pair. */
            memcpy(scratch, peer, NTFS_WRITE_LOG_PAGE);
            if (NTFSDecodeLogRestart(scratch, NTFS_WRITE_LOG_PAGE, source->size, &other) == 1)
                return 0;
        }
        if (!NTFSValidateCleanWriteLog(source, &restart))
            return 0;
        *plan = (struct ClosedRestartPair){ .page = closed, .lsn = restart.lsn, .peer = copy ^ 1u,
            .peer_tag = NTFSGet16(peer + NTFSGet16(closed + 4)), .pending_peer = pending };
        return 1;
    }
    return 0;
}

static int PublishClosedRestartPair(const struct NTFSLogImage *image, const struct ClosedRestartPair *plan)
{
    if (plan->pending_peer) {
        uint8_t sector[NTFS_LOG_SECTOR_BYTES];
        const unsigned usa = NTFSGet16(plan->page + 4);
        const uint16_t tag = NTFSGet16(plan->page + usa);

        /* Close the pending peer with its own tag first. If the later
         * tag normalization tears, either sector layout is now closed. */
        memcpy(sector, plan->page, sizeof(sector));
        RetagPage(sector, sizeof(sector), plan->peer_tag);
        if (!WriteLogSector(image, plan->peer, sector) || !NTFSLogImageFlush(image))
            return 0;
        if (plan->peer_tag == tag)
            return 1;
    }
    return NTFSLogImagePublishRestart(image, plan->peer, plan->page, NTFS_WRITE_LOG_PAGE);
}

/* The earlier body check proved each slot erased or carrying one tag
 * across all sectors, so the first trailer supplies the old tag. Include
 * inactive home slots as well as the tail copies and the anchor. */
static uint16_t NextLogPageTag(const struct NTFSLogSource *source, uint8_t *sector, unsigned count,
                               unsigned preceding, unsigned major)
{
    uint16_t previous[2 * NTFS_NATIVE_TX_PAGES + 2], tag;
    const unsigned slots = count + 2 + preceding;
    unsigned i;

    for (i = 0; i < slots; ++i) {
        uint64_t at = i < 2 ? NTFSNativeLogTail(major, i) :
            i < count + 2 ? NTFSNativeLogHome(major) + (i - 2) * NTFS_WRITE_LOG_PAGE :
            PreviousLogPage(source->size, i - count - 2);

        if (!source->read(source->context, at, sector, NTFS_LOG_SECTOR_BYTES))
            return 0;
        /* A checked record page carries its tag on the first sector. */
        previous[i] = NTFSGet16(sector + NTFS_LOG_SECTOR_BYTES - 2);
    }
    for (tag = 1; tag <= slots; ++tag) {
        for (i = 0; i < slots && previous[i] != tag; ++i)
            ;
        if (i == slots)
            break;
    }
    return tag;
}

/* data starts at offset and ends at end, or at the plan size when end is
 * zero. keep is the length of the existing stream prefix to preserve. A
 * write that keeps the size fills up to its new nonzero valid length. */
struct AllocationWrite {
    const struct NTFSNativeAllocation *plan;
    const uint8_t *before, *data;
    uint64_t offset, end, keep, valid;
    const struct AllocationWrite *next;
    const struct NTFSNativeMFTGrowth *mft_growth;
    const struct NTFSNativeAllocation *fresh;
    int zero_prefix;
};

static int FreshCluster(const struct NTFSNativeAllocation *fresh, uint64_t lcn)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(fresh);
    unsigned i;

    for (i = 0; i < fresh->count; ++i)
        if (lcn >= runs[i].lcn && lcn - runs[i].lcn < runs[i].clusters)
            return 1;
    return 0;
}

/* Write data into a sparse stream whose plan maps it from VCN 0 to the
 * end of the data. Clusters the write allocates start as zeros, and the
 * bytes of other clusters from the old valid length up become zeros, so
 * advancing the valid length exposes nothing stale. Holes are skipped. */
static int WriteSparseData(const struct NTFSLogImage *image, const struct AllocationWrite *write)
{
    const struct NTFSNativeAllocation *plan = write->plan;
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    const uint64_t cluster = NTFSLogImageGeometry(image)->cluster_bytes;
    const uint64_t batch = 32u * 1024 > cluster ? 32u * 1024 : cluster;
    const uint64_t old_valid = plan->old_valid, end = plan->clusters * cluster;
    uint64_t pos = (old_valid < write->offset ? old_valid : write->offset) / cluster * cluster, logical = 0;
    unsigned i;
    uint8_t *buffer = malloc(batch);
    int ok = 0;

    if (!buffer)
        return 0;
    for (i = 0; i < plan->count && pos < end; ++i) {
        const struct NTFSNativeDataRun *run = &runs[i];
        uint64_t next = logical + run->clusters * cluster;

        for (; run->lcn && pos < next; ) {
            uint64_t physical = run->lcn * cluster + (pos - logical), at;
            unsigned bytes = next - pos < batch ? (unsigned)(next - pos) : (unsigned)batch;

            /* Read what the write leaves of the batch, then clear what
             * holds no data. */
            if ((pos < write->offset || pos + bytes > write->end) &&
                !NTFSLogImageRead(image, physical, buffer, bytes))
                goto done;
            for (at = 0; at < bytes; at += cluster) {
                uint64_t from = pos + at;

                if (FreshCluster(write->fresh, (physical + at) / cluster))
                    memset(buffer + at, 0, cluster);
                else if (from + cluster > old_valid)
                    memset(buffer + at + (from < old_valid ? old_valid - from : 0), 0,
                           from < old_valid ? from + cluster - old_valid : cluster);
            }
            if (pos + bytes > write->offset && pos < write->end) {
                uint64_t from = pos > write->offset ? pos : write->offset;
                uint64_t to = pos + bytes < write->end ? pos + bytes : write->end;

                memcpy(buffer + (from - pos), write->data + (from - write->offset), to - from);
            }
            if (!NTFSLogImageWrite(image, physical, buffer, bytes))
                goto done;
            pos += bytes;
        }
        logical = next;
        if (pos < logical)
            pos = logical;
    }
    ok = NTFSLogImageFlush(image);
done:
    free(buffer);
    return ok;
}

static int WriteAllocationData(const struct NTFSLogImage *image, const struct AllocationWrite *write)
{
    const struct NTFSNativeAllocation *plan = write->plan;
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    const uint64_t cluster = NTFSLogImageGeometry(image)->cluster_bytes;
    const int extend = plan->size > plan->old_size;
    const uint64_t end = extend ? plan->clusters * cluster :
        (write->valid + NTFS_LOG_SECTOR_BYTES - 1) & ~(uint64_t)(NTFS_LOG_SECTOR_BYTES - 1);
    const uint64_t data_end = write->end ? write->end : plan->size;
    const uint64_t batch = 32u * 1024;
    const uint64_t preserve = write->keep;
    uint64_t pos = plan->resident_offset || write->zero_prefix ? 0 : preserve & ~(uint64_t)(NTFS_LOG_SECTOR_BYTES - 1);
    uint64_t logical = 0;
    unsigned buffer_bytes, run = 0;
    uint8_t *buffer;
    int ok = 0;

    if (write->fresh)
        return WriteSparseData(image, write);
    if (!extend && !write->valid)
        return 1;
    while (run < plan->count && pos >= logical + runs[run].clusters * cluster) {
        logical += runs[run].clusters * cluster;
        ++run;
    }
    if (run == plan->count)
        return 0;
    buffer_bytes = end - pos < batch ? (unsigned)(end - pos) : (unsigned)batch;
    buffer = malloc(buffer_bytes);
    if (!buffer)
        return 0;
    while (run < plan->count && pos < end) {
        const struct NTFSNativeDataRun *extent = &runs[run];
        uint64_t remaining = extent->clusters * cluster - (pos - logical);
        uint64_t physical = extent->lcn * cluster + (pos - logical);
        unsigned bytes = remaining < buffer_bytes ? (unsigned)remaining : buffer_bytes;

        if (!extent->lcn) {
            /* A hole of a sparse plan reads as zeros and takes no write. */
            logical += extent->clusters * cluster;
            pos = logical < end ? logical : end;
            ++run;
            continue;
        }
        if (bytes > end - pos)
            bytes = (unsigned)(end - pos);
        memset(buffer, 0, bytes);
        if (pos < preserve && !write->zero_prefix) {
            unsigned keep = preserve - pos < bytes ? (unsigned)(preserve - pos) : bytes;

            if (plan->resident_offset) {
                memcpy(buffer, write->before + plan->resident_offset + pos, keep);
            } else {
                /* Preserve the prefix of the first partial sector. Existing
                 * data overwritten before the resize commits is ordinary
                 * user data and is not covered by the metadata log. */
                if (!NTFSLogImageRead(image, physical, buffer, NTFS_LOG_SECTOR_BYTES))
                    goto done;
                memset(buffer + keep, 0, NTFS_LOG_SECTOR_BYTES - keep);
            }
        }
        if (write->data && pos + bytes > write->offset && pos < data_end) {
            uint64_t from = pos > write->offset ? pos : write->offset;
            uint64_t to = pos + bytes < data_end ? pos + bytes : data_end;

            memcpy(buffer + (from - pos), write->data + (from - write->offset), to - from);
        }
        if (!NTFSLogImageWrite(image, physical, buffer, bytes))
            goto done;
        pos += bytes;
        if (bytes == remaining) {
            logical = pos;
            ++run;
        }
    }
    ok = pos == end && NTFSLogImageFlush(image);
done:
    free(buffer);
    return ok;
}

/* Each bitmap write holds a single cluster of its bitmap. */
static int DisjointIndexEdit(const struct NTFSNativeIndexEdit *index, const uint64_t *files, unsigned file_count,
                              const struct BitmapWrite *writes, unsigned count, uint64_t cluster)
{
    unsigned i;

    for (i = 0; i < file_count; ++i)
        if (files[i] < index->physical + NTFS_NATIVE_INDEX_BYTES &&
            index->physical < files[i] + NTFS_NATIVE_FILE_BYTES)
            return 0;
    for (i = 0; i < count; ++i)
        if (writes[i].at < index->physical + NTFS_NATIVE_INDEX_BYTES &&
            index->physical < writes[i].at + cluster)
            return 0;
    return 1;
}

/* A staged replacement must neither occupy nor free a leaf which
 * the same transaction updates at its original address. */
static int IndexOutsideChangedClusters(const struct NTFSLogImage *image, const struct NTFSNativeIndexEdit *index,
                                       const struct NTFSNativeBitmaps *bitmaps)
{
    const uint64_t cluster = NTFSLogImageGeometry(image)->cluster_bytes;
    uint64_t first, last;
    unsigned i;

    if (!index || !bitmaps)
        return 1;
    first = index->physical / cluster;
    last = (index->physical + NTFS_NATIVE_INDEX_BYTES - 1) / cluster;
    for (i = 0; i < bitmaps->count; ++i) {
        const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(bitmaps, i);
        uint64_t changed;

        if ((map->reference & UINT64_C(0xffffffffffff)) != 6)
            continue;
        changed = map->vcn * map->sectors_per_cluster * NTFS_LOG_SECTOR_BYTES * 8 + map->bit;
        if (last >= changed && (first < changed || first - changed < map->count))
            return 0;
    }
    return 1;
}

static int WriteIndexHome(const struct NTFSLogImage *image, const struct NTFSNativeIndexEdit *index)
{
    unsigned at;

    for (at = NTFS_LOG_SECTOR_BYTES; at < index->bytes; at += NTFS_LOG_SECTOR_BYTES)
        if (!NTFSLogImageWrite(image, index->physical + at, index->home + at, NTFS_LOG_SECTOR_BYTES))
            return 0;
    return NTFSLogImageFlush(image) &&
        NTFSLogImageWrite(image, index->physical, index->home, NTFS_LOG_SECTOR_BYTES);
}

static int DisjointIndexHomes(const struct NTFSLogImage *image, struct NTFSNativeIndexEdit *const *indexes,
                              unsigned index_count, const uint64_t *files, unsigned file_count,
                              const struct BitmapWrite *writes, unsigned count, const struct NTFSNativeBitmaps *maps)
{
    unsigned i, j;

    for (i = 0; i < index_count; ++i) {
        const struct NTFSNativeIndexEdit *index = indexes[i];

        if (!DisjointIndexEdit(index, files, file_count, writes, count, NTFSLogImageGeometry(image)->cluster_bytes) ||
            !IndexOutsideChangedClusters(image, index, maps))
            return 0;
        for (j = 0; j < i; ++j)
            if (index->physical == indexes[j]->physical)
                return 0;
    }
    return 1;
}

static int WriteIndexHomes(const struct NTFSLogImage *image, struct NTFSNativeIndexEdit *const *indexes,
                           unsigned count, unsigned changed)
{
    unsigned i;

    for (i = 0; i < count; ++i)
        if ((changed & (1u << i)) && !WriteIndexHome(image, indexes[i]))
            return 0;
    return 1;
}

static int CommitRecordBatch(const struct NTFSNativeIO *io, const struct NTFSLogImage *image,
                             const struct NTFSResidentWrite *changes,
                             unsigned count, uint8_t *committed, const struct NTFSNativeBitmaps *bitmaps,
                             const struct AllocationWrite *allocation, struct NTFSNativeIndexEdit *const *indexes,
                             unsigned index_count)
{
    const struct NTFSLogSource *source = NTFSLogImageSource(image);
    struct NTFSNativeWriteState *state = io->state;
    const unsigned home_pages = count + index_count;
    const struct NTFSNativeIndexEdit *index = index_count ? indexes[0] : NULL;
    const unsigned bitmap_pages = BitmapLogPages(bitmaps, index);
    /* The mirror's home is written but not logged. */
    const unsigned log_count = home_pages - (count == 2 && changes[1].mft_mirror) + bitmap_pages;
    struct LogWriter writer = {
        .page = { .next = LOG_DATA },
        .count = 1, .capacity = log_count, .raw_files = 1, .decoded_files = 1, .home = committed,
        .index_count = index_count, .bitmap_pages = bitmap_pages
    };
    const uint32_t scratch_bytes = 2 * NTFS_WRITE_LOG_PAGE;
    struct BitmapWrite *bitmap_writes = NULL, *claims = NULL;
    struct ClosedRestartPair repaired = {0};
    uint8_t header[NTFS_LOG_SECTOR_BYTES], *scratch = NULL, *restart_copy = NULL, *baseline, *previous, *page;
    uint64_t floor, log_lsn, empty, step, sectors[NTFS_NATIVE_RESIZE_PAGES];
    unsigned i, old_tag, restart_bytes, bitmap_count = 0, preceding;
    int erased = 0, ok = 0;

    if (!count || home_pages > NTFS_NATIVE_RESIZE_PAGES || bitmap_pages > NTFS_NATIVE_BITMAP_PAGES ||
        (bitmap_pages && (home_pages < 2 || (count == 2 && changes[1].mft_mirror) ||
                         (index && index->bitmap_first))) ||
        source->size < NTFS_WRITE_LOG_HOME + (log_count + 1) * NTFS_WRITE_LOG_PAGE ||
        (index && index->bitmap_first && (index_count > 2 || count != (index_count == 2 ? 1u : 2u) || allocation)) ||
        (index && !index->bitmap_first && bitmaps && bitmaps->count > NTFS_NATIVE_INDEX_BITMAPS &&
         !bitmap_pages && !SplitBitmapPages(count, bitmaps, index)) ||
        source->size > NTFS_NATIVE_LOG_BYTES || source->size % NTFS_WRITE_LOG_PAGE)
        goto done;
    for (i = 0; i < index_count; ++i) {
        if (i + 1 < index_count && !indexes[i]->compact && indexes[i]->bytes > LOG_EARLY_INDEX_PREFIX)
            goto done;
        writer.indexes[i] = indexes[i];
    }
    for (i = 0; i < count; ++i)
        sectors[i] = ResidentHome(&changes[i]);
    if (!DisjointHomes(image, sectors, changes, count))
        goto done;
    if (bitmaps && bitmaps->count) {
        if (bitmaps->count > NTFS_NATIVE_BITMAPS)
            goto done;
        bitmap_writes = AllocateBitmapWrites(bitmaps);
        claims = AllocateBitmapWrites(bitmaps);
        if (!bitmap_writes || !claims ||
            !PrepareBitmapWrites(image, bitmaps, BITMAP_BEFORE, bitmap_writes, claims, &bitmap_count))
            goto done;
    }
    /* The claims cover the same sectors as the final bitmap writes. */
    if (!DisjointIndexHomes(image, indexes, index_count, sectors, count, bitmap_writes, bitmap_count, bitmaps))
        goto done;
    preceding = PrecedingLogPages(source->size, log_count, 1);
    if ((log_count > NTFS_NATIVE_RECORDS || index_count > 1 || (index && index->bitmap_first) ||
         bitmap_pages || SplitBitmapPages(count, bitmaps, index)) && preceding != log_count)
        goto done;
    scratch = calloc(2 + preceding + log_count, NTFS_WRITE_LOG_PAGE);
    if (!scratch)
        goto done;
    /* Reserve the backup area for the old restart until the new
     * restart and its publication size are known. */
    previous = baseline = scratch + scratch_bytes;
    page = previous + preceding * NTFS_WRITE_LOG_PAGE;
    writer.page.page = page;

    /* Establish a durable, closed baseline on a wholly erased log
     * before staging the first transaction. Existing logs keep their history. */
    if (!source->read(source->context, 0, scratch, scratch_bytes))
        goto done;
    memcpy(header, scratch, sizeof(header));
    if (memcmp(scratch, scratch + NTFS_WRITE_LOG_PAGE, NTFS_WRITE_LOG_PAGE)) {
        if (!NTFSLogImageNativePlacement(image) ||
            !PlanClosedRestartPair(source, scratch, scratch + NTFS_WRITE_LOG_PAGE, previous, page, &repaired, 0) ||
            NTFSLogImageCheckWritableMount(image, NULL) != 1)
            goto done;
        log_lsn = repaired.lsn;
        restart_copy = malloc(NTFS_WRITE_LOG_PAGE);
        if (!restart_copy)
            goto done;
        /* The log builder reuses the original restart read buffers. */
        memcpy(restart_copy, repaired.page, NTFS_WRITE_LOG_PAGE);
        repaired.page = restart_copy;
        memcpy(baseline, restart_copy, NTFS_WRITE_LOG_PAGE);
        memcpy(header, restart_copy, sizeof(header));
        memset(page, 0, NTFS_WRITE_LOG_PAGE);
    } else if (ErasedBytes(scratch, NTFS_WRITE_LOG_PAGE)) {
        uint8_t *clean = scratch + NTFS_WRITE_LOG_PAGE;

        if (!NTFSLogImageNativePlacement(image) || NTFSLogImageCheckWritableMount(image, NULL) != 1 ||
            !CheckLogBody(source, NULL, 0, 0, 0) || !BuildEmptyRestart(scratch, clean, source->size))
            goto done;
        log_lsn = 0;
        erased = 1;
        memcpy(header, clean, sizeof(header));
        memcpy(baseline, clean, NTFS_WRITE_LOG_PAGE);
    } else {
        memcpy(baseline, scratch, NTFS_WRITE_LOG_PAGE);
        if (!CleanWriteLogFloor(source, header, scratch, scratch_bytes, &log_lsn, 1, state))
            goto done;
    }
    if (!erased && !repaired.page && KnownClosedLog(state, source, log_lsn, header))
        floor = state->closed_lsn;
    else if (io->scan_floor ? !io->scan_floor(io->image.volume.context, image, &floor) :
             !NTFSLogImageWriteLSN(image, &floor))
        goto done;
    /* A failed transaction can leave a new log body or a newer home.
     * Recognize the cached epoch only after both clean copies return. */
    if (state)
        state->log_size = 0;
    if (erased && !NTFSLogImagePublishRestarts(image, scratch + NTFS_WRITE_LOG_PAGE, NTFS_WRITE_LOG_PAGE))
        goto done;
    old_tag = NTFSGet16(header + NTFSGet16(header + 4));
    writer.page.major = NTFSGet16(header + 28);
    writer.page.home = NTFSNativeLogHome(writer.page.major);
    if (source->size < writer.page.home + (log_count + 1) * NTFS_WRITE_LOG_PAGE)
        goto done;
    preceding = PrecedingLogPages(source->size, log_count, writer.page.major);
    if ((log_count > NTFS_NATIVE_RECORDS || index_count > 1 || (index && index->bitmap_first) ||
         bitmap_pages || SplitBitmapPages(count, bitmaps, index)) && preceding != log_count)
        goto done;
    previous = page - preceding * NTFS_WRITE_LOG_PAGE;
    step = UINT64_C(1) << LogOffsetBits(source->size);
    empty = (floor > log_lsn ? floor : log_lsn) & ~(step - 1);
    /* The tag scan uses only the first sector of this scratch page. */
    writer.page.update_tag = NextLogPageTag(source, page, log_count, preceding, writer.page.major);
    memset(page, 0, NTFS_LOG_SECTOR_BYTES);
    if (empty > UINT64_MAX - 3 * step || !writer.page.update_tag ||
        !BuildResidentWrites(&writer, scratch, source->size, empty + step, changes, count, bitmaps) ||
        writer.count != log_count || !PrepareLogSector(header, log_lsn, empty + step, log_count) ||
        NTFSDecodeRecord(scratch, NTFS_WRITE_LOG_PAGE, "RSTR") != NTFS_RECORD_OK)
        goto done;
    NTFSPut16(scratch + NTFSGet16(scratch + 4), old_tag);
    if (NTFSEncodeRecord(scratch, scratch + NTFS_WRITE_LOG_PAGE, NTFS_WRITE_LOG_PAGE, "RSTR") != NTFS_RECORD_OK ||
        !NTFSLogImageNativePlacement(image))
        goto done;
    restart_bytes = RetainRestartTail(scratch + NTFS_WRITE_LOG_PAGE, baseline) ?
        NTFS_LOG_SECTOR_BYTES : NTFS_WRITE_LOG_PAGE;
    BuildPreviousPage(page - NTFS_WRITE_LOG_PAGE, PreviousLogPage(source->size, 0),
                      writer.page.sequence_base - step, writer.page.major, writer.page.update_tag,
                      preceding > 1 ? LOG_BACKUP_ANCHOR : NULL, NULL);
    for (i = 1; i < preceding; ++i)
        if (!BuildLogBackup(page - (i + 1u) * NTFS_WRITE_LOG_PAGE, PreviousLogPage(source->size, i),
                            writer.page.sequence_base - step, writer.page.major, writer.page.update_tag,
                            page + (i - 1u) * NTFS_WRITE_LOG_PAGE))
            goto done;
    if (repaired.page && !PublishClosedRestartPair(image, &repaired))
        goto done;
    for (; allocation; allocation = allocation->next)
        if (allocation->mft_growth ? !NTFSLogImageInitMFTGrowth(image, allocation->mft_growth, 0) :
            !WriteAllocationData(image, allocation))
            goto done;
    if (!PublishLogSectors(image, header) ||
        !NTFSLogImageWriteLog(image, scratch + NTFS_WRITE_LOG_PAGE, page, writer.count, previous, preceding,
                              restart_bytes, 0))
        goto done;

    /* The complete log and both pending restarts are durable before the
     * FILE writes. If anything fails now, the pending log can replay them. */
    memcpy(previous, scratch + NTFS_WRITE_LOG_PAGE, NTFS_WRITE_LOG_PAGE);
    memcpy(header, previous, sizeof(header));
    restart_bytes = NTFSBuildCleanLogRestart(source, header, scratch, scratch_bytes,
                                             writer.clean_lsn, LOG_CHECKPOINT_BYTES);
    if (restart_bytes != NTFS_WRITE_LOG_PAGE)
        goto done;
    /* The same pending page is already durable in both copies. */
    if (RetainRestartTail(scratch, previous))
        restart_bytes = NTFS_LOG_SECTOR_BYTES;
    ok = (!bitmap_count || WriteClaims(image, claims, bitmap_count)) &&
        WriteResidentHomes(image, sectors, committed, count, (1u << count) - 1, NULL, 0) &&
        WriteIndexHomes(image, indexes, index_count, ~0u) &&
        (!bitmap_count || WriteBitmaps(image, bitmap_writes, claims, bitmap_count)) &&
        NTFSLogImageFlush(image);
    if (ok)
        ok = NTFSLogImagePublishRestarts(image, scratch, restart_bytes);
    if (ok && state) {
        state->closed_lsn = writer.clean_lsn;
        state->log_size = source->size;
        state->restart_tag = NTFSGet16(scratch + NTFSGet16(scratch + 4));
    }
done:
    free(restart_copy);
    free(claims);
    free(bitmap_writes);
    free(scratch);
    return ok;
}

static int CommitResidentRecords(const struct NTFSNativeIO *io, const struct NTFSLogImage *image,
                                 const struct NTFSResidentWrite *changes,
                                 unsigned count, uint8_t *committed, const struct NTFSNativeBitmaps *bitmaps,
                                 const struct AllocationWrite *allocation, struct NTFSNativeIndexEdit *index,
                                 struct NTFSNativeIndexEdit *second)
{
    struct NTFSNativeIndexEdit *indexes[] = { index, second };

    return (!second || (index && count == 1)) &&
        CommitRecordBatch(io, image, changes, count, committed, bitmaps, allocation, indexes,
                          (index != NULL) + (second != NULL));
}

struct NativeResizeWork {
    struct NTFSNativeFileEdit edit;
    struct NTFSNativeResizeIndexes indexes;
};

static void FreeResizeIndexes(struct NTFSNativeResizeIndexes *indexes)
{
    unsigned i;

    for (i = 0; i < NTFS_NATIVE_NAME_EDITS; ++i)
        free(indexes->roots[i]);
    for (i = 0; i < indexes->leaf_count; ++i)
        free(indexes->leaves[i]);
    free(indexes->allocation_runs);
    free(indexes->replacement_list);
    for (i = 0; i < indexes->data_extent_count; ++i)
        free(indexes->data_extents[i]);
    free(indexes->name_extent);
}

int NTFSCommitResidentWrite(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                             unsigned offset, const uint8_t *data, unsigned bytes, uint8_t *committed)
{
    struct NTFSLogImage *image = NULL;
    struct NTFSResidentWrite change;
    uint8_t before[NTFS_NATIVE_FILE_BYTES];
    int ok = 0;

    if (io->image.flush && io->image.write && sequence && (image = NTFSOpenNativeLogImage(io)) &&
        NTFSLogImageCanRecover(image) &&
        NTFSLogImageResidentWrite(image, &change, before, id, offset, data, bytes) &&
        NTFSGet16(before + 16) == sequence)
        ok = CommitResidentRecords(io, image, &change, 1, committed, NULL, NULL, NULL, NULL);
    NTFSCloseLogImage(image);
    return ok;
}

enum NTFSNativeResize NTFSCommitDOSMetadata(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                            const uint8_t *comment, unsigned length, uint32_t owner,
                                            uint8_t *committed, int *changed)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NTFSResidentWrite change;
    uint8_t *records = NULL;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (image && io->image.write && io->image.flush && sequence && NTFSLogImageCanRecover(image) &&
        (records = malloc(2 * NTFS_NATIVE_FILE_BYTES))) {
        result = NTFSLogImagePlanDOSMetadata(image, id, sequence, comment, length, owner, &change,
                                             records, records + NTFS_NATIVE_FILE_BYTES);
        if (result == NTFS_NATIVE_RESIZE_COMPLETE) {
            *changed = change.after_record != NULL;
            if (*changed && !CommitResidentRecords(io, image, &change, 1, committed, NULL, NULL, NULL, NULL))
                result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
        }
    }
    free(records);
    NTFSCloseLogImage(image);
    return result;
}

enum IndexedEdit { INDEXED_DATE, INDEXED_PROTECTION, INDEXED_SPARSE_GROWTH };

static enum NTFSNativeResize CommitIndexedMetadata(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                     uint64_t value, enum IndexedEdit edit, uint8_t *committed, int *changed)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NativeResizeWork *work = NULL;
    uint8_t *home = NULL;
    unsigned count;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (!image || !io->image.write || !io->image.flush || !sequence || !NTFSLogImageCanRecover(image))
        goto done;
    work = calloc(1, sizeof(*work));
    if (!work || !(count = NTFSLogImageLoadResizeIndexes(image, &work->edit, id, sequence, &work->indexes)))
        goto done;
    if (edit == INDEXED_PROTECTION)
        result = NTFSLogImagePlanProtection(image, &work->edit, id, value, &work->indexes, changed);
    else if (edit == INDEXED_SPARSE_GROWTH) {
        if (NTFSLogImagePlanSparseGrowth(image, &work->edit, id, value, &work->indexes, changed))
            result = NTFS_NATIVE_RESIZE_COMPLETE;
    } else if (NTFSLogImagePlanDate(image, &work->edit, id, value, &work->indexes, changed))
        result = NTFS_NATIVE_RESIZE_COMPLETE;
    if (result != NTFS_NATIVE_RESIZE_COMPLETE)
        goto done;
    if (!*changed) {
        if (edit == INDEXED_PROTECTION)
            memcpy(committed, work->edit.before[0], NTFS_NATIVE_FILE_BYTES);
        goto done;
    }
    home = malloc(count * NTFS_NATIVE_FILE_BYTES);
    if (!home || !CommitRecordBatch(io, image, work->indexes.changes, count, home, NULL, NULL,
                                    work->indexes.leaves, work->indexes.leaf_count)) {
        result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
        goto done;
    }
    memcpy(committed, home, NTFS_NATIVE_FILE_BYTES);
done:
    if (work)
        FreeResizeIndexes(&work->indexes);
    free(home);
    free(work);
    NTFSCloseLogImage(image);
    return result;
}

int NTFSCommitNativeDate(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                         uint64_t time, uint8_t *committed, int *changed)
{
    return CommitIndexedMetadata(io, id, sequence, time, INDEXED_DATE, committed, changed) == NTFS_NATIVE_RESIZE_COMPLETE;
}

enum NTFSNativeResize NTFSCommitNativeProtection(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                 uint32_t protection, uint8_t *committed, int *changed)
{
    return CommitIndexedMetadata(io, id, sequence, protection, INDEXED_PROTECTION, committed, changed);
}

enum NTFSNativeResize NTFSCommitNativeSparseGrowth(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                   uint64_t size, uint8_t *committed)
{
    int changed = 0;

    return CommitIndexedMetadata(io, id, sequence, size, INDEXED_SPARSE_GROWTH, committed, &changed);
}

/* Data from offset to its end is written before the FILE records. Either
 * it ends at the new size, or the size stays and it extends the valid
 * length of a nonresident stream. */
static enum NTFSNativeResize CommitNativeAllocation(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                   uint64_t size, uint64_t offset, const uint8_t *data,
                                                   unsigned bytes, uint8_t *committed, int64_t *cluster_delta)
{
    struct NTFSLogImage *image = NULL;
    struct NativeResizeWork *work = NULL;
    struct NTFSNativeFileEdit *resize;
    struct NTFSNativeResizeIndexes *indexes;
    struct NTFSNativeAllocation plan;
    struct NTFSNativeBitmaps bitmaps = {0};
    struct AllocationWrite allocation = { .plan = &plan, .data = data, .offset = offset, .end = offset + bytes };
    struct AllocationWrite list = {0};
    uint8_t *home = NULL;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    int resident, unchanged = 1;
    unsigned i, count;

    if (cluster_delta)
        *cluster_delta = 0;
    if (!io->image.flush || !io->image.write || !sequence || (data && (!bytes || bytes > size || offset > size - bytes)) ||
        !(image = NTFSOpenNativeLogImage(io)) || !NTFSLogImageCanRecover(image))
        goto done;
    work = malloc(sizeof(*work));
    if (!work)
        goto done;
    resize = &work->edit;
    indexes = &work->indexes;
    memset(indexes, 0, sizeof(*indexes));
    count = NTFSLogImageLoadResizeIndexes(image, resize, id, sequence, indexes);
    if (!count)
        goto done;
    resident = size <= NTFS_NATIVE_FILE_BYTES && NTFSLogImagePlanResize(image, resize, size, indexes);
    if (resident) {
        const struct NTFSResidentWrite *file = &indexes->changes[0];

        if (data) {
            if (offset > file->bytes || size <= file->bytes || offset + bytes != size)
                goto done;
            memcpy(resize->after[0] + file->value_offset + offset, data, bytes);
        }
    } else {
        result = NTFSLogImagePlanAllocation(image, resize, id, size, data ? offset + bytes : 0, NULL,
                                            &plan, &bitmaps, indexes);
        if (result != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
        if (data && (offset > plan.old_size ||
                     (size > plan.old_size ? offset + bytes != size : size != plan.old_size || plan.resident_offset ||
                      offset + bytes <= plan.old_valid)))
            goto done;
        /* Bytes above the old valid length are not data. Zero them. */
        allocation.keep = data ? offset : plan.old_size;
        if (allocation.keep > plan.old_valid)
            allocation.keep = plan.old_valid;
        if (size == plan.old_size && plan.valid > plan.old_valid)
            allocation.valid = plan.valid;
        allocation.before = resize->before[0];
        if (indexes->replacement_list) {
            /* Stage and flush the new list before publishing its mapping.
             * A shrink still walks this second allocation write. */
            list.plan = &indexes->replacement_list->allocation;
            list.data = indexes->replacement_list->value;
            allocation.next = &list;
        }
    }
    count += indexes->data_extent_count + (indexes->name_extent != NULL);
    for (i = 0; unchanged && i < count; ++i)
        unchanged = !memcmp(indexes->changes[i].before_record, indexes->changes[i].after_record, NTFS_NATIVE_FILE_BYTES);
    for (i = 0; unchanged && i < indexes->leaf_count; ++i) {
        const struct NTFSNativeIndexEdit *leaf = indexes->leaves[i];

        unchanged = !memcmp(leaf->before, leaf->after, leaf->bytes);
    }
    if (unchanged) {
        if (EncodeFilePreimage(resize->before[0], resize->after[0], committed))
            result = NTFS_NATIVE_RESIZE_COMPLETE;
        goto done;
    }
    home = malloc(count * NTFS_NATIVE_FILE_BYTES);
    if (!home || !CommitRecordBatch(io, image, indexes->changes, count, home, &bitmaps,
                           resident ? NULL : &allocation, indexes->leaves, indexes->leaf_count))
        goto done;
    memcpy(committed, home, NTFS_NATIVE_FILE_BYTES);
    if (cluster_delta && !resident)
        *cluster_delta = (int64_t)plan.clusters - (int64_t)plan.old_clusters + indexes->list_cluster_delta;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(bitmaps.extra);
    if (work)
        FreeResizeIndexes(&work->indexes);
    free(home);
    free(work);
    NTFSCloseLogImage(image);
    return result;
}

enum NTFSNativeResize NTFSCommitNativeResize(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                             uint64_t size, uint64_t offset, const uint8_t *data,
                                             uint8_t *committed, int64_t *cluster_delta)
{
    if (data && (size < offset || size - offset > UINT32_MAX))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    return CommitNativeAllocation(io, id, sequence, size, offset, data, data ? (unsigned)(size - offset) : 0,
                                  committed, cluster_delta);
}

/* Write bytes inside a plain stream of the given size that end above its
 * valid length. The gap from the valid length up to offset becomes zeros. */
enum NTFSNativeResize NTFSCommitNativeValidWrite(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                 uint64_t size, uint64_t offset, const uint8_t *data,
                                                 unsigned bytes, uint8_t *committed)
{
    if (!data)
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    return CommitNativeAllocation(io, id, sequence, size, offset, data, bytes, committed, NULL);
}

static enum NTFSNativeResize CommitStreamWrite(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                 uint64_t offset, const uint8_t *data, unsigned bytes,
                                                 uint8_t *committed, int64_t *cluster_delta,
                                                 const struct NTFSNativeCompressedChange *compressed)
{
    struct NTFSLogImage *image = NULL;
    struct NativeResizeWork *work = NULL;
    struct NTFSNativeAllocation plan = {0}, map = {0};
    struct NTFSNativeBitmaps bitmaps = {0};
    struct AllocationWrite allocation = { .plan = &plan, .data = data, .zero_prefix = 1 };
    uint8_t *home = NULL;
    unsigned files;
    int64_t delta = 0;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (cluster_delta)
        *cluster_delta = 0;
    if ((!compressed && (!bytes || !data)) || (compressed && compressed->stored && !data) || !io->image.write || !io->image.flush || !sequence ||
        !(image = NTFSOpenNativeLogImage(io)) || !NTFSLogImageCanRecover(image))
        goto done;
    work = calloc(1, sizeof(*work));
    map.extended_runs = compressed ? NULL : malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*map.extended_runs));
    if (!work || (!compressed && !map.extended_runs) ||
        !(files = NTFSLogImageLoadResizeIndexes(image, &work->edit, id, sequence, &work->indexes)))
        goto done;
    if (compressed)
        result = NTFSLogImagePlanCompressedWrite(image, &work->edit, id, compressed, NULL,
                                                 &plan, &bitmaps, &work->indexes, &delta);
    else
        result = NTFSLogImagePlanSparseFill(image, &work->edit, id, offset, bytes, NULL,
                                           &plan, &map, &bitmaps, &work->indexes);
    if (result != NTFS_NATIVE_RESIZE_COMPLETE)
        goto done;
    result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    files += work->indexes.data_extent_count + (work->indexes.name_extent != NULL);
    if (!compressed)
        allocation = (struct AllocationWrite){ .plan = &map, .fresh = &plan, .data = data,
                                               .offset = offset, .end = offset + bytes };
    home = malloc(files * NTFS_NATIVE_FILE_BYTES);
    if (!home || !CommitRecordBatch(io, image, work->indexes.changes, files, home, &bitmaps,
                                    &allocation, work->indexes.leaves, work->indexes.leaf_count))
        goto done;
    memcpy(committed, home, NTFS_NATIVE_FILE_BYTES);
    if (cluster_delta)
        *cluster_delta = compressed ? delta : (int64_t)plan.clusters;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(map.extended_runs);
    free(bitmaps.extra);
    if (work)
        FreeResizeIndexes(&work->indexes);
    free(home);
    free(work);
    NTFSCloseLogImage(image);
    return result;
}

/* Truncate a sparse stream, releasing the clusters past its new
 * allocation with the FILE record. */
enum NTFSNativeResize NTFSCommitNativeSparseShrink(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                   uint64_t size, uint8_t *committed, int64_t *cluster_delta)
{
    struct NTFSLogImage *image = NULL;
    struct NativeResizeWork *work = NULL;
    struct NTFSNativeAllocation freed = {0};
    struct NTFSNativeBitmaps bitmaps = {0};
    uint8_t *home = NULL;
    unsigned files;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (cluster_delta)
        *cluster_delta = 0;
    if (!io->image.write || !io->image.flush || !sequence ||
        !(image = NTFSOpenNativeLogImage(io)) || !NTFSLogImageCanRecover(image))
        goto done;
    work = calloc(1, sizeof(*work));
    freed.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*freed.extended_runs));
    if (!work || !freed.extended_runs ||
        !(files = NTFSLogImageLoadResizeIndexes(image, &work->edit, id, sequence, &work->indexes)) ||
        NTFSLogImagePlanSparseShrink(image, &work->edit, id, size, NULL, &freed, &bitmaps, &work->indexes) !=
        NTFS_NATIVE_RESIZE_COMPLETE)
        goto done;
    home = malloc(files * NTFS_NATIVE_FILE_BYTES);
    if (!home || !CommitRecordBatch(io, image, work->indexes.changes, files, home, &bitmaps, NULL,
                                    work->indexes.leaves, work->indexes.leaf_count))
        goto done;
    memcpy(committed, home, NTFS_NATIVE_FILE_BYTES);
    if (cluster_delta)
        *cluster_delta = -(int64_t)freed.clusters;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(freed.extended_runs);
    free(bitmaps.extra);
    if (work)
        FreeResizeIndexes(&work->indexes);
    free(home);
    free(work);
    NTFSCloseLogImage(image);
    return result;
}

enum NTFSNativeResize NTFSCommitNativeSparseFill(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                                                 uint64_t offset, const uint8_t *data, unsigned bytes,
                                                 uint8_t *committed, int64_t *cluster_delta)
{
    return CommitStreamWrite(io, id, sequence, offset, data, bytes, committed, cluster_delta, NULL);
}

enum NTFSNativeResize NTFSCommitNativeCompressedEdit(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence,
                           const struct NTFSNativeCompressedChange *change, const uint8_t *data,
                           uint8_t *committed, int64_t *cluster_delta)
{
    return CommitStreamWrite(io, id, sequence, 0, data, 0, committed, cluster_delta, change);
}

static void FreeRenameIndex(struct NTFSNativeIndexReplacement *rewrite)
{
    if (rewrite)
        free(rewrite->positions);
    free(rewrite);
}

enum NTFSNativeRename NTFSCommitRename(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence, unsigned instance,
                                       uint64_t parent, const uint8_t *text, unsigned units, unsigned *ordinal,
                                       uint64_t *vcn, unsigned *old_pivot, unsigned *new_pivot, int64_t *cluster_delta,
                                       struct NTFSNativeIndexPositions **positions, struct NTFSNativeIndexPositions **target_positions,
                                       struct NTFSNativeIndexPositions **own_positions)
{
    struct NTFSLogImage *image = NULL;
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeIndexEdit *source = NULL, *destination = NULL;
    struct NTFSNativeIndexReplacement *rewrite = NULL, *target_rewrite = NULL, *own = NULL;
    struct NTFSNativeBitmaps bitmaps = {0};
    struct AllocationWrite allocation = {0}, target_allocation = {0}, security = {0}, own_allocation = {0};
    const struct AllocationWrite *staged;
    /* Renames use a single POSIX name, like native creation. */
    struct NTFSNativeName target = { .text = text, .units = units, .name_space = NTFS_NAME_POSIX };
    uint8_t *home = NULL;
    unsigned count;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    if (!io->image.flush || !io->image.write || !sequence || !(image = NTFSOpenNativeLogImage(io)) ||
        !NTFSLogImageCanRecover(image))
        goto done;
    edit = malloc(sizeof(*edit));
    home = malloc(NTFS_NATIVE_RECORDS * NTFS_NATIVE_FILE_BYTES);
    if (edit)
        edit->saved_file = NULL;
    if (!edit || !home || !NTFSLogImageLoadNamespaceFile(image, edit, id, instance) ||
        NTFSGet16(edit->before[0] + 16) != sequence ||
        !NTFSLogImageLoadRenameParent(image, edit, parent & 0xffffffffffffULL, &target.parent))
        goto done;
    if ((parent >> 48) && parent != target.parent) {
        result = NTFS_NATIVE_RENAME_STALE;
        goto done;
    }
    result = NTFSLogImagePlanRename(image, edit, id, &target, &count, ordinal, NULL, NULL, &bitmaps,
                                    NULL, NULL, NULL, NULL, &own);
    if (result == NTFS_NATIVE_RENAME_UNSUPPORTED) {
        if (NTFSLogImageLoadRenameLeaves(image, edit, &target, &source, &destination) &&
            (source || destination)) {
            FreeRenameIndex(own);
            own = NULL;
            result = NTFSLogImagePlanRename(image, edit, id, &target, &count, ordinal, source, destination,
                                            &bitmaps, NULL, NULL, NULL, NULL, &own);
        }
        if (result == NTFS_NATIVE_RENAME_UNSUPPORTED) {
            if (destination != source)
                free(destination);
            free(source);
            source = destination = NULL;
            if (NTFSLogImageLoadRenameTarget(image, edit, &target, &destination)) {
                FreeRenameIndex(own);
                own = NULL;
                result = NTFSLogImagePlanRename(image, edit, id, &target, &count, ordinal, NULL, destination,
                                                &bitmaps, &rewrite, NULL, NULL, NULL, &own);
            }
        }
    }
    if (result == NTFS_NATIVE_RENAME_UNSUPPORTED || result == NTFS_NATIVE_RENAME_NO_SPACE) {
        enum NTFSNativeRename previous = result;

        if (destination != source)
            free(destination);
        free(source);
        source = destination = NULL;
        FreeRenameIndex(rewrite);
        FreeRenameIndex(own);
        rewrite = own = NULL;
        result = NTFSLogImagePlanRename(image, edit, id, &target, &count, ordinal, NULL, NULL,
                                        &bitmaps, &rewrite, NULL, &target_rewrite, NULL, &own);
        if (result == NTFS_NATIVE_RENAME_UNSUPPORTED)
            result = previous;
    }
    if (result == NTFS_NATIVE_RENAME_COMPLETE) {
        struct NTFSNativeIndexEdit *first = source ? source : destination;
        struct NTFSNativeIndexEdit *second = source && source != destination ? destination : NULL;

        if (target_rewrite) {
            target_allocation.plan = &target_rewrite->allocation;
            target_allocation.data = target_rewrite->blocks;
        }
        if (rewrite && rewrite->allocation.clusters) {
            allocation.plan = &rewrite->allocation;
            allocation.data = rewrite->blocks;
            allocation.next = target_rewrite ? &target_allocation : NULL;
        }
        staged = allocation.plan ? &allocation : target_rewrite ? &target_allocation : NULL;
        if (own && own->allocation.clusters) {
            own_allocation.plan = &own->allocation;
            own_allocation.data = own->blocks;
            own_allocation.next = staged;
            staged = &own_allocation;
        }
        if (edit->security.count) {
            security.plan = &edit->security;
            security.data = edit->security_data;
            security.next = staged;
            staged = &security;
        }
        if (!CommitResidentRecords(io, image, edit->changes, count, home, &bitmaps, staged, first, second)) {
            result = NTFS_NATIVE_RENAME_UNSUPPORTED;
        } else {
            if (vcn)
                *vcn = target_rewrite ? target_rewrite->vcn : destination ? destination->vcn :
                    rewrite && count == 2 ? rewrite->vcn : UINT64_MAX;
            if (old_pivot)
                *old_pivot = rewrite ? rewrite->old_pivot : UINT32_MAX;
            if (new_pivot)
                *new_pivot = rewrite ? rewrite->pivot_ordinal : UINT32_MAX;
            if (cluster_delta) {
                *cluster_delta = rewrite ? (int64_t)rewrite->allocation.clusters - rewrite->replaced : 0;
                if (target_rewrite)
                    *cluster_delta += (int64_t)target_rewrite->allocation.clusters - target_rewrite->replaced;
                if (own)
                    *cluster_delta += (int64_t)own->allocation.clusters - own->replaced;
                *cluster_delta += edit->security.clusters;
            }
            if (target_positions && target_rewrite) {
                *target_positions = target_rewrite->positions;
                target_rewrite->positions = NULL;
            }
            if (positions && rewrite) {
                *positions = rewrite->positions;
                rewrite->positions = NULL;
            }
            if (own_positions && own) {
                *own_positions = own->positions;
                own->positions = NULL;
            }
        }
    }
done:
    free(bitmaps.extra);
    if (destination != source)
        free(destination);
    free(source);
    FreeRenameIndex(rewrite);
    FreeRenameIndex(target_rewrite);
    FreeRenameIndex(own);
    free(home);
    free(edit);
    NTFSCloseLogImage(image);
    return result;
}

static enum NTFSNativeDelete CommitListedDelete(const struct NTFSNativeIO *io, const struct NTFSLogImage *image,
                                                 struct NTFSNativeFileEdit *edit, uint64_t id, uint16_t sequence,
                                                 unsigned instance, int64_t *cluster_delta)
{
    struct NTFSNativeResizeIndexes *indexes = calloc(1, sizeof(*indexes));
    struct NTFSNativeBitmaps bitmaps = {0};
    uint8_t *home = NULL;
    unsigned files;
    int64_t delta = 0;
    enum NTFSNativeDelete result = NTFS_NATIVE_DELETE_UNSUPPORTED;

    if (indexes && NTFSLogImageLoadResizeIndexes(image, edit, id, sequence, indexes) &&
        (files = NTFSLogImagePlanListedDelete(image, edit, id, instance, indexes, &bitmaps, 0, &delta)) &&
        (home = malloc(files * NTFS_NATIVE_FILE_BYTES)) &&
        CommitRecordBatch(io, image, indexes->changes, files, home, &bitmaps, NULL,
                          indexes->leaves, indexes->leaf_count)) {
        if (cluster_delta)
            *cluster_delta = delta;
        result = NTFS_NATIVE_DELETE_COMPLETE;
    }
    if (indexes)
        FreeResizeIndexes(indexes);
    free(indexes);
    free(bitmaps.extra);
    free(home);
    return result;
}

enum NTFSNativeDelete NTFSCommitDelete(const struct NTFSNativeIO *io, uint64_t id, uint16_t sequence, unsigned instance,
                                       int64_t *cluster_delta, unsigned *old_pivot, unsigned *new_pivot, struct NTFSNativeIndexPositions **positions)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeIndexEdit *index = NULL, *second_index = NULL;
    struct NTFSNativeIndexReplacement *rewrite = NULL;
    struct AllocationWrite allocation = {0};
    uint8_t *home = NULL;
    struct NTFSNativeBitmaps bitmaps = { .count = 1 };
    unsigned count;
    int loaded, listed;
    enum NTFSNativeDelete result = NTFS_NATIVE_DELETE_UNSUPPORTED;

    if (!image || !io->image.write || !io->image.flush || !NTFSLogImageCanRecover(image))
        goto done;
    edit = calloc(1, sizeof(*edit));
    if (!edit)
        goto done;
    loaded = NTFSLogImageLoadNamespaceFile(image, edit, id, instance);
    listed = NTFSLogImageHasAttributeList(edit->before[0]);
    if (!loaded && !listed)
        goto done;
    if (NTFSGet16(edit->before[0] + 16) != sequence) {
        result = NTFS_NATIVE_DELETE_STALE;
        goto done;
    }
    if (listed) {
        result = CommitListedDelete(io, image, edit, id, sequence, instance, cluster_delta);
        if (result == NTFS_NATIVE_DELETE_COMPLETE) {
            if (old_pivot)
                *old_pivot = UINT32_MAX;
            if (new_pivot)
                *new_pivot = UINT32_MAX;
            if (positions)
                *positions = NULL;
        }
        goto done;
    }
    count = NTFSLogImageDeleteRecordCount(edit->before[0]);
    if (!count)
        goto done;
    if (!NTFSLogImageLoadParentLeaf(image, edit, instance, &index, NULL, 0)) {
        if (count != 2)
            goto done;
        free(index);
        index = NULL;
    }
    if (index && count != 2)
        goto done;
    home = malloc(count * NTFS_NATIVE_FILE_BYTES);
    if (!home)
        goto done;
    result = NTFSLogImagePlanDelete(image, edit, id, instance, &bitmaps, 0, index, &rewrite, NULL, NULL);
    if (result == NTFS_NATIVE_DELETE_REPACK) {
        /* A DOS alias can sit in another leaf or in a separator. */
        free(index);
        index = NULL;
        result = NTFSLogImagePlanDelete(image, edit, id, instance, &bitmaps, 0, NULL, &rewrite, NULL, NULL);
    }
    if (result == NTFS_NATIVE_DELETE_COMPLETE && index && NTFSLogImageCompactAfterDelete(edit, index)) {
        /* The planner rebuilds the FILE images and bitmap edits each time.
         * Keep the usual leaf deletion if repacking cannot save space. */
        result = NTFSLogImagePlanDelete(image, edit, id, instance, &bitmaps, 0, NULL, &rewrite, NULL, NULL);
        if (result == NTFS_NATIVE_DELETE_COMPLETE && rewrite && !rewrite->in_place &&
            rewrite->allocation.clusters < rewrite->replaced) {
            free(index);
            index = NULL;
        } else {
            if (rewrite) {
                free(rewrite->second_in_place);
                free(rewrite->in_place);
                free(rewrite->positions);
                free(rewrite);
                rewrite = NULL;
            }
            memcpy(index->after, index->before, sizeof(index->after));
            result = NTFSLogImagePlanDelete(image, edit, id, instance, &bitmaps, 0, index, NULL, NULL, NULL);
        }
    }
    if (index)
        count = 1;
    if (result == NTFS_NATIVE_DELETE_COMPLETE) {
        if (rewrite && rewrite->in_place) {
            index = rewrite->in_place;
            second_index = rewrite->second_in_place;
            if (second_index)
                count = 1;
            rewrite->in_place = rewrite->second_in_place = NULL;
        } else if (rewrite && rewrite->allocation.clusters) {
            allocation.plan = &rewrite->allocation;
            allocation.data = rewrite->blocks;
        }
        if (!CommitResidentRecords(io, image, edit->changes, count, home, &bitmaps,
                                   allocation.plan ? &allocation : NULL, index, second_index)) {
            result = NTFS_NATIVE_DELETE_UNSUPPORTED;
        } else {
            if (cluster_delta) {
                const int freed_record = !(NTFSGet16(edit->after[0] + 22) & LOG_FILE_IN_USE);
                unsigned i;

                *cluster_delta = 0;
                for (i = freed_record; i < bitmaps.count; ++i) {
                    const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(&bitmaps, i);

                    *cluster_delta += map->allocate ? map->count : -(int64_t)map->count;
                }
            }
            if (old_pivot)
                *old_pivot = rewrite ? rewrite->old_pivot : UINT32_MAX;
            if (new_pivot)
                *new_pivot = rewrite ? rewrite->pivot_ordinal : UINT32_MAX;
            if (positions && rewrite) {
                *positions = rewrite->positions;
                rewrite->positions = NULL;
            }
        }
    }
done:
    free(bitmaps.extra);
    if (rewrite) {
        free(rewrite->second_in_place);
        free(rewrite->in_place);
        free(rewrite->positions);
    }
    free(rewrite);
    free(second_index);
    free(index);
    free(home);
    free(edit);
    NTFSCloseLogImage(image);
    return result;
}

enum NTFSNativeCreate NTFSCommitMFTGrowth(const struct NTFSNativeIO *io, int64_t *clusters)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeMFTGrowth plan = {0};
    struct NTFSNativeBitmaps bitmaps = {0};
    const struct AllocationWrite allocation = { .mft_growth = &plan };
    uint8_t home[2 * NTFS_NATIVE_FILE_BYTES], original[NTFS_NATIVE_FILE_BYTES];
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!image || !io->image.write || !io->image.flush || !NTFSLogImageCanRecover(image))
        goto done;
    edit = malloc(sizeof(*edit));
    if (!edit)
        goto done;
    result = NTFSLogImagePlanMFTGrowth(image, edit, &plan, &bitmaps, NULL);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    if (!EncodeFilePreimage(edit->before[0], home, original) ||
        !NTFSLogImageRead(image, ResidentHome(&edit->changes[1]), home, sizeof(original)) ||
        memcmp(home, original, sizeof(original)) ||
        !CommitResidentRecords(io, image, edit->changes, 2, home, &bitmaps, &allocation, NULL, NULL))
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    else
        *clusters = plan.records.clusters + plan.bitmap_clusters;
done:
    free(bitmaps.extra);
    free(edit);
    NTFSCloseLogImage(image);
    return result;
}

enum NTFSNativeCreate NTFSCommitLink(const struct NTFSNativeIO *io, const struct NTFSNativeNewFile *link,
                                      uint64_t id, uint16_t sequence, uint8_t *committed, unsigned *ordinal,
                                      int64_t *cluster_delta, struct NTFSNativeIndexPositions **positions)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeIndexEdit *index = NULL;
    struct NTFSNativeIndexReplacement *rewrite = NULL;
    struct NTFSNativeBitmaps bitmaps = {0};
    struct NTFSNativeNewFile request = *link;
    struct AllocationWrite allocation = {0};
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!image || !io->image.write || !io->image.flush || !NTFSLogImageCanRecover(image))
        goto done;
    edit = malloc(sizeof(*edit));
    request.name.parent &= UINT64_C(0xffffffffffff);
    if (!edit || !NTFSLogImageLoadLink(image, edit, id, &request.name.parent))
        goto done;
    if (NTFSGet16(edit->before[0] + 16) != sequence ||
        ((link->name.parent >> 48) && request.name.parent != link->name.parent)) {
        result = NTFS_NATIVE_CREATE_STALE;
        goto done;
    }
    result = NTFSLogImagePlanLink(image, edit, id, &request, ordinal, NULL, NULL, NULL, NULL);
    if (result != NTFS_NATIVE_CREATE_COMPLETE && result != NTFS_NATIVE_CREATE_EXISTS) {
        index = malloc(sizeof(*index));
        if (index && NTFSLogImageLoadLinkLeaf(image, edit, &request.name, index, NULL, 0))
            result = NTFSLogImagePlanLink(image, edit, id, &request, ordinal, index, NULL, NULL, NULL);
        if (result != NTFS_NATIVE_CREATE_COMPLETE) {
            free(index);
            index = NULL;
            if (result != NTFS_NATIVE_CREATE_EXISTS)
                result = NTFSLogImagePlanLink(image, edit, id, &request, ordinal, NULL, &bitmaps, &rewrite, NULL);
        }
    }
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    if (rewrite) {
        allocation.plan = &rewrite->allocation;
        allocation.data = rewrite->blocks;
    }
    if (!CommitResidentRecords(io, image, edit->changes, index ? 1 : 2, committed, &bitmaps,
                               rewrite ? &allocation : NULL, index, NULL)) {
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    } else if (rewrite) {
        *cluster_delta = (int64_t)rewrite->allocation.clusters - rewrite->replaced;
        *positions = rewrite->positions;
        rewrite->positions = NULL;
    }
done:
    free(bitmaps.extra);
    FreeRenameIndex(rewrite);
    free(index);
    free(edit);
    NTFSCloseLogImage(image);
    return result;
}

enum NTFSNativeCreate NTFSCommitCreate(const struct NTFSNativeIO *io, const struct NTFSNativeNewFile *file,
                                      NTFSReserveCreated reserve, void *context, uint8_t *committed, int64_t *index_clusters,
                                      int64_t *cluster_delta, unsigned *pivot_ordinal,
                                      struct NTFSNativeIndexPositions **positions)
{
    struct NTFSLogImage *image = NTFSOpenNativeLogImage(io);
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeIndexEdit *index = NULL;
    struct NTFSNativeIndexReplacement *promotion = NULL;
    struct NTFSNativeBitmaps bitmaps = { .count = 1 };
    struct NTFSNativeNewFile request = *file;
    struct AllocationWrite allocation = {0}, security = {0};
    const struct AllocationWrite *staged = NULL;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    uint64_t id;
    unsigned ordinal, count = 2;

    if (!image || !io->image.write || !io->image.flush || !NTFSLogImageCanRecover(image))
        goto done;
    edit = malloc(sizeof(*edit));
    if (!edit)
        goto done;
    edit->saved_file = NULL;
    if (!NTFSLogImageLoadCreateParent(image, edit, &request.name.parent))
        goto done;
    result = NTFSLogImageFindCreateSlot(image, edit, &id);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    result = NTFSLogImagePlanCreate(image, edit, id, &request, &bitmaps, &ordinal, &promotion, NULL);
    if (result == NTFS_NATIVE_CREATE_UNSUPPORTED && !promotion) {
        /* Both planners read the same unmodified FILE preimages. */
        index = malloc(sizeof(*index));
        if (!index)
            goto done;
        result = NTFSLogImagePlanIndexCreate(image, edit, id, &request, &bitmaps, &ordinal, index, NULL, 0);
        count = 1;
        if (result == NTFS_NATIVE_CREATE_UNSUPPORTED || result == NTFS_NATIVE_CREATE_NO_SPACE) {
            enum NTFSNativeCreate split = NTFSLogImagePlanSplitCreate(image, edit, id, &request, &bitmaps,
                                                                      &ordinal, &promotion, NULL);

            if (split != NTFS_NATIVE_CREATE_UNSUPPORTED)
                result = split;
            if (split == NTFS_NATIVE_CREATE_COMPLETE) {
                free(index);
                index = NULL;
                count = 2;
            }
        }
    }
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    if (reserve && !reserve(context, id, ordinal, index ? index->vcn : promotion ? promotion->vcn : UINT64_MAX, edit->after[0])) {
        result = NTFS_NATIVE_CREATE_CANCELLED;
        goto done;
    }
    if (edit->security.count) {
        security.plan = &edit->security;
        security.data = edit->security_data;
        staged = &security;
    }
    if (promotion) {
        allocation.plan = &promotion->allocation;
        allocation.data = promotion->blocks;
        allocation.next = staged;
        staged = &allocation;
    }
    if (!CommitResidentRecords(io, image, edit->changes, count, committed, &bitmaps, staged, index, NULL))
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    else {
        if (index_clusters)
            *index_clusters = promotion ? (int64_t)promotion->allocation.clusters - promotion->replaced : 0;
        if (cluster_delta) {
            unsigned i;

            /* The first map allocates the FILE record. */
            *cluster_delta = 0;
            for (i = 1; i < bitmaps.count; ++i) {
                const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(&bitmaps, i);

                *cluster_delta += map->allocate ? map->count : -(int64_t)map->count;
            }
        }
        if (pivot_ordinal)
            *pivot_ordinal = promotion ? promotion->pivot_ordinal : UINT32_MAX;
        if (positions && promotion) {
            *positions = promotion->positions;
            promotion->positions = NULL;
        }
    }
done:
    free(bitmaps.extra);
    if (promotion)
        free(promotion->positions);
    free(promotion);
    free(index);
    free(edit);
    NTFSCloseLogImage(image);
    return result;
}

/* Order classes by their authority for the resident transaction. */
enum ResidentRestart {
    RESIDENT_RESTART_OTHER,
    RESIDENT_RESTART_OLD,
    RESIDENT_RESTART_TORN,
    RESIDENT_RESTART_PENDING,
    RESIDENT_RESTART_CLOSED
};

struct ResidentRecovery {
    uint8_t restarts[2][NTFS_WRITE_LOG_PAGE];
    uint8_t logged[NTFS_WRITE_LOG_PAGE];
    uint8_t *records;
    uint8_t scratch[NTFS_WRITE_LOG_PAGE];
    uint8_t pending[NTFS_WRITE_LOG_PAGE];
    uint8_t clean[NTFS_WRITE_LOG_PAGE];
    uint8_t *committed, *short_headers;
    uint8_t (*original)[NTFS_NATIVE_FILE_BYTES], (*home)[NTFS_NATIVE_FILE_BYTES];
    uint64_t sectors[NTFS_NATIVE_RESIZE_PAGES];
    struct NTFSNativeBitmaps bitmaps;
    struct NTFSNativeIndexEdit *index, *second_index;
    struct NTFSNativeResizeIndexes *resize_indexes;
    const uint8_t *root_preimage;
    unsigned bitmap_pages;
    unsigned shortened;
    unsigned preceding_pages;
    unsigned major;
    uint8_t repair_pages, repair_homes[NTFS_NATIVE_TX_PAGES], repair_backups[NTFS_NATIVE_TX_PAGES];
    int log_read_failed, repair_needed;
};

static int AllocateRecoveryOutput(struct ResidentRecovery *work, struct LogWriter *writer, unsigned count)
{
    unsigned log_bytes = writer->capacity * NTFS_WRITE_LOG_PAGE, file_bytes = count * NTFS_NATIVE_FILE_BYTES;

    work->records = calloc(1, log_bytes + 3 * file_bytes + count * NTFS_LOG_SECTOR_BYTES);
    if (!work->records)
        return 0;
    writer->page.page = work->records;
    writer->home = work->committed = work->records + log_bytes;
    work->original = (void *)(work->committed + file_bytes);
    work->home = work->original + count;
    work->short_headers = (uint8_t *)(work->home + count);
    return 1;
}

static int ReadResidentLog(const struct NTFSLogSource *source, struct ResidentRecovery *work,
                            uint64_t at, uint32_t bytes)
{
    if (source->read(source->context, at, work->logged, bytes))
        return 1;
    work->log_read_failed = 1;
    return 0;
}

static enum ResidentRestart ClassifyResidentRestart(struct ResidentRecovery *work, unsigned copy,
                                                     uint64_t size, uint64_t checkpoint,
                                                     uint64_t newest, struct NTFSLogRestart *restart)
{
    const uint8_t *raw = work->restarts[copy];
    int result;

    memcpy(work->scratch, raw, NTFS_WRITE_LOG_PAGE);
    result = NTFSDecodeLogRestart(work->scratch, NTFS_WRITE_LOG_PAGE, size, restart);
    if (!result || restart->major != work->major || restart->system_page != NTFS_WRITE_LOG_PAGE ||
        restart->record_page != NTFS_WRITE_LOG_PAGE || restart->lsn > newest)
        return RESIDENT_RESTART_OTHER;
    if (result == -1)
        return RESIDENT_RESTART_TORN;
    if (restart->size != size || restart->sequence_bits != 64 - LogOffsetBits(size) ||
        restart->page_data != LOG_DATA || restart->record_header != LOG_HEADER)
        return RESIDENT_RESTART_OTHER;

    RetagPage(work->pending, NTFS_WRITE_LOG_PAGE, NTFSGet16(raw + 30));
    if (!memcmp(raw, work->pending, NTFS_WRITE_LOG_PAGE))
        return RESIDENT_RESTART_PENDING;
    RetagPage(work->clean, NTFS_WRITE_LOG_PAGE, NTFSGet16(raw + 30));
    if (!memcmp(raw, work->clean, NTFS_WRITE_LOG_PAGE))
        return RESIDENT_RESTART_CLOSED;
    if (restart->clean && restart->client == UINT16_MAX && restart->lsn < checkpoint)
        return RESIDENT_RESTART_OLD;
    return RESIDENT_RESTART_OTHER;
}

static unsigned ResidentLogUpdate(const uint8_t *page, unsigned at, struct NTFSLogUpdate *update,
                                  unsigned operation)
{
    const struct NTFSLogRecord record = {
        .bytes = NTFSGet32(page + at + 24),
        .type = NTFSGet32(page + at + 32),
        .flags = NTFSGet16(page + at + 40),
        .data = page + at + LOG_HEADER
    };

    if (record.bytes > NTFS_WRITE_LOG_PAGE - at - LOG_HEADER ||
        !NTFSLogUpdate(&record, update) || update->redo != operation || update->undo != operation ||
        update->redo_bytes != NTFS_NATIVE_FILE_BYTES || update->undo_bytes != NTFS_NATIVE_FILE_BYTES ||
        update->redo_present != NTFS_NATIVE_FILE_BYTES ||
        (operation == NTFS_LOG_INITIALIZE_FILE && !NTFSGet16(update->undo_data + 16)))
        return 0;
    return at + ALIGNED(LOG_HEADER + record.bytes);
}

/* Older writers gave an existing FILE its next tag outside MFT growth.
 * Any raw update of an existing FILE shows which form a log uses. */
static int LegacyFileTag(const struct NTFSLogUpdate *update)
{
    const uint8_t *undo = update->undo_data, *redo = update->redo_data;
    unsigned undo_tag = NTFSGet16(undo + 4), redo_tag = NTFSGet16(redo + 4);

    return !memcmp(undo, "FILE", 4) && !memcmp(redo, "FILE", 4) &&
        undo_tag < NTFS_LOG_SECTOR_BYTES - 1 && redo_tag < NTFS_LOG_SECTOR_BYTES - 1 &&
        NTFSGet16(undo + undo_tag) != NTFSGet16(redo + redo_tag);
}

static int ReadResidentBackup(const struct NTFSLogSource *source, struct ResidentRecovery *work,
                              unsigned index)
{
    const uint64_t step = UINT64_C(1) << LogOffsetBits(source->size);
    const uint64_t anchor = PreviousLogPage(source->size, 0);
    const uint64_t backup = PreviousLogPage(source->size, index + 1);
    const uint64_t home = NTFSNativeLogHome(work->major) + index * NTFS_WRITE_LOG_PAGE;
    const unsigned noop = LOG_DATA + LOG_HEADER + LOG_CHECKPOINT_BYTES;
    uint8_t *page = work->logged;
    uint64_t sequence;
    unsigned at, tag;

    /* Check the anchor's first sector before reading a backup. Old logs
     * can have leftover backup pages after a later one-page write. */
    if (index + 1 >= NTFS_NATIVE_TX_PAGES ||
        PrecedingLogPages(source->size, index + 2, work->major) == 1 ||
        !ReadResidentLog(source, work, anchor, NTFS_LOG_SECTOR_BYTES) ||
        memcmp(page, "RCRD", 4) || memcmp(page + LOG_BACKUP_OFFSET, LOG_BACKUP_ANCHOR, 8))
        return 0;
    sequence = NTFSGet64(page + 8) & ~(step - 1);
    tag = NTFSGet16(page + NTFS_LOG_SECTOR_BYTES - 2);
    if (sequence > UINT64_MAX - step || !tag || tag == UINT16_MAX ||
        NTFSGet64(page + 8) != (sequence | ((anchor + noop) / 8)) ||
        !ReadResidentLog(source, work, backup, NTFS_WRITE_LOG_PAGE) ||
        NTFSGet64(page + 8) != (sequence | ((backup + noop) / 8)) ||
        NTFSGet16(page + NTFS_LOG_SECTOR_BYTES - 2) != tag ||
        NTFSDecodeRecord(page, NTFS_WRITE_LOG_PAGE, "RCRD") != NTFS_RECORD_OK ||
        memcmp(page + LOG_BACKUP_OFFSET, LOG_BACKUP_PAGE, 8))
        return 0;
    memmove(page, page + LOG_BACKUP_OFFSET + 8, LOG_BACKUP_BYTES);
    memset(page + LOG_BACKUP_BYTES, 0, NTFS_WRITE_LOG_PAGE - LOG_BACKUP_BYTES);
    for (at = LOG_BACKUP_BYTES + NTFS_LOG_SECTOR_BYTES; at <= NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES)
        NTFSPut16(page + at - 2, tag);
    return NTFSDecodeRecord(page, NTFS_WRITE_LOG_PAGE, "RCRD") == NTFS_RECORD_OK &&
        NTFSGet16(page + NTFSGet16(page + 4)) == tag &&
        NTFSGet64(page + LOG_DATA) == ((sequence + step) | ((home + LOG_DATA) / 8));
}

/* Early pages have backups in the preceding generation. The final page
 * uses LFS tail copies. Only a matching restart can authorize replay. */
static int ReadResidentRecordPage(const struct NTFSLogSource *source, struct ResidentRecovery *work,
                                  unsigned index)
{
    uint64_t home = NTFSNativeLogHome(work->major) + index * NTFS_WRITE_LOG_PAGE;
    enum NTFSRecordResult result;
    unsigned i;

    if (!ReadResidentLog(source, work, home, NTFS_WRITE_LOG_PAGE))
        return 0;
    result = NTFSDecodeRecord(work->logged, NTFS_WRITE_LOG_PAGE, "RCRD");
    if (result == NTFS_RECORD_OK)
        return 1;
    if (result != NTFS_RECORD_TORN && !ErasedBytes(work->logged, NTFS_LOG_SECTOR_BYTES))
        return 0;

    for (i = 0; i < 2; ++i) {
        if (!ReadResidentLog(source, work, NTFSNativeLogTail(work->major, i), NTFS_WRITE_LOG_PAGE))
            return 0;
        if ((work->major == 2 ? NTFSGet32(work->logged + NTFS_LOG2_PAGE_FILE_OFFSET) :
                               NTFSGet64(work->logged + 8)) == home &&
            NTFSDecodeRecord(work->logged, NTFS_WRITE_LOG_PAGE, "RCRD") == NTFS_RECORD_OK) {
            if (work->major == 1)
                NTFSPut64(work->logged + 8, NTFSGet64(work->logged + 32));
            return 1;
        }
    }
    return ReadResidentBackup(source, work, index);
}

/* An intact header must identify this precise copy and generation.
 * The restart and another replica can identify a copy with an erased
 * header. Every other differing sector must have a broken tag. */
static int CheckResidentReplica(const uint8_t *page, const uint8_t *expected, uint8_t *repairs, unsigned bit)
{
    unsigned at, tag = NTFSGet16(expected + NTFSGet16(expected + 4));

    if (memcmp(page, expected, NTFS_LOG_SECTOR_BYTES)) {
        if (!ErasedBytes(page, NTFS_LOG_SECTOR_BYTES))
            return 0;
        *repairs |= bit;
    }
    for (at = NTFS_LOG_SECTOR_BYTES; at < NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES) {
        const uint8_t *sector = page + at;

        if (!memcmp(sector, expected + at, NTFS_LOG_SECTOR_BYTES))
            continue;
        if (NTFSGet16(sector + NTFS_LOG_SECTOR_BYTES - 2) == tag)
            return 0;
        *repairs |= bit;
    }
    return 1;
}

static int VerifyResidentPages(const struct NTFSLogSource *source, struct ResidentRecovery *work,
                               const struct LogWriter *writer, unsigned count)
{
    unsigned i;
    const uint64_t anchor = source->size - NTFS_WRITE_LOG_PAGE;
    const uint64_t step = UINT64_C(1) << LogOffsetBits(source->size);
    const uint8_t *last = work->records + (count - 1) * NTFS_WRITE_LOG_PAGE;
    const uint64_t home = NTFSNativeLogHome(work->major) + (count - 1) * NTFS_WRITE_LOG_PAGE;

    if (!ReadResidentLog(source, work, anchor, NTFS_WRITE_LOG_PAGE))
        return 0;
    work->preceding_pages = 1;
    BuildPreviousPage(work->scratch, anchor, writer->page.sequence_base - step, work->major,
                      writer->page.update_tag, NULL, NULL);
    if (memcmp(work->logged, work->scratch, NTFS_WRITE_LOG_PAGE)) {
        if (PrecedingLogPages(source->size, count, work->major) == 1)
            return 0;
        BuildPreviousPage(work->scratch, anchor, writer->page.sequence_base - step, work->major,
                          writer->page.update_tag, LOG_BACKUP_ANCHOR, NULL);
        if (memcmp(work->logged, work->scratch, NTFS_WRITE_LOG_PAGE))
            return 0;
        work->preceding_pages = count;
    }
    for (i = 0; i + 1 < count; ++i) {
        const uint8_t *expected = work->records + i * NTFS_WRITE_LOG_PAGE;
        const uint64_t backup = PreviousLogPage(source->size, i + 1);

        if (!ReadResidentLog(source, work, NTFSNativeLogHome(work->major) + i * NTFS_WRITE_LOG_PAGE, NTFS_WRITE_LOG_PAGE))
            return 0;
        if (work->preceding_pages == 1) {
            if (memcmp(work->logged, expected, NTFS_WRITE_LOG_PAGE))
                return 0;
        } else if (!CheckResidentReplica(work->logged, expected, &work->repair_homes[i], 1) ||
                   !BuildLogBackup(work->scratch, backup, writer->page.sequence_base - step, work->major,
                                   writer->page.update_tag, expected) ||
                   !ReadResidentLog(source, work, backup, NTFS_WRITE_LOG_PAGE) ||
                   !CheckResidentReplica(work->logged, work->scratch, &work->repair_backups[i], 1) ||
                   (work->repair_homes[i] && work->repair_backups[i])) {
            return 0;
        }
        work->repair_needed |= work->repair_homes[i] || work->repair_backups[i];
    }
    if (!ReadResidentLog(source, work, home, NTFS_WRITE_LOG_PAGE) || !CheckResidentReplica(work->logged, last, &work->repair_pages, 1))
        return 0;
    memcpy(work->scratch, last, NTFS_WRITE_LOG_PAGE);
    if (work->major == 1)
        NTFSPut64(work->scratch + 8, home);
    for (i = 0; i < 2; ++i)
        if (!ReadResidentLog(source, work, NTFSNativeLogTail(work->major, i), NTFS_WRITE_LOG_PAGE) ||
            !CheckResidentReplica(work->logged, work->scratch, &work->repair_pages, 2u << i))
            return 0;
    /* There must be at least one intact physical copy of the page. */
    return work->repair_pages != 7;
}

static int RepairResidentPages(const struct NTFSLogImage *image, struct ResidentRecovery *work,
                               const struct LogWriter *writer, unsigned count)
{
    const uint64_t size = NTFSLogImageSource(image)->size;
    const uint64_t sequence = writer->page.sequence_base - (UINT64_C(1) << LogOffsetBits(size));
    const uint8_t *last = work->records + (count - 1) * NTFS_WRITE_LOG_PAGE;
    const uint64_t home = NTFSNativeLogHome(work->major) + (count - 1) * NTFS_WRITE_LOG_PAGE;
    unsigned i;

    for (i = 0; i + 1 < count; ++i) {
        const uint8_t *expected = work->records + i * NTFS_WRITE_LOG_PAGE;
        if (work->repair_homes[i] &&
            !NTFSLogImageWriteLogSectors(image, NTFSNativeLogHome(work->major) + i * NTFS_WRITE_LOG_PAGE,
                                        expected, NTFS_WRITE_LOG_PAGE))
            return 0;
        if (work->repair_backups[i]) {
            uint64_t at = PreviousLogPage(size, i + 1);

            if (!BuildLogBackup(work->scratch, at, sequence, work->major, writer->page.update_tag, expected) ||
                !NTFSLogImageWriteLogSectors(image, at, work->scratch, NTFS_WRITE_LOG_PAGE))
                return 0;
        }
    }
    if ((work->repair_pages & 1) && !NTFSLogImageWriteLogSectors(image, home, last, NTFS_WRITE_LOG_PAGE))
        return 0;
    memcpy(work->logged, last, NTFS_WRITE_LOG_PAGE);
    if (work->major == 1)
        NTFSPut64(work->logged + 8, home);
    for (i = 0; i < 2; ++i)
        if ((work->repair_pages & (2u << i)) &&
            !NTFSLogImageWriteLogSectors(image, NTFSNativeLogTail(work->major, i), work->logged, NTFS_WRITE_LOG_PAGE))
            return 0;
    return NTFSLogImageFlush(image);
}

static int VerifyResidentImages(const struct NTFSLogImage *image, struct ResidentRecovery *work,
                                const struct NTFSResidentWrite *changes, unsigned count, int raw_files)
{
    unsigned i;

    for (i = 0; i < count; ++i) {
        uint8_t *home = work->home[i], *original = work->original[i];
        if (!EncodeFilePreimage(changes[i].before_record, home, original))
            return 0;
        work->sectors[i] = ResidentHome(&changes[i]);
        if (!raw_files && BuildShortFileHeader(&changes[i], work->short_headers + i * NTFS_LOG_SECTOR_BYTES))
            work->shortened |= 1u << i;
        if ((changes[i].vcn * changes[i].sectors_per_cluster + changes[i].sector_in_cluster) *
             NTFS_LOG_SECTOR_BYTES == LOG_ROOT_FILE_RECORD * NTFS_NATIVE_FILE_BYTES)
            work->root_preimage = original;
    }
    return DisjointHomes(image, work->sectors, changes, count);
}

/* Old FILE headers omit the record number. Derive the logical MFT
 * slot from the log operation and verify its physical mapping on rebuild. */
static int NativeUpdateFileNumber(const struct NTFSLogImage *image, const uint8_t *body, uint64_t *id)
{
    unsigned cluster = NTFSLogImageGeometry(image)->cluster_bytes;
    unsigned offset = NTFSGet16(body + 20) * NTFS_LOG_SECTOR_BYTES;
    uint64_t vcn = NTFSGet64(body + 24), at;

    if (NTFSGet16(body) == NTFS_LOG_UPDATE_NONRESIDENT)
        offset += NTFSGet16(body + 16);
    if (offset >= cluster || vcn > (UINT64_C(1) << 32) * NTFS_NATIVE_FILE_BYTES / cluster)
        return 0;
    at = vcn * cluster + offset;
    *id = at / NTFS_NATIVE_FILE_BYTES;
    return at % NTFS_NATIVE_FILE_BYTES == 0 && *id <= UINT32_MAX;
}

static int ReadIndexPreimage(const uint8_t *page, uint64_t checkpoint, unsigned max_prefix,
                            struct NTFSLogUpdate *update, int *has_next)
{
    const unsigned at = LOG_DATA + LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES;
    const struct NTFSLogRecord record = {
        .bytes = NTFSGet32(page + at + 24),
        .type = NTFSGet32(page + at + 32),
        .flags = NTFSGet16(page + at + 40),
        .data = page + at + LOG_HEADER
    };
    unsigned next;

    if (record.bytes > NTFS_WRITE_LOG_PAGE - at - LOG_HEADER ||
        !NTFSLogUpdate(&record, update) || update->redo != NTFS_LOG_UPDATE_NONRESIDENT ||
        update->undo != NTFS_LOG_UPDATE_NONRESIDENT || update->undo_bytes < 58 ||
        update->undo_bytes > max_prefix || NTFSGet64(update->undo_data + 8) >= checkpoint)
        return 0;
    next = at + LOG_HEADER + ALIGNED(record.bytes);
    *has_next = next <= NTFS_WRITE_LOG_PAGE - LOG_HEADER - LOG_OPERATION_BYTES &&
        NTFSGet16(page + next + LOG_HEADER) == 0 &&
        NTFSGet32(page + next + 24) == NTFS_WRITE_LOG_PAGE - next - LOG_HEADER;
    return 1;
}

/* Walk any bitmap operations after the FILE update. AdvanceLogPage
 * fills a nonfinal page with a no-op. The final page ends with
 * ForgetTransaction and the closing checkpoint. */
static int PageLinksToNext(const uint8_t *page, unsigned at)
{
    while (at <= NTFS_WRITE_LOG_PAGE - LOG_HEADER) {
        unsigned bytes = NTFSGet32(page + at + 24);
        unsigned available = NTFS_WRITE_LOG_PAGE - at - LOG_HEADER;

        if (!NTFSGet64(page + at) || bytes > available)
            break;
        if (bytes == available && bytes >= LOG_OPERATION_BYTES &&
            NTFSGet32(page + at + 32) == 1 &&
            NTFSGet16(page + at + LOG_HEADER) == NTFS_LOG_NOOP)
            return 1;
        at += LOG_HEADER + ALIGNED(bytes);
    }
    return 0;
}

static int ReadIndexNameUndo(const uint8_t *page, uint64_t checkpoint, struct NTFSNativeIndexNameUndo *compact,
                              int *next)
{
    unsigned at = LOG_DATA + LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES + LOG_INDEX_NAME_BYTES;
    while (at <= NTFS_WRITE_LOG_PAGE - LOG_HEADER - LOG_OPERATION_BYTES) {
        struct NTFSLogUpdate update;
        const struct NTFSLogRecord record = {
            .bytes = NTFSGet32(page + at + 24), .type = NTFSGet32(page + at + 32),
            .flags = NTFSGet16(page + at + 40), .data = page + at + LOG_HEADER
        };
        const uint8_t *body = record.data;
        uint64_t vcn;
        unsigned clusters, redo, tail;

        if (NTFSGet16(body) != NTFS_LOG_UPDATE_INDEX_NAME)
            break;
        vcn = NTFSGet64(body + 24);
        clusters = NTFSGet16(body + 14);
        redo = LOG_OPERATION_HEADER_BYTES + clusters * 8;
        tail = redo + 2 * NTFS_NATIVE_NAME_DUP_BYTES;
        if (!clusters || clusters > NTFS_NATIVE_INDEX_BYTES / NTFS_LOG_SECTOR_BYTES ||
            compact->count == NTFS_NATIVE_NAME_EDITS || record.bytes > NTFS_WRITE_LOG_PAGE - at - LOG_HEADER ||
            !NTFSLogUpdate(&record, &update) || update.undo != NTFS_LOG_UPDATE_INDEX_NAME ||
            update.undo_bytes != NTFS_NATIVE_NAME_DUP_BYTES || update.redo_bytes != NTFS_NATIVE_NAME_DUP_BYTES ||
            update.redo_present != update.redo_bytes || NTFSGet16(body + 4) != redo ||
            NTFSGet16(body + 8) != redo + NTFS_NATIVE_NAME_DUP_BYTES || NTFSGet16(body + 16) ||
            (compact->count && compact->vcn != vcn))
            return 0;
        if (record.bytes != tail + (compact->count ? 0 : 16))
            return 0;
        if (!compact->count) {
            if (memcmp(body + tail, LOG_INDEX_NAME_UNDO, 8))
                return 0;
            compact->lsn = NTFSGet64(body + tail + 8);
            if (compact->lsn >= checkpoint)
                return 0;
        }
        compact->vcn = vcn;
        compact->names[compact->count].offset = NTFSGet16(body + 18);
        compact->names[compact->count].undo = update.undo_data;
        compact->names[compact->count++].redo = update.redo_data;
        at += LOG_HEADER + ALIGNED(record.bytes);
    }
    *next = PageLinksToNext(page, at);
    return compact->count != 0;
}

/* The first bitmap page opens the volume or MFT bitmap. Later pages
 * can start with an update to a stream that is already open. Recovery
 * checks each page byte for byte after rebuilding the transaction. */
static int ReadBitmapPages(const struct NTFSLogSource *source, struct ResidentRecovery *work)
{
    const uint8_t *body = work->logged + LOG_DATA + LOG_HEADER;
    unsigned page;

    for (page = 1; page <= NTFS_NATIVE_BITMAP_PAGES + 1; ++page) {
        unsigned operation, bytes, type;
        uint64_t record;

        if (!ReadResidentRecordPage(source, work, page))
            return 0;
        operation = NTFSGet16(body);
        bytes = NTFSGet32(work->logged + LOG_DATA + 24);
        type = NTFSGet32(body + 48);
        record = NTFSGet64(body + 56) & UINT64_C(0xffffffffffff);
        if (operation == NTFS_LOG_OPEN_ATTRIBUTE && bytes == LOG_OPEN_ATTRIBUTE_BYTES &&
            !NTFSGet16(body + 10) && ((type == 0x80 && record == 6) || (type == 0xb0 && record == 0)))
            continue;
        if (page > 1 && (operation == NTFS_LOG_SET_BITS || operation == NTFS_LOG_CLEAR_BITS) &&
            bytes == LOG_OPERATION_BYTES + 16)
            continue;
        work->bitmap_pages = page - 1;
        return 1;
    }
    return 0;
}

static int ReadLogHomePage(const struct NTFSLogSource *source, struct ResidentRecovery *work, unsigned index)
{
    return ReadResidentRecordPage(source, work, index + work->bitmap_pages);
}

static unsigned RestoreResizeLog(const struct NTFSLogImage *image, struct ResidentRecovery *work,
                                 struct LogWriter *writer, struct NTFSNativeFileEdit *edit, uint64_t id,
                                 uint64_t checkpoint)
{
    static const uint8_t blank[NTFS_NATIVE_FILE_BYTES];
    const struct NTFSLogSource *source = NTFSLogImageSource(image);
    struct NTFSNativeResizeIndexes *indexes = calloc(1, sizeof(*indexes));
    struct NTFSLogUpdate update;
    struct NTFSResidentWrite change;
    uint64_t time, size;
    uint32_t protection;
    unsigned page, files = 1;
    int deleting = !(NTFSGet16(work->scratch + 22) & LOG_FILE_IN_USE);

    if (!indexes)
        return 0;
    work->resize_indexes = indexes;

    for (page = 1; page < NTFS_NATIVE_RESIZE_PAGES; ++page) {
        unsigned operation;
        int next;

        if (source->size < NTFSNativeLogHome(work->major) + (page + 2 + work->bitmap_pages) * NTFS_WRITE_LOG_PAGE ||
            !ReadLogHomePage(source, work, page))
            goto done;
        operation = NTFSGet16(work->logged + LOG_DATA + LOG_HEADER);
        if (operation == NTFS_LOG_OPEN_ATTRIBUTE) {
            uint64_t owner = NTFSGet64(work->logged + LOG_DATA + LOG_HEADER + 56);
            struct NTFSNativeIndexNameUndo compact = {0};
            const unsigned max_prefix = deleting && work->bitmap_pages ?
                NTFS_NATIVE_FINAL_INDEX_PREFIX : NTFS_NATIVE_INDEX_PREFIX;
            int whole = ReadIndexPreimage(work->logged, checkpoint, max_prefix, &update, &next);

            if ((files > 1 && !writer->raw_files) ||
                (!whole && (!writer->raw_files || !ReadIndexNameUndo(work->logged, checkpoint, &compact, &next))) ||
                (next && whole && update.undo_bytes > NTFS_NATIVE_EARLY_INDEX_PREFIX) ||
                !NTFSLogImageRestoreResizeLeaf(image, edit, indexes, owner, whole ? update.undo_data : NULL,
                                               whole ? update.undo_bytes : 0, whole ? NULL : &compact))
                goto done;
            writer->legacy_named_open = (NTFSGet16(work->logged + LOG_DATA + 40) & 4) != 0;
        } else {
            uint8_t *record = edit->after[0];
            uint64_t parent, base = id | (uint64_t)NTFSGet16(edit->before[0] + 16) << 48;
            int inactive;
            unsigned end;

            if (indexes->leaves[0] ||
                operation != (writer->raw_files ? NTFS_LOG_UPDATE_NONRESIDENT : NTFS_LOG_INITIALIZE_FILE) ||
                !(end = ResidentLogUpdate(work->logged, LOG_DATA, &update, operation)) ||
                NTFSGet64(update.undo_data + 8) >= checkpoint ||
                !NativeUpdateFileNumber(image, work->logged + LOG_DATA + LOG_HEADER, &parent))
                goto done;
            if (writer->raw_files && LegacyFileTag(&update))
                writer->legacy_tags = 1;
            memcpy(record, update.undo_data, NTFS_NATIVE_FILE_BYTES);
            if (writer->raw_files && memcmp(record, blank, sizeof(blank)) &&
                !NTFSDecodeLoggedFile(record, NTFS_NATIVE_FILE_BYTES, &writer->decoded_files))
                goto done;
            inactive = !(NTFSGet16(record + 22) & LOG_FILE_IN_USE);
            if (NTFSGet64(record + 32) || inactive) {
                int name_extent = !inactive && NTFSLogImageIsNameExtent(record);
                struct NTFSNativeResizeExtent *extension;
                unsigned i;

                if (!writer->raw_files || NTFSGet64(record + 32) != (inactive ? 0 : base) ||
                    (name_extent && indexes->name_extent) ||
                    (indexes->name_extent &&
                     (indexes->name_extent->reference & UINT64_C(0xffffffffffff)) == parent) ||
                    (!name_extent && indexes->data_extent_count == NTFS_NATIVE_NAME_EDITS))
                    goto done;
                for (i = 0; i < indexes->data_extent_count; ++i)
                    if ((indexes->data_extents[i]->reference & UINT64_C(0xffffffffffff)) == parent)
                        goto done;
                extension = malloc(sizeof(*extension));
                if (!extension)
                    goto done;
                if (name_extent)
                    indexes->name_extent = extension;
                else
                    indexes->data_extents[indexes->data_extent_count++] = extension;
                memcpy(extension->before, record, NTFS_NATIVE_FILE_BYTES);
                memcpy(extension->after, update.redo_data, NTFS_NATIVE_FILE_BYTES);
                if (!NTFSDecodeLoggedFile(extension->after, NTFS_NATIVE_FILE_BYTES, &writer->decoded_files) ||
                    (NTFSGet16(extension->after + 22) & LOG_FILE_IN_USE ?
                     NTFSGet64(extension->after + 32) != base :
                     inactive || (!deleting && name_extent) || NTFSGet64(extension->after + 32)))
                    goto done;
                extension->reference = parent |
                    (uint64_t)NTFSGet16((inactive ? extension->after : record) + 16) << 48;
            } else if (!NTFSLogImageRestoreResizeRoot(image, edit, indexes, parent, record)) {
                goto done;
            }
            ++files;
            next = PageLinksToNext(work->logged, end);
        }
        if (!next)
            break;
    }
    if (page == NTFS_NATIVE_RESIZE_PAGES)
        goto done;
    if (deleting) {
        if (NTFSLogImagePlanListedDelete(image, edit, id, UINT32_MAX, indexes, &work->bitmaps, 1, NULL) != files)
            goto done;
    } else if (!indexes->data_extent_count && !indexes->name_extent && NTFSLogImageDateEdit(edit->before[0], work->scratch, &time)) {
        int changed;

        if (!NTFSLogImagePlanDate(image, edit, id, time, indexes, &changed) || !changed)
            goto done;
    } else if (NTFSLogImageProtectionEdit(image, edit->before[0], work->scratch, id, &protection)) {
        int changed;

        if (NTFSLogImagePlanProtection(image, edit, id, protection, indexes, &changed) !=
            NTFS_NATIVE_RESIZE_COMPLETE || !changed)
            goto done;
    } else if (!indexes->data_extent_count && !indexes->name_extent &&
               NTFSLogImageCompressedEdit(edit->before[0], work->scratch)) {
        struct NTFSNativeAllocation plan = {0};

        if (NTFSLogImagePlanCompressedWrite(image, edit, id, NULL, work->scratch, &plan, &work->bitmaps, indexes, NULL) !=
            NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
    } else if (NTFSLogImageSparseGrowth(edit->before[0], work->scratch, &size)) {
        int changed;

        if (!NTFSLogImagePlanSparseGrowth(image, edit, id, size, indexes, &changed) || !changed)
            goto done;
    } else if (NTFSLogImageSparseFillEdit(edit->before[0], work->scratch)) {
        struct NTFSNativeAllocation plan = {0};

        if (NTFSLogImagePlanSparseFill(image, edit, id, 0, 0, work->scratch, &plan, NULL, &work->bitmaps,
                                       indexes) != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
    } else if (!indexes->data_extent_count && !indexes->name_extent &&
               NTFSLogImageSparseShrinkEdit(edit->before[0], work->scratch)) {
        struct NTFSNativeAllocation freed = {0};
        enum NTFSNativeResize planned;

        freed.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*freed.extended_runs));
        planned = freed.extended_runs ?
            NTFSLogImagePlanSparseShrink(image, edit, id, 0, work->scratch, &freed, &work->bitmaps, indexes) :
            NTFS_NATIVE_RESIZE_UNSUPPORTED;
        free(freed.extended_runs);
        if (planned != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
    } else if (indexes->data_extent_count || NTFSLogImageAllocationEdit(image, edit->before[0], work->scratch)) {
        struct NTFSNativeAllocation plan;

        if (NTFSLogImagePlanAllocation(image, edit, id, 0, 0, work->scratch, &plan, &work->bitmaps, indexes) !=
            NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
    } else {
        if (!NTFSLogImageDescribeResident(image, &change, work->scratch, id) ||
            !NTFSLogImagePlanResize(image, edit, change.bytes, indexes))
            goto done;
        if (change.bytes > indexes->changes[0].bytes)
            memcpy(edit->after[0] + indexes->changes[0].value_offset, work->scratch + change.value_offset, change.bytes);
    }
    memcpy(writer->indexes, indexes->leaves, indexes->leaf_count * sizeof(*writer->indexes));
    writer->index_count = indexes->leaf_count;
    return files;
done:
    return 0;
}

/* Prove the exact log layout produced by the live writer. Ordinary replay
 * supports more operations, including undo, and retains its read-only view. */
static unsigned VerifyResidentLog(const struct NTFSLogImage *image, struct ResidentRecovery *work,
                                   struct LogWriter *writer, uint64_t *checkpoint)
{
    const struct NTFSLogSource *source = NTFSLogImageSource(image);
    const unsigned at = LOG_DATA + LOG_HEADER + LOG_CHECKPOINT_BYTES +
                                   LOG_HEADER + LOG_OPEN_ATTRIBUTE_BYTES;
    uint64_t step = UINT64_C(1) << LogOffsetBits(source->size), sequence;
    struct NTFSLogUpdate update;
    struct NTFSResidentWrite change;
    struct NTFSNativeFileEdit *edit = NULL;
    struct NTFSNativeIndexReplacement *promotion = NULL, *target_rewrite = NULL, *own = NULL;
    const uint8_t *saved_parent = NULL, *saved_target = NULL;
    struct NTFSNativeIndexPreimage retained = {0};
    const struct NTFSResidentWrite *changes = &change;
    unsigned next, operation, count = 1, unlogged = 0, ok = 0;
    uint64_t id;
    int creating, raw_file;
    static const uint8_t blank[NTFS_NATIVE_FILE_BYTES];
    const uint8_t *before, *after;

    work->bitmap_pages = 0;
    if (!ReadResidentRecordPage(source, work, 0))
        goto done;
    operation = NTFSGet16(work->logged + at + LOG_HEADER);
    raw_file = operation == NTFS_LOG_UPDATE_NONRESIDENT;
    if ((!raw_file && operation != NTFS_LOG_INITIALIZE_FILE) ||
        !(next = ResidentLogUpdate(work->logged, at, &update, operation)) ||
        next > NTFS_WRITE_LOG_PAGE - LOG_HEADER - LOG_OPERATION_HEADER_BYTES ||
        !NativeUpdateFileNumber(image, work->logged + at + LOG_HEADER, &id))
        goto done;
    /* The decoded header still carries its tag, including tag 1 from
     * older writers. Use it to reconstruct every copy byte for byte. */
    writer->page.update_tag = NTFSGet16(work->logged + NTFSGet16(work->logged + 4));
    /* Older writers left the first page's no-op target and flags zero.
     * Reconstruct the dialect that actually reached disk. */
    writer->legacy_padding = NTFSGet32(work->logged + next + 32) == 1 &&
        NTFSGet16(work->logged + next + LOG_HEADER) == NTFS_LOG_NOOP &&
        !NTFSGet16(work->logged + next + 40);
    *checkpoint = NTFSGet64(work->logged + LOG_DATA);
    sequence = *checkpoint & ~(step - 1);
    if (!writer->page.update_tag || writer->page.update_tag == UINT16_MAX ||
        sequence < 2 * step || NTFSGet64(update.undo_data + 8) >= *checkpoint)
        goto done;
    writer->legacy_tags = raw_file && id && LegacyFileTag(&update);

    before = update.undo_data;
    after = update.redo_data;
    creating = raw_file && !(NTFSGet16(before + 22) & LOG_FILE_IN_USE);
    writer->raw_files = raw_file && !creating;
    if (raw_file || NTFSGet16(work->logged + next + LOG_HEADER) != NTFS_LOG_FORGET) {
        edit = malloc(sizeof(*edit));
        if (!edit)
            goto done;
        edit->saved_file = NULL;
        memcpy(edit->before[0], before, NTFS_NATIVE_FILE_BYTES);
        memcpy(work->scratch, after, NTFS_NATIVE_FILE_BYTES);
        if (raw_file &&
            (!NTFSDecodeLoggedFile(work->scratch, NTFS_NATIVE_FILE_BYTES, &writer->decoded_files) ||
             (memcmp(edit->before[0], blank, sizeof(blank)) &&
              !NTFSDecodeLoggedFile(edit->before[0], NTFS_NATIVE_FILE_BYTES, &writer->decoded_files))))
            goto done;
        before = edit->before[0];
        after = work->scratch;
        if (creating)
            edit->saved_file = after;
    }
    if (!id) {
        struct NTFSNativeMFTGrowth allocation = {0};

        if (!raw_file || creating || !edit ||
            NTFSLogImagePlanMFTGrowth(image, edit, &allocation, &work->bitmaps, after) != NTFS_NATIVE_CREATE_COMPLETE ||
            !NTFSLogImageInitMFTGrowth(image, &allocation, 1))
            goto done;
        /* Older writers logged the mirror on a second page. Either way
         * its home is rebuilt from record zero's. */
        writer->legacy_mirror = PageLinksToNext(work->logged, next);
        if (writer->legacy_mirror && !ReadResidentRecordPage(source, work, 1))
            goto done;
        unlogged = !writer->legacy_mirror;
        changes = edit->changes;
        count = 2;
    } else if (NTFSGet16(work->logged + next + LOG_HEADER) == NTFS_LOG_FORGET) {
        if (creating)
            goto done;
        if (raw_file && NTFSLogImageRecoverDOSMetadata(image, id, &change, before, after, edit->after[0]))
            goto verify;
        if (!NTFSLogImageDescribeResident(image, &change, before, id))
            goto done;
        change.after = after + change.value_offset;
    } else {
        struct NTFSNativeName target;
        struct NTFSNativeNewFile created, link;
        unsigned i, ordinal, planned, instance = UINT32_MAX, expected = NTFS_RESIZE_RECORDS;
        struct NTFSNativeIndexEdit *from = NULL, *to = NULL;
        unsigned link_leaf_bytes = 0;
        int deleting, linking, rename, retained_delete = 0;

        if ((PageLinksToNext(work->logged, next) && !ReadBitmapPages(source, work)) ||
            (creating && !NTFSLogImageCreateTarget(after, &created)))
            goto done;
        deleting = !creating && (!(NTFSGet16(work->scratch + 22) & LOG_FILE_IN_USE) ||
            NTFSLogImageUnlinkInstance(edit->before[0], work->scratch, &instance));
        if (deleting && !(NTFSGet16(work->scratch + 22) & LOG_FILE_IN_USE) &&
            NTFSLogImageHasAttributeList(edit->before[0])) {
            count = RestoreResizeLog(image, work, writer, edit, id, *checkpoint);
            if (!count)
                goto done;
            changes = work->resize_indexes->changes;
            goto verify;
        }
        if (deleting && !(expected = NTFSLogImageDeleteRecordCount(edit->before[0])))
            goto done;
        linking = !creating && !deleting && NTFSLogImageLinkTarget(edit->before[0], work->scratch, &link);
        rename = !creating && !deleting && !linking && NTFSLogImageRenameTarget(edit, work->scratch, &target, &expected);
        if (rename)
            edit->saved_file = after;
        if (!creating && !deleting && !linking && !rename) {
            count = RestoreResizeLog(image, work, writer, edit, id, *checkpoint);
            if (!count)
                goto done;
            changes = work->resize_indexes->changes;
            goto verify;
        }
        if (source->size < NTFSNativeLogHome(work->major) + (expected + 1 + work->bitmap_pages) * NTFS_WRITE_LOG_PAGE)
            goto done;
        for (i = 1; i < expected; ++i) {
            int has_next;

            if (!ReadLogHomePage(source, work, i))
                goto done;
            if (NTFSGet16(work->logged + LOG_DATA + LOG_HEADER) != NTFS_LOG_OPEN_ATTRIBUTE) {
                unsigned parent_op = NTFSGet16(work->logged + LOG_DATA + LOG_HEADER);
                int raw_parent = parent_op == NTFS_LOG_UPDATE_NONRESIDENT;
                unsigned parent_end;

                /* Only creates can start with a raw image and have a
                 * legacy initializer for the parent. */
                if (creating && i == 1)
                    writer->raw_files = raw_parent;
                if (raw_parent != writer->raw_files ||
                    (!raw_parent && parent_op != NTFS_LOG_INITIALIZE_FILE) ||
                    !(parent_end = ResidentLogUpdate(work->logged, LOG_DATA, &update, parent_op)) ||
                    NTFSGet64(update.undo_data + 8) >= *checkpoint)
                    goto done;
                if (raw_parent && LegacyFileTag(&update))
                    writer->legacy_tags = 1;
                memcpy(edit->before[i], update.undo_data, NTFS_NATIVE_FILE_BYTES);
                if (raw_parent &&
                    !NTFSDecodeLoggedFile(edit->before[i], NTFS_NATIVE_FILE_BYTES, &writer->decoded_files))
                    goto done;
                if (i == 1 && raw_parent && ((creating || deleting) ? expected == 2 : rename || linking)) {
                    /* Reuse the restart buffer until transaction verification
                     * finishes. A redo may name staged index blocks. */
                    memcpy(work->clean, update.redo_data, NTFS_NATIVE_FILE_BYTES);
                    if (!NTFSDecodeLoggedFile(work->clean, NTFS_NATIVE_FILE_BYTES, &writer->decoded_files))
                        goto done;
                    saved_parent = work->clean;
                    if (deleting && PageLinksToNext(work->logged, parent_end)) {
                        expected = 3;
                        retained_delete = 1;
                        if (PrecedingLogPages(source->size, expected, work->major) != expected)
                            goto done;
                    }
                }
                if (rename && i == 2 && raw_parent) {
                    uint8_t *target_after = work->clean + NTFS_NATIVE_FILE_BYTES;

                    memcpy(target_after, update.redo_data, NTFS_NATIVE_FILE_BYTES);
                    if (!NTFSDecodeLoggedFile(target_after, NTFS_NATIVE_FILE_BYTES, &writer->decoded_files))
                        goto done;
                    if (NTFSLogImageRenameTargetRepacked(image, edit->before[i], target_after, target.parent))
                        saved_target = target_after;
                }
                continue;
            }
            if (!ReadIndexPreimage(work->logged, *checkpoint, NTFS_NATIVE_INDEX_PREFIX, &update, &has_next) ||
                (has_next ? ((!rename && !deleting) || i != 1) : i + 1 != expected))
                goto done;
            /* Reconstruct the named opens using the flags on disk. */
            writer->legacy_named_open = (NTFSGet16(work->logged + LOG_DATA + 40) & 4) != 0;
            if (retained_delete) {
                if (i != 2 || has_next)
                    goto done;
                retained.data = update.undo_data;
                retained.bytes = update.undo_bytes;
            } else if (deleting && has_next) {
                if (update.undo_bytes > LOG_EARLY_INDEX_PREFIX ||
                    PrecedingLogPages(source->size, 3, work->major) != 3 ||
                    !NTFSLogImageLoadDeleteParent(image, edit, instance))
                    goto done;
                memcpy(work->clean, update.undo_data, update.undo_bytes);
                retained.data = work->clean;
                retained.bytes = update.undo_bytes;
                if (!ReadLogHomePage(source, work, 2) ||
                    NTFSGet16(work->logged + LOG_DATA + LOG_HEADER) != NTFS_LOG_OPEN_ATTRIBUTE ||
                    !ReadIndexPreimage(work->logged, *checkpoint, NTFS_NATIVE_INDEX_PREFIX, &update, &has_next) || has_next)
                    goto done;
                retained.second = update.undo_data;
                retained.second_bytes = update.undo_bytes;
                retained_delete = 1;
            } else if (creating) {
                uint64_t parent = created.name.parent;

                if (!NTFSLogImageLoadCreateParent(image, edit, &parent) || parent != created.name.parent)
                    goto done;
                work->index = malloc(sizeof(*work->index));
                if (!work->index ||
                    NTFSLogImagePlanIndexCreate(image, edit, id, &created, &work->bitmaps, &ordinal,
                                                work->index, update.undo_data, update.undo_bytes) !=
                    NTFS_NATIVE_CREATE_COMPLETE)
                    goto done;
            } else if (linking) {
                work->index = malloc(sizeof(*work->index));
                if (!work->index ||
                    !NTFSLogImageLoadLinkLeaf(image, edit, &link.name, work->index, update.undo_data, update.undo_bytes))
                    goto done;
                link_leaf_bytes = update.undo_bytes;
            } else if (rename) {
                uint64_t owner = NTFSGet64(work->logged + LOG_DATA + LOG_HEADER + 56);

                int destination = !has_next && expected == 3 && owner == target.parent;

                if (!NTFSLogImageRecoverRenameLeaf(image, edit, &target, &work->index,
                                                    owner, update.undo_data, update.undo_bytes, has_next, destination))
                    goto done;
                if (has_next) {
                    if (update.undo_bytes > LOG_EARLY_INDEX_PREFIX ||
                        PrecedingLogPages(source->size, 3, work->major) != 3 ||
                        !ReadLogHomePage(source, work, 2) ||
                        NTFSGet16(work->logged + LOG_DATA + LOG_HEADER) != NTFS_LOG_OPEN_ATTRIBUTE ||
                        !ReadIndexPreimage(work->logged, *checkpoint, NTFS_NATIVE_INDEX_PREFIX, &update, &has_next) || has_next ||
                        !NTFSLogImageRecoverRenameLeaf(image, edit, &target, &work->second_index,
                            NTFSGet64(work->logged + LOG_DATA + LOG_HEADER + 56),
                            update.undo_data, update.undo_bytes, 1, 1) ||
                        work->index->physical == work->second_index->physical)
                        goto done;
                    from = work->index;
                    to = work->second_index;
                } else {
                    from = destination ? NULL : work->index;
                    to = owner == target.parent ? work->index : NULL;
                }
            } else if (i != 1 ||
                       !NTFSLogImageLoadParentLeaf(image, edit, instance, &work->index, update.undo_data, update.undo_bytes)) {
                goto done;
            }
            writer->indexes[0] = work->index;
            writer->indexes[1] = work->second_index;
            expected = i;
            break;
        }
        if (creating) {
            /* An index leaf plan already holds the record's bitmap and
             * any staged descriptor's clusters. Keep them. */
            if (!work->index) {
                enum NTFSNativeCreate result;

                work->bitmaps.count = 1;
                result = NTFSLogImagePlanCreate(image, edit, id, &created, &work->bitmaps, &ordinal,
                                                saved_parent ? &promotion : NULL, saved_parent);

                /* A parent with allocation cannot enter resident
                 * promotion. Its redo can describe a two-leaf split. */
                if (result == NTFS_NATIVE_CREATE_UNSUPPORTED && saved_parent && !promotion)
                    result = NTFSLogImagePlanSplitCreate(image, edit, id, &created, &work->bitmaps,
                                                         &ordinal, &promotion, saved_parent);
                if (result != NTFS_NATIVE_CREATE_COMPLETE)
                    goto done;
            }
        } else if (deleting) {
            if (NTFSLogImagePlanDelete(image, edit, id, instance, &work->bitmaps, 1, work->index,
                                       saved_parent || retained_delete ? &promotion : NULL, saved_parent,
                                       retained_delete ? &retained : NULL) != NTFS_NATIVE_DELETE_COMPLETE)
                goto done;
            if (retained_delete) {
                if (!promotion || !promotion->in_place || !!promotion->second_in_place != !!retained.second)
                    goto done;
                work->index = promotion->in_place;
                work->second_index = promotion->second_in_place;
                promotion->in_place = promotion->second_in_place = NULL;
                writer->indexes[0] = work->index;
                writer->indexes[1] = work->second_index;
            }
        } else if (linking) {
            if (NTFSLogImagePlanLink(image, edit, id, &link, &ordinal, work->index, &work->bitmaps,
                                     saved_parent ? &promotion : NULL, saved_parent) != NTFS_NATIVE_CREATE_COMPLETE ||
                (work->index && work->index->bytes != link_leaf_bytes))
                goto done;
        } else if (rename) {
            if (NTFSLogImagePlanRename(image, edit, id, &target, &planned, &ordinal, from, to,
                                        &work->bitmaps, saved_parent ? &promotion : NULL,
                                        saved_parent, saved_target ? &target_rewrite : NULL,
                                        saved_target, &own) != NTFS_NATIVE_RENAME_COMPLETE || planned != expected)
                goto done;
        }
        changes = edit->changes;
        count = expected;
    }

verify:
    if (!work->resize_indexes)
        writer->index_count = (writer->indexes[0] != NULL) + (writer->indexes[1] != NULL);
    writer->bitmap_pages = work->bitmap_pages;
    writer->capacity = count - unlogged + writer->index_count + writer->bitmap_pages;
    if (count + writer->index_count > NTFS_NATIVE_RESIZE_PAGES ||
        (writer->bitmap_pages ? writer->bitmap_pages != BitmapLogPages(&work->bitmaps, writer->indexes[0]) :
                               work->bitmaps.count > NTFS_NATIVE_INLINE_BITMAPS) ||
        ((writer->capacity > NTFS_NATIVE_RECORDS || writer->index_count > 1 || work->bitmap_pages) &&
         PrecedingLogPages(source->size, writer->capacity, work->major) != writer->capacity) ||
        !AllocateRecoveryOutput(work, writer, count))
        goto done;
    /* The offline staging command publishes the same pending restart,
     * but omits the closing checkpoint. It belongs to generic replay. */
    if (BuildResidentWrites(writer, work->pending, source->size,
                            sequence - 2 * step, changes, count,
                            &work->bitmaps) &&
        writer->count == writer->capacity && NTFSGet64(work->logged + 8) == writer->clean_lsn &&
        VerifyResidentImages(image, work, changes, count, writer->raw_files))
        ok = count;
done:
    if (promotion) {
        free(promotion->second_in_place);
        free(promotion->in_place);
    }
    free(promotion);
    FreeRenameIndex(target_rewrite);
    FreeRenameIndex(own);
    free(edit);
    return ok;
}

/* Initialization flushes each restart before writing its peer, so a cut
 * leaves different copies. A transaction needs both copies to be durable. */
static enum NTFSResidentRecovery RepairEmptyRestarts(const struct NTFSLogImage *image,
                                                      const struct NTFSLogSource *source,
                                                      struct ResidentRecovery *work)
{
    unsigned copy, at, repair = 0;

    if (!BuildEmptyRestart(work->scratch, work->clean, source->size))
        return NTFS_RESIDENT_RECOVERY_NONE;
    for (copy = 0; copy < 2; ++copy) {
        const uint8_t *raw = work->restarts[copy];

        if (!memcmp(raw, work->clean, NTFS_WRITE_LOG_PAGE))
            continue;
        repair |= 1u << copy;
        for (at = 0; at < NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES)
            if (!ErasedBytes(raw + at, NTFS_LOG_SECTOR_BYTES) &&
                memcmp(raw + at, work->clean + at, NTFS_LOG_SECTOR_BYTES))
                return NTFS_RESIDENT_RECOVERY_NONE;
    }
    if (!repair || !CheckLogBody(source, NULL, 0, 0, 0) || NTFSLogImageCheckWritableMount(image, NULL) != 1)
        return NTFS_RESIDENT_RECOVERY_NONE;
    for (copy = 2; copy-- > 0;)
        if ((repair & (1u << copy)) && !NTFSLogImagePublishRestart(image, copy, work->clean, NTFS_WRITE_LOG_PAGE))
            return NTFS_RESIDENT_RECOVERY_IO_ERROR;
    return NTFS_RESIDENT_RECOVERY_COMPLETE;
}

static unsigned ReadPreparation(const uint8_t *raw, uint8_t *scratch, uint64_t size,
                                struct NTFSLogRestart *restart)
{
    const uint8_t *receipt = raw + LOG_PREPARE_OFFSET;
    const uint64_t step = UINT64_C(1) << LogOffsetBits(size);
    unsigned pages = NTFSGet32(receipt + 16), area;

    if (memcmp(receipt, LOG_PREPARE_MAGIC, 8) || !pages || pages > NTFS_NATIVE_TX_PAGES ||
        NTFSGet32(receipt + 20) != ~pages || size < NTFSNativeLogHome(NTFSGet16(raw + 28)) + (pages + 1) * NTFS_WRITE_LOG_PAGE)
        return 0;
    memcpy(scratch, raw, NTFS_WRITE_LOG_PAGE);
    if (NTFSDecodeLogRestart(scratch, NTFS_WRITE_LOG_PAGE, size, restart) != 1 ||
        !IsCleanNativeRestart(restart, size) || restart->client != UINT16_MAX ||
        (restart->lsn & (step - 1)) || restart->lsn <= NTFSGet64(receipt + 8))
        return 0;
    area = PreparationArea(scratch);
    return area && (NTFSGet16(scratch + area + 14) & LOG_CLEAN_DISMOUNT) &&
        !NTFSGet32(scratch + area + 32) ? pages : 0;
}

static enum NTFSResidentRecovery RecoverPreparation(const struct NTFSLogImage *image,
                                                      const struct NTFSLogSource *source,
                                                      struct ResidentRecovery *work)
{
    struct NTFSLogRestart active = {0}, old = {0};
    unsigned copy = 0, i, preceding, pages = ReadPreparation(work->restarts[0], work->scratch, source->size, &active);
    const uint8_t *prepared, *peer;
    uint64_t prior, at, end;

    if (!pages) {
        copy = 1;
        pages = ReadPreparation(work->restarts[1], work->scratch, source->size, &active);
        if (!pages)
            return NTFS_RESIDENT_RECOVERY_NONE;
    }
    prepared = work->restarts[copy];
    peer = work->restarts[copy ^ 1u];
    prior = NTFSGet64(prepared + LOG_PREPARE_OFFSET + 8);
    memcpy(work->clean, prepared, NTFS_WRITE_LOG_PAGE);
    memset(work->clean + LOG_PREPARE_OFFSET, 0, LOG_PREPARE_BYTES);

    if (memcmp(prepared, peer, NTFS_WRITE_LOG_PAGE) && memcmp(work->clean, peer, NTFS_WRITE_LOG_PAGE)) {
        /* If the peer is still the prior clean restart, preparation did
         * not touch the body. Restore just the changed sector. */
        memcpy(work->scratch, peer, NTFS_WRITE_LOG_PAGE);
        if (NTFSDecodeLogRestart(work->scratch, NTFS_WRITE_LOG_PAGE, source->size, &old) != 1 ||
            !IsCleanNativeRestart(&old, source->size) ||
            old.lsn != prior)
            return NTFS_RESIDENT_RECOVERY_NONE;
        memcpy(work->scratch, peer, NTFS_LOG_SECTOR_BYTES);
        if (!PrepareLogSector(work->scratch, prior, active.lsn, pages) ||
            memcmp(work->scratch, prepared, NTFS_LOG_SECTOR_BYTES) ||
            memcmp(peer + NTFS_LOG_SECTOR_BYTES, prepared + NTFS_LOG_SECTOR_BYTES,
                   NTFS_WRITE_LOG_PAGE - NTFS_LOG_SECTOR_BYTES) ||
            NTFSLogImageCheckWritableMount(image, NULL) != 1)
            return NTFS_RESIDENT_RECOVERY_NONE;
        return WriteLogSector(image, copy, peer) && NTFSLogImageFlush(image) ?
            NTFS_RESIDENT_RECOVERY_COMPLETE : NTFS_RESIDENT_RECOVERY_IO_ERROR;
    }

    /* Keep the receipt compatible with older readers. Once both copies
     * hold it, the page count identifies every slot staging may replace. */
    preceding = PrecedingLogPages(source->size, pages, active.major);
    if (!CheckLogBody(source, &active, prior, pages, preceding) || NTFSLogImageCheckWritableMount(image, NULL) != 1)
        return NTFS_RESIDENT_RECOVERY_NONE;

    /* No restart published this incomplete transaction. Discard every
     * slot named by the receipt, including the unverified backup slots.
     * Retain a valid clean restart even on a second cut. */
    memset(work->scratch, 0xff, NTFS_WRITE_LOG_PAGE);
    at = NTFSNativeLogHome(active.major);
    end = at + pages * NTFS_WRITE_LOG_PAGE;
    for (i = 0; i < 2; ++i)
        if (!NTFSLogImageWriteLogSectors(image, NTFSNativeLogTail(active.major, i), work->scratch, NTFS_WRITE_LOG_PAGE))
            return NTFS_RESIDENT_RECOVERY_IO_ERROR;
    for (; at < end; at += NTFS_WRITE_LOG_PAGE)
        if (!NTFSLogImageWriteLogSectors(image, at, work->scratch, NTFS_WRITE_LOG_PAGE))
            return NTFS_RESIDENT_RECOVERY_IO_ERROR;
    for (at = PreviousLogPage(source->size, preceding - 1); at < source->size; at += NTFS_WRITE_LOG_PAGE)
        if (!NTFSLogImageWriteLogSectors(image, at, work->scratch, NTFS_WRITE_LOG_PAGE))
            return NTFS_RESIDENT_RECOVERY_IO_ERROR;
    if (!NTFSLogImageFlush(image) || !PublishLogSectors(image, work->clean))
        return NTFS_RESIDENT_RECOVERY_IO_ERROR;
    return NTFS_RESIDENT_RECOVERY_COMPLETE;
}

/* The staged log includes the full transaction and its closing checkpoint.
 * Before the first restart made it to disk, both homes must still be old.
 * Require the other copy to be the old restart or an exact sector mix of it
 * and the first pending restart this writer would have published. */
static int PrepareStagedRestart(struct ResidentRecovery *work, const struct NTFSLogRestart *prior,
                               uint64_t size, uint64_t checkpoint)
{
    const uint8_t *base = work->restarts[0], *peer = work->restarts[1];
    const uint64_t step = UINT64_C(1) << LogOffsetBits(size);
    const uint64_t sequence = checkpoint & ~(step - 1);
    unsigned at;

    if (sequence < 2 * step || prior->lsn >= sequence - step)
        return 0;
    memcpy(work->scratch, work->pending, NTFS_WRITE_LOG_PAGE);
    if (NTFSDecodeRecord(work->scratch, NTFS_WRITE_LOG_PAGE, "RSTR") != NTFS_RECORD_OK)
        return 0;
    NTFSPut16(work->scratch + NTFSGet16(work->scratch + 4), NTFSGet16(base + NTFSGet16(base + 4)));
    if (NTFSEncodeRecord(work->scratch, work->pending, NTFS_WRITE_LOG_PAGE, "RSTR") != NTFS_RECORD_OK)
        return 0;
    for (at = 0; at < NTFS_WRITE_LOG_PAGE; at += NTFS_LOG_SECTOR_BYTES)
        if (memcmp(peer + at, base + at, NTFS_LOG_SECTOR_BYTES) &&
            memcmp(peer + at, work->pending + at, NTFS_LOG_SECTOR_BYTES))
            return 0;
    return 1;
}

static int CheckIndexHomeImages(const struct NTFSLogImage *image, const struct NTFSNativeIndexEdit *index,
                                enum ResidentRestart state, int *changed)
{
    uint8_t sector[NTFS_LOG_SECTOR_BYTES];
    unsigned at;

    for (at = 0; at < index->bytes; at += sizeof(sector)) {
        if (!NTFSLogImageRead(image, index->physical + at, sector, sizeof(sector)))
            return 0;
        if (state >= RESIDENT_RESTART_PENDING && !memcmp(sector, index->home + at, sizeof(sector)))
            continue;
        if (state == RESIDENT_RESTART_CLOSED || memcmp(sector, index->original + at, sizeof(sector)))
            return 0;
        *changed = 1;
    }
    return 1;
}

enum NTFSResidentRecovery NTFSRecoverResidentWrite(const struct NTFSNativeIO *io)
{
    struct NTFSLogImage *image = NULL;
    const struct NTFSLogSource *source;
    const uint8_t *shared_tail;
    struct ResidentRecovery *work = NULL;
    struct BitmapWrite *bitmap_writes = NULL, *claims = NULL;
    struct NTFSLogRestart restart[2] = {{0}};
    enum ResidentRestart state[2];
    struct LogWriter writer = {
        .page = { .next = LOG_DATA },
        .count = 1, .capacity = 1
    };
    uint64_t checkpoint = 0;
    unsigned copy, authority, other, at, i, count, close_bytes, changed = 0, bitmap_count = 0, index_changed = 0;
    enum NTFSResidentRecovery result = NTFS_RESIDENT_RECOVERY_NONE;
    int staged, repairing, change_bitmap = 0;

    if (!io->image.write || !io->image.flush || !(image = NTFSOpenNativeLogImage(io)) ||
        !NTFSLogImageCanRecover(image) || !NTFSLogImageNativePlacement(image))
        goto done;
    source = NTFSLogImageSource(image);
    if (source->size < NTFS_WRITE_LOG_HOME + 2 * NTFS_WRITE_LOG_PAGE ||
        source->size > NTFS_NATIVE_LOG_BYTES || source->size % NTFS_WRITE_LOG_PAGE)
        goto done;
    work = calloc(1, sizeof(*work));
    if (!work || !source->read(source->context, 0, work->restarts, sizeof(work->restarts)))
        goto done;
    /* The version field is in the first sector, which the native writer
     * preserves even when a restart tears. Initializing an erased log
     * still produces a 1.1 pair. */
    for (copy = 0; copy < 2; ++copy) {
        const uint8_t *raw = work->restarts[copy];

        if (!memcmp(raw, "RSTR", 4)) {
            unsigned major = NTFSGet16(raw + 28);

            if ((major != 1 && major != 2) || (work->major && work->major != major))
                goto done;
            work->major = major;
        }
    }
    if (!work->major)
        work->major = 1;
    writer.page.major = work->major;
    writer.page.home = NTFSNativeLogHome(work->major);
    if (source->size < writer.page.home + 2 * NTFS_WRITE_LOG_PAGE)
        goto done;
    if (!memcmp(work->restarts[0], work->restarts[1], NTFS_WRITE_LOG_PAGE)) {
        memcpy(work->scratch, work->restarts[0], NTFS_WRITE_LOG_PAGE);
        if (NTFSDecodeLogRestart(work->scratch, NTFS_WRITE_LOG_PAGE, source->size, &restart[0]) == 1 &&
            restart[0].clean) {
            /* A closed pair only needs inspection if the writer's first
             * record page is newer. Starting to replace just the anchor
             * or tails on an older log does not re-open the transaction. */
            if (restart[0].system_page != NTFS_WRITE_LOG_PAGE || restart[0].record_page != NTFS_WRITE_LOG_PAGE ||
                !ReadResidentLog(source, work, writer.page.home, NTFS_LOG_SECTOR_BYTES) ||
                memcmp(work->logged, "RCRD", 4) || NTFSGet64(work->logged + 8) <= restart[0].lsn)
                goto preparation;
        }
        memset(restart, 0, sizeof(restart));
    } else {
        result = RecoverPreparation(image, source, work);
        if (result != NTFS_RESIDENT_RECOVERY_NONE)
            goto done;
        result = RepairEmptyRestarts(image, source, work);
        if (result != NTFS_RESIDENT_RECOVERY_NONE)
            goto done;
    }
    count = VerifyResidentLog(image, work, &writer, &checkpoint);
    if (!count)
        goto preparation;

    memcpy(work->scratch, work->pending, NTFS_WRITE_LOG_PAGE);
    if (!NTFSCloseLogRestartPage(work->scratch, work->clean, NTFS_WRITE_LOG_PAGE, source->size,
                                 writer.clean_lsn, LOG_CHECKPOINT_BYTES))
        goto done;
    for (copy = 0; copy < 2; ++copy)
        state[copy] = ClassifyResidentRestart(work, copy, source->size, checkpoint, writer.clean_lsn, &restart[copy]);
    authority = state[0] >= state[1] ? 0 : 1;
    staged = state[authority] < RESIDENT_RESTART_PENDING;
    if (!VerifyResidentPages(source, work, &writer, writer.count)) {
        if (staged)
            goto preparation;
        /* A different writer may have advanced one restart and reused
         * the native log's slots. Leave that log to the generic reader. */
        if (state[0] != RESIDENT_RESTART_OTHER && state[1] != RESIDENT_RESTART_OTHER)
            result = work->log_read_failed ? NTFS_RESIDENT_RECOVERY_IO_ERROR : NTFS_RESIDENT_RECOVERY_REJECTED;
        goto done;
    }
    /* Reconstructed pages need a restart that matches the rebuilt
     * transaction. A tail alone cannot publish an incomplete write. */
    repairing = work->repair_pages || work->repair_needed;
    if (staged && repairing)
        goto preparation;
    if (staged) {
        const uint64_t step = UINT64_C(1) << LogOffsetBits(source->size);

        /* The writer always publishes its secondary pending copy first. */
        authority = 0;
        if (state[0] != RESIDENT_RESTART_OLD)
            goto done;
        if ((!memcmp(work->restarts[0] + LOG_PREPARE_OFFSET, LOG_PREPARE_MAGIC, 8) &&
             (ReadPreparation(work->restarts[0], work->scratch, source->size, &restart[0]) != writer.count ||
              (checkpoint & ~(step - 1)) - 2 * step != restart[0].lsn)) ||
            !PrepareStagedRestart(work, &restart[0], source->size, checkpoint))
            goto done;
    }
    result = NTFS_RESIDENT_RECOVERY_REJECTED;
    if (!staged && (state[0] == RESIDENT_RESTART_OTHER || state[1] == RESIDENT_RESTART_OTHER))
        goto done;
    other = authority ^ 1u;
    if (!CheckLogBody(source, &restart[authority], writer.clean_lsn, writer.count, work->preceding_pages) ||
        (writer.index_count ?
         NTFSLogImageCheckIndexMount(image, writer.indexes, writer.index_count, work->root_preimage) :
         NTFSLogImageCheckWritableMount(image, work->root_preimage)) != 1)
        goto done;
    for (i = 0; i < writer.index_count; ++i) {
        int changed_index = 0;

        if (!CheckIndexHomeImages(image, writer.indexes[i], state[authority], &changed_index))
            goto done;
        if (changed_index)
            index_changed |= 1u << i;
    }

    /* Staging leaves the slot untouched. A closed restart proves the
     * final bit durable. A pending restart allows either state. */
    if (work->bitmaps.count) {
        enum BitmapState bitmap_state = staged ? BITMAP_BEFORE :
            state[authority] == RESIDENT_RESTART_CLOSED ? BITMAP_AFTER : BITMAP_PENDING;

        bitmap_writes = AllocateBitmapWrites(&work->bitmaps);
        claims = AllocateBitmapWrites(&work->bitmaps);
        if (!bitmap_writes || !claims ||
            !PrepareBitmapWrites(image, &work->bitmaps, bitmap_state, bitmap_writes, claims, &bitmap_count))
            goto done;
        for (i = 0; i < bitmap_count; ++i)
            change_bitmap |= bitmap_writes[i].end != 0;
    }
    if (!DisjointIndexHomes(image, writer.indexes, writer.index_count, work->sectors, count,
                            bitmap_writes, bitmap_count, &work->bitmaps))
        goto done;
    for (i = 0; i < count; ++i) {
        if (!NTFSLogImageRead(image, work->sectors[i], work->home[i], NTFS_NATIVE_FILE_BYTES))
            goto done;
        if (staged && memcmp(work->home[i], work->original[i], NTFS_NATIVE_FILE_BYTES))
            goto done;
        for (at = 0; at < NTFS_NATIVE_FILE_BYTES; at += NTFS_LOG_SECTOR_BYTES) {
            if (!memcmp(work->home[i] + at, work->committed + i * NTFS_NATIVE_FILE_BYTES + at, NTFS_LOG_SECTOR_BYTES))
                continue;
            if (state[authority] == RESIDENT_RESTART_CLOSED ||
                (memcmp(work->home[i] + at, work->original[i] + at, NTFS_LOG_SECTOR_BYTES) &&
                 (at || !(work->shortened & (1u << i)) ||
                  memcmp(work->home[i], work->short_headers + i * NTFS_LOG_SECTOR_BYTES, NTFS_LOG_SECTOR_BYTES))))
                goto done;
            changed |= 1u << i;
        }
    }
    if (state[authority] == RESIDENT_RESTART_CLOSED) {
        memcpy(work->clean, work->restarts[authority], NTFS_WRITE_LOG_PAGE);
    } else {
        memcpy(work->scratch, staged ? work->pending : work->restarts[authority], NTFS_WRITE_LOG_PAGE);
        if (!NTFSCloseLogRestartPage(work->scratch, work->clean, NTFS_WRITE_LOG_PAGE, source->size,
                                     writer.clean_lsn, LOG_CHECKPOINT_BYTES))
            goto done;
    }

    result = NTFS_RESIDENT_RECOVERY_IO_ERROR;
    if (repairing && !RepairResidentPages(image, work, &writer, writer.count))
        goto done;
    shared_tail = SameRestartTail(work->restarts[0], work->restarts[1]) ? work->restarts[0] : NULL;
    if (staged) {
        unsigned bytes = shared_tail && RetainRestartTail(work->pending, shared_tail) ?
            NTFS_LOG_SECTOR_BYTES : NTFS_WRITE_LOG_PAGE;

        /* Both pending copies must be durable before changing any home. */
        if (!NTFSLogImageFlush(image) || !NTFSLogImagePublishRestarts(image, work->pending, bytes))
            goto done;
        shared_tail = work->pending;
    }
    /* A remount after an I/O failure can still see a pending restart in
     * the device cache. Make its publication durable before changing home. */
    if (((changed || change_bitmap || index_changed) && !staged && !NTFSLogImageFlush(image)) ||
        (change_bitmap && !WriteClaims(image, claims, bitmap_count)) ||
        (changed && !WriteResidentHomes(image, work->sectors, work->committed, count, changed, work->short_headers,
                                        work->shortened)) ||
        !WriteIndexHomes(image, writer.indexes, writer.index_count, index_changed) ||
        (change_bitmap && !WriteBitmaps(image, bitmap_writes, claims, bitmap_count)))
        goto done;
    /* Keep the authoritative restart until its peer is durably closed.
     * A second interruption always leaves either replay or repair possible. */
    close_bytes = shared_tail && RetainRestartTail(work->clean, shared_tail) ?
        NTFS_LOG_SECTOR_BYTES : NTFS_WRITE_LOG_PAGE;
    if (!NTFSLogImageFlush(image) || !NTFSLogImagePublishRestart(image, other, work->clean, close_bytes))
        goto done;
    if ((staged || state[authority] == RESIDENT_RESTART_PENDING) &&
        !NTFSLogImagePublishRestart(image, authority, work->clean, close_bytes))
        goto done;
    result = NTFS_RESIDENT_RECOVERY_COMPLETE;
    goto done;

preparation:
    /* Differing copies were checked above. Equal prepared copies reach
     * here only once there is no complete transaction to replay. */
    if (!memcmp(work->restarts[0], work->restarts[1], NTFS_WRITE_LOG_PAGE)) {
        if (!work->log_read_failed)
            result = RecoverPreparation(image, source, work);
        else if (ReadPreparation(work->restarts[0], work->scratch, source->size, &restart[0]))
            result = NTFS_RESIDENT_RECOVERY_IO_ERROR;
    }
done:
    /* A receipt identifies a native preparation even when its record
     * pages are incomplete. A generic replayer cannot resolve that state. */
    if (result == NTFS_RESIDENT_RECOVERY_NONE && work &&
        (ReadPreparation(work->restarts[0], work->scratch, source->size, &restart[0]) ||
         ReadPreparation(work->restarts[1], work->scratch, source->size, &restart[1])))
        result = NTFS_RESIDENT_RECOVERY_REJECTED;
    /* Finish an already-proven Windows close only after the native
     * replay checks have had a chance to handle their own transactions. */
    if (result == NTFS_RESIDENT_RECOVERY_NONE && work && !work->log_read_failed &&
        memcmp(work->restarts[0], work->restarts[1], NTFS_WRITE_LOG_PAGE)) {
        struct ClosedRestartPair repaired;

        if (PlanClosedRestartPair(source, work->restarts[0], work->restarts[1], work->scratch, work->clean, &repaired, 1) &&
            NTFSLogImageCheckWritableMount(image, NULL) == 1)
            result = PublishClosedRestartPair(image, &repaired) ?
                NTFS_RESIDENT_RECOVERY_COMPLETE : NTFS_RESIDENT_RECOVERY_IO_ERROR;
    }
    free(claims);
    free(bitmap_writes);
    if (work) {
        free(work->bitmaps.extra);
        free(work->second_index);
        free(work->index);
        if (work->resize_indexes) {
            FreeResizeIndexes(work->resize_indexes);
            free(work->resize_indexes);
        }
        free(work->records);
    }
    free(work);
    NTFSCloseLogImage(image);
    return result;
}
