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

#include "ntfs_log_write.h"

#define BOOT_SECTOR_BYTES 512u
#define FILE_RECORD_BYTES 1024u
#define MAX_RUNS (FILE_RECORD_BYTES / 3)
#define LOG_FILE_RECORD 2u
#define VOLUME_FILE_RECORD 3u
#define ROOT_FILE_RECORD 5u
#define BITMAP_FILE_RECORD 6u
#define UPCASE_FILE_RECORD 10u
#define FILE_NAME_BYTES 66u
#define MOUNT_ROOT_INDEX_PAGES 512u
#define LOG_INDEX_BYTES 4096u
#define ATTRIBUTE_LIST 0x20u
#define ATTRIBUTE_NAME 0x30u
#define ATTRIBUTE_VOLUME_INFO 0x70u
#define ATTRIBUTE_DATA 0x80u
#define ATTRIBUTE_INDEX_ROOT 0x90u
#define ATTRIBUTE_INDEX_ALLOCATION 0xa0u
#define ATTRIBUTE_BITMAP 0xb0u
#define NTFS_REFERENCE_RECORD 0xffffffffffffULL
#define NTFS_RECORD_IN_USE 0x01u
#define NTFS_RECORD_DIRECTORY 0x02u
#define NTFS_FLAG_ALLOWED 0x0081u
#define CHECK_BUFFER_BYTES 32768u
#define ATTRIBUTE_LIST_ENTRY_BYTES 26u
#define ATTRIBUTE_LIST_MAX_BYTES (256u * 1024u)

struct DataRun {
    uint64_t lcn;
    uint64_t clusters;
};

struct DataStream {
    uint64_t size;
    unsigned count;
    struct DataRun runs[MAX_RUNS];
};

struct NTFSLogImage {
    struct NTFSLogSource source;
    struct NTFSImageIO io;
    int (*read_log)(void *, uint64_t, void *, uint32_t);
    struct NTFSLogGeometry geometry;
    uint64_t mirror;
    struct DataStream mft;
    struct DataStream log;
};

static int ReadAt(const struct NTFSLogSource *source, uint64_t offset, void *out, uint32_t bytes)
{
    return offset <= source->size && bytes <= source->size - offset &&
        source->read(source->context, offset, out, bytes);
}

static uint64_t RunInteger(const uint8_t *p, unsigned bytes)
{
    uint64_t value = 0;

    while (bytes)
        value = (value << 8) | p[--bytes];
    return value;
}

static int DecodeRuns(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                      struct DataStream *stream)
{
    uint64_t lcn = 0, first = NTFSGet64(attribute + 16), vcn = first;
    uint32_t offset = NTFSGet16(attribute + 32);
    unsigned name_at = NTFSGet16(attribute + 10);
    unsigned name_bytes = 2u * attribute[9];
    const uint8_t *p, *end = attribute + bytes;

    if (offset < 64 || offset >= bytes || first >= image->geometry.clusters || NTFSGet16(attribute + 12) ||
        (name_bytes && (name_at < 64 || name_at > offset || name_bytes > offset - name_at)))
        return 0;
    stream->count = 0;

    for (p = attribute + offset; p < end && *p;) {
        unsigned sizes = *p++, count_bytes = sizes & 15, lcn_bytes = sizes >> 4;
        uint64_t count, delta;

        if (!count_bytes || count_bytes > 8 || !lcn_bytes || lcn_bytes > 8 ||
            (size_t)(end - p) < count_bytes + lcn_bytes || (p[count_bytes - 1] & 0x80))
            return 0;
        count = RunInteger(p, count_bytes);
        p += count_bytes;
        delta = RunInteger(p, lcn_bytes);
        if (p[lcn_bytes - 1] & 0x80) {
            if (lcn_bytes < 8)
                delta |= UINT64_MAX << (8 * lcn_bytes);
            delta = 0 - delta;
            if (delta > lcn)
                return 0;
            lcn -= delta;
        } else {
            if (delta >= image->geometry.clusters - lcn)
                return 0;
            lcn += delta;
        }
        if (!count || count > image->geometry.clusters - vcn || !lcn || count > image->geometry.clusters - lcn ||
            stream->count == MAX_RUNS)
            return 0;
        stream->runs[stream->count++] = (struct DataRun){ lcn, count };
        vcn += count;
        p += lcn_bytes;
    }
    return p < end && vcn > first && NTFSGet64(attribute + 24) == vcn - 1;
}

/* System streams and the attribute list itself need a complete run list. */
static int DecodeStream(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                        struct DataStream *stream)
{
    uint64_t allocated = NTFSGet64(attribute + 40);

    stream->size = NTFSGet64(attribute + 48);
    return !NTFSGet64(attribute + 16) && stream->size && stream->size <= allocated &&
        NTFSGet64(attribute + 56) == stream->size && DecodeRuns(attribute, bytes, image, stream) &&
        allocated == (NTFSGet64(attribute + 24) + 1) * image->geometry.cluster_bytes;
}

static int FileBounds(const uint8_t *record, unsigned *first, unsigned *used)
{
    *first = NTFSGet16(record + 20);
    *used = NTFSGet32(record + 24);
    return !memcmp(record, "FILE", 4) && *used <= FILE_RECORD_BYTES &&
        *first >= 48 && *first >= NTFSGet16(record + 4) + 2u * NTFSGet16(record + 6) &&
        !(*first & 7) && *first <= *used && NTFSGet32(record + 28) == FILE_RECORD_BYTES;
}

static unsigned AttributeSize(const uint8_t *attr, unsigned remaining)
{
    unsigned size;

    if (remaining < 24 || NTFSGet32(attr) == UINT32_MAX || attr[8] > 1)
        return 0;
    size = NTFSGet32(attr + 4);
    return size >= (attr[8] ? 64u : 24u) && size <= remaining && !(size & 7) ? size : 0;
}

static int FindData(uint8_t *record, const struct NTFSLogImage *image, struct DataStream *stream)
{
    unsigned first, used, at, bytes;

    if (NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK ||
        !FileBounds(record, &first, &used) || !(NTFSGet16(record + 22) & 1) || NTFSGet64(record + 32))
        return 0;
    for (at = first; (bytes = AttributeSize(record + at, used - at)) != 0; at += bytes) {
        const uint8_t *attr = record + at;

        if (NTFSGet32(attr) == ATTRIBUTE_DATA && !attr[9])
            return attr[8] && DecodeStream(attr, bytes, image, stream);
    }
    return 0;
}

static int ReadStream(const struct NTFSLogImage *image, const struct DataStream *stream,
                      uint64_t offset, void *buffer, uint32_t bytes)
{
    struct NTFSLogSource source = image->io.volume;
    uint8_t *out = buffer;
    unsigned i;

    if (offset > stream->size || bytes > stream->size - offset)
        return 0;
    if (stream == &image->log && image->read_log)
        source.read = image->read_log;
    for (i = 0; bytes && i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];
        uint64_t extent = run->clusters * image->geometry.cluster_bytes;
        uint32_t part;

        if (offset >= extent) {
            offset -= extent;
            continue;
        }
        part = extent - offset < bytes ? extent - offset : bytes;
        if (!ReadAt(&source, run->lcn * image->geometry.cluster_bytes + offset, out, part))
            return 0;
        out += part;
        bytes -= part;
        offset = 0;
    }
    return !bytes;
}

static int ReadLog(void *context, uint64_t offset, void *out, uint32_t bytes)
{
    const struct NTFSLogImage *image = context;

    return ReadStream(image, &image->log, offset, out, bytes);
}

struct NTFSLogImage *NTFSOpenLogImage(const struct NTFSImageIO *io)
{
    uint8_t boot[BOOT_SECTOR_BYTES], record[FILE_RECORD_BYTES];
    struct NTFSLogImage *image;
    uint64_t sectors, mft;
    unsigned sectors_per_cluster;

    if (!ReadAt(&io->volume, 0, boot, sizeof(boot)) || memcmp(boot + 3, "NTFS    ", 8) ||
        NTFSGet16(boot + 11) != BOOT_SECTOR_BYTES || NTFSGet16(boot + 510) != 0xaa55)
        return NULL;
    sectors = NTFSGet64(boot + 40);
    mft = NTFSGet64(boot + 48);
    sectors_per_cluster = boot[13];
    if (!sectors_per_cluster || sectors_per_cluster > 8 || (sectors_per_cluster & (sectors_per_cluster - 1)) ||
        !sectors || sectors > io->volume.size / BOOT_SECTOR_BYTES ||
        (boot[64] != 246 && (boot[64] > 2 || boot[64] * sectors_per_cluster != 2)))
        return NULL;

    image = malloc(sizeof(*image));
    if (!image)
        return NULL;
    image->io = *io;
    image->read_log = NULL;
    image->geometry.cluster_bytes = sectors_per_cluster * BOOT_SECTOR_BYTES;
    image->geometry.clusters = sectors / sectors_per_cluster;
    image->geometry.index_bytes = boot[68] <= 8 ? boot[68] * image->geometry.cluster_bytes :
        boot[68] == 244 ? 4096 : 0;
    image->mirror = NTFSGet64(boot + 56);

    if (!mft || mft >= image->geometry.clusters ||
        !ReadAt(&io->volume, mft * image->geometry.cluster_bytes, record, sizeof(record)) ||
        !FindData(record, image, &image->mft) || image->mft.runs[0].lcn != mft ||
        !ReadStream(image, &image->mft, LOG_FILE_RECORD * FILE_RECORD_BYTES, record, sizeof(record)) ||
        !FindData(record, image, &image->log))
        goto fail;
    image->source = (struct NTFSLogSource){ image, image->log.size, ReadLog };
    return image;

fail:
    free(image);
    return NULL;
}

struct NTFSLogImage *NTFSOpenNativeLogImage(const struct NTFSNativeIO *io)
{
    struct NTFSLogImage *image = NTFSOpenLogImage(&io->image);

    if (image)
        image->read_log = io->read_log;
    return image;
}

void NTFSCloseLogImage(struct NTFSLogImage *image)
{
    free(image);
}

const struct NTFSLogSource *NTFSLogImageSource(const struct NTFSLogImage *image)
{
    return &image->source;
}


const struct NTFSLogGeometry *NTFSLogImageGeometry(const struct NTFSLogImage *image)
{
    return &image->geometry;
}

static int ImageBounds(const struct NTFSLogImage *image, uint64_t at, uint32_t bytes)
{
    uint64_t end = image->geometry.clusters * image->geometry.cluster_bytes;

    return at <= end && bytes <= end - at;
}

int NTFSLogImageRead(const struct NTFSLogImage *image, uint64_t at, void *data, uint32_t bytes)
{
    return ImageBounds(image, at, bytes) && ReadAt(&image->io.volume, at, data, bytes);
}

int NTFSLogImageWrite(const struct NTFSLogImage *image, uint64_t at, const void *data, uint32_t bytes)
{
    return image->io.write && ImageBounds(image, at, bytes) &&
        image->io.write(image->io.volume.context, at, data, bytes);
}

static int OverlapsStream(const struct NTFSLogImage *image, const struct DataStream *stream,
                          uint64_t at, uint64_t bytes)
{
    uint64_t cluster_bytes = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];

        if (at < (run->lcn + run->clusters) * cluster_bytes && run->lcn * cluster_bytes < at + bytes)
            return 1;
    }
    return 0;
}

static int StreamPlacement(const struct NTFSLogImage *image, const struct DataStream *stream,
                           uint64_t at, uint64_t physical, unsigned bytes)
{
    unsigned i;

    for (i = 0; bytes && i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];
        uint64_t extent = run->clusters * image->geometry.cluster_bytes;
        uint64_t start = run->lcn * image->geometry.cluster_bytes;
        unsigned part;

        if (at >= extent) {
            at -= extent;
            continue;
        }
        if (physical != start + at)
            return 0;
        part = extent - at < bytes ? (unsigned)(extent - at) : bytes;
        bytes -= part;
        physical += part;
        at = 0;
    }
    return !bytes;
}

static const uint8_t *ResidentValue(const uint8_t *attr, unsigned bytes, unsigned *size)
{
    unsigned value = NTFSGet16(attr + 20);

    *size = NTFSGet32(attr + 16);
    if (attr[8] || value < 24 || value > bytes || *size > bytes - value)
        return NULL;
    return attr + value;
}

static const uint8_t *ReadAttributeList(const struct NTFSLogImage *image, const uint8_t *attr,
                                        unsigned attr_bytes, struct DataStream *stream,
                                        uint8_t **storage, unsigned *bytes)
{
    unsigned read_bytes;

    if (NTFSGet16(attr + 12))
        return NULL;
    if (!attr[8])
        return ResidentValue(attr, attr_bytes, bytes);
    if (!DecodeStream(attr, attr_bytes, image, stream) || stream->size > ATTRIBUTE_LIST_MAX_BYTES)
        return NULL;
    *bytes = stream->size;
    /* Device reads are sector-aligned. Parse only the initialized value. */
    read_bytes = (*bytes + BOOT_SECTOR_BYTES - 1) & ~(BOOT_SECTOR_BYTES - 1u);
    stream->size = read_bytes;
    *storage = malloc(read_bytes);
    return *storage && ReadStream(image, stream, 0, *storage, read_bytes) ? *storage : NULL;
}

static unsigned AttributeListEntrySize(const uint8_t *entry, unsigned remaining)
{
    unsigned length, name_bytes, name_at;

    if (remaining < ATTRIBUTE_LIST_ENTRY_BYTES)
        return 0;
    length = NTFSGet16(entry + 4);
    name_bytes = 2u * entry[6];
    name_at = entry[7];
    if (length < ATTRIBUTE_LIST_ENTRY_BYTES || length > remaining || (length & 7u) ||
        (name_bytes && (name_at < ATTRIBUTE_LIST_ENTRY_BYTES || name_at > length ||
                        name_bytes > length - name_at)))
        return 0;
    return length;
}

struct TargetRange {
    uint64_t offset, physical;
    uint32_t type;
    unsigned bytes;
};

/* A logged block can straddle extent boundaries, but its used portion
 * in each extent must still map to consecutive physical bytes. */
static int CoverStreamRange(const struct NTFSLogImage *image, const struct DataStream *stream,
                            uint64_t first, uint64_t end, const struct TargetRange *target,
                            unsigned *covered)
{
    uint64_t start = first > target->offset ? first : target->offset;
    uint64_t skip = start - target->offset;
    unsigned part;

    if (start >= end || skip >= target->bytes)
        return 1;
    part = target->bytes - (unsigned)skip;
    if (part > end - start)
        part = (unsigned)(end - start);
    if (!StreamPlacement(image, stream, start - first, target->physical + skip, part))
        return 0;
    *covered += part;
    return 1;
}

static int ReadSystemRecord(const struct NTFSLogImage *image, unsigned id, uint8_t *record,
                            unsigned *first, unsigned *used)
{
    return ReadStream(image, &image->mft, (uint64_t)id * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES) &&
        NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK &&
        FileBounds(record, first, used) && (NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) &&
        !NTFSGet64(record + 32);
}

static int ReadFileRecord(const struct NTFSLogImage *image, uint64_t reference, uint8_t *record,
                          unsigned *first, unsigned *used)
{
    uint64_t id = reference & NTFS_REFERENCE_RECORD;

    return ReadStream(image, &image->mft, id * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES) &&
        NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK &&
        FileBounds(record, first, used) && (NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) &&
        NTFSGet16(record + 16) == (reference >> 48);
}

static int SameListStream(const uint8_t *a, const uint8_t *b)
{
    return NTFSGet32(a) == NTFSGet32(b) && a[6] == b[6] &&
        (!a[6] || !memcmp(a + a[7], b + b[7], 2u * a[6]));
}

