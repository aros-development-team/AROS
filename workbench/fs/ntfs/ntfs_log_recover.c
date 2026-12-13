/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_image.h"
#include "ntfs_log_patch.h"
#include "ntfs_log_write.h"
#include "ntfs_record.h"

#define RECOVERY_FILE_BYTES 1024u
#define FIRST_USER_FILE_RECORD 24u
#define ROOT_DIRECTORY_RECORD 5u
#define VOLUME_BITMAP_RECORD 6u

enum Kind { RAW, FILE_RECORD, INDEX_RECORD };

struct StructuralEdit {
    uint64_t lsn;
    unsigned previous; /* one-based index of the previous unmatched edit */
};

struct StructuralEdits {
    uint64_t prior_redo;
    uint32_t tx;
    unsigned count, capacity;
    unsigned active, undo_from; /* one-based indices in the redo sequence */
    unsigned index_offset;
    int file_name;
    struct StructuralEdit records[];
};

struct Block {
    uint64_t at;
    uint64_t vbo;
    struct NTFSLogTarget target;
    uint32_t bytes;
    enum Kind kind;
    int valid;
    int changed;
    int restored_create; /* data holds the protected inactive slot, or zeroes */
    int reparse_index_image;
    enum NTFSLogPatchShape replay_shape;
    unsigned highest_attribute_offset;
    unsigned moving_attribute_offset;
    uint64_t first_patch_lsn;
    uint64_t observed_lsn;
    uint64_t create_parent; /* set after both raw FILE images prove the home sectors */
    struct StructuralEdits *structure;
    uint8_t *bitmap_logged;
    uint8_t data[];
};

struct NTFSLogReplay {
    struct Block **blocks;
    unsigned blocks_count;
    unsigned blocks_capacity;
    unsigned blocks_limit;
    unsigned structural_count, structural_limit, structural_undone;
    int try_in_place;
    const struct NTFSLogGeometry *geometry;
    const struct NTFSLogImage *image;
    uint64_t newest;
    uint32_t newest_bytes;
    struct NTFSLogTailRepair *tail;
    struct NTFSLogAppend *append;
    int newest_compensation;
    uint64_t applied[2];
};

struct RecoveryView {
    const struct NTFSLogSource *source;
    const struct NTFSLogReplay *replay;
};

static void SetHomeProtection(uint8_t *, unsigned, unsigned, uint16_t, uint64_t);

static const char *BlockMagic(enum Kind kind)
{
    return kind == FILE_RECORD ? "FILE" : "INDX";
}

static unsigned FindBlock(const struct NTFSLogReplay *replay, uint64_t at)
{
    unsigned high = replay->blocks_count, low = 0;

    while (low < high) {
        unsigned mid = low + (high - low) / 2;

        if (replay->blocks[mid]->at < at)
            low = mid + 1;
        else
            high = mid;
    }
    return low;
}

static struct Block *LoadBlock(struct NTFSLogReplay *replay, uint64_t at, uint64_t vbo,
                               uint32_t bytes, enum Kind kind, const struct NTFSLogTarget *target)
{
    unsigned low = FindBlock(replay, at);
    struct Block *block;

    if (low < replay->blocks_count && replay->blocks[low]->at == at) {
        block = replay->blocks[low];
        return block->bytes == bytes && block->kind == kind && block->vbo == vbo &&
            block->target.file == target->file && block->target.attribute == target->attribute ? block : NULL;
    }
    if (!NTFSLogImageRange(replay->image, at, bytes) || (low && replay->blocks[low - 1]->at + replay->blocks[low - 1]->bytes > at) ||
        (low < replay->blocks_count && at + bytes > replay->blocks[low]->at))
        return NULL;
    if (replay->blocks_count == replay->blocks_capacity) {
        unsigned capacity = replay->blocks_capacity ? replay->blocks_capacity * 2 : 128;
        struct Block **blocks;

        if (capacity > replay->blocks_limit)
            return NULL;
        blocks = realloc(replay->blocks, capacity * sizeof(*blocks));
        if (!blocks)
            return NULL;
        replay->blocks = blocks;
        replay->blocks_capacity = capacity;
    }
    block = malloc(sizeof(*block) + bytes);
    if (!block)
        return NULL;
    *block = (struct Block){
        .at = at, .vbo = vbo, .target = *target, .bytes = bytes, .kind = kind,
        .replay_shape = replay->try_in_place && (kind == INDEX_RECORD ||
            (kind == FILE_RECORD && vbo / RECOVERY_FILE_BYTES >= FIRST_USER_FILE_RECORD)) ?
            NTFS_LOG_PATCH_FIXED : NTFS_LOG_PATCH_UNSAFE
    };
    if (!NTFSLogImageRead(replay->image, at, block->data, bytes)) {
        free(block);
        return NULL;
    }
    block->valid = kind == RAW || NTFSDecodeRecord(block->data, bytes, BlockMagic(kind)) == NTFS_RECORD_OK;
    memmove(replay->blocks + low + 1, replay->blocks + low,
            (replay->blocks_count - low) * sizeof(*replay->blocks));
    replay->blocks[low] = block;
    ++replay->blocks_count;
    return block;
}

static int OperationKind(unsigned op, const struct NTFSLogTarget *target, enum Kind *kind)
{
    int mft = (target->file & 0xffffffffffffULL) == 0 && target->attribute == 0x80;

    switch (op) {
    case NTFS_LOG_INITIALIZE_FILE:
    case NTFS_LOG_DEALLOCATE_FILE:
    case NTFS_LOG_CREATE_ATTRIBUTE:
    case NTFS_LOG_DELETE_ATTRIBUTE:
    case NTFS_LOG_UPDATE_RESIDENT:
    case NTFS_LOG_UPDATE_MAPPING:
    case NTFS_LOG_UPDATE_SIZES:
    case NTFS_LOG_INSERT_ROOT_ENTRY:
    case NTFS_LOG_DELETE_ROOT_ENTRY:
    case NTFS_LOG_SET_ROOT_CHILD:
    case NTFS_LOG_UPDATE_ROOT_NAME:
    case NTFS_LOG_UPDATE_ROOT_DATA:
    case NTFS_LOG_ZERO_RECORD_TAIL:
        *kind = FILE_RECORD;
        return mft;
    case NTFS_LOG_INSERT_INDEX_ENTRY:
    case NTFS_LOG_DELETE_INDEX_ENTRY:
    case NTFS_LOG_WRITE_INDEX_TAIL:
    case NTFS_LOG_SET_INDEX_CHILD:
    case NTFS_LOG_UPDATE_INDEX_NAME:
    case NTFS_LOG_UPDATE_INDEX_DATA:
        *kind = INDEX_RECORD;
        return target->attribute == 0xa0;
    case NTFS_LOG_UPDATE_NONRESIDENT:
        *kind = mft ? FILE_RECORD : target->attribute == 0xa0 ? INDEX_RECORD : RAW;
        return 1;
    case NTFS_LOG_SET_BITS:
    case NTFS_LOG_CLEAR_BITS:
        *kind = RAW;
        return !mft && (target->attribute == 0x80 || target->attribute == 0xb0);
    default:
        return 0;
    }
}

