/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_image.h"
#include "ntfs_log_patch.h"
#include "ntfs_record.h"

#define RECOVERY_FILE_BYTES 1024u
#define FIRST_USER_FILE_RECORD 24u

enum Kind { RAW, FILE_RECORD, INDEX_RECORD };

struct Block {
    uint64_t at;
    uint64_t vbo;
    struct NTFSLogTarget target;
    uint32_t bytes;
    enum Kind kind;
    int valid;
    int changed;
    int fixed_replay;
    uint8_t data[];
};

struct NTFSLogReplay {
    struct Block **blocks;
    unsigned blocks_count;
    unsigned blocks_capacity;
    unsigned blocks_limit;
    int try_in_place;
    const struct NTFSLogGeometry *geometry;
    const struct NTFSLogImage *image;
    uint64_t newest;
    uint32_t newest_bytes;
    uint64_t applied[2];
};

struct RecoveryView {
    const struct NTFSLogSource *source;
    const struct NTFSLogReplay *replay;
};

static const char *BlockMagic(enum Kind kind)
{
    return kind == FILE_RECORD ? "FILE" : "INDX";
}

static struct Block *LoadBlock(struct NTFSLogReplay *replay, uint64_t at, uint64_t vbo,
                               uint32_t bytes, enum Kind kind, const struct NTFSLogTarget *target)
{
    unsigned high = replay->blocks_count, low = 0;
    struct Block *block;

    while (low < high) {
        unsigned mid = low + (high - low) / 2;

        if (replay->blocks[mid]->at < at)
            low = mid + 1;
        else
            high = mid;
    }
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
        .fixed_replay = replay->try_in_place && (kind == INDEX_RECORD ||
            (kind == FILE_RECORD && vbo / RECOVERY_FILE_BYTES >= FIRST_USER_FILE_RECORD))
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
        block->fixed_replay = repeatable && (block->changed ? block->fixed_replay : replay->try_in_place);
        if (bitmap) {
            uint64_t over = (start + part - at) * 8;

            if (over > bits_end)
                over = bits_end;
            while (first < over) {
                unsigned bit = first % 8;
                unsigned where = within + (at + first / 8 - start);

                if (patch->operation == NTFS_LOG_SET_BITS)
                    block->data[where] |= 1u << bit;
                else
                    block->data[where] &= ~(1u << bit);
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
 * an inactive slot. Recognize this form for read-only replay as well. */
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
            (NTFSGet16(record + 22) & ~2u) || NTFSGet16(record + 18) || NTFSGet64(record + 32) ||
            NTFSGet64(record + 8) >= lsn ||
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
    int initialize, raw_file;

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
    if (!block)
        goto fail;
    if (raw_file) {
        uint8_t *disk = zeroed + RECOVERY_FILE_BYTES;

        if (undo || patch.record_offset || patch.attribute_offset ||
            !DecodeRawFileCreate(update, block->vbo / size, record->lsn, zeroed))
            goto fail;
        if (block->valid && NTFSGet64(block->data + 8) > record->lsn) {
            if (NTFSGet64(block->data + 8) > replay->newest ||
                (NTFSGet16(block->data + 4) != 42 && NTFSGet32(block->data + 44) != block->vbo / size) ||
                NTFSLogImageCheckMountRecord(block->data, block->vbo) <= 0)
                goto fail;
            return 1;
        }
        if (block->changed || !NTFSLogImageRead(replay->image, block->at, disk, size))
            goto fail;
        if (!memcmp(disk, update->redo_data, size))
            return 1;
        /* Every sector must be old or new, including a blank old slot. */
        for (n = 0; n < size; n += NTFS_LOG_SECTOR_BYTES)
            if (memcmp(disk + n, update->redo_data + n, NTFS_LOG_SECTOR_BYTES) &&
                memcmp(disk + n, update->undo_data + n, NTFS_LOG_SECTOR_BYTES))
                goto fail;
        memcpy(block->data, zeroed, size);
        block->valid = block->changed = 1;
        block->fixed_replay = 0;
        ++replay->applied[0];
        return 1;
    }
    if (block->valid) {
        uint64_t page_lsn = NTFSGet64(block->data + 8);

        /* A reset log may start its sequence below still-valid home pages.
         * An LSN outside this log cannot prove the update reached disk. */
        if (page_lsn > replay->newest)
            goto fail;
        if (!undo && page_lsn >= record->lsn)
            return 1;
    }
    /* A skipped redo stays skipped because publication keeps the
     * original home LSN. Check every operation that can change it. */
    if (block->fixed_replay && (!block->valid || update->redo != patch.operation ||
        update->undo != patch.operation || update->redo_present != update->redo_bytes ||
        !(kind == FILE_RECORD ? NTFSLogIsFixedFilePatch(block->data, size, &patch) :
          NTFSLogIsFixedIndexPatch(block->data, size, &patch, target->file))))
        block->fixed_replay = 0;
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
    if (patch.operation != NTFS_LOG_UPDATE_ROOT_DATA && patch.operation != NTFS_LOG_UPDATE_INDEX_DATA &&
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
    uint8_t storage[4096];
    unsigned i;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];

        if (!block->changed)
            continue;
        if (block->kind != RAW) {
            if (mount && block->kind == FILE_RECORD &&
                NTFSLogImageCheckMountRecord(block->data, block->vbo) <= 0)
                return 0;
            if (block->kind == INDEX_RECORD &&
                (!NTFSLogValidateIndex(block->data, block->bytes) ||
                 NTFSGet64(block->data + 16) != block->vbo / replay->geometry->cluster_bytes))
                return 0;
            if (NTFSEncodeRecord(block->data, storage, block->bytes, BlockMagic(block->kind)) != NTFS_RECORD_OK)
                return 0;
            memcpy(block->data, storage, block->bytes);
        }
    }
    return 1;
}

static int VerifyTargets(const struct NTFSLogReplay *replay, const struct NTFSLogImage *updated)
{
    unsigned i;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];

        if (!block->changed ||
            NTFSLogImageTarget(updated, block->target.file, block->target.attribute,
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
    for (i = 0; i < replay->blocks_count; ++i)
        free(replay->blocks[i]);
    free(replay->blocks);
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
                          const struct NTFSImageIO *overlay, struct NTFSLogImage **updated)
{
    if (!NTFSLogImageOwnsIndexBlock(image, block->target.file, block->vbo, block->at, block->bytes))
        return 0;
    if (!*updated)
        *updated = NTFSOpenLogImage(overlay);
    return *updated && NTFSLogImageOwnsIndexBlock(*updated, block->target.file, block->vbo, block->at, block->bytes);
}

static int PrepareRecoveryHomes(const struct NTFSLogImage *image, const struct NTFSLogReplay *replay,
                                 const struct NTFSImageIO *overlay, struct NTFSLogImage **updated,
                                 struct NTFSLogHomeSector **homes, unsigned *count)
{
    uint8_t disk[4096];
    unsigned i;

    for (i = 0; i < replay->blocks_count; ++i) {
        struct Block *block = replay->blocks[i];
        uint64_t original_lsn = 0;
        uint16_t original_tag = 0;
        unsigned tag = 0, at;

        if (!block->changed)
            continue;
        if (block->bytes > sizeof(disk) ||
            !NTFSLogImageRead(image, block->at, disk, block->bytes))
            return 0;
        if (block->kind != RAW) {
            tag = NTFSGet16(block->data + 4);
            if (NTFSGet16(disk + 4) != tag ||
                NTFSDecodeRecord(disk, block->bytes, BlockMagic(block->kind)) != NTFS_RECORD_OK)
                return 0;
            original_lsn = NTFSGet64(disk + 8);
            original_tag = NTFSGet16(disk + tag);
            SetHomeProtection(disk, block->bytes, tag, NTFSGet16(block->data + tag), NTFSGet64(block->data + 8));
        }
        if (!memcmp(disk, block->data, block->bytes))
            continue;
        if (!block->fixed_replay || block->bytes % NTFS_LOG_SECTOR_BYTES ||
            (block->kind == INDEX_RECORD && !CheckIndexHome(image, block, overlay, updated)))
            return 0;
        if (block->kind == RAW) {
            if (!BitmapChangesFit(image, block, disk))
                return 0;
        } else {
            /* Keeping the original LSN preserves the redo decisions.
             * Keeping the fixup tag lets either sector be read after a
             * cut. The overlay still has the same logical contents. */
            SetHomeProtection(disk, block->bytes, tag, original_tag, original_lsn);
            SetHomeProtection(block->data, block->bytes, tag, original_tag, original_lsn);
        }
        if (!*homes) {
            unsigned sectors = 0, n;

            for (n = i; n < replay->blocks_count; ++n)
                if (replay->blocks[n]->fixed_replay && replay->blocks[n]->changed)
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
                                                 enum NTFSMountReplayStatus *status)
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
    walk = NTFSOpenLogWalk(source, limits);
    if (!walk || (!limits && NTFSLogHasIncompleteTail(walk)))
        goto done;
    replay->newest = NTFSLogNewest(walk);
    if (!NTFSVisitLogUpdates(walk, &analysis, Apply, replay) || !EncodeUpdates(replay, limits != NULL))
        goto done;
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
    return PrepareLogRecovery(io, block_limit, NULL, hibernated, NULL);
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
    static const struct NTFSLogLimits limits = {
        .record_bytes = 128u * 1024,
        .record_reads = 32768,
        .transactions = 256,
        .dirty_clusters = 16384,
        .undo_records = 8192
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
    replay = PrepareLogRecovery(&bounded, 1024, &limits, NULL, status);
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
        unsigned count = 0;
        int closed = image && PrepareRecoveryHomes(image, replay, &overlay, &updated, &homes, &count) ?
            NTFSLogImageCloseMountRecovery(image, replay->newest, replay->newest_bytes, homes, count) : 0;

        free(homes);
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

        for (i = 0; i < replay->blocks_count; ++i) {
            struct Block *block = replay->blocks[i];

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

    if (!io->write || !(replay = NTFSPrepareLogRecovery(io, 32768, hibernated)))
        return 0;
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
