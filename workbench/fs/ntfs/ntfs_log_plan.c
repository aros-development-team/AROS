/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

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
#define COMPENSATION_PROOF_BYTES 1024u
#define COMPENSATION_SAVED_BYTES (256u * 1024)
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
    unsigned table_bytes;
};

struct DirtyCluster {
    uint64_t vcn;
    uint64_t lsn;
    uint64_t lcn;
    uint16_t attribute;
};

struct CompensationRecord {
    uint64_t lsn, original;
    struct NTFSLogRecord *saved;
};

struct UndoRecord {
    uint64_t lsn;
    unsigned transaction;
};
struct UndoHead {
    uint64_t previous, next;
};

struct AppendBudget {
    size_t source_bytes, dirty_clusters;
};
struct ReplayTables {
    struct NTFSLogTarget *attributes;
    uint64_t oldest_table;
    struct DirtyCluster *dirty;
    struct UndoRecord *undo;
    struct UndoHead *undo_heads;
    int plan_append;
    struct CompensationRecord *compensations;
    size_t compensation_count, compensation_capacity, compensation_limit;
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
    update->compensation = NULL;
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
        if (tables && (!tables->oldest_table || locations[i] < tables->oldest_table))
            tables->oldest_table = locations[i];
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
        if (i == 3)
            transactions->table_bytes = table.bytes;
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

static int StructuralOperation(unsigned operation)
{
    return operation == NTFS_LOG_CREATE_ATTRIBUTE || operation == NTFS_LOG_DELETE_ATTRIBUTE ||
        (operation >= NTFS_LOG_INSERT_ROOT_ENTRY && operation <= NTFS_LOG_DELETE_INDEX_ENTRY);
}

/* Collect only records that the redo pass might need to retain. A
 * failed allocation leaves the page-local compensation check available. */
static void IndexCompensation(struct ReplayTables *tables, uint64_t lsn, uint64_t original)
{
    struct CompensationRecord *entry;

    if (!tables || !original || original >= lsn || tables->compensation_count == tables->compensation_limit)
        return;
    if (tables->compensation_count == tables->compensation_capacity) {
        struct CompensationRecord *entries = GrowArray(tables->compensations, &tables->compensation_capacity,
                                                         sizeof(*entries), tables->compensation_limit);

        if (!entries)
            return;
        tables->compensations = entries;
    }
    entry = &tables->compensations[tables->compensation_count++];
    *entry = (struct CompensationRecord){ .lsn = lsn, .original = original };
}

static int TrackTransaction(struct Transactions *transactions, const struct NTFSLogRecord *record,
                            const struct NTFSLogUpdate *update, int legacy, struct ReplayTables *tables)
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
    if (transaction->state == TRANSACTION_ACTIVE && update->undo == NTFS_LOG_COMPENSATION &&
        record->previous == transaction->last && StructuralOperation(update->redo) &&
        record->bytes <= COMPENSATION_PROOF_BYTES)
        IndexCompensation(tables, record->lsn, transaction->undo_head);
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