static int PatchRaw(struct NTFSLogReplay *replay, const uint8_t *lcns, unsigned count, unsigned at, uint64_t virtual_base,
                     const struct NTFSLogPatch *patch, const struct NTFSLogTarget *target)
{
    uint64_t start = at, end;
    uint64_t first = 0, bits_end = 0;
    int bitmap = patch->operation != NTFS_LOG_UPDATE_NONRESIDENT;
    int repeatable = bitmap && !patch->record_offset && !patch->attribute_offset;

    if (bitmap) {
        if (patch->bytes != 8)
            return 0;
        first = NTFSGet32(patch->data);
        bits_end = first + NTFSGet32(patch->data + 4);
        start += first / 8;
        end = at + (bits_end + 7) / 8;
    } else {
        start += patch->record_offset + patch->attribute_offset;
        end = start + patch->bytes;
    }
    if (end > (uint64_t)replay->geometry->cluster_bytes * count)
        return 0;
    while (start < end) {
        unsigned within = start % replay->geometry->cluster_bytes;
        unsigned part = replay->geometry->cluster_bytes - within;
        uint64_t lcn = NTFSGet64(lcns + 8 * (start / replay->geometry->cluster_bytes));
        struct Block *block;

        if (part > end - start)
            part = end - start;
        block = LoadBlock(replay, lcn * replay->geometry->cluster_bytes, virtual_base + start - within,
                          replay->geometry->cluster_bytes, RAW, target);
        if (!block)
            return 0;
        block->replay_shape = repeatable &&
            (block->changed ? block->replay_shape == NTFS_LOG_PATCH_FIXED : replay->try_in_place) ?
            NTFS_LOG_PATCH_FIXED : NTFS_LOG_PATCH_UNSAFE;
        if (bitmap) {
            uint64_t over = (start + part - at) * 8;

            if (repeatable && replay->try_in_place && !block->bitmap_logged &&
                (target->file & UINT64_C(0xffffffffffff)) == VOLUME_BITMAP_RECORD && target->attribute == 0x80) {
                block->bitmap_logged = calloc(1, block->bytes);
                if (!block->bitmap_logged)
                    replay->try_in_place = 0;
            }
            if (over > bits_end)
                over = bits_end;
            while (first < over) {
                unsigned bit = first % 8;
                unsigned where = within + (at + first / 8 - start);

                if (patch->operation == NTFS_LOG_SET_BITS)
                    block->data[where] |= 1u << bit;
                else
                    block->data[where] &= ~(1u << bit);
                if (repeatable && block->bitmap_logged)
                    block->bitmap_logged[where] |= 1u << bit;
                ++first;
            }
        } else {
            memcpy(block->data + within, patch->data + start - at - patch->record_offset -
                   patch->attribute_offset, part);
        }
        block->changed = 1;
        start += part;
    }
    return 1;
}

/* Native creation logs the protected bytes so a replayer can replace
 * an inactive slot. Recognize this form for read-only replay as well.
 * A slot Windows freed keeps its old link count and base reference. */
static int DecodeRawFileCreate(const struct NTFSLogUpdate *update, uint64_t id, uint64_t lsn, uint8_t *record)
{
    static const uint8_t blank[RECOVERY_FILE_BYTES];
    uint16_t previous = 0, sequence;

    if (id < FIRST_USER_FILE_RECORD || id > UINT32_MAX || update->undo != NTFS_LOG_UPDATE_NONRESIDENT ||
        update->redo_bytes != RECOVERY_FILE_BYTES || update->redo_present != RECOVERY_FILE_BYTES ||
        update->undo_bytes != RECOVERY_FILE_BYTES)
        return 0;
    if (memcmp(update->undo_data, blank, sizeof(blank))) {
        memcpy(record, update->undo_data, RECOVERY_FILE_BYTES);
        if (NTFSDecodeRecord(record, RECOVERY_FILE_BYTES, "FILE") != NTFS_RECORD_OK ||
            (NTFSGet16(record + 22) & 1u) || NTFSGet64(record + 8) >= lsn ||
            (NTFSGet16(record + 4) != 42 && NTFSGet32(record + 44) != id))
            return 0;
        previous = NTFSGet16(record + 16);
    }
    sequence = previous == UINT16_MAX ? 1 : previous + 1;
    memcpy(record, update->redo_data, RECOVERY_FILE_BYTES);
    return NTFSDecodeRecord(record, RECOVERY_FILE_BYTES, "FILE") == NTFS_RECORD_OK &&
        (NTFSGet16(record + 22) & ~2u) == 1 && NTFSGet16(record + 18) == 1 &&
        NTFSGet64(record + 8) == lsn && NTFSGet16(record + 16) == sequence &&
        NTFSGet32(record + 44) == id && !NTFSGet64(record + 32);
}

static int SectorsMatchImages(const uint8_t *disk, const uint8_t *before,
                              const uint8_t *after, unsigned size)
{
    unsigned at;

    for (at = 0; at < size; at += NTFS_LOG_SECTOR_BYTES)
        if (memcmp(disk + at, before + at, NTFS_LOG_SECTOR_BYTES) &&
            memcmp(disk + at, after + at, NTFS_LOG_SECTOR_BYTES))
            return 0;
    return 1;
}

static int UndoRawFileCreate(struct Block *block, const struct NTFSLogRecord *record,
                             const struct NTFSLogUpdate *update, uint8_t *created)
{
    unsigned fixup = NTFSGet16(created + 4);

    if (!block->valid || block->observed_lsn != record->lsn || fixup < 48)
        return 0;

    /* Later edits must already have been undone. Compare the decoded
     * contents, allowing only the LSN and fixup array to differ. */
    memcpy(created + 8, block->data + 8, 8);
    memcpy(created + fixup, block->data + fixup, 2u * NTFSGet16(created + 6));
    if (memcmp(created, block->data, block->bytes))
        return 0;

    /* Preserve the old record's sequence and exact disk representation.
     * An unused slot can be all zeroes and has no FILE fixups to encode. */
    memcpy(block->data, update->undo_data, block->bytes);
    block->restored_create = block->changed = 1;
    block->replay_shape = block->create_parent ? NTFS_LOG_PATCH_FILE_IMAGE : NTFS_LOG_PATCH_UNSAFE;
    return 1;
}

static void CheckRepeatablePatch(struct Block *block, const struct NTFSLogRecord *record,
                                 const struct NTFSLogUpdate *update, const struct NTFSLogPatch *patch, int undo)
{
    enum NTFSLogPatchShape shape = NTFS_LOG_PATCH_UNSAFE;

    if (block->valid && update->redo == patch->operation && update->undo == patch->operation &&
        update->redo_present == update->redo_bytes) {
        if (block->kind == FILE_RECORD)
            shape = NTFSLogFilePatchShape(block->data, block->bytes, patch,
                                          undo ? update->redo_data : update->undo_data);
        else if (NTFSLogIsFixedIndexPatch(block->data, block->bytes, patch, block->target.file))
            shape = NTFS_LOG_PATCH_FIXED;
    }

    /* The redo and undo of a single tail resize share an LSN. A
     * different update could depend on the first resize's old layout. */
    if ((shape == NTFS_LOG_PATCH_RESIDENT_TAIL || block->replay_shape == NTFS_LOG_PATCH_RESIDENT_TAIL) &&
        block->first_patch_lsn && block->first_patch_lsn != record->lsn)
        shape = NTFS_LOG_PATCH_UNSAFE;
    if (!block->first_patch_lsn)
        block->first_patch_lsn = record->lsn;
    if (shape != NTFS_LOG_PATCH_UNSAFE && block->kind == FILE_RECORD) {
        if (patch->record_offset > block->highest_attribute_offset)
            block->highest_attribute_offset = patch->record_offset;

        /* An absolute mapping update can move successors repeatedly.
         * Other logged updates must keep addressing the same attribute. */
        if (shape == NTFS_LOG_PATCH_MOVING_ALLOCATION && !block->moving_attribute_offset)
            block->moving_attribute_offset = patch->record_offset;
        if (block->moving_attribute_offset)
            shape = block->highest_attribute_offset <= block->moving_attribute_offset ?
                NTFS_LOG_PATCH_MOVING_ALLOCATION : NTFS_LOG_PATCH_UNSAFE;
        else if (shape == NTFS_LOG_PATCH_FIXED && block->replay_shape == NTFS_LOG_PATCH_ALLOCATION)
            shape = NTFS_LOG_PATCH_ALLOCATION;
    }
    block->replay_shape = shape;
}