static const uint8_t *FindListExtent(const uint8_t *record, unsigned first, unsigned used,
                                     const uint8_t *entry, unsigned *bytes)
{
    uint64_t vcn = NTFSGet64(entry + 8);
    unsigned pos, size, name_bytes = 2u * entry[6];

    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        unsigned name_at = NTFSGet16(attr + 10);

        if (NTFSGet32(attr) != NTFSGet32(entry) ||
            (attr[8] ? NTFSGet64(attr + 16) != vcn : vcn != 0) ||
            (!vcn && NTFSGet16(attr + 14) != NTFSGet16(entry + 24)) || 2u * attr[9] != name_bytes)
            continue;
        if (name_bytes && (name_at < (attr[8] ? 64u : 24u) || name_at > size || name_bytes > size - name_at ||
                           memcmp(attr + name_at, entry + entry[7], name_bytes)))
            continue;
        *bytes = size;
        return attr;
    }
    return NULL;
}

static int TargetInListStream(const struct NTFSLogImage *image, uint64_t reference,
                               const struct TargetRange *target, const uint8_t *entry,
                               const uint8_t *end, struct DataStream *stream)
{
    uint8_t record[FILE_RECORD_BYTES];
    uint64_t next_vcn = 0, allocated_clusters = 0;
    uint32_t cluster_bytes = image->geometry.cluster_bytes;
    unsigned covered = 0;

    for (; entry < end; entry += NTFSGet16(entry + 4)) {
        const uint8_t *attr;
        uint64_t vcn = NTFSGet64(entry + 8), extended_ref = NTFSGet64(entry + 16);
        unsigned first, used, size;

        if (vcn != next_vcn || !ReadFileRecord(image, extended_ref, record, &first, &used) ||
            NTFSGet64(record + 32) != (extended_ref == reference ? 0 : reference))
            return 0;
        attr = FindListExtent(record, first, used, entry, &size);
        if (!attr || !attr[8] || !DecodeRuns(attr, size, image, stream))
            return 0;
        if (!vcn) {
            uint64_t allocated = NTFSGet64(attr + 40);

            if (allocated % cluster_bytes)
                return 0;
            allocated_clusters = allocated / cluster_bytes;
            if (allocated_clusters > image->geometry.clusters)
                return 0;
        }
        next_vcn = NTFSGet64(attr + 24) + 1;
        if (next_vcn > allocated_clusters)
            return 0;
        if (!CoverStreamRange(image, stream, vcn * cluster_bytes, next_vcn * cluster_bytes, target, &covered))
            return 0;
    }
    /* A matching address in one extent is insufficient if the stream
     * has a gap, overlap, or incomplete allocation elsewhere. */
    return covered == target->bytes && next_vcn == allocated_clusters;
}

static int TargetInList(const struct NTFSLogImage *image, uint64_t reference,
                        const struct TargetRange *target, const uint8_t *list_attr,
                        unsigned attr_bytes, struct DataStream *stream)
{
    uint8_t *storage = NULL;
    const uint8_t *list;
    unsigned bytes, offset = 0;
    int matched = 0, ok = 0;

    list = ReadAttributeList(image, list_attr, attr_bytes, stream, &storage, &bytes);
    if (!list)
        goto done;

    while (offset < bytes) {
        const uint8_t *start = list + offset;

        do {
            const uint8_t *entry = list + offset;
            unsigned length = AttributeListEntrySize(entry, bytes - offset);

            if (!length)
                goto done;
            if (!SameListStream(start, entry))
                break;
            offset += length;
        } while (offset < bytes);
        if (NTFSGet32(start) == target->type &&
            TargetInListStream(image, reference, target, start, list + offset, stream)) {
            if (matched)
                goto done;
            matched = 1;
        }
    }
    ok = matched;
done:
    free(storage);
    return ok;
}

/* Validate the logged VCN and physical address against the recovered file. */
int NTFSLogImageTarget(const struct NTFSLogImage *image, uint64_t reference, uint32_t type,
                       uint64_t at, uint64_t physical, unsigned bytes)
{
    uint8_t record[FILE_RECORD_BYTES];
    const uint8_t *list = NULL;
    unsigned first, used, size, pos, list_size = 0;
    struct DataStream *stream;
    const struct TargetRange target = { .offset = at, .physical = physical, .type = type, .bytes = bytes };
    int matched = 0;

    if (!(reference & NTFS_REFERENCE_RECORD) && type == ATTRIBUTE_DATA)
        return StreamPlacement(image, &image->mft, at, physical, bytes);
    if (!ReadFileRecord(image, reference, record, &first, &used))
        return 0;
    stream = malloc(sizeof(*stream));
    if (!stream)
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t attr_type = NTFSGet32(attr);

        if (attr_type == ATTRIBUTE_LIST && !NTFSGet64(record + 32)) {
            if (list || attr[9])
                break;
            list = attr;
            list_size = size;
        }
        if (!list && attr_type == type && attr[8] && DecodeStream(attr, size, image, stream) &&
            StreamPlacement(image, stream, at, physical, bytes))
            matched = 1;
    }
    if (size || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        matched = 0;
    else if (list)
        matched = TargetInList(image, reference, &target, list, list_size, stream);
    free(stream);
    return matched;
}

/* The two callers check one record bit or at most one index block's
 * clusters, so the bit range fits in at most two sectors. */
static int BitmapRangeClear(const struct NTFSLogImage *image, struct DataStream *bitmap,
                            uint64_t first, unsigned count, uint8_t *scratch)
{
    uint64_t at = (first / 8) & ~(uint64_t)(BOOT_SECTOR_BYTES - 1u);
    uint64_t last_byte = (first + count - 1) / 8;
    unsigned read_bytes = last_byte - at < BOOT_SECTOR_BYTES ? BOOT_SECTOR_BYTES : 2 * BOOT_SECTOR_BYTES;
    uint64_t size = bitmap->size;
    unsigned i;
    int read;

    if (last_byte >= size)
        return 0;
    bitmap->size = at + read_bytes; /* allow reading the final sector */
    read = ReadStream(image, bitmap, at, scratch, read_bytes);
    bitmap->size = size;
    if (!read)
        return 0;
    for (i = 0; i < count; ++i) {
        uint64_t bit = first + i;

        if (scratch[bit / 8 - at] & (1u << (bit % 8)))
            return 0;
    }
    return 1;
}

static int RecordBitmapClear(const struct NTFSLogImage *image, uint64_t id, uint64_t physical,
                             unsigned bytes, uint8_t *record, struct DataStream *bitmap)
{
    unsigned first, used, pos, size, bitmap_size = 0;
    const uint8_t *attr = NULL, *value;

    if (!ReadSystemRecord(image, 0, record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *candidate = record + pos;

        if (NTFSGet32(candidate) != ATTRIBUTE_BITMAP || candidate[9])
            continue;
        if (attr || NTFSGet16(candidate + 12))
            return 0;
        attr = candidate;
        bitmap_size = size;
    }
    if (!attr || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (attr[8])
        return DecodeStream(attr, bitmap_size, image, bitmap) &&
            !OverlapsStream(image, bitmap, physical, bytes) &&
            BitmapRangeClear(image, bitmap, id, 1, record);
    value = ResidentValue(attr, bitmap_size, &size);
    return value && id / 8 < size && !(value[id / 8] & (1u << (id % 8)));
}

/* A retired directory's old index contents no longer matter. Dropping
 * the change requires the original mapping and explicit retirement in
 * the recovered FILE header, record bitmap and volume bitmap. */
int NTFSLogImageRetiredIndex(const struct NTFSLogImage *original, const struct NTFSLogImage *updated,
                            uint64_t reference, uint64_t at, uint64_t physical, unsigned bytes)
{
    uint8_t record[FILE_RECORD_BYTES];
    uint64_t id = reference & NTFS_REFERENCE_RECORD;
    unsigned first, used;
    uint16_t sequence = reference >> 48, retired = sequence + 1;
    uint32_t cluster_bytes = updated->geometry.cluster_bytes;
    uint64_t lcn = physical / cluster_bytes;
    struct DataStream *bitmap;
    int free_block = 0;

    if (id <= ROOT_FILE_RECORD || !sequence || cluster_bytes != original->geometry.cluster_bytes ||
        !bytes || bytes != updated->geometry.index_bytes || bytes % cluster_bytes ||
        bytes > LOG_INDEX_BYTES || physical % cluster_bytes ||
        !NTFSLogImageRange(updated, physical, bytes) || OverlapsStream(updated, &updated->mft, physical, bytes) ||
        !ReadFileRecord(original, reference, record, &first, &used) ||
        !(NTFSGet16(record + 22) & NTFS_RECORD_DIRECTORY) ||
        !NTFSLogImageTarget(original, reference, ATTRIBUTE_INDEX_ALLOCATION, at, physical, bytes))
        return 0;
    if (!ReadStream(updated, &updated->mft, id * FILE_RECORD_BYTES, record, sizeof(record)) ||
        NTFSDecodeRecord(record, sizeof(record), "FILE") != NTFS_RECORD_OK ||
        !FileBounds(record, &first, &used) || (NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) ||
        NTFSGet64(record + 32) ||
        (NTFSGet16(record + 16) != sequence && NTFSGet16(record + 16) != (retired ? retired : 1)))
        return 0;

    bitmap = malloc(sizeof(*bitmap));
    if (!bitmap)
        return 0;
    if (RecordBitmapClear(updated, id, physical, bytes, record, bitmap) &&
        ReadStream(updated, &updated->mft, BITMAP_FILE_RECORD * FILE_RECORD_BYTES, record, sizeof(record)) &&
        FindData(record, updated, bitmap) && !OverlapsStream(updated, bitmap, physical, bytes))
        free_block = BitmapRangeClear(updated, bitmap, lcn, bytes / cluster_bytes, record);
    free(bitmap);
    return free_block;
}

int NTFSLogImageRange(const struct NTFSLogImage *image, uint64_t at, unsigned bytes)
{
    uint64_t cluster_bytes = image->geometry.cluster_bytes;
    uint64_t mirror = image->mirror * cluster_bytes;

    return at >= cluster_bytes && ImageBounds(image, at, bytes) &&
        (at >= mirror + 4 * FILE_RECORD_BYTES || mirror >= at + bytes) &&
        !OverlapsStream(image, &image->log, at, bytes);
}

int NTFSLogImageSameStream(const struct NTFSLogImage *a, const struct NTFSLogImage *b)
{
    unsigned i;

    if (a->log.size != b->log.size || a->log.count != b->log.count)
        return 0;
    for (i = 0; i < a->log.count; ++i)
        if (a->log.runs[i].lcn != b->log.runs[i].lcn || a->log.runs[i].clusters != b->log.runs[i].clusters)
            return 0;
    return 1;
}

static int HibernationFile(const uint8_t *name, unsigned size)
{
    static const char hiber[] = "hiberfil.sys";
    unsigned i;

    if (size < 66 || (NTFSGet64(name) & NTFS_REFERENCE_RECORD) != 5 ||
        name[64] != sizeof(hiber) - 1 || size < 66 + 2 * (sizeof(hiber) - 1))
        return 0;
    for (i = 0; i < sizeof(hiber) - 1; ++i) {
        unsigned c = NTFSGet16(name + 66 + i * 2);

        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (c != (unsigned char)hiber[i])
            return 0;
    }
    return 1;
}

struct LogLSNScan;

struct LogLSNScan {
    struct DataStream stream;
    uint8_t page[NTFS_WRITE_LOG_PAGE];
    uint64_t newest;
};

static void IncludeLSN(struct LogLSNScan *scan, const uint8_t *record)
{
    uint64_t lsn = NTFSGet64(record + 8);

    if (lsn > scan->newest)
        scan->newest = lsn;
}

static int CheckIndexLSNs(const struct NTFSLogImage *image, struct LogLSNScan *scan,
                          const uint8_t *attr, unsigned bytes)
{
    uint64_t at;

    if (!attr[8] || NTFSGet64(attr + 16))
        return 0;
    if (!NTFSGet64(attr + 48) && !NTFSGet64(attr + 56))
        return 1; /* no initialized index blocks */
    if (!DecodeStream(attr, bytes, image, &scan->stream) ||
        scan->stream.size % sizeof(scan->page))
        return 0;
    for (at = 0; at < scan->stream.size; at += sizeof(scan->page)) {
        if (!ReadStream(image, &scan->stream, at, scan->page, sizeof(scan->page)))
            return 0;
        if (!NTFSGet32(scan->page))
            continue; /* unused, zero-initialized index block */
        if (NTFSDecodeRecord(scan->page, sizeof(scan->page), "INDX") != NTFS_RECORD_OK)
            return 0;
        IncludeLSN(scan, scan->page);
    }
    return 1;
}


static int CheckRecoveredRecords(const struct NTFSLogImage *image, uint8_t *buffer,
                                 struct LogLSNScan *scan)
{
    uint64_t at = 0;
    int version = 0;

    if (image->mft.size % FILE_RECORD_BYTES)
        return 0;
    /* Walk the initialized records, including extension records. Require
     * readable file names before ruling out a Windows hibernation file. */
    while (at < image->mft.size) {
        unsigned part = image->mft.size - at < CHECK_BUFFER_BYTES ?
            image->mft.size - at : CHECK_BUFFER_BYTES;
        unsigned i;

        if (!ReadStream(image, &image->mft, at, buffer, part))
            return 0;
        for (i = 0; i < part; i += FILE_RECORD_BYTES) {
            uint8_t *record = buffer + i;
            unsigned first, used, size, pos;
            int volume = at + i == 3 * FILE_RECORD_BYTES;

            if (!(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) && !volume) {
                if (scan && NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK)
                    IncludeLSN(scan, record);
                continue;
            }
            if (NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK ||
                !FileBounds(record, &first, &used))
                return 0;
            if (scan)
                IncludeLSN(scan, record);
            for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
                const uint8_t *attr = record + pos, *value;
                unsigned bytes, type = NTFSGet32(attr);

                if (scan && type == ATTRIBUTE_INDEX_ALLOCATION &&
                    !CheckIndexLSNs(image, scan, attr, size))
                    return 0;
                if (scan && type == ATTRIBUTE_INDEX_ROOT) {
                    value = ResidentValue(attr, size, &bytes);
                    if (!value || bytes < 16 || NTFSGet32(value + 8) != sizeof(scan->page))
                        return 0;
                }
                if (type != ATTRIBUTE_NAME && !(volume && type == ATTRIBUTE_VOLUME_INFO))
                    continue;
                value = ResidentValue(attr, size, &bytes);
                if (!value)
                    return 0;
                if (type == ATTRIBUTE_NAME) {
                    if (bytes < 66 || bytes < 66u + 2u * value[64])
                        return 0;
                    if (HibernationFile(value, bytes))
                        return -1;
                }
                if (type == ATTRIBUTE_VOLUME_INFO) {
                    if (bytes < 12 || value[8] != 3 || value[9] != 1 ||
                        (NTFSGet16(value + 10) & ~(scan ? 0x80u : NTFS_FLAG_ALLOWED)))
                        return 0;
                    version = 1;
                }
            }
            if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
                return 0;
        }
        at += part;
    }
    return version;
}

int NTFSLogImageCanRecover(const struct NTFSLogImage *image)
{
    uint64_t sectors;
    uint8_t boot[BOOT_SECTOR_BYTES], backup[BOOT_SECTOR_BYTES];

    if (!image->mirror || image->mirror >= image->geometry.clusters ||
        image->geometry.index_bytes != 4096 || !ReadAt(&image->io.volume, 0, boot, sizeof(boot)))
        return 0;
    sectors = NTFSGet64(boot + 40);
    /* A native volume image ends with its backup boot sector and has no
     * AROS journal tail. Recovery never clears the AROS journal. */
    return image->io.volume.size / BOOT_SECTOR_BYTES == sectors + 1 &&
        !(image->io.volume.size % BOOT_SECTOR_BYTES) && ReadAt(&image->io.volume, sectors * BOOT_SECTOR_BYTES, backup, sizeof(backup)) &&
        !memcmp(boot, backup, sizeof(boot));
}

static int CheckMountRecord(const uint8_t *record, uint64_t at, unsigned allowed_flags)
{
    unsigned first, used, pos, size;
    int volume = at == VOLUME_FILE_RECORD * FILE_RECORD_BYTES;
    int valid_volume = !volume;

    if (!FileBounds(record, &first, &used))
        return 0;
    if (!(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE))
        return !volume;

    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos, *value;
        unsigned bytes;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_NAME) {
            value = ResidentValue(attr, size, &bytes);
            if (!value || bytes < 66 || bytes < 66u + 2u * value[64])
                return 0;
            if (HibernationFile(value, bytes))
                return -1;
        } else if (volume && type == ATTRIBUTE_VOLUME_INFO) {
            value = ResidentValue(attr, size, &bytes);
            if (valid_volume || !value || bytes < 12 || value[8] != 3 || value[9] != 1 ||
                (NTFSGet16(value + 10) & ~allowed_flags))
                return 0;
            valid_volume = 1;
        }
    }
    return valid_volume && used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX;
}

