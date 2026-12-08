/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_plan.h"
#include "ntfs_record.h"

#define CLIENT_OPERATION 1u
#define CLIENT_CHECKPOINT 2u
#define REDO_IMPLICIT_ZEROS 4u
#define CHECKPOINT_BYTES 64u
#define UPDATE_HEADER_BYTES 32u
#define TABLE_HEADER_BYTES 24u
#define OPEN_ATTRIBUTE_BYTES 40u
#define LEGACY_OPEN_ATTRIBUTE_BYTES 44u
#define DIRTY_PAGE_BYTES 32u
#define TRANSACTION_BYTES 40u
enum TransactionState {
    TRANSACTION_ACTIVE = 1,
    TRANSACTION_PREPARED,
    TRANSACTION_COMMITTED
};

struct RestartTable {
    const uint8_t *entries;
    uint16_t bytes;
    uint16_t entries_count;
    uint16_t allocated;
};

struct Transaction {
    uint64_t last;
    uint64_t undo_head;
    uint32_t id;
    enum TransactionState state;
};

struct Transactions {
    struct Transaction *entries;
    unsigned count;
    unsigned capacity;
    unsigned limit;
};

struct DirtyCluster {
    uint64_t vcn;
    uint64_t lsn;
    uint64_t lcn;
    uint16_t attribute;
};

struct ReplayTables {
    struct NTFSLogTarget *attributes;
    struct DirtyCluster *dirty;
    uint64_t *undo;
    size_t dirty_count;
    size_t dirty_capacity;
    size_t undo_count;
    size_t undo_capacity;
    unsigned attribute_stride;
    size_t dirty_limit, undo_limit;
};

static void *GrowArray(void *array, size_t *capacity, size_t bytes, size_t limit)
{
    size_t count = *capacity ? *capacity * 2 : 64;
    void *allocated;

    if (count > SIZE_MAX / bytes || count > limit)
        return NULL;
    allocated = realloc(array, count * bytes);
    if (allocated)
        *capacity = count;
    return allocated;
}

static int IndexDirtyCluster(struct ReplayTables *tables, uint16_t id, uint64_t vcn,
                             uint64_t lsn, uint64_t lcn)
{
    if (!tables)
        return 1;
    if (tables->dirty_count == tables->dirty_capacity) {
        struct DirtyCluster *entries = GrowArray(tables->dirty, &tables->dirty_capacity,
                                                  sizeof(*entries), tables->dirty_limit);

        if (!entries)
            return 0;
        tables->dirty = entries;
    }
    tables->dirty[tables->dirty_count++] = (struct DirtyCluster){ vcn, lsn, lcn, id };
    return 1;
}

static int IndexAttribute(struct ReplayTables *tables, unsigned id, const uint8_t *entry,
                          int legacy)
{
    uint64_t reference = NTFSGet64(entry + (legacy ? 8 : 16));
    uint32_t type = NTFSGet32(entry + (legacy ? 28 : 8));
    struct NTFSLogTarget *target;

    if (!tables)
        return 1;
    if (id < TABLE_HEADER_BYTES || id > UINT16_MAX || id % tables->attribute_stride || !type)
        return 0;
    target = &tables->attributes[id / tables->attribute_stride];
    /* Later references would be ambiguous if two streams shared a slot. */
    if (target->attribute && (type != target->attribute || reference != target->file))
        return 0;
    *target = (struct NTFSLogTarget){ reference, type };
    return 1;
}

int NTFSLogUpdate(const struct NTFSLogRecord *record, struct NTFSLogUpdate *update)
{
    const uint8_t *body = record->data;
    uint32_t header, redo, undo;

    if (record->type != CLIENT_OPERATION || record->bytes < UPDATE_HEADER_BYTES)
        return 0;
    header = UPDATE_HEADER_BYTES + 8u * NTFSGet16(body + 14);
    if (header > record->bytes)
        return 0;

    update->redo = NTFSGet16(body);
    update->undo = NTFSGet16(body + 2);
    redo = NTFSGet16(body + 4);
    undo = NTFSGet16(body + 8);
    update->redo_bytes = NTFSGet16(body + 6);
    update->undo_bytes = NTFSGet16(body + 10);
    update->redo_data = update->undo_data = NULL;
    update->redo_present = 0;
    if (update->redo_bytes) {
        if (redo < header || redo > record->bytes)
            return 0;
        update->redo_present = record->bytes - redo < update->redo_bytes ?
            record->bytes - redo : update->redo_bytes;
        if (update->redo_present < update->redo_bytes &&
            (!(record->flags & REDO_IMPLICIT_ZEROS) ||
             (update->redo != NTFS_LOG_UPDATE_RESIDENT && update->redo != NTFS_LOG_ZERO_RECORD_TAIL)))
            return 0;
        update->redo_data = body + redo;
    }
    /* A compensation record uses UndoLength to carry an accounting value. */
    if (update->undo_bytes && update->undo != NTFS_LOG_COMPENSATION) {
        if (undo < header || undo > record->bytes || update->undo_bytes > record->bytes - undo)
            return 0;
        update->undo_data = body + undo;
    }
    return 1;
}