static int PairedEdit(unsigned redo, unsigned undo, unsigned insert, unsigned remove)
{
    return (redo == insert && undo == remove) || (redo == remove && undo == insert);
}

static int StructuralEditSeen(const struct StructuralEdits *edits, uint64_t lsn)
{
    unsigned i;

    for (i = 0; i < edits->count; ++i)
        if (edits->records[i].lsn == lsn)
            return 1;
    return 0;
}

static int AddStructuralRedo(struct NTFSLogReplay *replay, struct Block *block,
                             const struct NTFSLogRecord *record, unsigned at, int file_name, int compensation)
{
    struct StructuralEdits *edits = block->structure;
    int first = !edits;

    if (replay->structural_count == replay->structural_limit)
        return 0;
    if (!edits || edits->count == edits->capacity) {
        unsigned capacity = edits ? edits->capacity * 2 : 2;

        edits = realloc(edits, sizeof(*edits) + capacity * sizeof(*edits->records));
        if (!edits)
            return 0;
        if (first)
            *edits = (struct StructuralEdits){ .prior_redo = record->prior_redo, .tx = record->transaction,
                .index_offset = at, .file_name = file_name };
        block->structure = edits;
        edits->capacity = capacity;
    }
    edits->records[edits->count++] = (struct StructuralEdit){ record->lsn, edits->active };
    edits->active = compensation ? edits->records[edits->active - 1].previous : edits->count;
    ++replay->structural_count;
    return 1;
}

static int PlanStructuralEdit(struct NTFSLogReplay *replay, struct Block *block,
                               const struct NTFSLogRecord *record, const struct NTFSLogUpdate *update,
                               const struct NTFSLogPatch *operation, int undo, int skipped)
{
    const struct StructuralEdits *edits = block->structure;
    const struct NTFSLogCompensation *proof = update->compensation;
    const uint8_t *inverse = undo ? update->redo_data : update->undo_data;
    struct NTFSLogPatch patch = *operation;
    unsigned inverse_op = undo ? update->redo : update->undo;
    uint64_t id = block->vbo / RECOVERY_FILE_BYTES, owner = block->target.file;
    unsigned insert = block->kind == FILE_RECORD ? NTFS_LOG_INSERT_ROOT_ENTRY : NTFS_LOG_INSERT_INDEX_ENTRY;
    unsigned remove = block->kind == FILE_RECORD ? NTFS_LOG_DELETE_ROOT_ENTRY : NTFS_LOG_DELETE_INDEX_ENTRY;
    int file_name;

    if (undo || proof) {
        uint64_t lsn = undo ? record->lsn : proof->lsn;

        /* Rollback must consume the last unmatched edit on this page. */
        if (!edits || !edits->active || edits->records[edits->active - 1].lsn != lsn)
            return 0;
    }
    if (proof) {
        inverse_op = proof->operation;
        inverse = proof->inverse;
        patch.replaced = proof->bytes;
    }
    file_name = block->kind == FILE_RECORD && id >= FIRST_USER_FILE_RECORD &&
        PairedEdit(patch.operation, inverse_op, NTFS_LOG_CREATE_ATTRIBUTE, NTFS_LOG_DELETE_ATTRIBUTE);
    if (!block->valid || update->redo_present != update->redo_bytes ||
        (!file_name && !PairedEdit(patch.operation, inverse_op, insert, remove)))
        return 0;

    if (edits) {
        if (block->replay_shape != NTFS_LOG_PATCH_STRUCTURE || edits->tx != record->transaction ||
            (!undo && edits->undo_from) || edits->file_name != file_name ||
            (!file_name && block->kind == FILE_RECORD && edits->index_offset != patch.record_offset))
            return 0;
    } else if (undo || block->observed_lsn != record->lsn ||
               (!block->replay_shape && (block->kind != FILE_RECORD || id != ROOT_DIRECTORY_RECORD))) {
        return 0;
    }
    if (block->kind == FILE_RECORD)
        owner = id | (uint64_t)NTFSGet16(block->data + 16) << 48;
    if (file_name ? !NTFSLogMatchesFileNameEdit(block->data, block->bytes, &patch, inverse, skipped) :
        !NTFSLogMatchesIndexEdit(block->data, block->bytes, &patch, inverse, owner, skipped))
        return 0;
    if (undo) {
        struct StructuralEdits *group = block->structure;

        group->undo_from = group->active;
        group->active = group->records[group->active - 1].previous;
        ++replay->structural_undone;
    } else if (!AddStructuralRedo(replay, block, record, patch.record_offset, file_name, proof != NULL)) {
        return 0;
    }
    block->replay_shape = NTFS_LOG_PATCH_STRUCTURE;
    return 1;
}

static int PlanIndexImage(const struct NTFSLogImage *image, struct Block *block, const struct NTFSLogRecord *record,
                          const struct NTFSLogUpdate *update, const struct NTFSLogPatch *patch)
{
    int reparse = 0;

    if (block->kind != INDEX_RECORD || block->observed_lsn != record->lsn ||
        NTFSGet64(block->data + 8) > record->lsn || update->redo != NTFS_LOG_UPDATE_NONRESIDENT ||
        update->undo != NTFS_LOG_UPDATE_NONRESIDENT || update->redo_present != update->redo_bytes ||
        patch->record_offset || patch->attribute_offset || !update->undo_data)
        return 0;
    if (!NTFSLogMatchesIndexImages(block->data, block->bytes, update, block->target.file, 0) ||
        !NTFSLogImageOwnsIndexBlock(image, block->target.file, block->vbo, block->at, block->bytes)) {
        if (!NTFSLogMatchesIndexImages(block->data, block->bytes, update, block->target.file, 1) ||
            !NTFSLogImageOwnsReparseIndexBlock(image, block->target.file, block->vbo, block->at, block->bytes))
            return 0;
        reparse = 1;
    }
    block->reparse_index_image = reparse;
    block->replay_shape = NTFS_LOG_PATCH_INDEX_IMAGE;
    return 1;
}

/* The decoded log image already carries the tag and LSN to publish. */
static int EncodeDirectoryImage(const uint8_t *source, uint64_t reference, uint8_t *copy, uint8_t *output)
{
    unsigned fixup = NTFSGet16(source + 4);

    memcpy(copy, source, RECOVERY_FILE_BYTES);
    if (!NTFSLogResidentDirectoryIndexOffset(copy, reference) ||
        NTFSEncodeRecord(copy, output, RECOVERY_FILE_BYTES, "FILE") != NTFS_RECORD_OK)
        return 0;
    SetHomeProtection(output, RECOVERY_FILE_BYTES, fixup, NTFSGet16(source + fixup), NTFSGet64(source + 8));
    return 1;
}

/* A whole resident directory can be restored to either logged version
 * if every home sector matches one of the two protected images. */