int NTFSLogImageCheckMountRecord(const uint8_t *record, uint64_t at)
{
    return CheckMountRecord(record, at, NTFS_FLAG_ALLOWED);
}

struct MountRootIndex {
    struct DataStream allocation;
    uint8_t page[LOG_INDEX_BYTES];
    uint64_t children[MOUNT_ROOT_INDEX_PAGES];
    unsigned count;
    int hibernated;
};

static int VisitRootKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct MountRootIndex *index = context;
    uint64_t vcn;
    unsigned i;

    if (bytes) {
        if (bytes < 66 || bytes < 66u + 2u * key[64] ||
            (NTFSGet64(key) & NTFS_REFERENCE_RECORD) != ROOT_FILE_RECORD)
            return 0;
        if (HibernationFile(key, bytes)) {
            index->hibernated = 1;
            return 0;
        }
    }
    if (!child)
        return 1;
    if (index->count == MOUNT_ROOT_INDEX_PAGES)
        return 0;
    vcn = NTFSGet64(child);
    for (i = 0; i < index->count; ++i)
        if (index->children[i] == vcn)
            return 0;
    index->children[index->count++] = vcn;
    return 1;
}

static int IsFilenameIndexName(const uint8_t *name, unsigned units)
{
    static const uint8_t i30[] = { '$', 0, 'I', 0, '3', 0, '0', 0 };

    return units == 4 && !memcmp(name, i30, sizeof(i30));
}

static int HasFilenameIndexName(const uint8_t *attr, unsigned bytes)
{
    unsigned at = NTFSGet16(attr + 10);

    return at >= (attr[8] ? 64u : 24u) && at <= bytes && bytes - at >= 8 &&
        IsFilenameIndexName(attr + at, attr[9]);
}

struct IndexExtentProof {
    uint64_t next_vcn, clusters;
    unsigned covered;
    int found, resident;
};

/* Check the actual $I30 stream, including the slot's allocation bit.
 * A free slot can still contain an INDX page from an earlier use. */
static int CheckIndexExtent(const struct NTFSLogImage *image, const struct TargetRange *block,
                             const uint8_t *attr, unsigned bytes, struct DataStream *runs,
                             struct IndexExtentProof proof[2])
{
    const uint32_t cluster = image->geometry.cluster_bytes;
    const int bitmap = NTFSGet32(attr) == ATTRIBUTE_BITMAP;
    const uint64_t bit = block->offset / block->bytes;
    const uint64_t offset = bitmap ? bit / 8 : block->offset;
    struct IndexExtentProof *p = &proof[bitmap];
    uint64_t vcn, end;

    if (p->resident || NTFSGet16(attr + 12))
        return 0;
    if (!attr[8]) {
        unsigned name = NTFSGet16(attr + 10), start = NTFSGet16(attr + 20);
        const uint8_t *value = ResidentValue(attr, bytes, &bytes);

        if (!bitmap || p->next_vcn || !value || offset >= bytes || name > start || start - name < 8)
            return 0;
        p->resident = 1;
        p->found = (value[offset] >> (bit & 7)) & 1;
        return 1;
    }
    vcn = NTFSGet64(attr + 16);
    if (vcn != p->next_vcn || !DecodeRuns(attr, bytes, image, runs))
        return 0;
    if (!vcn) {
        uint64_t allocated = NTFSGet64(attr + 40), size = NTFSGet64(attr + 48);
        unsigned needed = bitmap ? 1 : block->bytes;

        if (allocated % cluster || size > allocated || size != NTFSGet64(attr + 56) ||
            offset > size || needed > size - offset)
            return 0;
        p->clusters = allocated / cluster;
        if (p->clusters > image->geometry.clusters)
            return 0;
    }
    end = NTFSGet64(attr + 24) + 1;
    if (end > p->clusters || (bitmap && OverlapsStream(image, runs, block->physical, block->bytes)))
        return 0;
    p->next_vcn = end;
    if (!bitmap)
        return CoverStreamRange(image, runs, vcn * cluster, end * cluster, block, &p->covered);
    if (offset / cluster >= vcn && offset / cluster < end) {
        uint8_t sector[BOOT_SECTOR_BYTES];
        unsigned within = offset % BOOT_SECTOR_BYTES;

        runs->size = (end - vcn) * cluster;
        if (!ReadStream(image, runs, offset - vcn * cluster - within, sector, sizeof(sector)))
            return 0;
        p->found = (sector[within] >> (bit & 7)) & 1;
    }
    return 1;
}

static int CheckIndexList(const struct NTFSLogImage *image, uint64_t reference,
                          const struct TargetRange *block, const uint8_t *list_attr, unsigned list_bytes,
                          struct DataStream *runs, struct IndexExtentProof proof[2])
{
    uint8_t record[FILE_RECORD_BYTES], *storage = NULL;
    const uint8_t *list = ReadAttributeList(image, list_attr, list_bytes, runs, &storage, &list_bytes);
    unsigned i, size;
    int ok = 0;

    if (!list)
        goto done;
    for (i = 0; i < list_bytes; i += size) {
        const uint8_t *entry = list + i, *attr;
        unsigned first, used, bytes;
        uint64_t owner;
        uint32_t type;

        size = AttributeListEntrySize(entry, list_bytes - i);
        if (!size)
            goto done;
        type = NTFSGet32(entry);
        if ((type != ATTRIBUTE_INDEX_ALLOCATION && type != ATTRIBUTE_BITMAP) ||
            entry[6] != 4 || !IsFilenameIndexName(entry + entry[7], entry[6]))
            continue;
        owner = NTFSGet64(entry + 16);
        if (!ReadFileRecord(image, owner, record, &first, &used) ||
            NTFSGet64(record + 32) != (owner == reference ? 0 : reference))
            goto done;
        attr = FindListExtent(record, first, used, entry, &bytes);
        if (!attr || !CheckIndexExtent(image, block, attr, bytes, runs, proof))
            goto done;
    }
    ok = 1;
done:
    free(storage);
    return ok;
}

int NTFSLogImageOwnsIndexBlock(const struct NTFSLogImage *image, uint64_t reference,
                               uint64_t at, uint64_t physical, unsigned bytes)
{
    uint8_t record[FILE_RECORD_BYTES];
    const uint8_t *attrs[2] = {NULL, NULL}, *list = NULL;
    const struct TargetRange block = { .offset = at, .physical = physical, .bytes = bytes };
    struct IndexExtentProof proof[2] = {0};
    struct DataStream *runs;
    unsigned first, used, pos, size, sizes[2], list_bytes = 0;
    int ok;

    if (!bytes || bytes != image->geometry.index_bytes || at % bytes ||
        !NTFSLogImageRange(image, physical, bytes) || OverlapsStream(image, &image->mft, physical, bytes) ||
        !ReadFileRecord(image, reference, record, &first, &used) || NTFSGet64(record + 32) ||
        !(NTFSGet16(record + 22) & NTFS_RECORD_DIRECTORY))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);
        int bitmap = type == ATTRIBUTE_BITMAP;

        if (type == ATTRIBUTE_LIST) {
            if (list || attr[9])
                return 0;
            list = attr;
            list_bytes = size;
        } else if ((type == ATTRIBUTE_INDEX_ALLOCATION || bitmap) && HasFilenameIndexName(attr, size)) {
            if (attrs[bitmap])
                return 0;
            attrs[bitmap] = attr;
            sizes[bitmap] = size;
        }
    }
    if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    runs = malloc(sizeof(*runs));
    if (!runs)
        return 0;
    if (list)
        ok = CheckIndexList(image, reference, &block, list, list_bytes, runs, proof);
    else
        ok = attrs[0] && attrs[1] && CheckIndexExtent(image, &block, attrs[0], sizes[0], runs, proof) &&
            CheckIndexExtent(image, &block, attrs[1], sizes[1], runs, proof);
    free(runs);
    return ok && proof[0].covered == bytes && proof[1].found &&
        proof[0].next_vcn == proof[0].clusters && proof[1].next_vcn == proof[1].clusters;
}

/* Resolve the original allocation bitmap independently of the verified
 * post-replay mapping. Report how many real bits lie in this block,
 * excluding the padding in the final byte or cluster. */
unsigned NTFSLogImageBitmapBits(const struct NTFSLogImage *image, uint64_t reference, uint32_t type,
                                 uint64_t at, uint64_t physical, unsigned bytes)
{
    uint64_t id = reference & NTFS_REFERENCE_RECORD, limit, bitmap_bytes;
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used, pos, size, bitmap_size = 0, index_size = 0;
    const uint8_t *bitmap = NULL, *index = NULL;
    int directory = id != 0 && id != BITMAP_FILE_RECORD;
    struct DataStream *stream;
    unsigned bits = 0;

    if (bytes != image->geometry.cluster_bytes || at % bytes ||
        type != (id == BITMAP_FILE_RECORD ? ATTRIBUTE_DATA : ATTRIBUTE_BITMAP) ||
        OverlapsStream(image, &image->mft, physical, bytes) ||
        !ReadFileRecord(image, reference, record, &first, &used) || NTFSGet64(record + 32) ||
        (directory && !(NTFSGet16(record + 22) & NTFS_RECORD_DIRECTORY)))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t attr_type = NTFSGet32(attr);

        if (directory ? !HasFilenameIndexName(attr, size) : attr[9] != 0)
            continue;
        if (attr_type == type) {
            if (bitmap || !attr[8] || NTFSGet16(attr + 12) || NTFSGet64(attr + 16))
                return 0;
            bitmap = attr;
            bitmap_size = size;
        } else if (directory && attr_type == ATTRIBUTE_INDEX_ALLOCATION) {
            if (index || !attr[8] || NTFSGet16(attr + 12) || NTFSGet64(attr + 16))
                return 0;
            index = attr;
            index_size = size;
        }
    }
    if (!bitmap || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (directory) {
        if (!index || !image->geometry.index_bytes ||
            NTFSGet64(index + 48) != NTFSGet64(index + 56) ||
            NTFSGet64(index + 48) % image->geometry.index_bytes)
            return 0;
        limit = NTFSGet64(index + 48) / image->geometry.index_bytes;
    } else {
        limit = id == BITMAP_FILE_RECORD ? image->geometry.clusters : image->mft.size / FILE_RECORD_BYTES;
    }
    if (at >= (limit + 7) / 8)
        return 0;
    bitmap_bytes = NTFSGet64(bitmap + 48);
    if (bitmap_bytes < (limit + 7) / 8)
        return 0;
    stream = malloc(sizeof(*stream));
    if (stream && (!directory || (DecodeStream(index, index_size, image, stream) &&
        !OverlapsStream(image, stream, physical, bytes))) &&
        DecodeStream(bitmap, bitmap_size, image, stream) && StreamPlacement(image, stream, at, physical, bytes)) {
        uint64_t remaining = limit - at * 8;

        bits = remaining < 8u * bytes ? (unsigned)remaining : 8u * bytes;
    }
    free(stream);
    return bits;
}

static int CheckMountRoot(const struct NTFSLogImage *image, const uint8_t *saved)
{
    uint8_t record[FILE_RECORD_BYTES], *value = NULL, *allocation = NULL;
    unsigned first, used, pos, size, bytes = 0, allocation_bytes = 0, i;
    struct MountRootIndex *index;
    int ok = 0;

    if (saved) {
        memcpy(record, saved, sizeof(record));
        if (NTFSDecodeRecord(record, sizeof(record), "FILE") != NTFS_RECORD_OK ||
            !FileBounds(record, &first, &used) ||
            NTFSGet16(record + 22) != (NTFS_RECORD_IN_USE | NTFS_RECORD_DIRECTORY) || NTFSGet64(record + 32))
            return 0;
    } else if (!ReadSystemRecord(image, ROOT_FILE_RECORD, record, &first, &used)) {
        return 0;
    }
    index = malloc(sizeof(*index));
    if (!index)
        return 0;
    index->count = 0;
    index->hibernated = 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST)
            goto done;
        if (!HasFilenameIndexName(attr, size))
            continue;
        if (type == ATTRIBUTE_INDEX_ROOT) {
            if (value)
                goto done;
            value = (uint8_t *)ResidentValue(attr, size, &bytes);
            if (!value || bytes < 32 || NTFSGet32(value) != ATTRIBUTE_NAME ||
                NTFSGet32(value + 4) != 1 || NTFSGet32(value + 8) != LOG_INDEX_BYTES)
                goto done;
        } else if (type == ATTRIBUTE_INDEX_ALLOCATION) {
            if (allocation || !attr[8])
                goto done;
            allocation = attr;
            allocation_bytes = size;
        }
    }
    if (!value || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX ||
        !NTFSLogVisitIndexKeys(value, bytes, 1, VisitRootKey, index) ||
        (index->count && (!allocation || !DecodeStream(allocation, allocation_bytes, image, &index->allocation))))
        goto done;
    for (i = 0; i < index->count; ++i) {
        uint64_t vcn = index->children[i], at;

        if (vcn >= image->geometry.clusters)
            goto done;
        at = vcn * image->geometry.cluster_bytes;
        if (at % LOG_INDEX_BYTES ||
            !ReadStream(image, &index->allocation, at, index->page, sizeof(index->page)) ||
            NTFSDecodeRecord(index->page, sizeof(index->page), "INDX") != NTFS_RECORD_OK ||
            NTFSGet64(index->page + 16) != vcn ||
            !NTFSLogVisitIndexKeys(index->page, sizeof(index->page), 0, VisitRootKey, index))
            goto done;
    }
    ok = 1;
done:
    if (index->hibernated)
        ok = -1;
    free(index);
    return ok;
}

static int CheckMountVolume(const struct NTFSLogImage *image, unsigned allowed_flags, const uint8_t *saved_root)
{
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used;
    int root = CheckMountRoot(image, saved_root);

    if (root <= 0)
        return root;
    if (!ReadSystemRecord(image, VOLUME_FILE_RECORD, record, &first, &used))
        return 0;
    return CheckMountRecord(record, VOLUME_FILE_RECORD * FILE_RECORD_BYTES, allowed_flags);
}

int NTFSLogImageCheckMount(const struct NTFSLogImage *image)
{
    return CheckMountVolume(image, NTFS_FLAG_ALLOWED, NULL);
}

int NTFSLogImageCheckWritableMount(const struct NTFSLogImage *image, const uint8_t *saved_root)
{
    return CheckMountVolume(image, 0, saved_root);
}

int NTFSLogImageCheckRecovery(const struct NTFSLogImage *image)
{
    uint8_t *buffer = malloc(CHECK_BUFFER_BYTES);
    int ok = buffer ? CheckRecoveredRecords(image, buffer, NULL) : 0;

    free(buffer);
    return ok;
}

int NTFSLogImageWriteLSN(const struct NTFSLogImage *image, uint64_t *floor)
{
    uint8_t *buffer = malloc(CHECK_BUFFER_BYTES);
    struct LogLSNScan *scan = malloc(sizeof(*scan));
    uint64_t mirror = image->mirror * image->geometry.cluster_bytes;
    unsigned i;
    int ok = 0;

    if (!buffer || !scan)
        goto done;
    scan->newest = 0;
    if (CheckRecoveredRecords(image, buffer, scan) != 1 ||
        !ReadAt(&image->io.volume, mirror, buffer, 4 * FILE_RECORD_BYTES))
        goto done;
    for (i = 0; i < 4; ++i) {
        uint8_t *record = buffer + i * FILE_RECORD_BYTES;

        if (NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK)
            goto done;
        IncludeLSN(scan, record);
    }
    *floor = scan->newest;
    ok = 1;
done:
    free(scan);
    free(buffer);
    return ok;
}