static int ReadTable(struct NTFSLogWalk *walk, uint64_t lsn, uint16_t operation, uint32_t bytes,
                     struct NTFSLogUpdate *update)
{
    struct NTFSLogRecord record;

    if (!lsn || !bytes || !NTFSReadLogRecord(walk, lsn, &record) ||
        !NTFSLogUpdate(&record, update) || update->redo != operation)
        return 0;
    return update->redo_present == bytes && update->redo_bytes == bytes;
}

static int DecodeTable(const struct NTFSLogUpdate *update, struct RestartTable *table)
{
    const uint8_t *body = update->redo_data;
    unsigned i, allocated = 0;

    if (update->redo_bytes < TABLE_HEADER_BYTES)
        return 0;
    table->bytes = NTFSGet16(body);
    table->entries_count = NTFSGet16(body + 2);
    table->allocated = NTFSGet16(body + 4);
    table->entries = body + TABLE_HEADER_BYTES;
    if (table->bytes < 4 ||
        table->entries_count > (update->redo_bytes - TABLE_HEADER_BYTES) / table->bytes)
        return 0;
    for (i = 0; i < table->entries_count; ++i)
        allocated += NTFSGet32(table->entries + i * table->bytes) == UINT32_MAX;
    return allocated == table->allocated;
}

static struct Transaction *FindTransaction(struct Transactions *transactions, uint32_t id)
{
    unsigned i;

    for (i = 0; i < transactions->count; ++i)
        if (transactions->entries[i].id == id)
            return &transactions->entries[i];
    return NULL;
}

static struct Transaction *AddTransaction(struct Transactions *transactions, uint32_t id)
{
    if (transactions->count == transactions->capacity) {
        unsigned capacity = transactions->capacity ? 2 * transactions->capacity : 16;
        struct Transaction *entries;

        /* Recovery analysis is optional. Bound memory and lookup cost. */
        if (capacity > transactions->limit)
            return NULL;
        entries = realloc(transactions->entries, capacity * sizeof(*entries));
        if (!entries)
            return NULL;
        transactions->entries = entries;
        transactions->capacity = capacity;
    }
    ++transactions->count;
    transactions->entries[transactions->count - 1] = (struct Transaction){ .id = id, .state = TRANSACTION_ACTIVE };
    return &transactions->entries[transactions->count - 1];
}

static int ReadCheckpoint(struct NTFSLogWalk *walk, struct NTFSLogAnalysis *analysis,
                          struct Transactions *transactions, struct ReplayTables *tables, int *legacy)
{
    struct NTFSLogRecord record;
    struct NTFSLogUpdate update;
    struct RestartTable table;
    uint64_t locations[4];
    uint32_t lengths[4];
    unsigned i, j, dirty_bytes, attribute_bytes;

    analysis->checkpoint = NTFSLogCheckpoint(walk);
    analysis->newest = NTFSLogNewest(walk);
    if (!NTFSReadLogRecord(walk, analysis->checkpoint, &record) || record.type != CLIENT_CHECKPOINT ||
        record.bytes < CHECKPOINT_BYTES || NTFSGet32(record.data) > 1 || NTFSGet32(record.data + 4))
        return 0;
    *legacy = NTFSGet32(record.data) == 0;
    dirty_bytes = DIRTY_PAGE_BYTES + (*legacy ? 4 : 0);
    attribute_bytes = *legacy ? LEGACY_OPEN_ATTRIBUTE_BYTES : OPEN_ATTRIBUTE_BYTES;
    if (tables) {
        tables->attribute_stride = *legacy ? 4 : 8;
        tables->attributes = calloc(UINT16_MAX / tables->attribute_stride + 1u, sizeof(*tables->attributes));
        if (!tables->attributes)
            return 0;
    }
    analysis->start = NTFSGet64(record.data + 8);
    if (!analysis->start)
        analysis->start = analysis->checkpoint;
    if (analysis->start > analysis->checkpoint)
        return 0;
    analysis->redo_start = analysis->start;
    for (i = 0; i < 4; ++i) {
        locations[i] = NTFSGet64(record.data + 16 + 8 * i);
        lengths[i] = NTFSGet32(record.data + 48 + 4 * i);
    }