static int PlanDirectoryImage(const struct NTFSLogImage *image, struct Block *block,
                              const struct NTFSLogRecord *record, const struct NTFSLogUpdate *update,
                              const struct NTFSLogPatch *patch, uint8_t *scratch)
{
    const uint8_t *before = update->undo_data, *after = update->redo_data;
    uint8_t *old = scratch + RECOVERY_FILE_BYTES, *new = old + RECOVERY_FILE_BYTES;
    uint8_t *copy = new + RECOVERY_FILE_BYTES;
    uint64_t id = block->vbo / RECOVERY_FILE_BYTES, reference;

    if (block->kind != FILE_RECORD || id > UINT32_MAX ||
        (id != ROOT_DIRECTORY_RECORD && id < FIRST_USER_FILE_RECORD) ||
        block->observed_lsn != record->lsn ||
        update->redo != NTFS_LOG_INITIALIZE_FILE || update->undo != NTFS_LOG_INITIALIZE_FILE ||
        update->redo_present != RECOVERY_FILE_BYTES || update->redo_bytes != RECOVERY_FILE_BYTES ||
        update->undo_bytes != RECOVERY_FILE_BYTES || patch->record_offset || patch->attribute_offset ||
        NTFSGet64(before + 8) >= record->lsn || NTFSGet64(after + 8) != record->lsn)
        return 0;
    reference = id | (uint64_t)NTFSGet16(after + 16) << 48;
    if (!(reference >> 48) ||
        !EncodeDirectoryImage(before, reference, copy, old) ||
        !EncodeDirectoryImage(after, reference, copy, new) ||
        !NTFSLogImageRead(image, block->at, scratch, RECOVERY_FILE_BYTES) ||
        !SectorsMatchImages(scratch, old, new, RECOVERY_FILE_BYTES))
        return 0;
    block->replay_shape = NTFS_LOG_PATCH_FILE_IMAGE;
    return 1;
}

static int Apply(void *context, const struct NTFSLogTarget *target,
                 const struct NTFSLogRecord *record, const struct NTFSLogUpdate *update, int undo)
{
    struct NTFSLogReplay *replay = context;
    const uint8_t *body = record->data, *lcns = body + 32;
    unsigned at = NTFSGet16(body + 20) * 512u, count = NTFSGet16(body + 14);
    unsigned size, first, n;
    uint64_t lcn, vcn = NTFSGet64(body + 24);
    struct NTFSLogPatch patch = {
        .data = undo ? update->undo_data : update->redo_data,
        .operation = undo ? update->undo : update->redo,
        .bytes = undo ? update->undo_bytes : update->redo_bytes,
        .replaced = undo ? update->redo_bytes : update->undo_bytes,
        .record_offset = NTFSGet16(body + 16),
        .attribute_offset = NTFSGet16(body + 18)
    };
    enum Kind kind;
    struct Block *block;
    uint8_t zeroed[4096];
    int initialize, raw_file, skipped = 0;

    /* NTFSVisitLogUpdates has checked the LCN array and both payload ranges. */
    if (vcn > UINT64_MAX / replay->geometry->cluster_bytes ||
        (uint64_t)count * replay->geometry->cluster_bytes >
        UINT64_MAX - vcn * replay->geometry->cluster_bytes)
        goto fail;
    for (n = 0; n < count; ++n)
        if (!NTFSGet64(lcns + 8 * n) || NTFSGet64(lcns + 8 * n) >= replay->geometry->clusters)
            goto fail;
    if (!OperationKind(patch.operation, target, &kind))
        goto fail;
    if (!undo && update->redo_present < patch.bytes) {
        if (patch.bytes > sizeof(zeroed))
            goto fail;
        memcpy(zeroed, patch.data, update->redo_present);
        memset(zeroed + update->redo_present, 0, patch.bytes - update->redo_present);
        patch.data = zeroed;
    }
    if (kind == RAW) {
        if (!PatchRaw(replay, lcns, count, at, vcn * replay->geometry->cluster_bytes, &patch, target))
            goto fail;
        ++replay->applied[undo];
        return 1;
    }
    size = kind == FILE_RECORD ? RECOVERY_FILE_BYTES : replay->geometry->index_bytes;
    raw_file = kind == FILE_RECORD && patch.operation == NTFS_LOG_UPDATE_NONRESIDENT;
    if (raw_file) {
        /* The raw image replaces a whole FILE at a byte offset in $MFT. */
        at += patch.record_offset;
        patch.record_offset = 0;
    }
    if (NTFSGet16(body + 22) * 512u != (raw_file ? 0 : size) ||
        at + size > (uint64_t)count * replay->geometry->cluster_bytes || at % size)
        goto fail;
    first = at / replay->geometry->cluster_bytes;
    lcn = NTFSGet64(lcns + 8 * first);
    for (n = first + 1; n <= (at + size - 1) / replay->geometry->cluster_bytes; ++n)
        if (NTFSGet64(lcns + 8 * n) != lcn + n - first)
            goto fail;
    block = LoadBlock(replay, lcn * replay->geometry->cluster_bytes + at % replay->geometry->cluster_bytes,
                      vcn * replay->geometry->cluster_bytes + at, size, kind, target);
    if (!block || block->restored_create)
        goto fail;
    if (!block->observed_lsn)
        block->observed_lsn = record->lsn;
    if (raw_file) {
        uint8_t *disk = zeroed + RECOVERY_FILE_BYTES;
        uint8_t *undo_image = disk + RECOVERY_FILE_BYTES, *redo_image = undo_image + RECOVERY_FILE_BYTES;
        struct NTFSLogUpdate images = *update;
        struct NTFSNativeNewFile created;

        if (block->replay_shape == NTFS_LOG_PATCH_STRUCTURE)
            block->replay_shape = NTFS_LOG_PATCH_UNSAFE;

        if (patch.record_offset || patch.attribute_offset ||
            update->redo_present != size || update->redo_bytes != size || update->undo_bytes != size ||
            !NTFSLoggedFileImage(update->redo_data, redo_image, size))
            goto fail;
        images.redo_data = redo_image;
        if (!memcmp(update->undo_data, "FILE", 4)) {
            if (!NTFSLoggedFileImage(update->undo_data, undo_image, size))
                goto fail;
            images.undo_data = undo_image;
        }
        if (!DecodeRawFileCreate(&images, block->vbo / size, record->lsn, zeroed))
            goto fail;
        if (undo) {
            if (!UndoRawFileCreate(block, record, &images, zeroed))
                goto fail;
            ++replay->applied[1];
            return 1;
        }
        if (block->valid && NTFSGet64(block->data + 8) > record->lsn) {
            if (NTFSGet64(block->data + 8) > replay->newest ||
                (NTFSGet16(block->data + 4) != 42 && NTFSGet32(block->data + 44) != block->vbo / size) ||
                NTFSLogImageCheckMountRecord(block->data, block->vbo) <= 0)
                goto fail;
            return 1;
        }
        if (block->changed || !NTFSLogImageRead(replay->image, block->at, disk, size) ||
            !SectorsMatchImages(disk, images.undo_data, images.redo_data, size))
            goto fail;
        if (NTFSLogImageCreateTarget(zeroed, &created) && (created.name.parent >> 48) &&
            (created.name.parent & UINT64_C(0xffffffffffff)) != block->vbo / size)
            block->create_parent = created.name.parent;
        if (!memcmp(disk, images.redo_data, size))
            return 1;
        memcpy(block->data, zeroed, size);
        block->valid = block->changed = 1;
        block->replay_shape = NTFS_LOG_PATCH_UNSAFE;
        ++replay->applied[0];
        return 1;
    }
    if (block->valid) {
        uint64_t page_lsn = NTFSGet64(block->data + 8);

        /* A reset log may start its sequence below still-valid home pages.
         * An LSN outside this log cannot prove the update reached disk. */
        if (page_lsn > replay->newest)
            goto fail;
        skipped = !undo && page_lsn >= record->lsn;
    }
    if ((block->replay_shape == NTFS_LOG_PATCH_INDEX_IMAGE ||
         block->replay_shape == NTFS_LOG_PATCH_FILE_IMAGE) && block->observed_lsn != record->lsn)
        block->replay_shape = NTFS_LOG_PATCH_UNSAFE;
    if (!undo && (PlanIndexImage(replay->image, block, record, update, &patch) ||
                  PlanDirectoryImage(replay->image, block, record, update, &patch, zeroed))) {
        /* A complete image also repairs a partially written home with the new LSN. */
        skipped = 0;
    } else if (block->replay_shape != NTFS_LOG_PATCH_INDEX_IMAGE &&
               block->replay_shape != NTFS_LOG_PATCH_FILE_IMAGE &&
               (!replay->try_in_place || !PlanStructuralEdit(replay, block, record, update, &patch, undo, skipped))) {
        if (block->replay_shape == NTFS_LOG_PATCH_STRUCTURE)
            block->replay_shape = NTFS_LOG_PATCH_UNSAFE;
        /* Repeatable edits keep the original LSN. Only applied patches
         * use offsets, and they stamp the same LSN on retry. */
        if (!skipped && block->replay_shape)
            CheckRepeatablePatch(block, record, update, &patch, undo);
    }
    if (skipped)
        return 1;
    initialize = patch.bytes >= 4 &&
        (patch.operation == NTFS_LOG_INITIALIZE_FILE ||
         (kind == INDEX_RECORD && patch.operation == NTFS_LOG_UPDATE_NONRESIDENT &&
          !patch.record_offset && !patch.attribute_offset)) &&
        !memcmp(patch.data, BlockMagic(kind), 4);
    if (!block->valid) {
        if (!initialize)
            goto fail;
        memset(block->data, 0, size);
    }
    if (kind == FILE_RECORD) {
        if (!NTFSLogPatchFile(block->data, size, &patch))
            goto fail;
    } else if (!NTFSLogPatchIndex(block->data, size, &patch)) {
        goto fail;
    }
    /* Older FILE headers place their fixups where 3.1 stores the record number. */
    if (kind == FILE_RECORD && (NTFSGet16(block->data + 22) & 1) &&
        NTFSGet16(block->data + 4) != 42 && NTFSGet32(block->data + 44) != block->vbo / size)
        goto fail;
    if (block->replay_shape != NTFS_LOG_PATCH_FILE_IMAGE &&
        patch.operation != NTFS_LOG_UPDATE_ROOT_DATA && patch.operation != NTFS_LOG_UPDATE_INDEX_DATA &&
        (undo || (patch.operation != NTFS_LOG_UPDATE_ROOT_NAME && patch.operation != NTFS_LOG_UPDATE_INDEX_NAME)))
        NTFSPut64(block->data + 8, undo ? replay->newest : record->lsn);
    block->valid = block->changed = 1;
    ++replay->applied[undo];
    return 1;
fail:
    return 0;
}

