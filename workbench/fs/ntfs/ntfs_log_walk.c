/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_walk.h"
#include "ntfs_record.h"

#define LOG_RECORD_HEADER_BYTES 48u
#define LOG_PAGE_RECORD_END 1u
#define LOG_RECORD_MULTI_PAGE 1u
#define LOG_CLIENT_RECORD 1u

struct TailPage {
    uint64_t source;
    uint64_t home;
    uint64_t last;
};

struct NTFSLogWalk {
    struct NTFSLogSource source;
    struct NTFSLogRestart restart;
    const struct NTFSLogLimits *limits;
    uint32_t record_reads;
    struct TailPage tails[NTFS_LOG2_TAIL_PAGES];
    uint64_t first;
    uint64_t newest;
    uint64_t last_page_lsn;
    uint64_t torn_last, torn_end;
    uint64_t record_end_home;
    uint32_t record_end_offset;
    uint64_t cached_home, cached_source;
    uint64_t *page_lsns;
    const struct NTFSLogTailRepair *repair;
    uint64_t cached_last;
    uint8_t *page;
    uint8_t *candidate;
    uint8_t *record;
    uint32_t record_capacity;
    unsigned tail_count;
};

static int ReadPage(struct NTFSLogWalk *walk, uint64_t offset, uint8_t *page)
{
    const struct NTFSLogTailRepair *repair = walk->repair;
    unsigned i;

    if (repair) {
        if (repair->erase_authority && repair->authority == offset)
            return 0;
        for (i = 0; i < repair->erase_count; ++i)
            if (repair->erase[i] == offset)
                return 0;
    }
    if (repair && repair->prefix && repair->prefix_home == offset)
        memcpy(page, repair->prefix, walk->restart.record_page);
    else if (!walk->source.read(walk->source.context, offset, page, walk->restart.record_page))
        return 0;
    if (repair && repair->authority == offset)
        memcpy(page, repair->sector, sizeof(repair->sector));
    return NTFSDecodeLogPage(page, &walk->restart);
}

static uint64_t TailLSN(const struct NTFSLogWalk *walk, const uint8_t *page)
{
    return NTFSGet64(page + (walk->restart.major == 1 ? 32u : 8u));
}

/* Select the newest checked copy that can hold the requested LSN. */
static int ChoosePage(struct NTFSLogWalk *walk, uint64_t home, uint64_t lsn)
{
    uint64_t last = 0, source = home;
    int at_home = 0, ambiguous = 0;
    unsigned i;

    if (walk->cached_home == home && walk->cached_last >= lsn)
        return 1;
    walk->cached_home = 0;
    if (ReadPage(walk, home, walk->page)) {
        last = NTFSGet64(walk->page + 8);
        at_home = 1;
    }
    for (i = 0; i < walk->tail_count; ++i) {
        const struct TailPage *tail = &walk->tails[i];

        if (tail->home != home || tail->last < lsn || tail->last < last ||
            (tail->last == last && at_home))
            continue;
        if (!ReadPage(walk, tail->source, walk->candidate) ||
            TailLSN(walk, walk->candidate) != tail->last)
            return 0;
        if (walk->restart.major == 1)
            NTFSPut64(walk->candidate + 8, tail->last);
        if (tail->last == last) {
            if (memcmp(walk->page, walk->candidate, walk->restart.record_page))
                ambiguous = 1;
        } else {
            memcpy(walk->page, walk->candidate, walk->restart.record_page);
            last = tail->last;
            source = tail->source;
            at_home = ambiguous = 0;
        }
    }
    if (last < lsn || ambiguous)
        return 0;
    walk->cached_home = home;
    walk->cached_source = source;
    walk->cached_last = last;
    return 1;
}

static uint64_t NextPage(const struct NTFSLogWalk *walk, uint64_t home, unsigned *wraps)
{
    home += walk->restart.record_page;
    if (home == walk->restart.size) {
        ++*wraps;
        return walk->first;
    }
    return home;
}

