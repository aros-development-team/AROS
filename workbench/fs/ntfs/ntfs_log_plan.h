/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_PLAN_H
#define NTFS_LOG_PLAN_H

#include "ntfs_log_walk.h"

struct NTFSLogAnalysis {
    uint64_t checkpoint;
    uint64_t start;
    uint64_t redo_start;
    uint64_t newest;
    uint64_t records;
    uint64_t undo_records;
    uint32_t newest_bytes;
    int newest_compensation;
    uint32_t dirty_pages;
    uint32_t transactions;
    uint32_t free_transaction;
    int compensated; /* the append holds a compensation for every pending undo */
};

enum NTFSLogOperation {
    NTFS_LOG_NOOP = 0x00,
    NTFS_LOG_COMPENSATION = 0x01,
    NTFS_LOG_INITIALIZE_FILE = 0x02,
    NTFS_LOG_DEALLOCATE_FILE = 0x03,
    NTFS_LOG_CREATE_ATTRIBUTE = 0x05,
    NTFS_LOG_DELETE_ATTRIBUTE = 0x06,
    NTFS_LOG_UPDATE_RESIDENT = 0x07,
    NTFS_LOG_UPDATE_NONRESIDENT = 0x08,
    NTFS_LOG_UPDATE_MAPPING = 0x09,
    NTFS_LOG_UPDATE_SIZES = 0x0b,
    NTFS_LOG_INSERT_ROOT_ENTRY = 0x0c,
    NTFS_LOG_DELETE_ROOT_ENTRY = 0x0d,
    NTFS_LOG_INSERT_INDEX_ENTRY = 0x0e,
    NTFS_LOG_DELETE_INDEX_ENTRY = 0x0f,
    NTFS_LOG_WRITE_INDEX_TAIL = 0x10,
    NTFS_LOG_SET_ROOT_CHILD = 0x11,
    NTFS_LOG_SET_INDEX_CHILD = 0x12,
    NTFS_LOG_UPDATE_ROOT_NAME = 0x13,
    NTFS_LOG_UPDATE_INDEX_NAME = 0x14,
    NTFS_LOG_SET_BITS = 0x15,
    NTFS_LOG_CLEAR_BITS = 0x16,
    NTFS_LOG_END_ACTION = 0x18,
    NTFS_LOG_PREPARE = 0x19,
    NTFS_LOG_COMMIT = 0x1a,
    NTFS_LOG_FORGET = 0x1b,
    NTFS_LOG_OPEN_ATTRIBUTE = 0x1c,
    NTFS_LOG_DUMP_ATTRIBUTES = 0x1d,
    NTFS_LOG_DUMP_NAMES = 0x1e,
    NTFS_LOG_DUMP_DIRTY = 0x1f,
    NTFS_LOG_DUMP_TRANSACTIONS = 0x20,
    NTFS_LOG_UPDATE_ROOT_DATA = 0x21,
    NTFS_LOG_UPDATE_INDEX_DATA = 0x22,
    NTFS_LOG_ZERO_RECORD_TAIL = 0x25
};

/* The redo visitor may use this proof and its payload during the call. */
struct NTFSLogCompensation {
    uint64_t lsn;
    const uint8_t *inverse;
    uint16_t operation;
    uint16_t bytes;
};

struct NTFSLogUpdate {
    uint16_t redo;
    uint16_t undo;
    uint16_t redo_bytes;
    uint16_t undo_bytes;
    uint16_t redo_present;
    const uint8_t *redo_data;
    const uint8_t *undo_data;
    const struct NTFSLogCompensation *compensation;
};

int NTFSLogUpdate(const struct NTFSLogRecord *, struct NTFSLogUpdate *);
int NTFSAnalyzeLog(struct NTFSLogWalk *, struct NTFSLogAnalysis *);

struct NTFSLogTarget {
    uint64_t file;
    uint32_t attribute;
};

typedef int (*NTFSVisitLogUpdate)(void *, const struct NTFSLogTarget *,
                                  const struct NTFSLogRecord *, const struct NTFSLogUpdate *, int);

/* Where an appended write lands, as the records it replaces address it. */
struct NTFSLogWriteTarget {
    uint64_t vcn, lcn;
    uint16_t attribute, clusters;
    uint16_t record_offset, block_offset, block_sectors;
};

uint8_t *NTFSAppendLogWrite(struct NTFSLogAppend *, const struct NTFSLogWriteTarget *, uint32_t transaction,
                            uint64_t previous, unsigned offset, unsigned bytes, uint64_t *lsn);
int NTFSAppendLogForget(struct NTFSLogAppend *, uint32_t transaction, uint64_t previous, unsigned cluster_sectors);

/* Visit redo candidates and then undo candidates in transaction order. The
 * visitor must only prepare changes, because later records may fail checks. */
int NTFSVisitLogUpdates(struct NTFSLogWalk *, struct NTFSLogAnalysis *, NTFSVisitLogUpdate, void *,
                        struct NTFSLogAppend **);

#endif