static int EncodeUpdates(const struct NTFSLogReplay *replay, int mount)
{
    struct NTFSLogNameCollation *collation = NULL;
    uint8_t storage[4096];
    unsigned i;
    int ok = 0;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];
        unsigned fixup = 0;
        uint16_t sequence = 0;

        if (!block->changed || block->kind == RAW || block->restored_create)
            continue;
        if (mount && block->kind == FILE_RECORD &&
            NTFSLogImageCheckMountRecord(block->data, block->vbo) <= 0)
            goto done;
        if (block->kind == INDEX_RECORD &&
            (!NTFSLogValidateIndex(block->data, block->bytes) ||
             NTFSGet64(block->data + 16) != block->vbo / replay->geometry->cluster_bytes))
            goto done;
        if (block->replay_shape == NTFS_LOG_PATCH_INDEX_IMAGE ||
            block->replay_shape == NTFS_LOG_PATCH_FILE_IMAGE) {
            int root = block->kind == FILE_RECORD;
            unsigned offset = 0;

            if (root) {
                uint64_t reference = block->vbo / RECOVERY_FILE_BYTES |
                    (uint64_t)NTFSGet16(block->data + 16) << 48;

                offset = NTFSLogResidentDirectoryIndexOffset(block->data, reference);
                if (!offset)
                    goto done;
                fixup = NTFSGet16(block->data + 4);
                sequence = NTFSGet16(block->data + fixup);
            }
            /* A mixed home cannot establish the index order. Check
             * the reconstructed leaf before making it visible. */
            if (!root && block->reparse_index_image) {
                if (!NTFSLogReparseLeafInOrder(block->data, block->bytes))
                    goto done;
            } else {
                if (!collation)
                    collation = NTFSLogImageOpenCollation(replay->image);
                if (!collation || !NTFSLogIndexNamesInOrder(block->data, block->bytes, offset, root,
                                                            NTFSLogCompareIndexKeys, collation))
                    goto done;
            }
        }
        if (NTFSEncodeRecord(block->data, storage, block->bytes, BlockMagic(block->kind)) != NTFS_RECORD_OK)
            goto done;
        if (fixup)
            SetHomeProtection(storage, block->bytes, fixup, sequence, NTFSGet64(block->data + 8));
        memcpy(block->data, storage, block->bytes);
    }
    ok = 1;
done:
    free(collation);
    return ok;
}

static int VerifyTargets(struct NTFSLogReplay *replay, const struct NTFSLogImage *updated)
{
    unsigned i;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];

        if (!block->changed)
            continue;
        if (block->restored_create) {
            uint64_t id = block->vbo / RECOVERY_FILE_BYTES;

            if (!NTFSLogImageRecordBitmapClear(updated, id, block->at))
                return 0;
            if (block->create_parent) {
                uint16_t sequence = NTFSGet16(block->data + 16) + 1u;
                uint64_t reference = id | (uint64_t)(sequence ? sequence : 1u) << 48;
                int unlinked = NTFSLogImageDirectoryOmitsRecord(updated, block->create_parent, reference);

                if (!unlinked)
                    return 0;
                if (unlinked < 0)
                    replay->try_in_place = 0;
            }
        }
        if (NTFSLogImageTarget(updated, block->target.file, block->target.attribute,
                               block->vbo, block->at, block->bytes))
            continue;
        if (block->kind != INDEX_RECORD ||
            !NTFSLogImageRetiredIndex(replay->image, updated, block->target.file,
                                     block->vbo, block->at, block->bytes))
            return 0;
        block->changed = 0;
    }
    return 1;
}

void NTFSOverlayLogRecovery(const struct NTFSLogReplay *replay, uint64_t at, void *data, uint32_t bytes)
{
    unsigned low = 0, high = replay->blocks_count;
    uint64_t end = at + bytes;

    while (low < high) {
        unsigned mid = low + (high - low) / 2;
        const struct Block *block = replay->blocks[mid];

        if (block->at + block->bytes <= at)
            low = mid + 1;
        else
            high = mid;
    }
    for (; low < replay->blocks_count; ++low) {
        const struct Block *block = replay->blocks[low];
        uint64_t first = at > block->at ? at : block->at;
        uint64_t stop = block->at + block->bytes;

        if (block->at >= end)
            break;
        if (block->changed)
            memcpy((uint8_t *)data + first - at, block->data + first - block->at,
                   (stop < end ? stop : end) - first);
    }
}