static int IndexPages(struct NTFSLogWalk *walk)
{
    const struct NTFSLogRestart *restart = &walk->restart;
    uint32_t page_bytes = restart->record_page;
    uint64_t at;

    for (at = 2u * restart->system_page; at < restart->size; at += page_bytes) {
        uint64_t last, end;
        int record_end;

        if (!walk->source.read(walk->source.context, at, walk->page, page_bytes))
            return 0;
        last = at < walk->first ? TailLSN(walk, walk->page) : NTFSGet64(walk->page + 8);
        if (walk->page_lsns && !memcmp(walk->page, "RCRD", 4))
            walk->page_lsns[at / page_bytes] = last;
        if (!NTFSDecodeLogPage(walk->page, restart)) {
            /* A newer torn record page can hide changes after the last
             * complete record we can read. Do not treat that as the end. */
            if (!memcmp(walk->page, "RCRD", 4)) {
                if (last > walk->torn_last)
                    walk->torn_last = last;
                end = NTFSGet64(walk->page + 32);
                if ((NTFSGet32(walk->page + 16) & LOG_PAGE_RECORD_END) && end > walk->torn_end)
                    walk->torn_end = end;
            }
            continue;
        }
        last = at < walk->first ? TailLSN(walk, walk->page) : NTFSGet64(walk->page + 8);
        if (last > walk->last_page_lsn)
            walk->last_page_lsn = last;
        end = NTFSGet64(walk->page + 32);
        record_end = (NTFSGet32(walk->page + 16) & LOG_PAGE_RECORD_END) != 0;
        if (record_end && end > walk->newest)
            walk->newest = end;
        if (at < walk->first && last) {
            /* LFS 1.1 puts the destination in place of LastLsn and
             * uses LastEndLsn to identify the staged version. */
            uint64_t home = restart->major == 1 ? NTFSGet64(walk->page + 8) :
                NTFSGet32(walk->page + NTFS_LOG2_PAGE_FILE_OFFSET);

            if ((restart->major == 1 && !record_end) || home < walk->first ||
                home >= restart->size || home % page_bytes)
                return 0;
            walk->tails[walk->tail_count++] = (struct TailPage){ at, home, last };
        }
    }
    return 1;
}

struct NTFSLogWalk *NTFSOpenLogWalk(const struct NTFSLogSource *source, const struct NTFSLogLimits *limits,
                                     int inspect_torn_tail)
{
    uint8_t header[NTFS_LOG_SECTOR_BYTES];
    uint32_t scratch_bytes;
    struct NTFSLogWalk *walk;

    if (!NTFSReadLogHeader(source, header))
        return NULL;
    scratch_bytes = NTFSLogScratchBytes(header);
    if (!scratch_bytes || memcmp(header, "RSTR", 4))
        return NULL;
    walk = calloc(1, sizeof(*walk));
    if (!walk)
        return NULL;
    walk->source = *source;
    walk->limits = limits;
    walk->page = malloc(scratch_bytes);
    if (!walk->page ||
        NTFSSelectRecoveryRestart(source, header, walk->page, scratch_bytes, &walk->restart) != 1)
        goto fail;
    {
        const struct NTFSLogRestart *r = &walk->restart;
        uint32_t both = r->record_page > r->system_page ? r->record_page : r->system_page;

        walk->first = 2u * r->system_page +
            (r->major == 1 ? NTFS_LOG1_TAIL_PAGES : NTFS_LOG2_TAIL_PAGES) * r->record_page;
        if (r->record_page != 4096 || !r->ntfs_client ||
            !r->checkpoint || r->size != source->size ||
            r->sequence_bits < 3 || r->sequence_bits >= 64 ||
            NTFSLogOffset(UINT64_MAX, r->sequence_bits) < r->size - 8 ||
            r->record_header < LOG_RECORD_HEADER_BYTES || r->record_header >= r->record_page ||
            (r->record_header & 7) || r->page_data < 64 || (r->page_data & 7) ||
            r->page_data > r->record_page - r->record_header ||
            (2u * r->system_page) % r->record_page || r->size % r->record_page ||
            walk->first >= r->size || both + r->record_page > scratch_bytes)
            goto fail;
        walk->candidate = walk->page + both;
        /* Windows tail offsets are 32-bit. Bound the optional index to
         * 8 MiB even when the offline tool reads an oversized log. */
        if (inspect_torn_tail && r->size <= UINT32_MAX)
            walk->page_lsns = calloc(r->size / r->record_page, sizeof(*walk->page_lsns));
    }
    /* An older complete prefix cannot stand in for a record already
     * published by the restart if neither its home nor its tail survived. */
    if (!IndexPages(walk) || walk->restart.checkpoint > walk->newest || walk->restart.lsn > walk->newest ||
        (!inspect_torn_tail && (walk->torn_last > walk->newest || walk->torn_end > walk->newest)))
        goto fail;
    if (walk->restart.replay_floor &&
        (walk->restart.replay_floor > walk->newest || NTFSLogHasIncompleteTail(walk)))
        goto fail;
    return walk;

fail:
    NTFSCloseLogWalk(walk);
    return NULL;
}

void NTFSCloseLogWalk(struct NTFSLogWalk *walk)
{
    if (!walk)
        return;
    free(walk->record);
    free(walk->page_lsns);
    free(walk->page);
    free(walk);
}

const struct NTFSLogLimits *NTFSLogWalkLimits(const struct NTFSLogWalk *walk)
{
    return walk->limits;
}

uint64_t NTFSLogCheckpoint(const struct NTFSLogWalk *walk)
{
    return walk->restart.checkpoint;
}

uint64_t NTFSLogNewest(const struct NTFSLogWalk *walk)
{
    return walk->newest;
}

int NTFSLogHasIncompleteTail(const struct NTFSLogWalk *walk)
{
    return walk->last_page_lsn > walk->newest || walk->torn_last > walk->newest || walk->torn_end > walk->newest;
}

