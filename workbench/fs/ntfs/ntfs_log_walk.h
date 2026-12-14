/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_WALK_H
#define NTFS_LOG_WALK_H

#include "ntfs_log.h"

struct NTFSLogWalk;
struct NTFSLogLimits {
    uint32_t record_bytes;
    uint32_t record_reads;
    uint32_t transactions;
    uint32_t dirty_clusters;
    uint32_t undo_records;
    uint32_t compensation_records, append_pages;
};
struct NTFSLogRecord {
    uint64_t lsn;
    uint64_t previous;
    uint64_t undo_next;
    uint64_t next;
    uint64_t prior_redo; /* previous record in the verified redo walk, if known */
    uint32_t type;
    uint32_t transaction;
    uint32_t bytes;
    uint16_t flags;
    const uint8_t *data;
};

/* Allow callers to examine a torn suffix before proving it unpublished. */
struct NTFSLogWalk *NTFSOpenLogWalk(const struct NTFSLogSource *, const struct NTFSLogLimits *, int);
const struct NTFSLogLimits *NTFSLogWalkLimits(const struct NTFSLogWalk *);
void NTFSCloseLogWalk(struct NTFSLogWalk *);
uint64_t NTFSLogCheckpoint(const struct NTFSLogWalk *);
uint64_t NTFSLogNewest(const struct NTFSLogWalk *);
int NTFSLogHasIncompleteTail(const struct NTFSLogWalk *);
/* The record data stays available until the next call on this walk. */
int NTFSReadLogRecord(struct NTFSLogWalk *, uint64_t, struct NTFSLogRecord *);
/* Optional proof reads stay on the current checked page. */
int NTFSReadCachedLogRecord(struct NTFSLogWalk *, uint64_t, struct NTFSLogRecord *);

#define NTFS_LOG_APPEND_BYTES 4096u
struct NTFSLogAppendPage {
    struct NTFSLogAppendPage *next;
    uint64_t home, first_lsn, last;
    unsigned used;
    uint16_t tag; /* a stale page's update sequence, or zero for an erased one */
    int prefix; /* an encoded copy of the newest page, from a tail copy to its home */
    uint8_t data[NTFS_LOG_APPEND_BYTES];
};
/* The pages after the current one are reserved while the walk is open.
 * Records are placed on them later, and unused ones are dropped. */
struct NTFSLogAppend {
    struct NTFSLogAppendPage *first, *page;
    uint64_t last, oldest_page_lsn;
    unsigned page_data, header_bytes, page_count, last_bytes;
    unsigned major, client, client_sequence;
};

struct NTFSLogAppend *NTFSStartLogAppend(struct NTFSLogWalk *, const struct NTFSLogRecord *, uint64_t);
uint8_t *NTFSAddLogAppendRecord(struct NTFSLogAppend *, unsigned bytes, uint64_t *lsn);
void NTFSClearLogAppend(struct NTFSLogAppend *);
int NTFSFinishLogAppend(struct NTFSLogAppend *);
void NTFSFreeLogAppend(struct NTFSLogAppend *);

struct NTFSLogTailRepair {
    uint64_t authority;
    uint64_t prefix_home;
    const uint8_t *prefix; /* Optional encoded home image after the erase list. */
    uint32_t page_bytes;
    unsigned erase_count;
    int erase_authority;
    uint8_t sector[NTFS_LOG_SECTOR_BYTES];
    uint64_t erase[];
};

/* Returns a plan and uses its post-repair view for subsequent reads.
 * Keep the plan alive until the walk is closed. */
struct NTFSLogTailRepair *NTFSPlanLogTailRepair(struct NTFSLogWalk *);
int NTFSLogCanReplayIncompleteTail(const struct NTFSLogWalk *);

int NTFSDiscardUnpublishedLogTail(struct NTFSLogWalk *,
                                  int (*)(void *, uint64_t, const uint8_t *, unsigned), void *);

#endif