static int WriteStream(const struct NTFSLogImage *image, const struct DataStream *stream,
                       uint64_t offset, const uint8_t *data, uint32_t bytes)
{
    uint64_t cluster_bytes = image->geometry.cluster_bytes;
    unsigned i;

    if (offset > stream->size || bytes > stream->size - offset)
        return 0;
    for (i = 0; bytes && i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];
        uint64_t extent = run->clusters * cluster_bytes;
        uint32_t part;

        if (offset >= extent) {
            offset -= extent;
            continue;
        }
        part = extent - offset < bytes ? extent - offset : bytes;
        if (!NTFSLogImageWrite(image, run->lcn * cluster_bytes + offset, data, part))
            return 0;
        data += part;
        bytes -= part;
        offset = 0;
    }
    return !bytes;
}

/* In-place recovery does not write the mirror. Resolve its mapping
 * and require it to be current before publishing a clean restart. */
static int RecoveryMirrorCurrent(const struct NTFSLogImage *image)
{
    const unsigned mirrored = 4 * FILE_RECORD_BYTES;
    uint64_t mirror = image->mirror * image->geometry.cluster_bytes;
    struct DataStream *stream = malloc(sizeof(*stream));
    uint8_t *pages = malloc(2 * mirrored);
    int ok = stream && pages &&
        ReadStream(image, &image->mft, FILE_RECORD_BYTES, pages, FILE_RECORD_BYTES) &&
        FindData(pages, image, stream) &&
        StreamPlacement(image, stream, 0, mirror, mirrored) &&
        ReadStream(image, &image->mft, 0, pages, mirrored) &&
        NTFSLogImageRead(image, mirror, pages + mirrored, mirrored) &&
        !memcmp(pages, pages + mirrored, mirrored);

    free(pages);
    free(stream);
    return ok;
}

int NTFSLogImageCloseMountRecovery(const struct NTFSLogImage *image, uint64_t newest, uint32_t newest_bytes,
                                  const struct NTFSLogHomeSector *homes, unsigned count)
{
    uint8_t sectors[2][NTFS_LOG_SECTOR_BYTES];
    uint32_t peer, authority, page_bytes;
    unsigned i;

    if (!NTFSLogImageNativePlacement(image) || !RecoveryMirrorCurrent(image) ||
        !NTFSBuildLogCloseSectors(&image->source, newest, newest_bytes, sectors, &peer))
        return 0;
    for (i = 0; i < count; ++i)
        if (homes[i].at % NTFS_LOG_SECTOR_BYTES || !NTFSLogImageRange(image, homes[i].at, NTFS_LOG_SECTOR_BYTES))
            return 0;

    /* Leave the Windows journal pending through all home writes. Each
     * sector can be replayed again until the writes have been flushed. */
    if (!NTFSLogImageFlush(image))
        return -1;
    for (i = 0; i < count; ++i)
        if (!NTFSLogImageWrite(image, homes[i].at, homes[i].data, NTFS_LOG_SECTOR_BYTES))
            return -1;
    if (count && !NTFSLogImageFlush(image))
        return -1;

    /* Keep the pending authority until its peer is durably closed. */
    page_bytes = NTFSGet32(sectors[0] + 16);
    authority = page_bytes - peer;
    if (!WriteStream(image, &image->log, peer, sectors[peer != 0], sizeof(sectors[0])) ||
        !NTFSLogImageFlush(image) ||
        !WriteStream(image, &image->log, authority, sectors[authority != 0], sizeof(sectors[0])) ||
        !NTFSLogImageFlush(image))
        return -1;
    return 1;
}

/* The caller must discard its private copy if any write fails. */
int NTFSLogImageFinishRecovery(const struct NTFSLogImage *image, uint64_t newest, uint32_t newest_bytes)
{
    uint8_t header[BOOT_SECTOR_BYTES], *buffer = NULL;
    uint64_t cluster_bytes = image->geometry.cluster_bytes;
    uint64_t mirror = image->mirror * cluster_bytes;
    struct DataStream *mirror_stream = malloc(sizeof(*mirror_stream));
    uint32_t scratch_bytes, page_bytes;
    unsigned i;
    int ok = 0;

    if (!mirror_stream || !NTFSReadLogHeader(&image->source, header) ||
        !(scratch_bytes = NTFSLogScratchBytes(header)))
        goto done;
    scratch_bytes *= 2;
    if (scratch_bytes < 4 * FILE_RECORD_BYTES)
        scratch_bytes = 4 * FILE_RECORD_BYTES;
    buffer = malloc(scratch_bytes);
    if (!buffer ||
        !ReadStream(image, &image->mft, FILE_RECORD_BYTES, buffer, FILE_RECORD_BYTES) ||
        !FindData(buffer, image, mirror_stream) ||
        !StreamPlacement(image, mirror_stream, 0, mirror, 4 * FILE_RECORD_BYTES) ||
        OverlapsStream(image, &image->mft, mirror, 4 * FILE_RECORD_BYTES) ||
        OverlapsStream(image, &image->log, mirror, 4 * FILE_RECORD_BYTES))
        goto done;

    for (i = 0; i < image->log.count; ++i) {
        const struct DataRun *run = &image->log.runs[i];

        if (OverlapsStream(image, &image->mft, run->lcn * cluster_bytes, run->clusters * cluster_bytes))
            goto done;
    }
    if (!ReadStream(image, &image->mft, 0, buffer, 4 * FILE_RECORD_BYTES) ||
        !NTFSLogImageWrite(image, mirror, buffer, 4 * FILE_RECORD_BYTES))
        goto done;

    /* Keep the native log's sequence and history. An erased log could
     * restart below LSNs that are already stamped on metadata pages. */
    page_bytes = NTFSBuildCleanLogRestart(&image->source, header, buffer, scratch_bytes, newest, newest_bytes);
    ok = page_bytes && WriteStream(image, &image->log, page_bytes, buffer, page_bytes) &&
        WriteStream(image, &image->log, 0, buffer, page_bytes);
done:
    free(mirror_stream);
    free(buffer);
    return ok;
}

/* A list can describe unrelated extension attributes. Prove that its
 * only unnamed $DATA entry points to the resident value in this record. */
static int ResidentDataInBaseList(const struct NTFSLogImage *image, const uint8_t *attr,
                                  unsigned attr_bytes, uint64_t reference, uint16_t instance)
{
    struct DataStream *stream = malloc(sizeof(*stream));
    uint8_t *storage = NULL;
    const uint8_t *list;
    unsigned bytes, at = 0;
    int found = 0, ok = 0;

    if (!stream || !(list = ReadAttributeList(image, attr, attr_bytes, stream, &storage, &bytes)))
        goto done;
    while (at < bytes) {
        const uint8_t *entry = list + at;
        unsigned size = AttributeListEntrySize(entry, bytes - at);

        if (!size)
            goto done;
        at += size;
        if (NTFSGet32(entry) != ATTRIBUTE_DATA || entry[6])
            continue;
        if (found || NTFSGet64(entry + 8) || NTFSGet64(entry + 16) != reference ||
            NTFSGet16(entry + 24) != instance)
            goto done;
        found = 1;
    }
    ok = found;
done:
    free(storage);
    free(stream);
    return ok;
}

static int DescribeLogFileRecord(const struct NTFSLogImage *image, struct NTFSResidentWrite *change,
                                  const uint8_t *record, uint64_t id)
{
    uint64_t vbo = id * FILE_RECORD_BYTES, vcn;
    uint8_t mft[FILE_RECORD_BYTES];
    unsigned i;

    if (!ReadStream(image, &image->mft, 0, mft, sizeof(mft)) ||
        NTFSDecodeRecord(mft, sizeof(mft), "FILE") != NTFS_RECORD_OK)
        return 0;
    *change = (struct NTFSResidentWrite){
        .reference = (uint64_t)NTFSGet16(mft + 16) << 48, /* base $MFT record */
        .before_record = record
    };
    change->sectors_per_cluster = image->geometry.cluster_bytes / BOOT_SECTOR_BYTES;
    change->sector_in_cluster = (vbo % image->geometry.cluster_bytes) / BOOT_SECTOR_BYTES;
    vcn = vbo / image->geometry.cluster_bytes;
    change->vcn = vcn;
    for (i = 0; i < image->mft.count; ++i) {
        const struct DataRun *run = &image->mft.runs[i];

        if (vcn < run->clusters) {
            /* The recovery walker needs the sectors of one FILE record
             * to be physically contiguous, even if they span clusters. */
            uint64_t remaining = (run->clusters - vcn) * image->geometry.cluster_bytes -
                vbo % image->geometry.cluster_bytes;

            if (remaining < FILE_RECORD_BYTES)
                return 0;
            change->lcn = run->lcn + vcn;
            return 1;
        }
        vcn -= run->clusters;
    }
    return 0;
}

int NTFSLogImageDescribeResident(const struct NTFSLogImage *image, struct NTFSResidentWrite *change,
                                 const uint8_t *record, uint64_t id)
{
    unsigned first, used, pos, length, list_bytes = 0, resident_bytes = 0;
    uint16_t instance = 0;
    const uint8_t *resident = NULL, *list = NULL;
    int have_info = 0;

    if (image->log.count != 1 || id < 16 || id > UINT32_MAX)
        return 0;
    if (!FileBounds(record, &first, &used) || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
        NTFSGet16(record + 18) != 1 || NTFSGet32(record + 44) != id || NTFSGet64(record + 32))
        return 0;
    for (pos = first; (length = AttributeSize(record + pos, used - pos)) != 0; pos += length) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr), value_bytes;
        const uint8_t *value;

        if (type == 0xc0) /* $REPARSE_POINT */
            return 0;
        if (type == ATTRIBUTE_LIST) {
            if (list || attr[9])
                return 0;
            list = attr;
            list_bytes = length;
        }
        if (type == 0x10) { /* $STANDARD_INFORMATION */
            const uint32_t unsupported = 0x7c045u; /* read-only, system, device and special streams */

            value = ResidentValue(attr, length, &value_bytes);
            if (have_info || !value || value_bytes < 36 || NTFSGet32(value + 32) & unsupported)
                return 0;
            have_info = 1;
        }
        if (type != ATTRIBUTE_DATA || attr[9])
            continue;
        value = ResidentValue(attr, length, &value_bytes);
        if (resident || !value || NTFSGet16(attr + 12))
            return 0;
        resident = value;
        resident_bytes = value_bytes;
        instance = NTFSGet16(attr + 14);
    }
    if (!have_info || !resident || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX ||
        (list && !ResidentDataInBaseList(image, list, list_bytes,
                                         id | ((uint64_t)NTFSGet16(record + 16) << 48), instance)))
        return 0;

    if (!DescribeLogFileRecord(image, change, record, id))
        return 0;
    change->value_offset = resident - record;
    change->bytes = resident_bytes;
    return 1;
}

int NTFSLogImageResidentWrite(const struct NTFSLogImage *image, struct NTFSResidentWrite *change,
                             uint8_t *record, uint64_t id, unsigned offset, const uint8_t *data,
                             unsigned bytes)
{
    if (!bytes || id > UINT32_MAX ||
        !ReadStream(image, &image->mft, id * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES) ||
        NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK ||
        !NTFSLogImageDescribeResident(image, change, record, id) ||
        offset > change->bytes || bytes > change->bytes - offset)
        return 0;
    change->value_offset += offset;
    change->after = data;
    change->bytes = bytes;
    return 1;
}

static const uint8_t *SingleFileName(const uint8_t *record, unsigned *bytes, unsigned *attribute)
{
    unsigned first, used, pos, size;
    const uint8_t *name = NULL;

    if (!FileBounds(record, &first, &used))
        return NULL;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;

        if (NTFSGet32(attr) == ATTRIBUTE_LIST)
            return NULL;
        if (NTFSGet32(attr) == ATTRIBUTE_NAME) {
            if (name || attr[9] || NTFSGet16(attr + 12))
                return NULL;
            name = ResidentValue(attr, size, bytes);
            if (!name || *bytes < FILE_NAME_BYTES || FILE_NAME_BYTES + 2u * name[64] != *bytes ||
                !name[64] || name[65] > 3)
                return NULL;
            if (attribute)
                *attribute = pos;
        }
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX ? name : NULL;
}

struct ResidentIndexKey {
    const uint8_t *name;
    uint64_t reference;
    unsigned name_bytes;
    uint8_t *key;
};

static int FindResidentKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct ResidentIndexKey *match = context;

    if (child)
        return 0;
    if (!bytes || NTFSGet64(key - 16) != match->reference)
        return 1;
    if (match->key || bytes != match->name_bytes ||
        NTFSGet64(key) != NTFSGet64(match->name) ||
        memcmp(key + 64, match->name + 64, bytes - 64))
        return 0;
    match->key = (uint8_t *)key;
    return 1;
}

static int FileRecordNumberMatches(const uint8_t *file, uint64_t number)
{
    unsigned fixups = NTFSGet16(file + 4);

    /* The older header has no record number before the fixup array. */
    return fixups == 42 || (fixups >= 48 && NTFSGet32(file + 44) == number);
}

static int DirectoryRecordMatches(const uint8_t *record, uint64_t reference, unsigned *first, unsigned *used)
{
    return FileBounds(record, first, used) &&
        FileRecordNumberMatches(record, reference & NTFS_REFERENCE_RECORD) &&
        NTFSGet16(record + 22) == (NTFS_RECORD_IN_USE | NTFS_RECORD_DIRECTORY) &&
        NTFSGet16(record + 16) == (reference >> 48) && !NTFSGet64(record + 32);
}

static uint8_t *ResidentDirectoryIndex(uint8_t *parent, uint64_t reference)
{
    unsigned first, used, pos, size;
    uint8_t *index = NULL;

    if (!DirectoryRecordMatches(parent, reference, &first, &used))
        return NULL;
    for (pos = first; (size = AttributeSize(parent + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = parent + pos;
        uint32_t type = NTFSGet32(attr), root_bytes;
        const uint8_t *root;

        if (type == ATTRIBUTE_LIST || type == ATTRIBUTE_INDEX_ALLOCATION)
            return NULL;
        if (type != ATTRIBUTE_INDEX_ROOT || !HasFilenameIndexName(attr, size))
            continue;
        if (index || NTFSGet16(attr + 12) ||
            !(root = ResidentValue(attr, size, &root_bytes)) || root_bytes < 32 ||
            NTFSGet32(root) != ATTRIBUTE_NAME || NTFSGet32(root + 4) != 1 || root[28])
            return NULL;
        index = attr;
    }
    return used - pos >= 4 && NTFSGet32(parent + pos) == UINT32_MAX ? index : NULL;
}

static uint8_t *FindDirectoryKey(uint8_t *index, const uint8_t *name, unsigned bytes,
                                 uint64_t reference)
{
    struct ResidentIndexKey match = { .name = name, .reference = reference, .name_bytes = bytes };

    if (!NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16), 1,
                              FindResidentKey, &match))
        return NULL;
    return match.key;
}

