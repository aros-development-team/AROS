/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_walk.h"
#include "ntfs_record.h"

#define LOG1_TAIL_PAGES 2u
#define LOG2_TAIL_PAGES 32u
#define LOG_RECORD_HEADER_BYTES 48u
#define LOG_PAGE_RECORD_END 1u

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
    struct TailPage tails[LOG2_TAIL_PAGES];
    uint64_t first;
    uint64_t newest;
    uint64_t last_page_lsn;
    uint64_t torn_last;
    uint64_t cached_home;
    uint64_t cached_last;
    uint8_t *page;
    uint8_t *candidate;
    uint8_t *record;
    uint32_t record_capacity;
    unsigned tail_count;
};

static int ReadPage(struct NTFSLogWalk *walk, uint64_t offset, uint8_t *page)
{
    return walk->source.read(walk->source.context, offset, page, walk->restart.record_page) &&
        NTFSDecodeLogPage(page, &walk->restart);
}

static uint64_t TailLSN(const struct NTFSLogWalk *walk, const uint8_t *page)
{
    return NTFSGet64(page + (walk->restart.major == 1 ? 32u : 8u));
}

/* Select the newest checked copy that can hold the requested LSN. */
static int ChoosePage(struct NTFSLogWalk *walk, uint64_t home, uint64_t lsn)
{
    uint64_t last = 0;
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
            at_home = ambiguous = 0;
        }
    }
    if (last < lsn || ambiguous)
        return 0;
    walk->cached_home = home;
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
        if (!NTFSDecodeLogPage(walk->page, restart)) {
            /* A newer torn record page can hide changes after the last
             * complete record we can read. Do not treat that as the end. */
            if (!memcmp(walk->page, "RCRD", 4) && last > walk->torn_last)
                walk->torn_last = last;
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
                NTFSGet32(walk->page + 60);

            if ((restart->major == 1 && !record_end) || home < walk->first ||
                home >= restart->size || home % page_bytes)
                return 0;
            walk->tails[walk->tail_count++] = (struct TailPage){ at, home, last };
        }
    }
    return 1;
}

struct NTFSLogWalk *NTFSOpenLogWalk(const struct NTFSLogSource *source, const struct NTFSLogLimits *limits)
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
            (r->major == 1 ? LOG1_TAIL_PAGES : LOG2_TAIL_PAGES) * r->record_page;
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
    }
    if (!IndexPages(walk) || walk->restart.checkpoint > walk->newest ||
        walk->torn_last > walk->newest)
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
    return walk->last_page_lsn > walk->newest;
}

int NTFSReadLogRecord(struct NTFSLogWalk *walk, uint64_t lsn, struct NTFSLogRecord *record)
{
    const struct NTFSLogRestart *r = &walk->restart;
    uint64_t offset = NTFSLogOffset(lsn, r->sequence_bits), home;
    uint64_t wrap = lsn >> (64 - r->sequence_bits);
    uint32_t at = offset % r->record_page, copied = 0;
    const uint8_t *header;
    unsigned wraps = 0;

    if (walk->limits && walk->record_reads++ >= walk->limits->record_reads)
        return 0;
    home = offset - at;
    if (!lsn || lsn > walk->newest || home < walk->first || home >= r->size ||
        at < r->page_data || at > r->record_page - r->record_header ||
        !ChoosePage(walk, home, lsn))
        return 0;
    header = walk->page + at;
    if (NTFSGet64(header) != lsn || NTFSGet16(header + 28) != r->client_sequence ||
        NTFSGet16(header + 30) != r->client)
        return 0;
    record->lsn = lsn;
    record->previous = NTFSGet64(header + 8);
    record->undo_next = NTFSGet64(header + 16);
    record->bytes = NTFSGet32(header + 24);
    record->type = NTFSGet32(header + 32);
    record->transaction = NTFSGet32(header + 36);
    record->flags = NTFSGet16(header + 40);
    if (record->bytes > r->size - walk->first ||
        (walk->limits && record->bytes > walk->limits->record_bytes))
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