    for (i = 0; i < 4; ++i) {
        if (!locations[i] && !lengths[i])
            continue;
        if (locations[i] >= analysis->checkpoint ||
            !ReadTable(walk, locations[i], NTFS_LOG_DUMP_ATTRIBUTES + i, lengths[i], &update))
            return 0;
        /* The name dump is a byte stream rather than a restart table. */
        if (i == 1)
            continue;
        if (!DecodeTable(&update, &table))
            return 0;
        if (i == 0 && table.bytes != attribute_bytes)
            return 0;
        if (i == 2 && table.bytes < dirty_bytes + 8)
            return 0;
        if (i == 3 && table.bytes < TRANSACTION_BYTES)
            return 0;
        for (j = 0; j < table.entries_count; ++j) {
            const uint8_t *entry = table.entries + j * table.bytes;

            if (NTFSGet32(entry) != UINT32_MAX)
                continue;
            if (i == 0) {
                unsigned id = TABLE_HEADER_BYTES + j * table.bytes;

                /* The old entry's word at +4 is a saved pointer. Its
                 * table position, like the modern entry, supplies the ID. */
                if (!IndexAttribute(tables, id, entry, *legacy))
                    return 0;
            } else if (i == 2) {
                uint64_t oldest = NTFSGet64(entry + dirty_bytes - 8);
                uint32_t clusters = NTFSGet32(entry + 12);
                uint32_t id = NTFSGet32(entry + 4), n;
                uint64_t vcn = NTFSGet64(entry + dirty_bytes - 16);

                if (!oldest || oldest >= analysis->checkpoint || !clusters ||
                    clusters > (table.bytes - dirty_bytes) / 8u ||
                    vcn > UINT64_MAX - (clusters - 1u) || id > UINT16_MAX)
                    return 0;
                for (n = 0; n < clusters && tables; ++n)
                    if (!IndexDirtyCluster(tables, id, vcn + n, oldest, NTFSGet64(entry + dirty_bytes + 8 * n)))
                        return 0;
                ++analysis->dirty_pages;
                if (oldest < analysis->redo_start)
                    analysis->redo_start = oldest;
            } else if (i == 3) {
                uint64_t last = NTFSGet64(entry + 16), undo = NTFSGet64(entry + 24);
                struct Transaction *transaction;

                if (entry[4] < TRANSACTION_ACTIVE || entry[4] > TRANSACTION_COMMITTED ||
                    !last || last >= analysis->checkpoint || undo > last)
                    return 0;
                transaction = AddTransaction(transactions, TABLE_HEADER_BYTES + j * table.bytes);
                if (!transaction)
                    return 0;
                transaction->state = entry[4];
                transaction->undo_head = undo;
                transaction->last = last;
            }
        }
    }
    return 1;
}

static int TrackTransaction(struct Transactions *transactions, const struct NTFSLogRecord *record,
                            const struct NTFSLogUpdate *update, int legacy)
{
    struct Transaction *transaction = FindTransaction(transactions, record->transaction);

    switch (update->redo) {
    case NTFS_LOG_FORGET:
        if (transaction && record->lsn >= transaction->last)
            *transaction = transactions->entries[--transactions->count];
        return 1;
    case NTFS_LOG_OPEN_ATTRIBUTE:
        if (update->redo_present < (legacy ? LEGACY_OPEN_ATTRIBUTE_BYTES : OPEN_ATTRIBUTE_BYTES))
            return 0;
        break;
    }
    if (update->redo >= NTFS_LOG_DUMP_ATTRIBUTES && update->redo <= NTFS_LOG_DUMP_TRANSACTIONS)
        return 1;
    if (!transaction)
        transaction = AddTransaction(transactions, record->transaction);
    if (!transaction)
        return 0;
    if (record->lsn <= transaction->last)
        return 1;
    transaction->last = record->lsn;
    if (transaction->state == TRANSACTION_COMMITTED)
        return update->redo == NTFS_LOG_COMMIT || update->redo == NTFS_LOG_NOOP;

    if (update->redo == NTFS_LOG_COMMIT) {
        transaction->state = TRANSACTION_COMMITTED;
    } else if (update->redo == NTFS_LOG_PREPARE) {
        transaction->state = TRANSACTION_PREPARED;
    }
    if (update->undo == NTFS_LOG_COMPENSATION || update->redo == NTFS_LOG_END_ACTION) {
        if (record->undo_next >= record->lsn)
            return 0;
        transaction->undo_head = record->undo_next;
    } else if (update->undo != NTFS_LOG_NOOP)
        transaction->undo_head = record->lsn;
    return 1;
}