int NTFSLogImageLoadFileAndParent(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *resize, uint64_t id)
{
    const uint8_t *name;
    unsigned first, used, name_bytes;

    return id >= 16 && id <= UINT32_MAX &&
        ReadStream(image, &image->mft, id * FILE_RECORD_BYTES, resize->before[0], FILE_RECORD_BYTES) &&
        NTFSDecodeRecord(resize->before[0], FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK &&
        (name = SingleFileName(resize->before[0], &name_bytes, NULL)) &&
        ReadFileRecord(image, NTFSGet64(name), resize->before[1], &first, &used);
}

int NTFSLogImagePlanResize(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *resize, unsigned size)
{
    struct NTFSResidentWrite *file = &resize->changes[0], *directory = &resize->changes[1];
    uint8_t *record = resize->after[0], *parent = resize->after[1], *key;
    const uint8_t *name;
    uint64_t id = NTFSGet32(resize->before[0] + 44), parent_id, reference;
    unsigned name_bytes, pos, first, used;
    struct NTFSLogPatch patch;

    if (size > FILE_RECORD_BYTES || NTFSGet16(resize->before[0] + 4) < 48 ||
        !NTFSLogImageDescribeResident(image, file, resize->before[0], id) ||
        !(name = SingleFileName(resize->before[0], &name_bytes, NULL)))
        return 0;
    parent_id = NTFSGet64(name) & NTFS_REFERENCE_RECORD;
    if (parent_id < ROOT_FILE_RECORD || parent_id > UINT32_MAX || parent_id == id ||
        !DescribeLogFileRecord(image, directory, resize->before[1], parent_id))
        return 0;
    reference = id | ((uint64_t)NTFSGet16(resize->before[0] + 16) << 48);
    memcpy(record, resize->before[0], FILE_RECORD_BYTES);
    memcpy(parent, resize->before[1], FILE_RECORD_BYTES);
    key = ResidentDirectoryIndex(parent, NTFSGet64(name));
    if (!key || !(key = FindDirectoryKey(key, name, name_bytes, reference)) || !FileBounds(record, &first, &used))
        return 0;
    for (pos = first; pos < file->value_offset; pos += NTFSGet32(record + pos + 4))
        if (NTFSGet32(record + pos) == ATTRIBUTE_DATA && !record[pos + 9])
            break;
    if (pos >= file->value_offset || (unsigned)(name - resize->before[0]) + name_bytes > pos)
        return 0;

    if (size != file->bytes) {
        unsigned offset = file->value_offset - pos, new_used;

        /* Resize by replacing the tail with zeros. The old prefix is
         * already in the record and stays byte-for-byte intact. */
        patch = (struct NTFSLogPatch){
            .operation = NTFS_LOG_UPDATE_RESIDENT, .record_offset = pos,
            .attribute_offset = offset + (size < file->bytes ? size : file->bytes),
            .data = (const uint8_t [FILE_RECORD_BYTES]){0},
            .bytes = size > file->bytes ? size - file->bytes : 0,
            .replaced = size < file->bytes ? file->bytes - size : 0
        };
        if (!NTFSLogPatchFile(record, FILE_RECORD_BYTES, &patch))
            return 0;
        memset(record + file->value_offset + size, 0, ((size + offset + 7u) & ~7u) - size - offset);
        new_used = NTFSGet32(record + 24);
        if (new_used < used)
            memset(record + new_used, 0, used - new_used);
    }
    NTFSPut64(record + (name - resize->before[0]) + 40, (size + 7u) & ~7u);
    NTFSPut64(record + (name - resize->before[0]) + 48, size);
    NTFSPut64(key + 40, (size + 7u) & ~7u);
    NTFSPut64(key + 48, size);
    file->after_record = record;
    directory->after_record = parent;
    return 1;
}

static int ValidRenameName(const uint8_t *name, unsigned units)
{
    unsigned i;
    uint16_t unit = 0;

    if (!units || units > 255)
        return 0;
    for (i = 0; i < units; ++i) {
        unit = NTFSGet16(name + 2 * i);
        if (unit < 32 || unit == 127 || unit >= 0xfffe ||
            (unit < 128 && strchr("<>:\"/\\|?*", unit)))
            return 0;
        if (unit >= 0xd800 && unit <= 0xdfff) {
            if (unit >= 0xdc00 || ++i == units)
                return 0;
            unit = NTFSGet16(name + 2 * i);
            if (unit < 0xdc00 || unit > 0xdfff)
                return 0;
        }
    }
    return unit != ' ' && unit != '.';
}

/* Reconstruct the requested name from the redo record. All other bytes,
 * including the directory updates, must match the independent plan. */
int NTFSLogImageRenameTarget(const uint8_t *before, const uint8_t *after, struct NTFSNativeName *target,
                             unsigned *count)
{
    unsigned old_bytes, new_bytes;
    const uint8_t *old = SingleFileName(before, &old_bytes, NULL);
    const uint8_t *name = SingleFileName(after, &new_bytes, NULL);

    if (!old || !name || name[65] != 1 ||
        (NTFSGet64(old) == NTFSGet64(name) && old_bytes == new_bytes &&
         !memcmp(old + FILE_NAME_BYTES, name + FILE_NAME_BYTES, new_bytes - FILE_NAME_BYTES)))
        return 0;
    *target = (struct NTFSNativeName){ NTFSGet64(name), name + FILE_NAME_BYTES, name[64] };
    *count = NTFSGet64(old) == target->parent ? 2 : 3;
    return 1;
}

static int UserDirectoryNumber(uint64_t number)
{
    return number == ROOT_FILE_RECORD || (number >= 16 && number <= UINT32_MAX);
}

int NTFSLogImageLoadRenameParent(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                 uint64_t parent, uint64_t *reference)
{
    unsigned bytes, first, used;
    const uint8_t *name = SingleFileName(edit->before[0], &bytes, NULL);

    if (!name || !UserDirectoryNumber(parent))
        return 0;
    if ((NTFSGet64(name) & NTFS_REFERENCE_RECORD) == parent) {
        *reference = NTFSGet64(name);
        return 1;
    }
    if (!ReadSystemRecord(image, parent, edit->before[2], &first, &used))
        return 0;
    *reference = parent | (uint64_t)NTFSGet16(edit->before[2] + 16) << 48;
    return 1;
}

struct RenameIndexScan {
    const struct NTFSLogImage *image;
    const struct NTFSNativeName *name;
    uint64_t reference;
    struct DataStream upcase;
    uint8_t sector[BOOT_SECTOR_BYTES];
    uint32_t offset;
    const uint8_t *insert;
    unsigned ordinal;
    int conflict;
};

static int ReadRenameUpcase(struct RenameIndexScan *scan, uint16_t *unit)
{
    uint32_t at = 2u * *unit, aligned = at & ~(BOOT_SECTOR_BYTES - 1);

    if (aligned != scan->offset) {
        if (!ReadStream(scan->image, &scan->upcase, aligned, scan->sector, sizeof(scan->sector)))
            return 0;
        scan->offset = aligned;
    }
    *unit = NTFSGet16(scan->sector + at - aligned);
    return 1;
}

static int FindRenamePosition(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct RenameIndexScan *scan = context;
    int order;
    unsigned i;

    if (child)
        return 0;
    if (!bytes) {
        if (!scan->insert)
            scan->insert = key - 16;
        return 1;
    }
    if (bytes < FILE_NAME_BYTES || bytes != FILE_NAME_BYTES + 2u * key[64] || !key[64] || key[65] > 3 ||
        NTFSGet64(key) != scan->name->parent || NTFSGet64(key - 16) == scan->reference)
        return 0;
    order = (int)scan->name->units - key[64];
    for (i = 0; i < scan->name->units && i < key[64]; ++i) {
        uint16_t a = NTFSGet16(scan->name->text + 2 * i), b = NTFSGet16(key + FILE_NAME_BYTES + 2 * i);

        if (a != b) {
            if (!ReadRenameUpcase(scan, &a) || !ReadRenameUpcase(scan, &b))
                return 0;
            if (a != b) {
                order = (int)a - b;
                break;
            }
        }
    }
    if (!order) {
        scan->conflict = 1;
        return 0;
    }
    if (!scan->insert) {
        if (order < 0)
            scan->insert = key - 16;
        else if (key[65] != 2)
            ++scan->ordinal;
    } else if (order > 0) {
        return 0;
    }
    return 1;
}

static int RenameableRecord(const uint8_t *record, uint64_t id)
{
    unsigned first, used, pos, size;
    int valid = 0;

    unsigned flags = NTFSGet16(record + 22);

    if (id < 16 || id > UINT32_MAX || !FileBounds(record, &first, &used) ||
        (flags & ~NTFS_RECORD_DIRECTORY) != NTFS_RECORD_IN_USE ||
        NTFSGet16(record + 18) != 1 || !FileRecordNumberMatches(record, id) || NTFSGet64(record + 32))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr), bytes;

        if (type == 0xc0) /* $REPARSE_POINT */
            return 0;
        if (type == 0x10) { /* $STANDARD_INFORMATION */
            const uint8_t *info = ResidentValue(attr, size, &bytes);

            if (valid || !info || bytes < 36 || NTFSGet32(info + 32) & 0x7c044u)
                return 0;
            valid = 1;
        }
    }
    return valid;
}

#define CREATE_SECURITY_BYTES 768u
#define SECURITY_HEADER_BYTES 20u
#define SDS_ENTRY_BYTES 20u
#define SDS_COPY_BYTES (256u * 1024)