static int ReadOverlay(void *context, uint64_t at, void *data, uint32_t bytes)
{
    const struct RecoveryView *view = context;
    const struct NTFSLogSource *source = view->source;

    if (!source->read(source->context, at, data, bytes))
        return 0;
    NTFSOverlayLogRecovery(view->replay, at, data, bytes);
    return 1;
}

void NTFSFreeLogRecovery(struct NTFSLogReplay *replay)
{
    unsigned i;

    if (!replay)
        return;
    for (i = 0; i < replay->blocks_count; ++i) {
        free(replay->blocks[i]->bitmap_logged);
        free(replay->blocks[i]->structure);
        free(replay->blocks[i]);
    }
    free(replay->blocks);
    free(replay->tail);
    NTFSFreeLogAppend(replay->append);
    free(replay);
}

/* The encoded buffer's saved trailer words belong to the contents.
 * Only the LSN, fixup tag and physical tags at the sector ends change. */
static void SetHomeProtection(uint8_t *data, unsigned bytes, unsigned tag, uint16_t sequence, uint64_t lsn)
{
    unsigned end;

    NTFSPut64(data + 8, lsn);
    NTFSPut16(data + tag, sequence);
    for (end = NTFS_LOG_SECTOR_BYTES; end <= bytes; end += NTFS_LOG_SECTOR_BYTES)
        NTFSPut16(data + end - 2, sequence);
}

static int BitmapChangesFit(const struct NTFSLogImage *image, const struct Block *block, const uint8_t *disk)
{
    unsigned bits = NTFSLogImageBitmapBits(image, block->target.file, block->target.attribute,
                                          block->vbo, block->at, block->bytes);
    unsigned end = (bits + 7) / 8;

    if (!bits || ((bits & 7) && ((disk[end - 1] ^ block->data[end - 1]) & (0xffu << (bits & 7)))))
        return 0;
    return !memcmp(disk + end, block->data + end, block->bytes - end);
}

/* Only durable publication needs ownership in both views. Perform
 * these optional reads after the ordinary overlay has been verified. */
static int CheckIndexHome(const struct NTFSLogImage *image, const struct Block *block,
                          const struct NTFSImageIO *overlay, struct NTFSLogImage **updated,
                          struct NTFSLogNameCollation **routed_names)
{
    /* Whole-image planning has already checked the live $I30 slot. */
    if (block->replay_shape != NTFS_LOG_PATCH_INDEX_IMAGE &&
        !NTFSLogImageOwnsIndexBlock(image, block->target.file, block->vbo, block->at, block->bytes))
        return 0;
    if (!*updated)
        *updated = NTFSOpenLogImage(overlay);
    if (!*updated)
        return 0;
    if (block->replay_shape == NTFS_LOG_PATCH_INDEX_IMAGE && block->reparse_index_image)
        return NTFSLogImageOwnsReparseIndexBlock(*updated, block->target.file, block->vbo, block->at, block->bytes);
    if (!NTFSLogImageOwnsIndexBlock(*updated, block->target.file, block->vbo, block->at, block->bytes))
        return 0;
    if (block->replay_shape != NTFS_LOG_PATCH_INDEX_IMAGE && block->replay_shape != NTFS_LOG_PATCH_STRUCTURE)
        return 1;
    if (!*routed_names)
        *routed_names = NTFSLogImageOpenCollation(*updated);
    return *routed_names &&
        NTFSLogImageCheckDirectoryLeaf(*routed_names, block->target.file, block->data, block->bytes);
}

static int BitmapRangeLogged(const void *context, uint64_t physical, unsigned bit, unsigned count)
{
    const struct NTFSLogReplay *replay = context;
    unsigned i = FindBlock(replay, physical);
    const struct Block *block;

    if (i == replay->blocks_count)
        return 0;
    block = replay->blocks[i];
    if (block->at != physical || !block->bitmap_logged || !block->changed ||
        bit > block->bytes * 8 || count > block->bytes * 8 - bit)
        return 0;
    for (i = bit; i < bit + count; ++i)
        if (!(block->bitmap_logged[i / 8] & (1u << (i % 8))))
            return 0;
    return 1;
}

static int CheckAllocationHome(const struct NTFSLogReplay *replay, const struct Block *block,
                               const uint8_t *disk, const struct NTFSImageIO *overlay,
                               struct NTFSLogImage **updated)
{
    if (!*updated)
        *updated = NTFSOpenLogImage(overlay);
    return *updated && NTFSLogImageCheckAllocationReplay(*updated, block->vbo, disk, BitmapRangeLogged, replay);
}

/* Pending undo consumes a suffix of the unmatched edits. Any later
 * logged compensation has already canceled its matching forward edit.
 * Publish the state just before the earliest pending undo so retry
 * redoes exactly the necessary suffix before rolling it back again. */
static int StructuralHomeLSN(const struct StructuralEdits *edits, uint64_t original, uint64_t *lsn)
{
    uint64_t first = edits->records[0].lsn;

    if (original >= first && !StructuralEditSeen(edits, original))
        return 0;
    if (!edits->undo_from)
        *lsn = edits->records[edits->count - 1].lsn;
    else if (edits->undo_from > 1)
        *lsn = edits->records[edits->undo_from - 2].lsn;
    else if (original >= first) {
        if (!edits->prior_redo || edits->prior_redo >= first)
            return 0;
        *lsn = edits->prior_redo;
    }
    return 1;
}

static int IndexEditOrder(const struct Block *block, const uint8_t *disk,
                          struct NTFSLogNameCollation *collation)
{
    uint8_t after[4096];
    int root = block->kind == FILE_RECORD;
    unsigned at = block->structure->index_offset;

    memcpy(after, block->data, block->bytes);
    return NTFSDecodeRecord(after, block->bytes, BlockMagic(block->kind)) == NTFS_RECORD_OK &&
        NTFSLogIndexNamesInOrder(disk, block->bytes, at, root, NTFSLogCompareIndexKeys, collation) &&
        NTFSLogIndexNamesInOrder(after, block->bytes, at, root, NTFSLogCompareIndexKeys, collation);
}