static int CountUndo(struct NTFSLogWalk *walk, const struct Transactions *transactions,
                     struct NTFSLogAnalysis *analysis, struct ReplayTables *tables)
{
    unsigned i;

    for (i = 0; i < transactions->count; ++i) {
        const struct Transaction *transaction = &transactions->entries[i];
        uint64_t lsn = transaction->undo_head;
        int undo = 0;

        /* A prepared transaction with no recorded outcome requires
         * resolution before this volume can be recovered independently. */
        if (transaction->state == TRANSACTION_PREPARED)
            return 0;
        if (transaction->state == TRANSACTION_COMMITTED)
            continue;
        while (lsn) {
            struct NTFSLogRecord record;
            struct NTFSLogUpdate update;

            if (!NTFSReadLogRecord(walk, lsn, &record) ||
                record.transaction != transaction->id || !NTFSLogUpdate(&record, &update) ||
                record.undo_next >= lsn)
                return 0;
            if (update.undo != NTFS_LOG_NOOP && update.undo != NTFS_LOG_COMPENSATION) {
                if (tables) {
                    if (tables->undo_count == tables->undo_capacity) {
                        uint64_t *entries = GrowArray(tables->undo, &tables->undo_capacity,
                                                      sizeof(*entries), tables->undo_limit);

                        if (!entries)
                            return 0;
                        tables->undo = entries;
                    }
                    tables->undo[tables->undo_count++] = record.lsn;
                }
                ++analysis->undo_records;
                undo = 1;
            }
            lsn = record.undo_next;
        }
        analysis->transactions += undo;
    }
    return 1;
}

static int AnalyzeLog(struct NTFSLogWalk *walk, struct NTFSLogAnalysis *analysis,
                      struct ReplayTables *tables)
{
    struct NTFSLogAnalysis result = {0};
    const struct NTFSLogLimits *limits = NTFSLogWalkLimits(walk);
    struct Transactions transactions = { .limit = limits ? limits->transactions : 4096 };
    uint64_t lsn;
    int ok = 0, legacy;

    if (!ReadCheckpoint(walk, &result, &transactions, tables, &legacy))
        goto done;

    lsn = result.redo_start;
    for (;;) {
        struct NTFSLogRecord record;
        struct NTFSLogUpdate update;

        if (!NTFSReadLogRecord(walk, lsn, &record))
            goto done;
        if (record.type == CLIENT_OPERATION) {
            if (!NTFSLogUpdate(&record, &update) ||
                (lsn >= result.start && !TrackTransaction(&transactions, &record, &update, legacy)))
                goto done;
            if (tables && lsn >= result.start) {
                uint16_t id = NTFSGet16(record.data + 12);
                uint16_t clusters = NTFSGet16(record.data + 14);
                uint64_t vcn = NTFSGet64(record.data + 24);
                unsigned n;

                if (update.redo == NTFS_LOG_OPEN_ATTRIBUTE) {
                    if (!IndexAttribute(tables, id, update.redo_data, legacy))
                        goto done;
                } else if (clusters) {
                    if (vcn > UINT64_MAX - (clusters - 1u))
                        goto done;
                    for (n = 0; n < clusters; ++n)
                        if (!IndexDirtyCluster(tables, id, vcn + n, lsn, NTFSGet64(record.data + 32 + 8 * n)))
                            goto done;
                }
            }
        } else if (record.type != CLIENT_CHECKPOINT || record.bytes < CHECKPOINT_BYTES) {
            goto done;
        }
        ++result.records;
        if (lsn == result.newest) {
            result.newest_bytes = record.bytes;
            break;
        }
        lsn = record.next;
    }
    if (!CountUndo(walk, &transactions, &result, tables))
        goto done;

    *analysis = result;
    ok = 1;

done:
    free(transactions.entries);
    return ok;
}


int NTFSAnalyzeLog(struct NTFSLogWalk *walk, struct NTFSLogAnalysis *analysis)
{
    return AnalyzeLog(walk, analysis, NULL);
}

static int CompareDirtyKey(const void *a, const void *b)
{
    const struct DirtyCluster *x = a, *y = b;

    if (x->attribute != y->attribute)
        return (int)x->attribute - y->attribute;
    return (x->vcn > y->vcn) - (x->vcn < y->vcn);
}

static int CompareDirty(const void *a, const void *b)
{
    const struct DirtyCluster *x = a, *y = b;
    int key = CompareDirtyKey(a, b);

    return key ? key : (x->lsn > y->lsn) - (x->lsn < y->lsn);
}