int NTFSLogCanReplayIncompleteTail(const struct NTFSLogWalk *walk)
{
    return walk->restart.lsn <= walk->newest && walk->torn_last <= walk->newest &&
        walk->torn_end <= walk->newest;
}

static int ReadLogRecord(struct NTFSLogWalk *walk, uint64_t lsn, struct NTFSLogRecord *record, int cached)
{
    const struct NTFSLogRestart *r = &walk->restart;
    uint64_t offset = NTFSLogOffset(lsn, r->sequence_bits), home;
    uint64_t wrap = lsn >> (64 - r->sequence_bits);
    uint32_t at = offset % r->record_page, copied = 0;
    const uint8_t *header;
    unsigned wraps = 0;

    if (!cached && walk->limits && walk->record_reads++ >= walk->limits->record_reads)
        return 0;
    home = offset - at;
    if (!lsn || lsn > walk->newest || home < walk->first || home >= r->size ||
        at < r->page_data || at > r->record_page - r->record_header ||
        (cached && (home != walk->cached_home || lsn > walk->cached_last)) ||
        !ChoosePage(walk, home, lsn))
        return 0;
    header = walk->page + at;
    if (NTFSGet64(header) != lsn || NTFSGet16(header + 28) != r->client_sequence ||
        NTFSGet16(header + 30) != r->client)
        return 0;
    record->lsn = lsn;
    record->prior_redo = 0;
    record->previous = NTFSGet64(header + 8);
    record->undo_next = NTFSGet64(header + 16);
    record->bytes = NTFSGet32(header + 24);
    record->type = NTFSGet32(header + 32);
    record->transaction = NTFSGet32(header + 36);
    record->flags = NTFSGet16(header + 40);
    if (record->bytes > r->size - walk->first ||
        (walk->limits && record->bytes > walk->limits->record_bytes) ||
        (cached && record->bytes > r->record_page - at - r->record_header))
        return 0;
    if (record->bytes > walk->record_capacity) {
        uint8_t *data = realloc(walk->record, record->bytes);

        if (!data)
            return 0;
        walk->record = data;
        walk->record_capacity = record->bytes;
    }
    at += r->record_header;
    while (copied < record->bytes) {
        uint32_t part = r->record_page - at;

        if (part > record->bytes - copied)
            part = record->bytes - copied;
        memcpy(walk->record + copied, walk->page + at, part);
        copied += part;
        at += part;
        if (copied < record->bytes) {
            home = NextPage(walk, home, &wraps);
            if (wraps > 1 || !ChoosePage(walk, home, lsn))
                return 0;
            at = r->page_data;
        }
    }
    at = (at + 7u) & ~7u;
    if ((NTFSGet32(walk->page + 16) & LOG_PAGE_RECORD_END) &&
        NTFSGet64(walk->page + 8) == NTFSGet64(walk->page + 32) &&
        at > NTFSGet16(walk->page + 24))
        return 0;
    walk->record_end_home = home;
    walk->record_end_offset = at;
    if (at > r->record_page - r->record_header ||
        ((NTFSGet32(walk->page + 16) & LOG_PAGE_RECORD_END) &&
         NTFSGet64(walk->page + 8) == lsn && NTFSGet64(walk->page + 32) == lsn &&
         at == NTFSGet16(walk->page + 24))) {
        home = NextPage(walk, home, &wraps);
        at = r->page_data;
    }
    if (wraps > 1 || wrap > (UINT64_MAX >> (64 - r->sequence_bits)) - wraps)
        return 0;
    record->next = ((wrap + wraps) << (64 - r->sequence_bits)) | ((home + at) >> 3);
    record->data = walk->record;
    return record->next > lsn;
}

int NTFSReadLogRecord(struct NTFSLogWalk *walk, uint64_t lsn, struct NTFSLogRecord *record)
{
    return ReadLogRecord(walk, lsn, record, 0);
}

int NTFSReadCachedLogRecord(struct NTFSLogWalk *walk, uint64_t lsn, struct NTFSLogRecord *record)
{
    return ReadLogRecord(walk, lsn, record, 1);
}

/* A page after the tail can take new records if no reader treats it as
 * part of this log: its header sector is erased, or it holds a record
 * page older than any this restart needs. Its other sectors keep that
 * page's update sequence until the header is written, so that tag must
 * lie in the header sector read here. */
static int ReusableLogPage(struct NTFSLogWalk *walk, uint64_t home, uint64_t oldest_page_lsn, uint16_t *tag)
{
    const struct NTFSLogRestart *r = &walk->restart;
    uint8_t sector[NTFS_LOG_SECTOR_BYTES];
    unsigned i, fixups;

    if (!walk->source.read(walk->source.context, home, sector, sizeof(sector)))
        return 0;
    for (i = 0; i < sizeof(sector) && sector[i] == 0xff; ++i)
        ;
    if (i == sizeof(sector)) {
        *tag = 0;
        return 1;
    }
    fixups = NTFSGet16(sector + 4);
    if (memcmp(sector, "RCRD", 4) || NTFSGet64(sector + 8) >= oldest_page_lsn ||
        NTFSGet16(sector + 6) != r->record_page / NTFS_LOG_SECTOR_BYTES + 1 ||
        fixups < 40 || fixups + 2u * NTFSGet16(sector + 6) > r->page_data || fixups + 2u > sizeof(sector))
        return 0;
    *tag = NTFSGet16(sector + fixups);
    return 1;
}