static int PrepareRecoveryHomes(const struct NTFSLogImage *image, const struct NTFSLogReplay *replay,
                                 const struct NTFSImageIO *overlay, struct NTFSLogImage **updated,
                                 struct NTFSLogNameCollation **collation, struct NTFSLogNameCollation **routed_names,
                                 struct NTFSLogHomeSector **homes, unsigned *count)
{
    uint8_t disk[4096];
    unsigned i;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];
        uint64_t original_lsn = 0, home_lsn = 0;
        uint16_t original_tag = 0;
        unsigned tag = 0, at;
        int allocation = block->replay_shape == NTFS_LOG_PATCH_ALLOCATION ||
            block->replay_shape == NTFS_LOG_PATCH_MOVING_ALLOCATION;
        int structural = block->replay_shape == NTFS_LOG_PATCH_STRUCTURE;
        int index_image = block->replay_shape == NTFS_LOG_PATCH_INDEX_IMAGE;
        int file_image = block->replay_shape == NTFS_LOG_PATCH_FILE_IMAGE;
        int leaf_edit = (index_image && !block->reparse_index_image) || (structural && block->kind == INDEX_RECORD);

        if (!block->changed)
            continue;
        if (block->bytes > sizeof(disk) ||
            !NTFSLogImageRead(image, block->at, disk, block->bytes) ||
            (leaf_edit && !CheckIndexHome(image, block, overlay, updated, routed_names)))
            return 0;
        if (file_image || block->restored_create) {
            if (!memcmp(disk, block->data, block->bytes))
                continue;
            if (!file_image ||
                !NTFSLogImageTarget(image, block->target.file, block->target.attribute,
                                    block->vbo, block->at, block->bytes))
                return 0;
        } else if (block->kind != RAW) {
            tag = NTFSGet16(block->data + 4);
            if (NTFSGet16(disk + 4) != tag ||
                (!index_image && NTFSDecodeRecord(disk, block->bytes, BlockMagic(block->kind)) != NTFS_RECORD_OK))
                return 0;
            if (allocation && !CheckAllocationHome(replay, block, disk, overlay, updated))
                return 0;
            original_lsn = home_lsn = NTFSGet64(disk + 8);
            if (structural) {
                const struct StructuralEdits *edits = block->structure;

                if (!StructuralHomeLSN(edits, original_lsn, &home_lsn))
                    return 0;
            }
            if (structural && !block->structure->file_name) {
                if (!*collation)
                    *collation = NTFSLogImageOpenCollation(image);
                if (!*collation || !IndexEditOrder(block, disk, *collation))
                    return 0;
            }
            if (structural && block->structure->undo_from == 1 &&
                original_lsn < block->structure->records[0].lsn)
                continue; /* The home is already the preimage. */
            original_tag = NTFSGet16(disk + tag);
            if (index_image) {
                /* Compare with the raw home, including old trailers.
                 * Redo and undo can replace the leaf again if a cut
                 * leaves the original log pending. */
                SetHomeProtection(block->data, block->bytes, tag, original_tag, home_lsn);
            } else {
                SetHomeProtection(disk, block->bytes, tag, NTFSGet16(block->data + tag), NTFSGet64(block->data + 8));
            }
        }
        if (!memcmp(disk, block->data, block->bytes))
            continue;
        if (!block->replay_shape || block->bytes % NTFS_LOG_SECTOR_BYTES ||
            (block->kind == INDEX_RECORD && !leaf_edit && !CheckIndexHome(image, block, overlay, updated, routed_names)))
            return 0;
        if (block->kind == RAW) {
            if (!BitmapChangesFit(image, block, disk))
                return 0;
        } else if (!index_image && !file_image) {
            /* Keeping the original LSN preserves the redo decisions.
             * Keeping the fixup tag lets either sector be read after a
             * cut. The overlay still has the same logical contents. */
            SetHomeProtection(disk, block->bytes, tag, original_tag, original_lsn);
            SetHomeProtection(block->data, block->bytes, tag, original_tag, home_lsn);
            if ((block->replay_shape == NTFS_LOG_PATCH_RESIDENT_TAIL || allocation || structural) &&
                memcmp(disk + NTFS_LOG_SECTOR_BYTES, block->data + NTFS_LOG_SECTOR_BYTES,
                       block->bytes - NTFS_LOG_SECTOR_BYTES))
                return 0;
        }
        if (!*homes) {
            unsigned sectors = 0, n;

            for (n = i; n < replay->blocks_count; ++n)
                if (replay->blocks[n]->replay_shape && replay->blocks[n]->changed)
                    sectors += replay->blocks[n]->bytes / NTFS_LOG_SECTOR_BYTES;
            *homes = malloc(sectors * sizeof(**homes));
            if (!*homes)
                return 0;
        }
        for (at = 0; at < block->bytes; at += NTFS_LOG_SECTOR_BYTES) {
            if (!memcmp(disk + at, block->data + at, NTFS_LOG_SECTOR_BYTES))
                continue;
            (*homes)[*count] = (struct NTFSLogHomeSector){ block->at + at, block->data + at };
            ++*count;
        }
    }
    return 1;
}

static struct NTFSLogReplay *PrepareLogRecovery(const struct NTFSImageIO *io, unsigned block_limit,
                                                 const struct NTFSLogLimits *limits, int *hibernated,
                                                 enum NTFSMountReplayStatus *status, int repair_tail)
{
    struct NTFSLogReplay *replay = NULL;
    struct NTFSLogImage *image = NTFSOpenLogImage(io), *updated = NULL;
    struct NTFSLogWalk *walk = NULL;
    struct NTFSLogAnalysis analysis;
    uint8_t header[NTFS_LOG_SECTOR_BYTES];
    const struct NTFSLogSource *source;
    struct NTFSImageIO overlay;
    struct RecoveryView view;
    uint32_t scratch_bytes;
    void *scratch;
    enum NTFSLogState state;
    int ok = 0, checked;

    if (hibernated)
        *hibernated = 0;
    if (!image || !NTFSLogImageCanRecover(image))
        goto done;
    source = NTFSLogImageSource(image);
    if (!NTFSReadLogHeader(source, header) || memcmp(header, "RSTR", 4))
        goto done;
    if (status)
        *status = NTFS_MOUNT_REPLAY_SKIPPED;
    scratch_bytes = NTFSLogScratchBytes(header);
    if (!scratch_bytes || !(scratch = malloc(scratch_bytes)))
        goto done;
    if (limits && source->size > NTFS_MOUNT_LOG_BYTES) {
        struct NTFSLogRestart restart;

        /* A clean restart flag is cheap to check. An active checkpoint
         * on a large log needs the offline tool, even if it proves clean. */
        state = NTFSSelectLogRestart(source, header, scratch, scratch_bytes, &restart) == 1 &&
            restart.clean ? NTFS_LOG_CLEAN : NTFS_LOG_PENDING;
        free(scratch);
        if (status && state == NTFS_LOG_CLEAN)
            *status = NTFS_MOUNT_REPLAY_NONE;
        goto done;
    }
    state = NTFSInspectRecoveryLog(source, header, scratch, scratch_bytes);
    free(scratch);
    if (state != NTFS_LOG_PENDING) {
        if (status && state == NTFS_LOG_CLEAN)
            *status = NTFS_MOUNT_REPLAY_NONE;
        goto done;
    }
    if (limits && NTFSLogImageCheckMount(image) < 0)
        goto done;