static int CompareUndo(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

    return (x < y) - (x > y);
}

static int MergeDirtyClusters(struct ReplayTables *tables)
{
    size_t read, used = 0;

    if (tables->dirty_count > 1)
        qsort(tables->dirty, tables->dirty_count, sizeof(*tables->dirty), CompareDirty);
    for (read = 0; read < tables->dirty_count; ++read) {
        const struct DirtyCluster *entry = &tables->dirty[read];

        if (used && !CompareDirtyKey(entry, &tables->dirty[used - 1])) {
            struct DirtyCluster *first = &tables->dirty[used - 1];

            if (first->lcn && entry->lcn && first->lcn != entry->lcn)
                return 0;
            if (!first->lcn)
                first->lcn = entry->lcn;
        } else {
            tables->dirty[used++] = *entry;
        }
    }
    tables->dirty_count = used;
    return 1;
}

static const struct DirtyCluster *FindDirty(const struct ReplayTables *tables,
                                            uint16_t id, uint64_t vcn)
{
    const struct DirtyCluster key = { .vcn = vcn, .attribute = id };

    if (!tables->dirty_count)
        return NULL;
    return bsearch(&key, tables->dirty, tables->dirty_count, sizeof(*tables->dirty), CompareDirtyKey);
}

static int VisitUpdate(const struct ReplayTables *tables, const struct NTFSLogRecord *record,
                       int undo, NTFSVisitLogUpdate visit, void *context)
{
    struct NTFSLogUpdate update;
    uint16_t id, clusters, operation;
    uint64_t vcn;
    const struct DirtyCluster *dirty;
    unsigned n;
    int should_apply = undo;

    if (record->type == CLIENT_CHECKPOINT)
        return 1;
    if (!NTFSLogUpdate(record, &update))
        return 0;
    operation = undo ? update.undo : update.redo;
    if (operation == NTFS_LOG_NOOP || operation == NTFS_LOG_COMPENSATION ||
        (operation >= NTFS_LOG_END_ACTION && operation <= NTFS_LOG_DUMP_TRANSACTIONS))
        return 1;
    if (operation > NTFS_LOG_ZERO_RECORD_TAIL || operation == 0x04 || operation == 0x0a ||
        operation == 0x17 || operation == 0x23 || operation == 0x24)
        return 0;
    id = NTFSGet16(record->data + 12);
    clusters = NTFSGet16(record->data + 14);
    vcn = NTFSGet64(record->data + 24);
    if (!clusters || vcn > UINT64_MAX - (clusters - 1u))
        return 0;
    for (n = 0; n < clusters; ++n) {
        dirty = FindDirty(tables, id, vcn + n);
        if (dirty && dirty->lsn <= record->lsn) {
            if (dirty->lcn && NTFSGet64(record->data + 32 + 8 * n) != dirty->lcn)
                return 0;
            should_apply = 1;
        }
    }
    if (!should_apply)
        return 1;
    if (id % tables->attribute_stride || !tables->attributes[id / tables->attribute_stride].attribute)
        return 0;
    return visit(context, &tables->attributes[id / tables->attribute_stride], record, &update, undo);
}

int NTFSVisitLogUpdates(struct NTFSLogWalk *walk, struct NTFSLogAnalysis *analysis,
                        NTFSVisitLogUpdate visit, void *context)
{
    const struct NTFSLogLimits *limits = NTFSLogWalkLimits(walk);
    struct ReplayTables tables = {
        .dirty_limit = limits ? limits->dirty_clusters : 1048576,
        .undo_limit = limits ? limits->undo_records : 1048576
    };
    uint64_t lsn;
    size_t i;
    int ok = 0;

    if (!AnalyzeLog(walk, analysis, &tables) ||
        !MergeDirtyClusters(&tables))
        goto done;
    lsn = analysis->redo_start;
    for (;;) {
        struct NTFSLogRecord record;

        if (!NTFSReadLogRecord(walk, lsn, &record) || !VisitUpdate(&tables, &record, 0, visit, context))
            goto done;
        if (lsn == analysis->newest)
            break;
        lsn = record.next;
    }
    if (tables.undo_count > 1)
        qsort(tables.undo, tables.undo_count, sizeof(*tables.undo), CompareUndo);
    for (i = 0; i < tables.undo_count; ++i) {
        struct NTFSLogRecord record;

        if (!NTFSReadLogRecord(walk, tables.undo[i], &record) ||
            !VisitUpdate(&tables, &record, 1, visit, context))
            goto done;
    }
    ok = 1;
done:
    free(tables.undo);
    free(tables.dirty);
    free(tables.attributes);
    return ok;
}