static int AddLogAppendPage(struct NTFSLogWalk *walk, struct NTFSLogAppend *append,
                            struct NTFSLogAppendPage **tail, uint64_t home, uint64_t lsn)
{
    const struct NTFSLogRestart *r = &walk->restart;
    struct NTFSLogAppendPage *page;
    uint16_t tag;
    unsigned i;

    /* Even a reusable slot is unavailable if reaching it would wrap
     * into the oldest page still needed by this restart. */
    if (append->page_count >= walk->limits->append_pages ||
        home < walk->first || home >= r->size || (r->major == 2 && home > UINT32_MAX) ||
        ((lsn - append->oldest_page_lsn) >> (64 - r->sequence_bits)))
        return 0;
    for (i = 0; i < walk->tail_count; ++i)
        if (walk->tails[i].home == home)
            return 0;
    if (!ReusableLogPage(walk, home, append->oldest_page_lsn, &tag))
        return 0;

    page = calloc(1, sizeof(*page));
    if (!page)
        return 0;
    page->home = home;
    page->first_lsn = lsn;
    page->used = append->page_data;
    page->tag = tag;
    if (*tail)
        (*tail)->next = page;
    else
        append->first = page;
    if (!append->page)
        append->page = page;
    *tail = page;
    ++append->page_count;
    return 1;
}

/* LFS 1.1 can leave the newest page only in a tail copy. Windows takes
 * a tail copy newer than its home as the end of the log, so the copy is
 * first written to its home. Until its first sector lands, the old tag
 * there rejects any mix with the new sectors and the tail copy stays
 * the newest valid version. */
static int AddLogPrefixPage(struct NTFSLogWalk *walk, struct NTFSLogAppend *append,
                            struct NTFSLogAppendPage **tail)
{
    const struct NTFSLogRestart *r = &walk->restart;
    uint8_t sector[NTFS_LOG_SECTOR_BYTES];
    struct NTFSLogAppendPage *page;
    uint16_t first_tag;

    if (walk->cached_home != walk->record_end_home || r->record_page != NTFS_LOG_APPEND_BYTES ||
        !walk->source.read(walk->source.context, walk->record_end_home, sector, sizeof(sector)) ||
        !(page = calloc(1, sizeof(*page))))
        return 0;
    first_tag = NTFSGet16(sector + sizeof(sector) - 2);
    memcpy(walk->candidate, walk->page, r->record_page);
    if (NTFSEncodeRecord(walk->candidate, page->data, r->record_page, "RCRD") != NTFS_RECORD_OK ||
        (NTFSGet16(page->data + sizeof(sector) - 2) == first_tag &&
         NTFSEncodeRecord(walk->candidate, page->data, r->record_page, "RCRD") != NTFS_RECORD_OK)) {
        free(page);
        return 0;
    }
    page->home = walk->record_end_home;
    page->prefix = 1;
    append->first = page;
    *tail = page;
    ++append->page_count;
    return 1;
}

struct NTFSLogAppend *NTFSStartLogAppend(struct NTFSLogWalk *walk, const struct NTFSLogRecord *last,
                                        uint64_t oldest)
{
    const struct NTFSLogRestart *r = &walk->restart;
    const uint64_t step = UINT64_C(1) << (64 - r->sequence_bits);
    uint64_t offset = NTFSLogOffset(last->next, r->sequence_bits);
    uint64_t home = offset - offset % r->record_page, oldest_offset, lsn = last->next;
    unsigned offset_bits = 64 - r->sequence_bits;
    struct NTFSLogAppend *append;
    struct NTFSLogAppendPage *tail = NULL;

    if (!walk->limits || !walk->limits->append_pages || walk->repair || r->replay_floor || NTFSLogHasIncompleteTail(walk) ||
        r->lsn > last->lsn || (r->lsn == last->lsn && r->last_record_bytes != last->bytes) ||
        r->record_page != NTFS_LOG_APPEND_BYTES || walk->cached_home != walk->record_end_home ||
        offset - home != r->page_data || oldest > last->lsn || r->oldest > last->lsn)
        return NULL;

    if (r->oldest && r->oldest < oldest)
        oldest = r->oldest;
    if (r->lsn && r->lsn < oldest)
        oldest = r->lsn;
    oldest_offset = NTFSLogOffset(oldest, r->sequence_bits);
    if (oldest_offset < walk->first || oldest_offset >= r->size)
        return NULL;

    append = calloc(1, sizeof(*append));
    if (!append)
        return NULL;
    append->oldest_page_lsn = ((oldest >> offset_bits) << offset_bits) |
        ((oldest_offset - oldest_offset % r->record_page) / 8);
    append->page_data = r->page_data;
    append->header_bytes = r->record_header;
    append->major = r->major;
    append->client = r->client;
    append->client_sequence = r->client_sequence;
    if ((walk->cached_source != walk->record_end_home && !AddLogPrefixPage(walk, append, &tail)) ||
        !AddLogAppendPage(walk, append, &tail, home, lsn)) {
        NTFSFreeLogAppend(append);
        return NULL;
    }
    /* Reserve the following pages while the log can still be read. */
    for (;;) {
        unsigned wraps = 0;
        uint64_t base = tail->first_lsn & ~(step - 1);

        home = NextPage(walk, tail->home, &wraps);
        if (wraps && base > UINT64_MAX - step)
            break;
        lsn = (base + wraps * step) | ((home + r->page_data) / 8);
        if (lsn <= tail->first_lsn || !AddLogAppendPage(walk, append, &tail, home, lsn))
            break;
    }
    return append;
}