    replay = calloc(1, sizeof(*replay));
    if (!replay)
        goto done;
    replay->image = image;
    replay->geometry = NTFSLogImageGeometry(image);
    replay->blocks_limit = block_limit;
    replay->try_in_place = limits && io->write && io->flush;
    replay->structural_limit = limits ? limits->undo_records : 0;
    walk = NTFSOpenLogWalk(source, limits, repair_tail || limits != NULL);
    if (!walk)
        goto done;
    if (NTFSLogHasIncompleteTail(walk)) {
        if (limits || (repair_tail && io->flush))
            replay->tail = NTFSPlanLogTailRepair(walk);
        if (!replay->tail) {
            if (limits) {
                if (!NTFSLogCanReplayIncompleteTail(walk))
                    goto done;
            } else {
                if (!repair_tail || !NTFSLogImageDiscardTail(image, walk))
                    goto done;
                NTFSCloseLogWalk(walk);
                walk = NTFSOpenLogWalk(source, limits, 0);
                if (!walk || NTFSLogHasIncompleteTail(walk))
                    goto done;
            }
        }
    }
    replay->newest = NTFSLogNewest(walk);
    if (!NTFSVisitLogUpdates(walk, &analysis, Apply, replay, replay->try_in_place ? &replay->append : NULL) ||
        !EncodeUpdates(replay, limits != NULL))
        goto done;
    replay->newest_compensation = analysis.newest_compensation;
    if (replay->append && (replay->structural_undone != analysis.undo_records ||
        replay->structural_undone > replay->structural_limit - replay->structural_count)) {
        NTFSFreeLogAppend(replay->append);
        replay->append = NULL;
    }
    view = (struct RecoveryView){ &io->volume, replay };
    overlay = (struct NTFSImageIO){ .volume = { &view, io->volume.size, ReadOverlay } };
    updated = NTFSOpenLogImage(&overlay);
    if (!updated || !NTFSLogImageSameStream(image, updated) ||
        !VerifyTargets(replay, updated))
        goto done;
    if (!NTFSLogHasIncompleteTail(walk))
        replay->newest_bytes = analysis.newest_bytes;
    checked = limits ? NTFSLogImageCheckMount(updated) : NTFSLogImageCheckRecovery(updated);
    if (hibernated)
        *hibernated = checked < 0;
    ok = checked > 0;
done:
    NTFSCloseLogWalk(walk);
    NTFSCloseLogImage(updated);
    NTFSCloseLogImage(image);
    if (!ok) {
        NTFSFreeLogRecovery(replay);
        return NULL;
    }
    /* Only the prepared sector contents are used after returning. */
    replay->image = NULL;
    replay->geometry = NULL;
    if (status)
        *status = NTFS_MOUNT_REPLAY_READY;
    return replay;
}

struct NTFSLogReplay *NTFSPrepareLogRecovery(const struct NTFSImageIO *io, unsigned block_limit,
                                             int *hibernated)
{
    return PrepareLogRecovery(io, block_limit, NULL, hibernated, NULL, 0);
}

struct MountReads {
    const struct NTFSImageIO *io;
    uint32_t bytes_left, calls_left;
    int limited;
};

static int ReadForMountReplay(void *context, uint64_t at, void *data, uint32_t bytes)
{
    struct MountReads *reads = context;

    if (reads->limited || bytes > reads->bytes_left || !reads->calls_left) {
        reads->limited = 1;
        return 0;
    }
    reads->bytes_left -= bytes;
    --reads->calls_left;
    return reads->io->volume.read(reads->io->volume.context, at, data, bytes);
}

static int WriteMountReplay(void *context, uint64_t at, const void *data, uint32_t bytes)
{
    struct MountReads *reads = context;

    return reads->io->write(reads->io->volume.context, at, data, bytes);
}

static int FlushMountReplay(void *context)
{
    struct MountReads *reads = context;

    return reads->io->flush(reads->io->volume.context);
}

struct NTFSLogReplay *NTFSPrepareMountLogRecovery(const struct NTFSImageIO *io,
                                                  enum NTFSMountReplayStatus *status)
{
    /* Bound reads and peak scratch memory separately from the overlay.
     * Offline recovery retains its larger limits. */
    const struct NTFSLogLimits limits = {
        .record_bytes = 128u * 1024,
        .record_reads = 32768,
        .transactions = 256,
        .dirty_clusters = 16384,
        .undo_records = 8192,
        .compensation_records = io->write && io->flush ? 8192 : 0,
        .append_pages = 32
    };
    struct MountReads reads = { .io = io, .bytes_left = 32u * 1024 * 1024, .calls_left = 8192 };
    struct NTFSImageIO bounded = {
        .volume = { &reads, io->volume.size, ReadForMountReplay },
        .write = io->write ? WriteMountReplay : NULL,
        .flush = io->flush ? FlushMountReplay : NULL
    };
    struct NTFSLogReplay *replay;

    /* The handler separately verifies an explicitly writable mount when
     * no native replay is available or applicable. */
    *status = NTFS_MOUNT_REPLAY_NONE;
    replay = PrepareLogRecovery(&bounded, 1024, &limits, NULL, status, 0);
    if (reads.limited) {
        NTFSFreeLogRecovery(replay);
        *status = NTFS_MOUNT_REPLAY_SKIPPED;
        return NULL;
    }
    if (replay && replay->newest_bytes && replay->try_in_place) {
        struct RecoveryView view = { &bounded.volume, replay };
        const struct NTFSImageIO overlay = { .volume = { &view, bounded.volume.size, ReadOverlay } };
        struct NTFSLogImage *image = NTFSOpenLogImage(&bounded), *updated = NULL;
        struct NTFSLogHomeSector *homes = NULL;
        struct NTFSLogNameCollation *collation = NULL, *routed_names = NULL;
        unsigned count = 0;
        int closed = 0;

        if (image && PrepareRecoveryHomes(image, replay, &overlay, &updated, &collation, &routed_names, &homes, &count)) {
            const struct NTFSLogAppend *append = replay->append;

            if (append) {
                /* A retry visits the new pages during analysis and redo.
                 * Each published CLR replaces one undo read in both passes. */
                unsigned reads_needed = 2 * (append->page_count + 1);

                if (reads.calls_left < reads_needed || reads.bytes_left < reads_needed * NTFS_LOG_APPEND_BYTES)
                    append = NULL;
            }
            closed = NTFSLogImageCloseMountRecovery(image, replay->newest, replay->newest_bytes, homes, count,
                                                    replay->tail, append, replay->newest_compensation);
        }
        free(homes);
        free(collation);
        free(routed_names);
        NTFSCloseLogImage(updated);
        NTFSCloseLogImage(image);
        if (closed > 0) {
            NTFSFreeLogRecovery(replay);
            *status = NTFS_MOUNT_REPLAY_NONE;
            return NULL;
        }
        /* A close failure leaves the verified read-only overlay usable. */
        if (closed < 0)
            *status = NTFS_MOUNT_REPLAY_CLOSE_FAILED;
    }
    if (replay) {
        unsigned i, kept = 0;

        free(replay->tail);
        replay->tail = NULL;
        NTFSFreeLogAppend(replay->append);
        replay->append = NULL;
        for (i = 0; i < replay->blocks_count; ++i) {
            struct Block *block = replay->blocks[i];

            free(block->bitmap_logged);
            block->bitmap_logged = NULL;
            free(block->structure);
            block->structure = NULL;
            if (block->changed)
                replay->blocks[kept++] = block;
            else
                free(block);
        }
        replay->blocks_count = kept;
    }
    return replay;
}

/* The caller owns a private copy and discards it if updating it fails. */
int NTFSRecoverLogImage(const struct NTFSImageIO *io, uint64_t applied[2], int *hibernated)
{
    struct NTFSLogReplay *replay;
    struct NTFSLogImage *updated;
    unsigned i;
    int ok = 0;

    if (!io->write || !(replay = PrepareLogRecovery(io, 32768, NULL, hibernated, NULL, 1)))
        return 0;
    if (replay->tail) {
        struct NTFSLogImage *original = NTFSOpenLogImage(io);
        int repaired = original && NTFSLogImageApplyTailRepair(original, replay->tail);

        NTFSCloseLogImage(original);
        if (!repaired)
            goto done;
    }
    for (i = 0; i < replay->blocks_count; ++i) {
        const struct Block *block = replay->blocks[i];

        if (block->changed && !io->write(io->volume.context, block->at, block->data, block->bytes))
            goto done;
    }
    updated = NTFSOpenLogImage(io);
    ok = updated && NTFSLogImageFinishRecovery(updated, replay->newest, replay->newest_bytes);
    NTFSCloseLogImage(updated);
    if (ok) {
        applied[0] = replay->applied[0];
        applied[1] = replay->applied[1];
    }
done:
    NTFSFreeLogRecovery(replay);
    return ok;
}
