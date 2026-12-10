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

/* Older AROS logs used protected sector copies. The native NTFS client
 * replays FILE updates into decoded records and protects them at flush. */
static int LoggedFileLayout(const uint8_t *data, uint32_t bytes, unsigned *offset, int *decoded)
{
    unsigned at = SequenceOffset(data, bytes, "FILE");
    uint32_t stride;
    int raw = 1, restored = 1;

    if (!at)
        return 0;
    for (stride = UPDATE_STRIDE; stride <= bytes; stride += UPDATE_STRIDE) {
        uint16_t trailer = NTFSGet16(data + stride - 2);

        raw &= trailer == NTFSGet16(data + at);
        restored &= trailer == NTFSGet16(data + at + 2 * (stride / UPDATE_STRIDE));
    }
    if (!raw && !restored)
        return 0;
    *offset = at;
    *decoded = !raw;
    return 1;
}

int NTFSDecodeLoggedFile(void *record, uint32_t bytes, int *decoded)
{
    unsigned offset;
    int logical;

    if (!LoggedFileLayout(record, bytes, &offset, &logical))
        return 0;
    if (logical)
        *decoded = 1;
    else if (NTFSDecodeRecord(record, bytes, "FILE") != NTFS_RECORD_OK)
        return 0;
    return 1;
}

int NTFSLoggedFileImage(const void *record, void *disk_record, uint32_t bytes)
{
    uint8_t *disk = disk_record;
    unsigned offset;
    uint32_t stride;
    int logical;

    if (!LoggedFileLayout(record, bytes, &offset, &logical))
        return 0;
    memcpy(disk, record, bytes);
    if (logical)
        for (stride = UPDATE_STRIDE; stride <= bytes; stride += UPDATE_STRIDE)
            NTFSPut16(disk + stride - 2, NTFSGet16(disk + offset));
    return 1;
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


uint32_t NTFSSecurityHash(const uint8_t *sd, uint32_t size)
{
    uint32_t hash = 0, offset;

    for (offset = 0; size - offset >= 4; offset += 4)
        hash = ((hash << 3) | (hash >> 29)) + NTFSGet32(sd + offset);
    return hash;
}

int NTFSCompareFileNameValues(const uint8_t *a, uint32_t a_bytes, const uint8_t *b, uint32_t b_bytes)
{
    int order = memcmp(a, b, a_bytes < b_bytes ? a_bytes : b_bytes);

    return order ? order : (a_bytes > b_bytes) - (a_bytes < b_bytes);
}

/* Order unnamed resident $FILE_NAME attributes by their value. Keep
 * the instance IDs intact so open locks and directory cursors still
 * refer to the same names. Scratch is disjoint from the decoded record. */
int NTFSOrderFileNames(uint8_t *record, uint8_t *scratch, uint32_t bytes)
{
    uint32_t first, used, at, length, beginning = 0;

    if (bytes < 48 || memcmp(record, "FILE", 4))
        return 0;
    first = NTFSGet16(record + 20);
    used = NTFSGet32(record + 24);
    if (first < 48 || (first & 7) || first >= used || used > bytes)
        return 0;

    for (at = first; used - at >= 4; at += length) {
        const uint8_t *attr = record + at;
        uint32_t type = NTFSGet32(attr), start, value, value_bytes;

        if (type > 0x30)
            return 1;
        if (used - at < 24)
            return 0;
        length = NTFSGet32(attr + 4);
        if (length < 24 || (length & 7) || length > used - at)
            return 0;
        if (type != 0x30) {
            if (beginning)
                return 0;
            continue;
        }
        value = NTFSGet16(attr + 20);
        value_bytes = NTFSGet32(attr + 16);
        if (attr[8] || attr[9] || value < 24 || value > length ||
            value_bytes < 66 || value_bytes > length - value)
            return 0;
        if (!beginning)
            beginning = at;
        for (start = beginning; start < at;) {
            const uint8_t *earlier = record + start;

            if (NTFSCompareFileNameValues(attr + value, value_bytes,
                                          earlier + NTFSGet16(earlier + 20), NTFSGet32(earlier + 16)) < 0)
                break;
            start += NTFSGet32(earlier + 4);
        }
        if (start < at) {
            memcpy(scratch, attr, length);
            memmove(record + start + length, record + start, at - start);
            memcpy(record + start, scratch, length);
        }
    }
    return 0;
}

void NTFSInitEmptyFileRecord(uint8_t *record, unsigned bytes, uint32_t number)
{
    unsigned fixups = bytes / 512 + 1;
    unsigned first = (48 + 2 * fixups + 7) & ~7u;

    memset(record, 0, bytes);
    memcpy(record, "FILE", 4);
    NTFSPut16(record + 4, 48);
    NTFSPut16(record + 6, fixups);
    NTFSPut16(record + 20, first);
    NTFSPut32(record + 24, first + 8);
    NTFSPut32(record + 28, bytes);
    NTFSPut32(record + 44, number);
    NTFSPut32(record + first, UINT32_MAX);
}