/* Place a record on the current page, or start the next reserved page.
 * The caller fills the header's transaction fields and the body. */
uint8_t *NTFSAddLogAppendRecord(struct NTFSLogAppend *append, unsigned bytes, uint64_t *lsn)
{
    struct NTFSLogAppendPage *page = append->page;
    unsigned span = (append->header_bytes + bytes + 7u) & ~7u;
    uint8_t *header;

    if (span > NTFS_LOG_APPEND_BYTES - append->page_data)
        return NULL;
    if (span > NTFS_LOG_APPEND_BYTES - page->used) {
        if (!page->next || page->used == append->page_data)
            return NULL;
        page->last = append->last;
        page = append->page = page->next;
    }
    header = page->data + page->used;
    *lsn = page->first_lsn + (page->used - append->page_data) / 8u;
    memset(header, 0, span);
    NTFSPut64(header, *lsn);
    NTFSPut32(header + 24, bytes);
    NTFSPut16(header + 28, append->client_sequence);
    NTFSPut16(header + 30, append->client);
    NTFSPut32(header + 32, 1); /* client operation */
    page->used += span;
    append->last = *lsn;
    append->last_bytes = bytes;
    return header;
}

/* Drop every record and keep the reserved pages. */
void NTFSClearLogAppend(struct NTFSLogAppend *append)
{
    struct NTFSLogAppendPage *page;

    append->page = NULL;
    for (page = append->first; page; page = page->next) {
        if (page->prefix)
            continue;
        page->used = append->page_data;
        page->last = 0;
        if (!append->page)
            append->page = page;
    }
    append->last = 0;
    append->last_bytes = 0;
}

/* Encode the used pages and release the reserved ones. A stale page's
 * sectors keep its update sequence, so the old header still reads as a
 * complete older page until the new header is written. */
int NTFSFinishLogAppend(struct NTFSLogAppend *append)
{
    struct NTFSLogAppendPage *current = append->page, *page, *next;
    uint8_t *encoded;
    unsigned i;

    if (!current || current->used == append->page_data || !(encoded = malloc(NTFS_LOG_APPEND_BYTES)))
        return 0;
    current->last = append->last;
    for (page = current->next; page; page = next) {
        next = page->next;
        free(page);
        --append->page_count;
    }
    current->next = NULL;
    for (page = append->first; page; page = page->next) {
        uint8_t *data = page->data;

        if (page->prefix)
            continue;
        memcpy(data, "RCRD", 4);
        NTFSPut16(data + 4, 40);
        NTFSPut16(data + 6, NTFS_LOG_APPEND_BYTES / NTFS_LOG_SECTOR_BYTES + 1);
        NTFSPut64(data + 8, page->last);
        NTFSPut32(data + 16, LOG_PAGE_RECORD_END);
        NTFSPut16(data + 20, 1);
        NTFSPut16(data + 22, 1);
        NTFSPut16(data + 24, page->used);
        NTFSPut64(data + 32, page->last);
        if (append->major == 2)
            NTFSPut32(data + NTFS_LOG2_PAGE_FILE_OFFSET, page->home);
        if (NTFSEncodeRecord(data, encoded, NTFS_LOG_APPEND_BYTES, "RCRD") != NTFS_RECORD_OK) {
            free(encoded);
            return 0;
        }
        if (page->tag) {
            NTFSPut16(encoded + 40, page->tag);
            for (i = 1; i <= NTFS_LOG_APPEND_BYTES / NTFS_LOG_SECTOR_BYTES; ++i)
                NTFSPut16(encoded + i * NTFS_LOG_SECTOR_BYTES - 2, page->tag);
        }
        memcpy(data, encoded, NTFS_LOG_APPEND_BYTES);
    }
    free(encoded);
    return 1;
}

