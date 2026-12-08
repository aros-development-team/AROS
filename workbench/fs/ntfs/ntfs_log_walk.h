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
};
struct NTFSLogRecord {
    uint64_t lsn;
    uint64_t previous;
    uint64_t undo_next;
    uint64_t next;
    uint32_t type;
    uint32_t transaction;
    uint32_t bytes;
    uint16_t flags;
    const uint8_t *data;
};

struct NTFSLogWalk *NTFSOpenLogWalk(const struct NTFSLogSource *, const struct NTFSLogLimits *);
const struct NTFSLogLimits *NTFSLogWalkLimits(const struct NTFSLogWalk *);
void NTFSCloseLogWalk(struct NTFSLogWalk *);
uint64_t NTFSLogCheckpoint(const struct NTFSLogWalk *);
uint64_t NTFSLogNewest(const struct NTFSLogWalk *);
int NTFSLogHasIncompleteTail(const struct NTFSLogWalk *);
/* The record data stays available until the next call on this walk. */
int NTFSReadLogRecord(struct NTFSLogWalk *, uint64_t, struct NTFSLogRecord *);

#endif