static int ReadSecurityDescriptor(const struct NTFSLogImage *image, uint32_t id, uint8_t *descriptor,
                                  unsigned *bytes)
{
    static const uint8_t sds[] = {'$', 0, 'S', 0, 'D', 0, 'S', 0};
    uint8_t record[FILE_RECORD_BYTES], window[2 * BOOT_SECTOR_BYTES];
    struct DataStream *stream;
    const uint8_t *attr = NULL;
    unsigned first, used, pos, size, attr_size = 0, valid = 0;
    uint64_t at = 0, cached = UINT64_MAX, limit;
    int ok = 0;

    if (!id || !ReadSystemRecord(image, 9, record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *a = record + pos;
        unsigned name = NTFSGet16(a + 10);

        if (NTFSGet32(a) == ATTRIBUTE_LIST)
            return 0;
        if (NTFSGet32(a) != ATTRIBUTE_DATA || a[9] != 4 || name > size || sizeof(sds) > size - name ||
            memcmp(a + name, sds, sizeof(sds)))
            continue;
        if (attr || !a[8])
            return 0;
        attr = a;
        attr_size = size;
    }
    if (!attr || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    stream = malloc(sizeof(*stream));
    if (!stream || !DecodeStream(attr, attr_size, image, stream))
        goto done;
    limit = stream->size;
    stream->size = (limit + BOOT_SECTOR_BYTES - 1) & ~(uint64_t)(BOOT_SECTOR_BYTES - 1);
    while (at < limit && limit - at >= SDS_ENTRY_BYTES) {
        const uint8_t *entry;
        unsigned len;
        uint64_t block_end = (at & ~(uint64_t)(SDS_COPY_BYTES - 1)) + SDS_COPY_BYTES;

        if (block_end - at < SDS_ENTRY_BYTES) {
            at = block_end + SDS_COPY_BYTES;
            continue;
        }
        if (cached == UINT64_MAX || at - cached > valid - SDS_ENTRY_BYTES) {
            cached = at & ~(uint64_t)(BOOT_SECTOR_BYTES - 1);
            valid = stream->size - cached < sizeof(window) ? (unsigned)(stream->size - cached) : sizeof(window);
            if (!ReadStream(image, stream, cached, window, valid))
                goto done;
        }
        entry = window + (at - cached);
        len = NTFSGet32(entry + 16);
        if (!len && !NTFSGet64(entry) && !NTFSGet64(entry + 8)) {
            at = block_end + SDS_COPY_BYTES;
            continue;
        }
        if (len < SDS_ENTRY_BYTES + SECURITY_HEADER_BYTES || (len & 3) || len > block_end - at ||
            len > limit - at || NTFSGet64(entry + 8) != at)
            goto done;
        if (NTFSGet32(entry + 4) == id) {
            unsigned within = at % BOOT_SECTOR_BYTES;
            unsigned read_bytes = (within + len + BOOT_SECTOR_BYTES - 1u) & ~(BOOT_SECTOR_BYTES - 1u);
            uint8_t target[3 * BOOT_SECTOR_BYTES];

            if (len - SDS_ENTRY_BYTES > CREATE_SECURITY_BYTES ||
                !ReadStream(image, stream, at - within, target, read_bytes) ||
                memcmp(entry, target + within, SDS_ENTRY_BYTES) ||
                NTFSSecurityHash(target + within + SDS_ENTRY_BYTES, len - SDS_ENTRY_BYTES) != NTFSGet32(entry))
                goto done;
            *bytes = len - SDS_ENTRY_BYTES;
            memcpy(descriptor, target + within + SDS_ENTRY_BYTES, *bytes);
            ok = 1;
            goto done;
        }
        at += (len + 15u) & ~15u;
        if (at == block_end)
            at += SDS_COPY_BYTES;
    }
done:
    free(stream);
    return ok;
}

static unsigned SecuritySIDBytes(const uint8_t *descriptor, unsigned bytes, unsigned offset)
{
    const uint8_t *sid;

    if (offset > bytes || bytes - offset < 8)
        return 0;
    sid = descriptor + offset;
    return sid[0] == 1 && sid[1] <= 15 && 8u + sid[1] * 4u <= bytes - offset ? 8u + sid[1] * 4u : 0;
}

static uint32_t FileAccessMask(uint32_t mask)
{
    uint32_t access = mask & 0x0fffffffU;

    if (mask & 0x80000000U)
        access |= 0x00120089U;
    if (mask & 0x40000000U)
        access |= 0x00120116U;
    if (mask & 0x20000000U)
        access |= 0x001200a0U;
    if (mask & 0x10000000U)
        access |= 0x001f01ffU;
    return access;
}

static int AppendChildACE(uint8_t *out, unsigned *used, unsigned type, unsigned flags,
                           uint32_t mask, const uint8_t *sid, unsigned sid_bytes)
{
    uint8_t *dest;

    if (sid_bytes + 8 > CREATE_SECURITY_BYTES - *used)
        return 0;
    dest = out + *used;
    dest[0] = type;
    dest[1] = flags;
    NTFSPut16(dest + 2, sid_bytes + 8);
    NTFSPut32(dest + 4, mask);
    memcpy(dest + 8, sid, sid_bytes);
    *used += sid_bytes + 8;
    return 1;
}

/* Without a Windows token, keep the parent's owner and group. */
static unsigned BuildChildSecurity(uint8_t *out, const uint8_t *sd, unsigned bytes, int directory)
{
    unsigned owner, group, owner_bytes, group_bytes, acl, acl_end, count, at, used, out_acl, written = 0;
    unsigned control;

    if (bytes < SECURITY_HEADER_BYTES || sd[0] != 1)
        return 0;
    control = NTFSGet16(sd + 2);
    if (!(control & 0x8000) || (control & 0x0010) || NTFSGet32(sd + 12))
        return 0; /* Do not drop audit or mandatory policies. */
    owner = NTFSGet32(sd + 4);
    group = NTFSGet32(sd + 8);
    owner_bytes = SecuritySIDBytes(sd, bytes, owner);
    group_bytes = SecuritySIDBytes(sd, bytes, group);
    if (owner < SECURITY_HEADER_BYTES || group < SECURITY_HEADER_BYTES || !owner_bytes || !group_bytes)
        return 0;
    memset(out, 0, CREATE_SECURITY_BYTES);
    out[0] = 1;
    NTFSPut16(out + 2, 0x8004);
    NTFSPut32(out + 4, SECURITY_HEADER_BYTES);
    memcpy(out + SECURITY_HEADER_BYTES, sd + owner, owner_bytes);
    NTFSPut32(out + 8, SECURITY_HEADER_BYTES + owner_bytes);
    memcpy(out + SECURITY_HEADER_BYTES + owner_bytes, sd + group, group_bytes);
    out_acl = SECURITY_HEADER_BYTES + owner_bytes + group_bytes;
    NTFSPut32(out + 16, out_acl);
    out[out_acl] = 2;
    used = out_acl + 8;
    acl = (control & 4) ? NTFSGet32(sd + 16) : 0;
    if (acl) {
        if (acl < SECURITY_HEADER_BYTES || acl > bytes || bytes - acl < 8 || sd[acl] != 2 ||
            NTFSGet16(sd + acl + 2) < 8 || NTFSGet16(sd + acl + 2) > bytes - acl)
            return 0;
        acl_end = acl + NTFSGet16(sd + acl + 2);
        count = NTFSGet16(sd + acl + 4);
        for (at = acl + 8; count; --count) {
            const uint8_t *ace, *sid, *effective_sid;
            unsigned len, flags, inheritance, sid_bytes, effective_bytes, effective;
            uint32_t mask, actual;
            int split;

            if (acl_end - at < 4)
                return 0;
            ace = sd + at;
            len = NTFSGet16(ace + 2);
            if (len < 4 || len > acl_end - at || (len & 3))
                return 0;
            at += len;
            flags = ace[1];
            effective = flags & (directory ? 2 : 1);
            inheritance = directory && !(flags & 4) ? flags & 3 : 0;
            if (!effective && !inheritance)
                continue;
            if (ace[0] > 1 || (flags & ~31u))
                return 0;
            sid_bytes = SecuritySIDBytes(ace, len, 8);
            if (!sid_bytes || len != sid_bytes + 8)
                return 0;
            sid = ace + 8;
            effective_sid = sid;
            effective_bytes = sid_bytes;
            mask = NTFSGet32(ace + 4);
            actual = FileAccessMask(mask);
            if (sid_bytes == 12 && NTFSGet64(sid) == UINT64_C(0x0300000000000101)) {
                uint32_t creator = NTFSGet32(sid + 8);

                if (creator > 1)
                    return 0;
                effective_sid = sd + (creator ? group : owner);
                effective_bytes = creator ? group_bytes : owner_bytes;
            }
            split = effective && inheritance && (effective_sid != sid || actual != mask);
            if (effective) {
                if (!AppendChildACE(out, &used, ace[0], 16u | (split ? 0 : inheritance),
                                    actual, effective_sid, effective_bytes))
                    return 0;
                ++written;
            }
            if (inheritance && (!effective || split)) {
                if (!AppendChildACE(out, &used, ace[0], 24u | inheritance, mask, sid, sid_bytes))
                    return 0;
                ++written;
            }
        }
    }
    if (!written) {
        if (!AppendChildACE(out, &used, 0, 0, 0x001f01ffU, sd + owner, owner_bytes))
            return 0;
        written = 1;
    } else {
        NTFSPut16(out + 2, 0x8404); /* The DACL contains inherited ACEs. */
    }
    NTFSPut16(out + out_acl + 2, used - out_acl);
    NTFSPut16(out + out_acl + 4, written);
    return used;
}

static unsigned ReadChildSecurity(const struct NTFSLogImage *image, const uint8_t *parent,
                                  const struct NTFSNativeNewFile *file, uint8_t *security)
{
    uint8_t storage[CREATE_SECURITY_BYTES];
    unsigned first, used, pos, size, bytes = 0, info_bytes = 0;
    const uint8_t *descriptor = NULL, *info = NULL;
    unsigned unsupported = 0x7ce44u; /* System, reparse and storage-dependent flags. */

    if (!FileBounds(parent, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(parent + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = parent + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == 0xc0) /* $REPARSE_POINT */
            return 0;
        if (type == 0x10) {
            if (info || !(info = ResidentValue(attr, size, &info_bytes)))
                return 0;
        } else if (type == 0x50) {
            if (descriptor || !(descriptor = ResidentValue(attr, size, &bytes)))
                return 0;
        }
    }
    /* Ordinary creation under the volume root is compatible with the
     * root's system flag. Other system directories remain protected. */
    if ((file->name.parent & NTFS_REFERENCE_RECORD) == ROOT_FILE_RECORD)
        unsupported &= ~4u;
    if (used - pos < 4 || NTFSGet32(parent + pos) != UINT32_MAX ||
        !info || (info_bytes != 48 && info_bytes != 72) || (NTFSGet32(info + 32) & unsupported))
        return 0;
    if (info_bytes == 72 && NTFSGet32(info + 52)) {
        if (!ReadSecurityDescriptor(image, NTFSGet32(info + 52), storage, &bytes))
            return 0;
        descriptor = storage;
    }
    return descriptor ? BuildChildSecurity(security, descriptor, bytes, file->directory) : 0;
}


static int LoadRecordBitmap(const struct NTFSLogImage *image, struct DataStream *stream, uint64_t *reference)
{
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used, pos, size, attr_size = 0;
    const uint8_t *attr = NULL;

    if (!ReadSystemRecord(image, 0, record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *candidate = record + pos;
        uint32_t type = NTFSGet32(candidate);

        if (type == ATTRIBUTE_LIST)
            return 0;
        if (type == ATTRIBUTE_BITMAP && !candidate[9]) {
            if (attr || !candidate[8] || NTFSGet16(candidate + 12))
                return 0;
            attr = candidate;
            attr_size = size;
        }
    }
    *reference = (uint64_t)NTFSGet16(record + 16) << 48;
    return attr && used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX &&
        DecodeStream(attr, attr_size, image, stream);
}

static int DescribeRecordBitmap(const struct NTFSLogImage *image, uint64_t id, struct NTFSNativeBitmap *bitmap)
{
    struct DataStream *stream = malloc(sizeof(*stream));
    uint64_t cluster = image->geometry.cluster_bytes, vcn = id / (cluster * 8), offset = vcn, reference;
    int ok = 0;

    if (stream && LoadRecordBitmap(image, stream, &reference) && id / 8 < stream->size) {
        unsigned i;

        for (i = 0; i < stream->count; ++i) {
            const struct DataRun *run = &stream->runs[i];

            if (offset < run->clusters) {
                uint64_t lcn = run->lcn + offset, physical = lcn * cluster;
                unsigned bit = id % (cluster * 8);

                if (NTFSLogImageRange(image, physical, cluster) &&
                    !OverlapsStream(image, &image->mft, physical, cluster)) {
                    *bitmap = (struct NTFSNativeBitmap){
                        .reference = reference, .vcn = vcn, .lcn = lcn,
                        .at = physical, .bit = bit, .count = 1, .type = ATTRIBUTE_BITMAP,
                        .sectors_per_cluster = cluster / BOOT_SECTOR_BYTES
                    };
                    ok = 1;
                }
                break;
            }
            offset -= run->clusters;
        }
    }
    free(stream);
    return ok;
}

static const uint8_t *AllocationData(const uint8_t *record, unsigned *bytes)
{
    const uint8_t *data = NULL;
    unsigned first, used, pos, len;
    int info = 0;

    if (!FileBounds(record, &first, &used) || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
        NTFSGet16(record + 18) != 1 || NTFSGet64(record + 32))
        return NULL;
    for (pos = first; (len = AttributeSize(record + pos, used - pos)) != 0; pos += len) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST || type == 0xc0)
            return NULL;
        if (type == 0x10) {
            unsigned n;
            const uint8_t *value = ResidentValue(attr, len, &n);

            if (info || !value || n < 36 || (NTFSGet32(value + 32) & 0x7ce45u))
                return NULL;
            info = 1;
        }
        if (type != ATTRIBUTE_DATA || attr[9])
            continue;
        if (data || NTFSGet16(attr + 12))
            return NULL;
        data = attr;
        *bytes = len;
    }
    return info && used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX ? data : NULL;
}

int NTFSLogImageAllocationEdit(const uint8_t *before, const uint8_t *after)
{
    unsigned bytes;
    const uint8_t *old = AllocationData(before, &bytes), *next = AllocationData(after, &bytes);

    return old && next && (old[8] || next[8]);
}

/* Split at bitmap-cluster boundaries so the same run list can always
 * be released within the native transaction's bitmap budget. */
static int AppendAllocationRun(struct NTFSNativeAllocation *plan, uint64_t lcn, uint64_t count,
                                unsigned window)
{
    while (count) {
        struct NTFSNativeDataRun *last = plan->count ? &plan->runs[plan->count - 1] : NULL;
        uint64_t span = window - lcn % window;

        if (span > count)
            span = count;
        if (last && last->lcn + last->clusters == lcn && last->lcn / window == lcn / window) {
            last->clusters += span;
        } else {
            if (plan->count == NTFS_NATIVE_DATA_RUNS)
                return 0;
            plan->runs[plan->count++] = (struct NTFSNativeDataRun){ lcn, span };
        }
        plan->clusters += span;
        lcn += span;
        count -= span;
    }
    return 1;
}

static int DescribeAllocation(const struct NTFSLogImage *image, const uint8_t *record,
                              struct NTFSNativeAllocation *plan, unsigned *attr_at, unsigned *attr_bytes)
{
    const uint8_t *attr = AllocationData(record, attr_bytes), *value;
    struct DataStream *runs;
    unsigned bytes, i;
    int ok;

    if (!attr)
        return 0;
    *attr_at = attr - record;
    if (!attr[8]) {
        value = ResidentValue(attr, *attr_bytes, &bytes);
        if (!value)
            return 0;
        plan->size = bytes;
        plan->resident_offset = value - record;
        return 1;
    }
    runs = malloc(sizeof(*runs));
    if (!runs)
        return 0;
    ok = DecodeStream(attr, *attr_bytes, image, runs);
    if (ok) {
        plan->size = runs->size;
        for (i = 0; i < runs->count && ok; ++i)
            ok = AppendAllocationRun(plan, runs->runs[i].lcn, runs->runs[i].clusters,
                                     image->geometry.cluster_bytes * 8);
    }
    free(runs);
    return ok;
}

static int AllocationRange(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                            uint64_t lcn, uint64_t count)
{
    const uint64_t cluster = image->geometry.cluster_bytes;

    return lcn && lcn < image->geometry.clusters && count && count <= cluster * 8 &&
        count <= image->geometry.clusters - lcn &&
        lcn % (cluster * 8) + count <= cluster * 8 &&
        NTFSLogImageRange(image, lcn * cluster, count * cluster) &&
        !OverlapsStream(image, &image->mft, lcn * cluster, count * cluster) &&
        !OverlapsStream(image, bitmap, lcn * cluster, count * cluster);
}

static int CheckAllocationRuns(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                const struct NTFSNativeAllocation *plan)
{
    unsigned i, j;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &plan->runs[i];

        if (!AllocationRange(image, bitmap, run->lcn, run->clusters))
            return 0;
        for (j = 0; j < i; ++j)
            if (run->lcn < plan->runs[j].lcn + plan->runs[j].clusters &&
                plan->runs[j].lcn < run->lcn + run->clusters)
                return 0;
    }
    return 1;
}

static int LoadVolumeBitmap(const struct NTFSLogImage *image, struct DataStream *bitmap, uint64_t *reference)
{
    uint8_t raw[FILE_RECORD_BYTES];
    uint32_t cluster = image->geometry.cluster_bytes;

    if (!ReadStream(image, &image->mft, BITMAP_FILE_RECORD * FILE_RECORD_BYTES, raw, sizeof(raw)) ||
        !FindData(raw, image, bitmap) || (image->geometry.clusters + 7) / 8 > bitmap->size)
        return 0;
    *reference = BITMAP_FILE_RECORD | (uint64_t)NTFSGet16(raw + 16) << 48;
    bitmap->size = (bitmap->size + cluster - 1) & ~(uint64_t)(cluster - 1);
    return 1;
}

static int VolumeBitmapRange(const struct NTFSLogImage *image, const struct DataStream *bitmap, uint64_t ref,
                              uint64_t lcn, uint64_t count, int allocate, struct NTFSNativeBitmap *change)
{
    const uint64_t cluster = image->geometry.cluster_bytes, vcn = lcn / (cluster * 8);
    uint64_t run_offset = vcn;
    unsigned i;

    if (!AllocationRange(image, bitmap, lcn, count))
        return 0;
    for (i = 0; i < bitmap->count; ++i) {
        const struct DataRun *run = &bitmap->runs[i];

        if (run_offset < run->clusters) {
            uint64_t physical = (run->lcn + run_offset) * cluster;

            if (!NTFSLogImageRange(image, physical, cluster) ||
                OverlapsStream(image, &image->mft, physical, cluster))
                return 0;
            *change = (struct NTFSNativeBitmap){
                .reference = ref, .vcn = vcn, .lcn = run->lcn + run_offset, .at = physical,
                .bit = lcn % (cluster * 8), .count = count, .type = ATTRIBUTE_DATA,
                .sectors_per_cluster = cluster / BOOT_SECTOR_BYTES, .allocate = allocate
            };
            return 1;
        }
        run_offset -= run->clusters;
    }
    return 0;
}

static int AllocationBits(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                           uint64_t lcn, uint64_t clusters, int allocated)
{
    uint8_t page[LOG_INDEX_BYTES];
    unsigned cluster = image->geometry.cluster_bytes, first = lcn % (cluster * 8), i;

    if (!clusters)
        return 1;
    if (!ReadStream(image, bitmap, lcn / (cluster * 8) * cluster, page, cluster))
        return -1;
    for (i = first; i < first + clusters; ++i)
        if (!!(page[i / 8] & (1u << (i % 8))) != allocated)
            return 0;
    return 1;
}

static int ChooseAllocation(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                            const struct NTFSNativeAllocation *plan, uint64_t wanted,
                            uint64_t *lcn, uint64_t *count)
{
    uint8_t page[LOG_INDEX_BYTES];
    const unsigned cluster = image->geometry.cluster_bytes, bits = cluster * 8;
    uint64_t base;

    *count = 0;
    for (base = 0; base < image->geometry.clusters; base += bits) {
        uint64_t left = image->geometry.clusters - base;
        unsigned limit = left < bits ? (unsigned)left : bits;
        unsigned j, free = 0;

        if (!ReadStream(image, bitmap, base / 8, page, cluster))
            return 0;
        /* The on-disk bitmap does not show clusters selected earlier
         * in this transaction. Exclude them before choosing another run. */
        for (j = 0; j < plan->count; ++j) {
            const struct NTFSNativeDataRun *run = &plan->runs[j];
            unsigned bit, end;

            if (run->lcn < base || run->lcn >= base + limit)
                continue;
            bit = run->lcn - base;
            end = bit + run->clusters;
            for (; bit < end; ++bit)
                page[bit / 8] |= 1u << (bit % 8);
        }
        for (j = 0; j <= limit; ++j) {
            if (j < limit && !(page[j / 8] & (1u << (j % 8)))) {
                ++free;
                if (free >= wanted && AllocationRange(image, bitmap, base + j + 1 - wanted, wanted)) {
                    *lcn = base + j + 1 - wanted;
                    *count = wanted;
                    return 1;
                }
                continue;
            }
            if (free > *count && free < wanted && AllocationRange(image, bitmap, base + j - free, free)) {
                *lcn = base + j - free;
                *count = free;
            }
            free = 0;
        }
    }
    return 1;
}

static enum NTFSNativeResize ResizeAllocation(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                              struct NTFSNativeAllocation *plan, uint64_t clusters)
{
    unsigned window = image->geometry.cluster_bytes * 8;

    if (clusters > image->geometry.clusters)
        return NTFS_NATIVE_RESIZE_NO_SPACE;
    while (clusters > plan->clusters) {
        const struct NTFSNativeDataRun *last = plan->count ? &plan->runs[plan->count - 1] : NULL;
        uint64_t add = clusters - plan->clusters, lcn = last ? last->lcn + last->clusters : 0;
        int adjacent = last && AllocationRange(image, bitmap, lcn, add) &&
            lcn / window == last->lcn / window;
        int available = adjacent ? AllocationBits(image, bitmap, lcn, add, 0) : 0;

        if (available < 0)
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
        if (!available) {
            uint64_t found;

            if (plan->count == NTFS_NATIVE_DATA_RUNS)
                return NTFS_NATIVE_RESIZE_UNSUPPORTED;
            if (!ChooseAllocation(image, bitmap, plan, add, &lcn, &found))
                return NTFS_NATIVE_RESIZE_UNSUPPORTED;
            if (!found)
                return NTFS_NATIVE_RESIZE_NO_SPACE;
            add = found;
        }
        if (!AppendAllocationRun(plan, lcn, add, window))
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    }
    while (clusters < plan->clusters) {
        struct NTFSNativeDataRun *last = &plan->runs[plan->count - 1];
        uint64_t drop = plan->clusters - clusters;

        if (drop >= last->clusters) {
            plan->clusters -= last->clusters;
            --plan->count;
        } else {
            last->clusters -= drop;
            plan->clusters -= drop;
        }
    }
    return NTFS_NATIVE_RESIZE_COMPLETE;
}

/* The retained logical prefix keeps exactly the same physical mapping.
 * This is also checked when reconstructing the transaction from disk. */
static int CheckAllocationPrefix(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                 const struct NTFSNativeAllocation *old, const struct NTFSNativeAllocation *next)
{
    uint64_t left = old->clusters < next->clusters ? old->clusters : next->clusters;
    unsigned i;

    for (i = 0; left; ++i) {
        const struct NTFSNativeDataRun *a = &old->runs[i], *b = &next->runs[i];
        uint64_t keep = a->clusters < left ? a->clusters : left;

        if (a->lcn != b->lcn || b->clusters < keep || (left > keep && b->clusters != keep) ||
            AllocationBits(image, bitmap, a->lcn, keep, 1) != 1)
            return 0;
        left -= keep;
    }
    return 1;
}

static int ChangeAllocationTail(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                 uint64_t reference, const struct NTFSNativeAllocation *plan, uint64_t keep,
                                 int allocate, struct NTFSNativeBitmaps *changes)
{
    unsigned i;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &plan->runs[i];

        if (keep >= run->clusters) {
            keep -= run->clusters;
            continue;
        }
        if (changes->count == NTFS_NATIVE_BITMAPS ||
            !VolumeBitmapRange(image, bitmap, reference, run->lcn + keep, run->clusters - keep,
                               allocate, &changes->maps[changes->count]))
            return 0;
        ++changes->count;
        keep = 0;
    }
    return !keep;
}