void NTFSFreeLogAppend(struct NTFSLogAppend *append)
{
    struct NTFSLogAppendPage *page;

    if (!append)
        return;
    page = append->first;
    while (page) {
        struct NTFSLogAppendPage *next = page->next;

        free(page);
        page = next;
    }
    free(append);
}

static uint64_t IncompleteLSN(const struct NTFSLogWalk *walk)
{
    return walk->torn_last > walk->last_page_lsn ? walk->torn_last : walk->last_page_lsn;
}

/* Erasing an isolated start's trailing sectors can tear it on retry.
 * Its first sector still proves the unfinished record. Never take the
 * complete prefix from such a page. */
static int ReadIsolatedTailStart(struct NTFSLogWalk *walk, uint64_t home, uint64_t lsn, unsigned at)
{
    const struct NTFSLogRestart *r = &walk->restart;
    unsigned copies = r->major == 2 ? NTFS_LOG2_TAIL_PAGES : 0;
    uint64_t copy = 0;
    unsigned i, fixup, count;

    if (!walk->page_lsns || home == walk->record_end_home || at != r->page_data ||
        at > NTFS_LOG_SECTOR_BYTES - 2 || r->record_header > NTFS_LOG_SECTOR_BYTES - 2 - at)
        return 0;

    for (i = 0; i <= copies; ++i) {
        uint64_t source = i ? 2u * r->system_page + (i - 1) * r->record_page : home;

        if (walk->page_lsns[source / r->record_page] != lsn)
            continue;
        if (!walk->source.read(walk->source.context, source, walk->candidate, NTFS_LOG_SECTOR_BYTES))
            return 0;
        if (memcmp(walk->candidate, "RCRD", 4) || NTFSGet64(walk->candidate + 8) != lsn ||
            (source != home && NTFSGet32(walk->candidate + NTFS_LOG2_PAGE_FILE_OFFSET) != home))
            continue;
        fixup = NTFSGet16(walk->candidate + 4);
        count = NTFSGet16(walk->candidate + 6);
        if (fixup < 40 || (fixup & 1) || count != r->record_page / NTFS_LOG_SECTOR_BYTES + 1 ||
            fixup + 2u * count > at ||
            NTFSGet16(walk->candidate + fixup) != NTFSGet16(walk->candidate + NTFS_LOG_SECTOR_BYTES - 2) ||
            (NTFSGet32(walk->candidate + 16) & LOG_PAGE_RECORD_END) || NTFSGet16(walk->candidate + 24) != at)
            continue;
        if (copy) {
            if (memcmp(walk->page + at, walk->candidate + at, r->record_header))
                return 0;
        } else {
            memcpy(walk->page, walk->candidate, NTFS_LOG_SECTOR_BYTES);
            copy = source;
        }
    }
    if (!copy)
        return 0;
    walk->cached_home = 0;
    walk->cached_last = lsn;
    walk->cached_source = copy;
    return 1;
}

/* Find a single unfinished multi-page record immediately after the
 * complete prefix. Neither restart nor a page's end LSN may publish it. */
static int UnpublishedTail(struct NTFSLogWalk *walk, uint64_t *start, uint64_t *end,
                            uint8_t *prefix, uint64_t *prefix_source, int allow_isolated_torn)
{
    const struct NTFSLogRestart *r = &walk->restart;
    struct NTFSLogRecord last;
    const uint8_t *header;
    uint64_t offset, remaining, pages, distance;
    uint64_t incomplete = IncompleteLSN(walk);
    unsigned at;

    if (incomplete <= walk->newest || r->clean || r->replay_floor ||
        r->lsn > walk->newest || (!allow_isolated_torn && walk->torn_last > walk->last_page_lsn) ||
        walk->torn_end > walk->newest || !NTFSReadLogRecord(walk, walk->newest, &last) ||
        last.next != incomplete || (r->lsn == walk->newest && r->last_record_bytes != last.bytes))
        return 0;

    /* Preserve the page on which the last complete record ended. */
    if (!(NTFSGet32(walk->page + 16) & LOG_PAGE_RECORD_END) ||
        NTFSGet64(walk->page + 32) != walk->newest ||
        NTFSGet16(walk->page + 24) != walk->record_end_offset ||
        (r->major == 2 && walk->record_end_home > UINT32_MAX) ||
        !NTFSGet16(walk->page + 22) || NTFSGet16(walk->page + 20) != NTFSGet16(walk->page + 22))
        return 0;
    NTFSPut64(walk->page + 8, walk->newest);
    if (r->major == 2)
        NTFSPut32(walk->page + NTFS_LOG2_PAGE_FILE_OFFSET, walk->record_end_home);
    memset(walk->page + walk->record_end_offset, 0, r->record_page - walk->record_end_offset);
    if (prefix_source)
        *prefix_source = walk->cached_source;
    if (NTFSEncodeRecord(walk->page, prefix, r->record_page, "RCRD") != NTFS_RECORD_OK)
        return 0;
    walk->cached_home = 0;

    offset = NTFSLogOffset(last.next, r->sequence_bits);
    at = offset % r->record_page;
    *start = offset - at;
    if (*start < walk->first || *start >= r->size || at < r->page_data ||
        at > r->record_page - r->record_header)
        return 0;
    if (!ChoosePage(walk, *start, last.next) &&
        (!allow_isolated_torn || !ReadIsolatedTailStart(walk, *start, last.next, at)))
        return 0;
    if (walk->cached_last != last.next || NTFSGet16(walk->page + 24) != at)
        return 0;
    header = walk->page + at;
    remaining = NTFSGet32(header + 24);
    if (NTFSGet64(header) != last.next || NTFSGet16(header + 28) != r->client_sequence ||
        NTFSGet16(header + 30) != r->client || NTFSGet32(header + 32) != LOG_CLIENT_RECORD ||
        !(NTFSGet16(header + 40) & LOG_RECORD_MULTI_PAGE) ||
        remaining <= r->record_page - at - r->record_header)
        return 0;
    remaining -= r->record_page - at - r->record_header;
    pages = (remaining + r->record_page - r->page_data - 1) / (r->record_page - r->page_data);
    if (pages >= (r->size - walk->first) / r->record_page)
        return 0;
    distance = pages * r->record_page;
    *end = distance < r->size - *start ? *start + distance : walk->first + distance - (r->size - *start);
    return 1;
}

