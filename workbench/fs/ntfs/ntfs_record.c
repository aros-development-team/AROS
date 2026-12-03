/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <string.h>

#include "ntfs_record.h"

/* The update sequence stride is independent of device geometry. */
#define UPDATE_STRIDE 512

static unsigned SequenceOffset(const uint8_t *record, uint32_t bytes, const char *magic)
{
    unsigned offset, count;

    if (!record || !magic || bytes < UPDATE_STRIDE || bytes % UPDATE_STRIDE ||
        memcmp(record, magic, 4) != 0)
        return 0;
    offset = NTFSGet16(record + 4);
    count = NTFSGet16(record + 6);
    if (count != bytes / UPDATE_STRIDE + 1 ||
        offset < 8 || (offset & 1) || offset > UPDATE_STRIDE - 2 ||
        count > (UPDATE_STRIDE - 2 - offset) / 2)
        return 0;
    return offset;
}

enum NTFSRecordResult NTFSDecodeRecord(void *record, uint32_t bytes, const char *magic)
{
    uint8_t *data = record;
    unsigned offset = SequenceOffset(data, bytes, magic);
    uint32_t stride;

    if (!offset)
        return NTFS_RECORD_INVALID;

    /* Check all tags before restoring any sector trailer. */
    for (stride = UPDATE_STRIDE; stride <= bytes; stride += UPDATE_STRIDE)
        if (NTFSGet16(data + stride - 2) != NTFSGet16(data + offset))
            return NTFS_RECORD_TORN;
    for (stride = UPDATE_STRIDE; stride <= bytes; stride += UPDATE_STRIDE) {
        offset += 2;
        memcpy(data + stride - 2, data + offset, 2);
    }
    return NTFS_RECORD_OK;
}

/* Advance the tag in the private decoded record and write a disjoint image. */
enum NTFSRecordResult NTFSEncodeRecord(void *record, void *disk_record, uint32_t bytes,
                                       const char *magic)
{
    uint8_t *data = record, *output = disk_record;
    uintptr_t src = (uintptr_t)data, dst = (uintptr_t)output;
    uintptr_t distance = src < dst ? dst - src : src - dst;
    unsigned offset = SequenceOffset(data, bytes, magic);
    uint16_t tag;
    uint32_t stride;

    if (!offset || !output || distance < bytes)
        return NTFS_RECORD_INVALID;
    tag = NTFSGet16(data + offset) + 1;
    if (!tag || tag == UINT16_MAX)
        tag = 1;
    NTFSPut16(data + offset, tag);
    memcpy(output, data, bytes);
    for (stride = UPDATE_STRIDE; stride <= bytes; stride += UPDATE_STRIDE) {
        offset += 2;
        memcpy(output + offset, output + stride - 2, 2);
        NTFSPut16(output + stride - 2, tag);
    }
    return NTFS_RECORD_OK;
}