static unsigned PositiveRunWidth(uint64_t value)
{
    unsigned bytes = 1;

    for (; value > 127u && bytes < 8; value >>= 8)
        ++bytes;
    return bytes;
}

static unsigned EncodeAllocationRuns(uint8_t *bytes, const struct NTFSNativeAllocation *plan)
{
    uint64_t previous = 0;
    unsigned pos = 0, i;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &plan->runs[i];
        uint64_t delta = run->lcn - previous;
        unsigned count_bytes = PositiveRunWidth(run->clusters);
        unsigned delta_bytes = PositiveRunWidth(run->lcn < previous ? ~delta : delta);
        unsigned n;

        bytes[pos++] = count_bytes | (delta_bytes << 4);
        for (n = 0; n < count_bytes; ++n)
            bytes[pos++] = run->clusters >> (8 * n);
        for (n = 0; n < delta_bytes; ++n)
            bytes[pos++] = delta >> (8 * n);
        previous = run->lcn;
    }
    bytes[pos++] = 0;
    return pos;
}

static int ReplaceAllocationAttribute(uint8_t *record, unsigned at, unsigned old_bytes,
                                      const struct NTFSNativeAllocation *plan, unsigned cluster)
{
    uint8_t *attr = record + at;
    uint8_t runs[17 * NTFS_NATIVE_DATA_RUNS + 1];
    unsigned used = NTFSGet32(record + 24), len = 24, run_bytes = 0;
    uint16_t instance = NTFSGet16(attr + 14);

    if (plan->clusters) {
        run_bytes = EncodeAllocationRuns(runs, plan);
        len = (64 + run_bytes + 7u) & ~7u;
    }
    if (len > FILE_RECORD_BYTES - (used - old_bytes))
        return 0;
    memmove(attr + len, attr + old_bytes, used - at - old_bytes);
    memset(attr, 0, len);
    NTFSPut32(attr, ATTRIBUTE_DATA);
    NTFSPut32(attr + 4, len);
    NTFSPut16(attr + 14, instance);
    NTFSPut32(record + 24, used - old_bytes + len);
    if (len < old_bytes)
        memset(record + used - old_bytes + len, 0, old_bytes - len);
    if (!plan->clusters) {
        NTFSPut16(attr + 20, 24);
        return 1;
    }
    attr[8] = 1;
    NTFSPut64(attr + 24, plan->clusters - 1);
    NTFSPut16(attr + 32, 64);
    NTFSPut64(attr + 40, plan->clusters * cluster);
    NTFSPut64(attr + 48, plan->size);
    NTFSPut64(attr + 56, plan->size);
    memcpy(attr + 64, runs, run_bytes);
    return 1;
}

enum NTFSNativeResize NTFSLogImagePlanAllocation(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                uint64_t id, uint64_t size, const uint8_t *logged_after,
                                                struct NTFSNativeAllocation *plan, struct NTFSNativeBitmaps *changes)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    uint8_t *file = edit->after[0], *parent = edit->after[1], *index, *key;
    const uint8_t *name;
    unsigned name_bytes, name_at, attr_at, attr_bytes;
    uint64_t parent_ref, parent_id, reference, bitmap_ref, clusters;
    struct DataStream *bitmap = NULL;
    struct NTFSNativeAllocation old = {0};
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (!RenameableRecord(edit->before[0], id) ||
        !(name = SingleFileName(edit->before[0], &name_bytes, &name_at)) || name[65] == 2 ||
        !DescribeAllocation(image, edit->before[0], &old, &attr_at, &attr_bytes))
        return result;
    if (logged_after) {
        unsigned at, bytes;

        *plan = (struct NTFSNativeAllocation){0};
        if (!DescribeAllocation(image, logged_after, plan, &at, &bytes) ||
            (plan->resident_offset && (old.resident_offset || plan->size)))
            return result;
        size = plan->size;
    } else {
        *plan = old;
    }
    if (size > INT64_MAX || (old.resident_offset && size <= old.size))
        return result;
    parent_ref = NTFSGet64(name);
    parent_id = parent_ref & NTFS_REFERENCE_RECORD;
    if (!UserDirectoryNumber(parent_id) || parent_id == id)
        return result;
    reference = id | (uint64_t)NTFSGet16(edit->before[0] + 16) << 48;
    memcpy(file, edit->before[0], FILE_RECORD_BYTES);
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    index = ResidentDirectoryIndex(parent, parent_ref);
    if (!index || !(key = FindDirectoryKey(index, name, name_bytes, reference)))
        return result;
    clusters = (size + cluster - 1) / cluster;
    bitmap = malloc(sizeof(*bitmap));
    if (!bitmap || !LoadVolumeBitmap(image, bitmap, &bitmap_ref) || !CheckAllocationRuns(image, bitmap, &old))
        goto done;
    if (!logged_after) {
        result = ResizeAllocation(image, bitmap, plan, clusters);
        if (result != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    }
    plan->size = size;
    plan->resident_offset = old.resident_offset;
    plan->old_size = old.size;
    plan->old_clusters = old.clusters;
    if (plan->clusters != clusters || !CheckAllocationRuns(image, bitmap, plan) ||
        !CheckAllocationPrefix(image, bitmap, &old, plan))
        goto done;
    if (clusters > old.clusters) {
        if (!ChangeAllocationTail(image, bitmap, bitmap_ref, plan, old.clusters, 1, changes))
            goto done;
    } else if (clusters < old.clusters &&
               !ChangeAllocationTail(image, bitmap, bitmap_ref, &old, clusters, 0, changes)) {
        goto done;
    }

    /* FILE_NAME sorts before DATA. Its value stays in place as the run
     * list changes size, and the directory's duplicate gets both sizes. */
    if (name_at >= attr_at || (unsigned)(name - edit->before[0]) + name_bytes > attr_at ||
        !ReplaceAllocationAttribute(file, attr_at, attr_bytes, plan, cluster) ||
        !DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id))
        goto done;
    NTFSPut64(file + (name - edit->before[0]) + 40, clusters * cluster);
    NTFSPut64(file + (name - edit->before[0]) + 48, size);
    NTFSPut64(key + 40, clusters * cluster);
    NTFSPut64(key + 48, size);
    edit->changes[0].after_record = file;
    edit->changes[1].after_record = parent;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(bitmap);
    return result;
}

static int FileCanBeDeleted(const uint8_t *record, int directory, int *allocated)
{
    unsigned first, used, pos, size;

    if (!FileBounds(record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (NTFSGet16(attr + 12) || (attr[8] && (directory || type != ATTRIBUTE_DATA || attr[9])))
            return 0;
        switch (type) {
        case 0x10: /* $STANDARD_INFORMATION */
        case ATTRIBUTE_NAME:
        case 0x50: /* Resident $SECURITY_DESCRIPTOR */
        case 0xd0: /* $EA_INFORMATION */
        case 0xe0: /* Resident $EA */
            break;
        case ATTRIBUTE_DATA:
            if (directory)
                return 0;
            *allocated |= attr[8];
            break;
        case ATTRIBUTE_INDEX_ROOT:
            if (!directory || !HasFilenameIndexName(attr, size))
                return 0;
            break;
        default:
            return 0;
        }
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX;
}

static int CheckDeleteDirectoryKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    int *found = context;

    (void)key;
    if (bytes)
        *found = 1;
    return child == NULL;
}

enum NTFSNativeDelete NTFSLogImagePlanDelete(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, struct NTFSNativeBitmaps *bitmaps)
{
    uint8_t *file = edit->after[0], *parent = edit->after[1], *key, *index;
    const uint8_t *name;
    uint64_t parent_ref, parent_id, reference;
    unsigned bytes;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16);
    int directory = (NTFSGet16(edit->before[0] + 22) & NTFS_RECORD_DIRECTORY) != 0;
    int allocated = 0;
    struct NTFSLogPatch patch;

    if (!sequence || !RenameableRecord(edit->before[0], id) ||
        !FileCanBeDeleted(edit->before[0], directory, &allocated) ||
        !(name = SingleFileName(edit->before[0], &bytes, NULL)) || name[65] == 2)
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    parent_ref = NTFSGet64(name);
    parent_id = parent_ref & NTFS_REFERENCE_RECORD;
    if (!UserDirectoryNumber(parent_id) || parent_id == id)
        return NTFS_NATIVE_DELETE_UNSUPPORTED;

    memcpy(file, edit->before[0], FILE_RECORD_BYTES);
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    reference = id | (uint64_t)sequence << 48;
    if (directory) {
        int nonempty = 0;

        index = ResidentDirectoryIndex(file, reference);
        if (!index || !NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16), 1,
                                           CheckDeleteDirectoryKey, &nonempty))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        if (nonempty)
            return NTFS_NATIVE_DELETE_NOT_EMPTY;
    }
    index = ResidentDirectoryIndex(parent, parent_ref);
    if (!index || !(key = FindDirectoryKey(index, name, bytes, reference)))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_DELETE_ROOT_ENTRY, .record_offset = index - parent,
        .attribute_offset = key - 16 - index
    };
    if (!NTFSLogPatchFile(parent, FILE_RECORD_BYTES, &patch) ||
        !DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id) ||
        !DescribeRecordBitmap(image, id, &bitmaps->maps[0]))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    bitmaps->count = 1;
    if (allocated) {
        struct NTFSNativeAllocation plan = {0};
        struct DataStream *bitmap = malloc(sizeof(*bitmap));
        uint64_t bitmap_ref;
        unsigned at;
        int ok = bitmap && DescribeAllocation(image, edit->before[0], &plan, &at, &bytes) &&
            LoadVolumeBitmap(image, bitmap, &bitmap_ref) && CheckAllocationRuns(image, bitmap, &plan) &&
            ChangeAllocationTail(image, bitmap, bitmap_ref, &plan, 0, 0, bitmaps);

        free(bitmap);
        if (!ok)
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
    }
    NTFSPut16(file + 16, sequence == UINT16_MAX ? 1 : sequence + 1);
    NTFSPut16(file + 18, 0);
    NTFSPut16(file + 22, NTFSGet16(file + 22) & ~NTFS_RECORD_IN_USE);
    edit->changes[0].after_record = file;
    edit->changes[1].after_record = parent;
    return NTFS_NATIVE_DELETE_COMPLETE;
}

static enum NTFSNativeRename CheckNativeMove(const struct NTFSLogImage *image, const struct NTFSNativeFileEdit *edit,
                                            uint64_t id, uint64_t from, uint64_t target)
{
    uint8_t storage[FILE_RECORD_BYTES];
    uint64_t remaining = image->mft.size / FILE_RECORD_BYTES, parent = target;

    while (remaining--) {
        uint64_t number = parent & NTFS_REFERENCE_RECORD;
        const uint8_t *record, *name;
        unsigned first, used, bytes;

        if (number == id)
            return NTFS_NATIVE_RENAME_LOOP;
        if (!UserDirectoryNumber(number))
            break;
        if (parent == target) {
            record = edit->before[2];
        } else if (parent == from) {
            record = edit->before[1];
        } else {
            if (!ReadFileRecord(image, parent, storage, &first, &used))
                break;
            record = storage;
        }
        if (!DirectoryRecordMatches(record, parent, &first, &used))
            break;
        if (number == ROOT_FILE_RECORD)
            return NTFS_NATIVE_RENAME_COMPLETE;
        name = SingleFileName(record, &bytes, NULL);
        if (!name)
            break;
        parent = NTFSGet64(name);
    }
    return NTFS_NATIVE_RENAME_UNSUPPORTED;
}

enum NTFSNativeRename NTFSLogImagePlanRename(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, const struct NTFSNativeName *name, unsigned *count,
                                             unsigned *ordinal)
{
    uint8_t *file = edit->after[0], *parent = edit->after[1], *destination;
    uint8_t *source_index, *target_index, *old_key, *fname;
    uint8_t entry[16 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    uint8_t upcase[FILE_RECORD_BYTES];
    const uint8_t *old;
    uint64_t old_parent, reference;
    unsigned bytes, name_at, value, entry_bytes, to, i;
    struct RenameIndexScan *scan = NULL;
    struct NTFSLogPatch patch;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    if (!ValidRenameName(name->text, name->units) ||
        !RenameableRecord(edit->before[0], id) ||
        !(old = SingleFileName(edit->before[0], &bytes, &name_at)) || old[65] == 2)
        return result;
    old_parent = NTFSGet64(old);
    to = old_parent == name->parent ? 1 : 2;
    if (to == 1 && bytes == FILE_NAME_BYTES + 2u * name->units &&
        !memcmp(old + FILE_NAME_BYTES, name->text, 2 * name->units))
        return NTFS_NATIVE_RENAME_UNCHANGED;
    if (!UserDirectoryNumber(old_parent & NTFS_REFERENCE_RECORD) ||
        !UserDirectoryNumber(name->parent & NTFS_REFERENCE_RECORD) ||
        (old_parent & NTFS_REFERENCE_RECORD) == id)
        return result;
    if (to == 2 && (NTFSGet16(edit->before[0] + 22) & NTFS_RECORD_DIRECTORY)) {
        enum NTFSNativeRename checked = CheckNativeMove(image, edit, id, old_parent, name->parent);

        if (checked != NTFS_NATIVE_RENAME_COMPLETE)
            return checked;
    }
    reference = id | (uint64_t)NTFSGet16(edit->before[0] + 16) << 48;
    destination = edit->after[to];
    memcpy(file, edit->before[0], FILE_RECORD_BYTES);
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    if (to == 2)
        memcpy(destination, edit->before[2], FILE_RECORD_BYTES);
    source_index = ResidentDirectoryIndex(parent, old_parent);
    target_index = ResidentDirectoryIndex(destination, name->parent);
    if (!source_index || !target_index || !(old_key = FindDirectoryKey(source_index, old, bytes, reference)))
        return result;

    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_DELETE_ROOT_ENTRY, .record_offset = source_index - parent,
        .attribute_offset = old_key - 16 - source_index
    };
    if (!NTFSLogPatchFile(parent, FILE_RECORD_BYTES, &patch))
        return result;
    scan = calloc(1, sizeof(*scan));
    if (!scan)
        goto done;
    scan->image = image;
    scan->name = name;
    scan->reference = reference;
    scan->offset = UINT32_MAX;
    if (!ReadStream(image, &image->mft, UPCASE_FILE_RECORD * FILE_RECORD_BYTES, upcase, sizeof(upcase)) ||
        !FindData(upcase, image, &scan->upcase) || scan->upcase.size != 2u * 65536 ||
        !NTFSLogVisitIndexKeys(target_index + NTFSGet16(target_index + 20), NTFSGet32(target_index + 16), 1,
                              FindRenamePosition, scan)) {
        if (scan->conflict)
            result = NTFS_NATIVE_RENAME_EXISTS;
        goto done;
    }

    fname = entry + 16;
    memcpy(fname, old, FILE_NAME_BYTES);
    NTFSPut64(fname, name->parent);
    fname[64] = name->units;
    fname[65] = 1; /* The new spelling need not be a DOS 8.3 name. */
    memcpy(fname + FILE_NAME_BYTES, name->text, 2 * name->units);
    entry_bytes = FILE_NAME_BYTES + 2u * name->units;
    NTFSPut64(entry, reference);
    NTFSPut16(entry + 8, (16 + entry_bytes + 7u) & ~7u);
    NTFSPut16(entry + 10, entry_bytes);
    value = NTFSGet16(file + name_at + 20);
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_UPDATE_RESIDENT, .record_offset = name_at,
        .attribute_offset = value, .data = fname, .bytes = entry_bytes, .replaced = bytes
    };
    if (!NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch)) {
        result = NTFS_NATIVE_RENAME_NO_SPACE;
        goto done;
    }
    memset(file + name_at + value + entry_bytes, 0, (8u - ((value + entry_bytes) & 7u)) & 7u);
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_INSERT_ROOT_ENTRY, .record_offset = target_index - destination,
        .attribute_offset = scan->insert - target_index, .data = entry, .bytes = NTFSGet16(entry + 8)
    };
    if (!NTFSLogPatchFile(destination, FILE_RECORD_BYTES, &patch)) {
        result = NTFS_NATIVE_RENAME_NO_SPACE;
        goto done;
    }
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], old_parent & NTFS_REFERENCE_RECORD) ||
        (to == 2 && !DescribeLogFileRecord(image, &edit->changes[2], edit->before[2], name->parent & NTFS_REFERENCE_RECORD)))
        goto done;
    *count = to + 1;
    *ordinal = scan->ordinal;
    for (i = 0; i < *count; ++i)
        edit->changes[i].after_record = edit->after[i];
    result = NTFS_NATIVE_RENAME_COMPLETE;