/* Keep a matching home or restore it from the checked tail copy.
 * Do not replace an independently readable, conflicting recent page. */
static int PrepareMountPrefix(struct NTFSLogWalk *walk, uint8_t *prefix, uint64_t source, int *restore)
{
    const struct NTFSLogRestart *r = &walk->restart;
    uint8_t *home = walk->candidate;
    unsigned end, first_tag;

    if (!NTFSDecodeLogPage(prefix, r) ||
        !walk->source.read(walk->source.context, walk->record_end_home, home, r->record_page))
        return 0;
    end = NTFSGet16(prefix + 24);
    first_tag = NTFSGet16(home + NTFS_LOG_SECTOR_BYTES - 2);
    if (NTFSDecodeLogPage(home, r)) {
        if ((NTFSGet32(home + 16) & LOG_PAGE_RECORD_END) && NTFSGet64(home + 32) == walk->newest &&
            NTFSGet16(home + 24) == end &&
            !memcmp(prefix + r->page_data, home + r->page_data, end - r->page_data))
            return 1;
        if (NTFSGet64(home + 8) >= walk->newest)
            return 0;
    }
    if (source == walk->record_end_home)
        return 0;

    /* Sector zero is published last. Until then its old tag must
     * reject any mixture containing sectors of the replacement.
     * Encoding also advances the tag in the decoded source. */
    memcpy(walk->page, prefix, r->record_page);
    if (NTFSEncodeRecord(walk->page, prefix, r->record_page, "RCRD") != NTFS_RECORD_OK ||
        (NTFSGet16(prefix + NTFS_LOG_SECTOR_BYTES - 2) == first_tag &&
         NTFSEncodeRecord(walk->page, prefix, r->record_page, "RCRD") != NTFS_RECORD_OK))
        return 0;
    *restore = 1;
    return 1;
}

/* Only sector zero of the authority changes. It stays readable even
 * if recovery stops after any of the other pages has been erased. */
static int BuildTailAuthority(struct NTFSLogWalk *walk, uint64_t start, struct NTFSLogTailRepair *repair)
{
    const struct NTFSLogRestart *r = &walk->restart;

    if (!walk->source.read(walk->source.context, repair->authority, repair->sector, sizeof(repair->sector)) ||
        memcmp(repair->sector, "RCRD", 4) || NTFSGet64(repair->sector + 8) != IncompleteLSN(walk))
        return 0;
    if (start == walk->record_end_home) {
        if (!(NTFSGet32(repair->sector + 16) & LOG_PAGE_RECORD_END) ||
            NTFSGet64(repair->sector + 32) != walk->newest ||
            NTFSGet16(repair->sector + 24) != walk->record_end_offset)
            return 0;
        NTFSPut64(repair->sector + 8, walk->newest);
    } else {
        if ((NTFSGet32(repair->sector + 16) & LOG_PAGE_RECORD_END) ||
            NTFSGet16(repair->sector + 24) != r->page_data)
            return 0;
        memset(repair->sector, 0xff, sizeof(repair->sector));
        repair->erase_authority = 1;
    }
    return 1;
}

struct NTFSLogTailRepair *NTFSPlanLogTailRepair(struct NTFSLogWalk *walk)
{
    const struct NTFSLogRestart *r = &walk->restart;
    struct NTFSLogTailRepair *repair = NULL;
    uint32_t bytes = r->record_page;
    uint8_t *prefix;
    uint64_t start, end, at, prefix_source, incomplete = IncompleteLSN(walk);
    unsigned count = 0, i, kept = 0;
    int ok = 0, restore = 0;