    /* The ordinary replay remains available if planning cannot allocate. */
    if (tables && tables->plan_append && transactions->count)
        tables->undo_heads = calloc(transactions->count, sizeof(*tables->undo_heads));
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
        if (tables && tables->undo_heads)
            tables->undo_heads[i] = (struct UndoHead){ transaction->last, lsn };
        while (lsn) {
            struct NTFSLogRecord record;
            struct NTFSLogUpdate update;

            if (!NTFSReadLogRecord(walk, lsn, &record) ||
                record.transaction != transaction->id || !NTFSLogUpdate(&record, &update) ||
                record.undo_next >= lsn)
                return 0;
            /* A nonresident write with no undo bytes has nothing to undo. */
            if (update.undo != NTFS_LOG_NOOP && update.undo != NTFS_LOG_COMPENSATION &&
                (update.undo != NTFS_LOG_UPDATE_NONRESIDENT || update.undo_bytes)) {
                if (tables) {
                    if (tables->undo_count == tables->undo_capacity) {
                        struct UndoRecord *entries = GrowArray(tables->undo, &tables->undo_capacity,
                                                      sizeof(*entries), tables->undo_limit);

                        if (!entries)
                            return 0;
                        tables->undo = entries;
                    }
                    tables->undo[tables->undo_count++] = (struct UndoRecord){ record.lsn, i };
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
    unsigned slot;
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
                (lsn >= result.start && !TrackTransaction(&transactions, &record, &update, legacy, tables)))
                goto done;
            if (lsn == result.newest)
                result.newest_compensation = update.undo == NTFS_LOG_COMPENSATION && StructuralOperation(update.redo);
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
    /* A transaction table slot that no record still holds. Both replays
     * allocate a transaction at the slot its first record names, as they
     * do for transactions begun after the checkpoint. */
    if (!transactions.table_bytes)
        transactions.table_bytes = TRANSACTION_BYTES;
    for (slot = 0; slot <= transactions.count; ++slot) {
        uint32_t id = TABLE_HEADER_BYTES + slot * transactions.table_bytes;

        if (!FindTransaction(&transactions, id)) {
            result.free_transaction = id;
            break;
        }
    }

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
    const struct UndoRecord *x = a, *y = b;

    return (x->lsn < y->lsn) - (x->lsn > y->lsn);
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

static int MatchCompensation(const struct NTFSLogRecord *original, const struct NTFSLogRecord *record,
                             const struct NTFSLogUpdate *update, struct NTFSLogCompensation *proof)
{
    struct NTFSLogUpdate earlier;
    uint16_t clusters = NTFSGet16(record->data + 14);

    if (original->transaction != record->transaction || !NTFSLogUpdate(original, &earlier) ||
        update->redo_present != update->redo_bytes ||
        original->undo_next != record->undo_next || original->undo_next >= original->lsn ||
        earlier.undo != update->redo || earlier.redo_present != earlier.redo_bytes ||
        earlier.undo_bytes != update->redo_bytes || NTFSGet16(original->data + 14) != clusters ||
        memcmp(original->data + 12, record->data + 12, UPDATE_HEADER_BYTES - 12 + 8u * clusters) ||
        (earlier.undo_bytes && memcmp(earlier.undo_data, update->redo_data, earlier.undo_bytes)))
        return 0;
    *proof = (struct NTFSLogCompensation){ original->lsn, earlier.redo_data, earlier.redo, earlier.redo_bytes };
    return 1;
}

static int ReadCachedCompensation(struct NTFSLogWalk *walk, const struct NTFSLogRecord *record,
                                  const struct NTFSLogUpdate *update, struct NTFSLogCompensation *proof)
{
    struct NTFSLogRecord original;
    struct NTFSLogUpdate earlier;
    uint64_t lsn = record->previous;

    if (!lsn || lsn >= record->lsn || !NTFSReadCachedLogRecord(walk, lsn, &original) ||
        original.transaction != record->transaction || !NTFSLogUpdate(&original, &earlier))
        return 0;
    if (earlier.undo == NTFS_LOG_COMPENSATION || earlier.redo == NTFS_LOG_END_ACTION) {
        uint64_t next = original.undo_next;

        if (!next || next >= lsn || !NTFSReadCachedLogRecord(walk, next, &original))
            return 0;
    }
    return MatchCompensation(&original, record, update, proof);
}

static int CompareCompensationSource(const void *a, const void *b)
{
    const struct CompensationRecord *left = *(struct CompensationRecord *const *)a;
    const struct CompensationRecord *right = *(struct CompensationRecord *const *)b;
    uint64_t x = left->original, y = right->original;

    return (x > y) - (x < y);
}

static struct CompensationRecord **OrderCompensationSources(struct ReplayTables *tables)
{
    struct CompensationRecord **sources;
    size_t i;

    if (!tables->compensation_count)
        return NULL;
    sources = malloc(tables->compensation_count * sizeof(*sources));
    if (!sources)
        return NULL;
    for (i = 0; i < tables->compensation_count; ++i)
        sources[i] = &tables->compensations[i];
    qsort(sources, tables->compensation_count, sizeof(*sources), CompareCompensationSource);
    return sources;
}

static void SaveCompensationSource(struct CompensationRecord *entry, const struct NTFSLogRecord *record,
                                   size_t *saved_bytes)
{
    size_t bytes = sizeof(*record) + record->bytes;
    uint8_t *body;

    if (record->bytes > COMPENSATION_PROOF_BYTES || bytes > COMPENSATION_SAVED_BYTES - *saved_bytes)
        return;
    entry->saved = malloc(bytes);
    if (!entry->saved)
        return;
    *entry->saved = *record;
    body = (uint8_t *)(entry->saved + 1);
    memcpy(body, record->data, record->bytes);
    entry->saved->data = body;
    *saved_bytes += bytes;
}

static void ReleaseCompensationSource(struct CompensationRecord *entry, size_t *saved_bytes)
{
    if (!entry->saved)
        return;
    *saved_bytes -= sizeof(*entry->saved) + entry->saved->bytes;
    free(entry->saved);
    entry->saved = NULL;
}

static int VisitCompensation(struct NTFSLogWalk *walk, const struct NTFSLogTarget *target,
                             const struct NTFSLogRecord *record, const struct NTFSLogRecord *original,
                             NTFSVisitLogUpdate visit, void *context)
{
    uint8_t body[COMPENSATION_PROOF_BYTES];
    struct NTFSLogRecord saved = *record;
    struct NTFSLogUpdate update;
    struct NTFSLogCompensation proof;

    /* The journal reader shares its record buffer across lookups.
     * Keep the compensation record while inspecting its predecessor. */
    memcpy(body, record->data, record->bytes);
    saved.data = body;
    if (!NTFSLogUpdate(&saved, &update))
        return 0;
    if (((original && MatchCompensation(original, &saved, &update, &proof)) ||
         ReadCachedCompensation(walk, &saved, &update, &proof)) && proof.bytes <= sizeof(body) - saved.bytes) {
        if (proof.bytes) {
            memcpy(body + saved.bytes, proof.inverse, proof.bytes);
            proof.inverse = body + saved.bytes;
        }
        update.compensation = &proof;
    }
    return visit(context, target, &saved, &update, 0);
}

static int VisitUpdate(struct NTFSLogWalk *walk, const struct ReplayTables *tables,
                       const struct NTFSLogRecord *record, const struct NTFSLogRecord *original, int undo,
                       NTFSVisitLogUpdate visit, void *context)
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
    if (!undo && NTFSLogWalkLimits(walk) && update.undo == NTFS_LOG_COMPENSATION &&
        StructuralOperation(operation) && record->bytes <= COMPENSATION_PROOF_BYTES)
        return VisitCompensation(walk, &tables->attributes[id / tables->attribute_stride], record, original,
                                 visit, context);
    return visit(context, &tables->attributes[id / tables->attribute_stride], record, &update, undo);
}

static int AppendCompensation(struct NTFSLogAppend *append, const struct NTFSLogRecord *original,
                              struct UndoHead *head, struct AppendBudget *budget)
{
    struct NTFSLogUpdate update;
    unsigned clusters, header_bytes, bytes;
    size_t source_bytes = sizeof(*original) + original->bytes;
    uint8_t *header, *body;
    uint64_t lsn;

    if (!head->previous || head->next != original->lsn || !NTFSLogUpdate(original, &update) ||
        !StructuralOperation(update.redo) || !StructuralOperation(update.undo) ||
        update.redo_present != update.redo_bytes)
        return 0;

    clusters = NTFSGet16(original->data + 14);
    header_bytes = UPDATE_HEADER_BYTES + 8u * clusters;
    bytes = header_bytes + update.undo_bytes;
    /* A retry adds the new CLR to the dirty-cluster scan and must be
     * able to retain its original record for the inverse edit proof. */
    if (bytes + update.redo_bytes > COMPENSATION_PROOF_BYTES ||
        source_bytes > budget->source_bytes || clusters > budget->dirty_clusters ||
        !(header = NTFSAddLogAppendRecord(append, bytes, &lsn)))
        return 0;

    NTFSPut64(header + 8, head->previous);
    NTFSPut64(header + 16, original->undo_next);
    NTFSPut32(header + 36, original->transaction);
    if (!update.undo_bytes)
        NTFSPut16(header + 40, REDO_IMPLICIT_ZEROS);

    body = header + append->header_bytes;
    NTFSPut16(body, update.undo);
    NTFSPut16(body + 2, NTFS_LOG_COMPENSATION);
    NTFSPut16(body + 4, header_bytes);
    NTFSPut16(body + 6, update.undo_bytes);
    /* In a Windows compensation record UndoLength accounts for
     * the original redo payload. There is no undo payload here. */
    NTFSPut16(body + 8, bytes);
    NTFSPut16(body + 10, update.redo_bytes);
    memcpy(body + 12, original->data + 12, header_bytes - 12);
    if (update.undo_bytes)
        memcpy(body + header_bytes, update.undo_data, update.undo_bytes);
    budget->source_bytes -= source_bytes;
    budget->dirty_clusters -= clusters;
    head->previous = lsn;
    head->next = original->undo_next;
    return 1;
}

/* A write of whole sectors of a FILE or INDX block. Both replays copy
 * the bytes, so a later interruption repeats them. Windows refuses this
 * operation with no undo operation, so the undo names the same one with
 * no bytes, and undoing an unfinished write changes nothing. */
uint8_t *NTFSAppendLogWrite(struct NTFSLogAppend *append, const struct NTFSLogWriteTarget *target,
                            uint32_t transaction, uint64_t previous, unsigned offset, unsigned bytes,
                            uint64_t *lsn)
{
    unsigned header_bytes = UPDATE_HEADER_BYTES + 8u * target->clusters, i;
    uint8_t *header, *body;

    if (!target->clusters || target->record_offset + offset > UINT16_MAX ||
        header_bytes + bytes > UINT16_MAX ||
        !(header = NTFSAddLogAppendRecord(append, header_bytes + bytes, lsn)))
        return NULL;
    NTFSPut64(header + 8, previous);
    NTFSPut32(header + 36, transaction);
    body = header + append->header_bytes;
    NTFSPut16(body, NTFS_LOG_UPDATE_NONRESIDENT);
    NTFSPut16(body + 2, NTFS_LOG_UPDATE_NONRESIDENT);
    NTFSPut16(body + 4, header_bytes);
    NTFSPut16(body + 6, bytes);
    NTFSPut16(body + 8, header_bytes + bytes);
    NTFSPut16(body + 12, target->attribute);
    NTFSPut16(body + 14, target->clusters);
    NTFSPut16(body + 16, target->record_offset + offset);
    NTFSPut16(body + 20, target->block_offset);
    NTFSPut16(body + 22, target->block_sectors);
    NTFSPut64(body + 24, target->vcn);
    for (i = 0; i < target->clusters; ++i)
        NTFSPut64(body + 32 + 8 * i, target->lcn + i);
    return body + header_bytes;
}

/* End the transaction as the native writer does. */
int NTFSAppendLogForget(struct NTFSLogAppend *append, uint32_t transaction, uint64_t previous,
                        unsigned cluster_sectors)
{
    const unsigned bytes = UPDATE_HEADER_BYTES + 8u;
    uint8_t *header, *body;
    uint64_t lsn;

    if (!(header = NTFSAddLogAppendRecord(append, bytes, &lsn)))
        return 0;
    NTFSPut64(header + 8, previous);
    NTFSPut32(header + 36, transaction);
    NTFSPut16(header + 40, 2);
    body = header + append->header_bytes;
    NTFSPut16(body, NTFS_LOG_FORGET);
    NTFSPut16(body + 2, NTFS_LOG_COMPENSATION);
    NTFSPut16(body + 4, bytes);
    NTFSPut16(body + 8, bytes);
    NTFSPut16(body + 12, 24);
    NTFSPut16(body + 20, cluster_sectors);
    NTFSPut64(body + 32, UINT64_MAX);
    return 1;
}

int NTFSVisitLogUpdates(struct NTFSLogWalk *walk, struct NTFSLogAnalysis *analysis,
                        NTFSVisitLogUpdate visit, void *context, struct NTFSLogAppend **append)
{
    const struct NTFSLogLimits *limits = NTFSLogWalkLimits(walk);
    struct ReplayTables tables = {
        .dirty_limit = limits ? limits->dirty_clusters : 1048576,
        .undo_limit = limits ? limits->undo_records : 1048576,
        .compensation_limit = limits ? limits->compensation_records : 0,
        .plan_append = append != NULL
    };
    struct CompensationRecord **sources = NULL;
    struct NTFSLogAppend *pending = NULL;
    struct AppendBudget budget = { .source_bytes = COMPENSATION_SAVED_BYTES };
    uint64_t lsn, prior = 0, oldest;
    size_t i, source = 0, compensation = 0, saved_bytes = 0;
    int ok = 0, compensate = 0;

    if (!AnalyzeLog(walk, analysis, &tables))
        goto done;
    budget.dirty_clusters = tables.dirty_limit - tables.dirty_count;
    if (!MergeDirtyClusters(&tables))
        goto done;
    oldest = analysis->redo_start;
    if (tables.oldest_table && tables.oldest_table < oldest)
        oldest = tables.oldest_table;
    for (i = 0; i < tables.undo_count; ++i)
        if (tables.undo[i].lsn < oldest)
            oldest = tables.undo[i].lsn;
    /* Use source order to retain original records on the redo walk.
     * The compensation table itself remains in journal order. */
    sources = OrderCompensationSources(&tables);
    lsn = analysis->redo_start;
    for (;;) {
        struct NTFSLogRecord record;
        struct CompensationRecord *entry = NULL;

        if (!NTFSReadLogRecord(walk, lsn, &record))
            goto done;
        while (compensation < tables.compensation_count && tables.compensations[compensation].lsn < lsn)
            ReleaseCompensationSource(&tables.compensations[compensation++], &saved_bytes);
        while (sources && source < tables.compensation_count && sources[source]->original <= lsn) {
            if (sources[source]->original == lsn) {
                size_t bytes = sizeof(record) + record.bytes;

                SaveCompensationSource(sources[source], &record, &saved_bytes);
                budget.source_bytes -= bytes <= budget.source_bytes ? bytes : budget.source_bytes;
            }
            ++source;
        }
        if (compensation < tables.compensation_count && tables.compensations[compensation].lsn == lsn)
            entry = &tables.compensations[compensation++];
        record.prior_redo = prior;
        if (lsn == analysis->newest && append) {
            pending = NTFSStartLogAppend(walk, &record, oldest);
            compensate = tables.undo_heads &&
                tables.undo_count <= tables.compensation_limit - tables.compensation_count &&
                (!tables.compensation_count || sources);
        }
        if (!VisitUpdate(walk, &tables, &record, entry ? entry->saved : NULL, 0, visit, context))
            goto done;
        if (entry)
            ReleaseCompensationSource(entry, &saved_bytes);
        if (lsn == analysis->newest)
            break;
        prior = lsn;
        lsn = record.next;
    }
    if (tables.undo_count > 1)
        qsort(tables.undo, tables.undo_count, sizeof(*tables.undo), CompareUndo);
    for (i = 0; i < tables.undo_count; ++i) {
        struct NTFSLogRecord record;

        if (!NTFSReadLogRecord(walk, tables.undo[i].lsn, &record) ||
            !VisitUpdate(walk, &tables, &record, NULL, 1, visit, context))
            goto done;
        if (pending && compensate && !AppendCompensation(pending, &record,
                                                         &tables.undo_heads[tables.undo[i].transaction], &budget)) {
            /* Keep the reserved pages for other records. */
            NTFSClearLogAppend(pending);
            compensate = 0;
        }
    }
    analysis->compensated = !tables.undo_count || (pending && compensate);
    /* The caller may add records before it finishes the append. */
    if (pending) {
        *append = pending;
        pending = NULL;
    }
    ok = 1;
done:
    NTFSFreeLogAppend(pending);
    for (i = 0; i < tables.compensation_count; ++i)
        free(tables.compensations[i].saved);
    free(sources);
    free(tables.compensations);
    free(tables.undo_heads);
    free(tables.undo);
    free(tables.dirty);
    free(tables.attributes);
    return ok;
}