done:
    free(scan);
    return result;
}

static int FreeCreateRecord(const uint8_t *record, uint64_t number)
{
    static const uint8_t blank[FILE_RECORD_BYTES];
    unsigned first, used;

    return !memcmp(record, blank, sizeof(blank)) ||
        (FileBounds(record, &first, &used) && FileRecordNumberMatches(record, number) &&
         !(NTFSGet16(record + 22) & ~NTFS_RECORD_DIRECTORY) && !NTFSGet16(record + 18) && !NTFSGet64(record + 32));
}

enum NTFSNativeCreate NTFSLogImageFindCreateSlot(const struct NTFSLogImage *image,
                                                 struct NTFSNativeFileEdit *edit, uint64_t *id)
{
    static const uint8_t blank[FILE_RECORD_BYTES];
    const uint64_t records = image->mft.size / FILE_RECORD_BYTES;
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    uint8_t sector[BOOT_SECTOR_BYTES];
    uint64_t at, reference, limit;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!bitmap || !LoadRecordBitmap(image, bitmap, &reference) || (records + 7) / 8 > bitmap->size)
        goto done;
    limit = (records + 7) / 8;
    bitmap->size = (bitmap->size + BOOT_SECTOR_BYTES - 1) & ~(uint64_t)(BOOT_SECTOR_BYTES - 1);
    for (at = 0; at < limit; at += sizeof(sector)) {
        uint64_t number, end = (at + sizeof(sector)) * 8;

        if (!ReadStream(image, bitmap, at, sector, sizeof(sector)))
            goto done;
        if (end > records)
            end = records;
        for (number = at ? at * 8 : 24; number < end && number <= UINT32_MAX; ++number) {
            uint8_t *record = edit->before[0];

            if (sector[number / 8 - at] & (1u << (number & 7)))
                continue;
            if (!ReadStream(image, &image->mft, number * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES))
                goto done;
            if ((memcmp(record, blank, sizeof(blank)) &&
                 NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK) ||
                !FreeCreateRecord(record, number))
                continue;
            *id = number;
            result = NTFS_NATIVE_CREATE_COMPLETE;
            goto done;
        }
    }
    result = NTFS_NATIVE_CREATE_NO_SPACE;
done:
    free(bitmap);
    return result;
}

int NTFSLogImageLoadCreateParent(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, uint64_t *parent)
{
    uint64_t number = *parent & NTFS_REFERENCE_RECORD;
    unsigned first, used;
    uint16_t expected = *parent >> 48, sequence;

    if (!UserDirectoryNumber(number) || !ReadSystemRecord(image, number, edit->before[1], &first, &used))
        return 0;
    sequence = NTFSGet16(edit->before[1] + 16);
    if (!sequence || (expected && sequence != expected))
        return 0;
    *parent = number | (uint64_t)sequence << 48;
    return 1;
}

static uint8_t *AppendCreateAttribute(uint8_t **next, uint32_t type, unsigned instance, unsigned bytes,
                                      int index)
{
    uint8_t *attr = *next;
    unsigned offset = index ? 32 : 24, length = (offset + bytes + 7u) & ~7u;

    NTFSPut32(attr, type);
    NTFSPut32(attr + 4, length);
    NTFSPut16(attr + 14, instance);
    NTFSPut32(attr + 16, bytes);
    NTFSPut16(attr + 20, offset);
    if (type == ATTRIBUTE_NAME)
        attr[22] = 1;
    if (index) {
        attr[9] = 4;
        NTFSPut16(attr + 10, 24);
        NTFSPut64(attr + 24, UINT64_C(0x0030003300490024));
    }
    *next += length;
    return attr + offset;
}

static uint8_t *BuildCreatedRecord(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                   uint64_t id, const struct NTFSNativeNewFile *file, uint16_t sequence,
                                   unsigned key_bytes)
{
    uint8_t security[CREATE_SECURITY_BYTES], *record = edit->after[0], *next = record + 56;
    unsigned size = ReadChildSecurity(image, edit->before[1], file, security);
    uint8_t *info, *key, *root;
    unsigned i;

    if (!size || 56u + 72u + ((24u + key_bytes + 7u) & ~7u) + ((24u + size + 7u) & ~7u) +
                 (file->directory ? 80u : 24u) + 8u > FILE_RECORD_BYTES)
        return NULL;
    memset(record, 0, FILE_RECORD_BYTES);
    memcpy(record, "FILE", 4);
    NTFSPut16(record + 4, 48);
    NTFSPut16(record + 6, 3);
    NTFSPut16(record + 16, sequence);
    NTFSPut16(record + 18, 1);
    NTFSPut16(record + 20, 56);
    NTFSPut16(record + 22, NTFS_RECORD_IN_USE | (file->directory ? NTFS_RECORD_DIRECTORY : 0));
    NTFSPut32(record + 28, FILE_RECORD_BYTES);
    NTFSPut16(record + 40, 4);
    NTFSPut32(record + 44, id);
    if (!memcmp(edit->before[0], "FILE", 4))
        NTFSPut16(record + 48, NTFSGet16(edit->before[0] + NTFSGet16(edit->before[0] + 4)));
    info = AppendCreateAttribute(&next, 0x10, 0, 48, 0);
    key = AppendCreateAttribute(&next, ATTRIBUTE_NAME, 1, key_bytes, 0);
    memcpy(AppendCreateAttribute(&next, 0x50, 2, size, 0), security, size);
    NTFSPut64(key, file->name.parent);
    for (i = 0; i < 4; ++i) {
        NTFSPut64(info + i * 8, file->time);
        NTFSPut64(key + 8 + i * 8, file->time);
    }
    NTFSPut32(info + 32, 0x20); /* Archive. */
    NTFSPut32(key + 56, file->directory ? 0x10000020u : 0x20u);
    key[64] = file->name.units;
    key[65] = 1;
    memcpy(key + FILE_NAME_BYTES, file->name.text, file->name.units * 2);
    if (file->directory) {
        root = AppendCreateAttribute(&next, ATTRIBUTE_INDEX_ROOT, 3, 48, 1);
        NTFSPut32(root, ATTRIBUTE_NAME);
        NTFSPut32(root + 4, 1);
        NTFSPut32(root + 8, image->geometry.index_bytes);
        root[12] = image->geometry.index_bytes / image->geometry.cluster_bytes;
        NTFSPut32(root + 16, 16);
        NTFSPut32(root + 20, 32);
        NTFSPut32(root + 24, 32);
        NTFSPut16(root + 40, 16);
        NTFSPut16(root + 44, 2);
    } else {
        AppendCreateAttribute(&next, ATTRIBUTE_DATA, 3, 0, 0);
    }
    NTFSPut32(next, UINT32_MAX);
    NTFSPut32(record + 24, next + 8 - record);
    return key;
}

int NTFSLogImageCreateTarget(const uint8_t *record, struct NTFSNativeNewFile *file)
{
    unsigned bytes, flags = NTFSGet16(record + 22);
    const uint8_t *name = SingleFileName(record, &bytes, NULL);

    if (!name || name[65] != 1 || (flags & ~NTFS_RECORD_DIRECTORY) != NTFS_RECORD_IN_USE)
        return 0;
    file->name = (struct NTFSNativeName){ NTFSGet64(name), name + FILE_NAME_BYTES, name[64] };
    file->time = NTFSGet64(name + 8);
    file->directory = (flags & NTFS_RECORD_DIRECTORY) != 0;
    return 1;
}

enum NTFSNativeCreate NTFSLogImagePlanCreate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, const struct NTFSNativeNewFile *file,
                                             struct NTFSNativeBitmap *bitmap, unsigned *ordinal)
{
    uint8_t *parent = edit->after[1], *index, *key;
    uint8_t entry[16 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    uint8_t upcase[FILE_RECORD_BYTES];
    uint64_t parent_id = file->name.parent & NTFS_REFERENCE_RECORD;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16) + 1;
    unsigned key_bytes;
    struct RenameIndexScan *scan;
    struct NTFSLogPatch patch;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (id < 24 || id > UINT32_MAX || id == parent_id || id >= image->mft.size / FILE_RECORD_BYTES ||
        !UserDirectoryNumber(parent_id) || !ValidRenameName(file->name.text, file->name.units) ||
        !FreeCreateRecord(edit->before[0], id))
        return result;
    if (!sequence)
        sequence = 1;
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    index = ResidentDirectoryIndex(parent, file->name.parent);
    if (!index)
        return result;
    scan = calloc(1, sizeof(*scan));
    if (!scan)
        return result;
    scan->image = image;
    scan->name = &file->name;
    scan->reference = id | (uint64_t)sequence << 48;
    scan->offset = UINT32_MAX;
    if (!ReadStream(image, &image->mft, UPCASE_FILE_RECORD * FILE_RECORD_BYTES, upcase, sizeof(upcase)) ||
        !FindData(upcase, image, &scan->upcase) || scan->upcase.size != 2u * 65536 ||
        !NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16), 1,
                              FindRenamePosition, scan)) {
        if (scan->conflict)
            result = NTFS_NATIVE_CREATE_EXISTS;
        goto done;
    }
    key_bytes = FILE_NAME_BYTES + 2u * file->name.units;
    key = BuildCreatedRecord(image, edit, id, file, sequence, key_bytes);
    if (!key)
        goto done;
    NTFSPut64(entry, scan->reference);
    NTFSPut16(entry + 8, (16u + key_bytes + 7u) & ~7u);
    NTFSPut16(entry + 10, key_bytes);
    memcpy(entry + 16, key, key_bytes);
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_INSERT_ROOT_ENTRY, .record_offset = index - parent,
        .attribute_offset = scan->insert - index, .data = entry, .bytes = NTFSGet16(entry + 8)
    };
    if (!NTFSLogPatchFile(parent, FILE_RECORD_BYTES, &patch)) {
        result = NTFS_NATIVE_CREATE_NO_SPACE;
        goto done;
    }
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id) ||
        !DescribeRecordBitmap(image, id, bitmap))
        goto done;
    edit->changes[0].after_record = edit->after[0];
    edit->changes[0].raw_file = 1;
    edit->changes[1].after_record = edit->after[1];
    bitmap->allocate = 1;
    *ordinal = scan->ordinal;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(scan);
    return result;
}

/* A staged image starts a new sequence. Remove inactive pages from
 * the previous log dialect before publishing the new restart pages. */
static int ClearInactiveLog(const struct NTFSLogImage *image, uint64_t at)
{
    uint64_t end = image->log.size - NTFS_WRITE_LOG_PAGE;
    uint8_t *buffer = malloc(CHECK_BUFFER_BYTES);
    int ok = 1;

    if (!buffer)
        return 0;
    memset(buffer, 0xff, CHECK_BUFFER_BYTES);
    while (at < end) {
        uint32_t bytes = end - at < CHECK_BUFFER_BYTES ? end - at : CHECK_BUFFER_BYTES;

        if (!WriteStream(image, &image->log, at, buffer, bytes)) {
            ok = 0;
            break;
        }
        at += bytes;
    }
    free(buffer);
    return ok;
}

int NTFSLogImageFlush(const struct NTFSLogImage *image)
{
    return image->io.flush && image->io.flush(image->io.volume.context);
}

/* Callers order these writes with NTFSLogImageFlush. */
int NTFSLogImageWriteLogSectors(const struct NTFSLogImage *image, uint64_t at,
                                const uint8_t *data, unsigned bytes)
{
    return WriteStream(image, &image->log, at, data, bytes);
}

int NTFSLogImagePublishRestart(const struct NTFSLogImage *image, unsigned copy, const uint8_t *restart)
{
    return WriteStream(image, &image->log, copy * NTFS_WRITE_LOG_PAGE, restart, NTFS_WRITE_LOG_PAGE) &&
        NTFSLogImageFlush(image);
}

int NTFSLogImagePublishRestarts(const struct NTFSLogImage *image, const uint8_t *restart)
{
    /* Keep either the old or new restart readable at every barrier. */
    return NTFSLogImagePublishRestart(image, 1, restart) &&
        NTFSLogImagePublishRestart(image, 0, restart);
}

static int LogPlacementDisjoint(const struct NTFSLogImage *image)
{
    uint64_t cluster_bytes = image->geometry.cluster_bytes;

    return image->log.count == 1 &&
        !OverlapsStream(image, &image->mft, image->log.runs[0].lcn * cluster_bytes, image->log.size) &&
        !OverlapsStream(image, &image->log, image->mirror * cluster_bytes, 4 * FILE_RECORD_BYTES);
}

int NTFSLogImageNativePlacement(const struct NTFSLogImage *image)
{
    return LogPlacementDisjoint(image) && !OverlapsStream(image, &image->mft,
        image->mirror * image->geometry.cluster_bytes, 4 * FILE_RECORD_BYTES);
}

int NTFSLogImageWriteLog(const struct NTFSLogImage *image, const uint8_t *restart, uint8_t *pages,
                         unsigned count, const uint8_t *previous, int reuse)
{
    uint64_t start = image->log.runs[0].lcn * image->geometry.cluster_bytes;
    uint32_t bytes = count * NTFS_WRITE_LOG_PAGE;
    uint64_t end = NTFS_WRITE_LOG_HOME + (uint64_t)bytes;
    uint8_t *page;
    uint64_t lsn;
    int tails_written;

    if (!count || count > NTFS_STAGE_MAX_WRITES + 1 || image->log.size < end + NTFS_WRITE_LOG_PAGE ||
        !(image->io.flush ? NTFSLogImageNativePlacement(image) : LogPlacementDisjoint(image)) ||
        (reuse && !ClearInactiveLog(image, end)) ||
        !NTFSLogImageWrite(image, start + image->log.size - NTFS_WRITE_LOG_PAGE, previous, NTFS_WRITE_LOG_PAGE))
        return 0;

    /* The 1.1 tail copies carry the home offset where the home page
     * carries its LSN. This field is outside the protected trailers. */
    page = pages + bytes - NTFS_WRITE_LOG_PAGE;
    lsn = NTFSGet64(page + 8);
    NTFSPut64(page + 8, end - NTFS_WRITE_LOG_PAGE);
    tails_written = NTFSLogImageWrite(image, start + 2 * NTFS_WRITE_LOG_PAGE, page, NTFS_WRITE_LOG_PAGE) &&
        NTFSLogImageWrite(image, start + 3 * NTFS_WRITE_LOG_PAGE, page, NTFS_WRITE_LOG_PAGE);
    NTFSPut64(page + 8, lsn);
    if (!tails_written || !NTFSLogImageWrite(image, start + NTFS_WRITE_LOG_HOME, pages, bytes))
        return 0;
    if (image->io.flush)
        return NTFSLogImageFlush(image) && NTFSLogImagePublishRestarts(image, restart);
    return NTFSLogImageWrite(image, start, restart, NTFS_WRITE_LOG_PAGE) &&
        NTFSLogImageWrite(image, start + NTFS_WRITE_LOG_PAGE, restart, NTFS_WRITE_LOG_PAGE);
}