    if (!walk->page_lsns)
        return NULL;
    prefix = malloc(bytes);
    if (!prefix || !UnpublishedTail(walk, &start, &end, prefix, &prefix_source, 1) ||
        !PrepareMountPrefix(walk, prefix, prefix_source, &restore))
        goto done;
    for (at = 2u * r->system_page; at < r->size; at += bytes)
        if (walk->page_lsns[at / bytes] > walk->newest)
            ++count;
    if (!count)
        goto done;
    repair = malloc(sizeof(*repair) + (count - 1) * sizeof(*repair->erase) + (restore ? bytes : 0));
    if (!repair)
        goto done;
    repair->authority = walk->cached_source;
    repair->prefix = NULL;
    repair->prefix_home = walk->record_end_home;
    repair->page_bytes = bytes;
    repair->erase_count = 0;
    repair->erase_authority = 0;
    if (walk->page_lsns[repair->authority / bytes] != incomplete ||
        !BuildTailAuthority(walk, start, repair))
        goto done;

    for (at = 2u * r->system_page; at < r->size; at += bytes) {
        uint64_t home = at, last = walk->page_lsns[at / bytes];

        if (last <= walk->newest || at == repair->authority)
            continue;
        if (at < walk->first) {
            if (r->major == 1 || !walk->source.read(walk->source.context, at, walk->page, NTFS_LOG_SECTOR_BYTES) ||
                memcmp(walk->page, "RCRD", 4) || NTFSGet64(walk->page + 8) != last)
                goto done;
            home = NTFSGet32(walk->page + NTFS_LOG2_PAGE_FILE_OFFSET);
        }
        if (last != incomplete || home < walk->first || home >= r->size || home % bytes ||
            (start <= end ? home < start || home > end : home < start && home > end))
            goto done;
        if (at == repair->prefix_home) {
            if (!restore || start != home)
                goto done;
            continue;
        }
        repair->erase[repair->erase_count++] = at;
    }
    if (restore) {
        uint8_t *image = (uint8_t *)(repair->erase + repair->erase_count);

        memcpy(image, prefix, bytes);
        repair->prefix = image;
    }

    /* Verify every redo and undo using the same log-page view a mount
     * sees after publication. No earlier record may need an erased page. */
    for (i = 0; i < walk->tail_count; ++i) {
        struct TailPage tail = walk->tails[i];

        if (tail.source == repair->authority)
            tail.last = repair->erase_authority ? 0 : NTFSGet64(repair->sector + 8);
        if (tail.last && tail.last <= walk->newest)
            walk->tails[kept++] = tail;
    }
    walk->tail_count = kept;
    walk->last_page_lsn = walk->torn_last = walk->newest;
    walk->repair = repair;
    ok = 1;
done:
    walk->cached_home = 0;
    free(prefix);
    if (!ok) {
        free(repair);
        repair = NULL;
    }
    return repair;
}

/* The caller owns a disposable copy. Keep the verified prefix, and
 * erase only newer fragments in the unfinished record's page range. */
int NTFSDiscardUnpublishedLogTail(struct NTFSLogWalk *walk,
                                  int (*write)(void *, uint64_t, const uint8_t *, unsigned), void *context)
{
    const struct NTFSLogSource *source = &walk->source;
    uint32_t bytes = walk->restart.record_page;
    uint8_t *prefix = malloc(bytes);
    uint64_t start, end, at;
    int ok = 0;

    if (!prefix || !UnpublishedTail(walk, &start, &end, prefix, NULL, 0))
        goto done;

    memset(walk->candidate, 0xff, bytes);
    for (at = 2u * walk->restart.system_page; at < walk->restart.size; at += bytes) {
        uint64_t home, last;

        if (!source->read(source->context, at, walk->page, bytes))
            goto done;
        if (memcmp(walk->page, "RCRD", 4))
            continue;
        last = at < walk->first ? TailLSN(walk, walk->page) : NTFSGet64(walk->page + 8);
        if (at < walk->first && walk->restart.major == 1 && last == walk->newest &&
            NTFSGet64(walk->page + 8) == walk->record_end_home) {
            NTFSPut64(prefix + 8, walk->record_end_home);
            if (!write(context, at, prefix, bytes))
                goto done;
            NTFSPut64(prefix + 8, walk->newest);
            continue;
        }
        if (last <= walk->newest)
            continue;
        home = at;
        if (at < walk->first) {
            if (walk->restart.major == 1)
                goto done;
            home = NTFSGet32(walk->page + NTFS_LOG2_PAGE_FILE_OFFSET);
        }
        if (last != walk->last_page_lsn || home < walk->first ||
            home >= walk->restart.size || home % bytes ||
            (start <= end ? home < start || home > end : home < start && home > end))
            goto done;
        if (at != walk->record_end_home && !write(context, at, walk->candidate, bytes))
            goto done;
    }
    ok = write(context, walk->record_end_home, prefix, bytes);
done:
    free(prefix);
    return ok;
}
