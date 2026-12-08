/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <stdlib.h>
#include <string.h>

#include "ntfs_log_memory.h"
#include "ntfs_log_image.h"
#include "ntfs_log_patch.h"
#include "ntfs_log_walk.h"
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
#define MOUNT_INDEX_PAGES 512u
#define LOG_INDEX_BYTES 4096u
#define INDEX_NODE_FLAGS 36u
#define ATTRIBUTE_STANDARD_INFO 0x10u
#define ATTRIBUTE_LIST 0x20u
#define ATTRIBUTE_NAME 0x30u
#define ATTRIBUTE_VOLUME_INFO 0x70u
#define ATTRIBUTE_DATA 0x80u
#define ATTRIBUTE_INDEX_ROOT 0x90u
#define ATTRIBUTE_INDEX_ALLOCATION 0xa0u
#define ATTRIBUTE_BITMAP 0xb0u
#define ATTRIBUTE_REPARSE_POINT 0xc0u
#define FILE_ATTRIBUTES_SPECIAL 0x5e55u /* read-only, system, directory, device and special streams */
#define NTFS_REFERENCE_RECORD 0xffffffffffffULL
#define NTFS_RECORD_IN_USE 0x01u
#define NTFS_RECORD_DIRECTORY 0x02u
#define NTFS_FLAG_ALLOWED 0x0081u
#define CHECK_BUFFER_BYTES 32768u
#define ATTRIBUTE_LIST_ENTRY_BYTES 26u
#define ATTRIBUTE_LIST_MAX_BYTES (256u * 1024u)

#ifdef NTFS_EFS_TOOL
#define MAX_IMAGE_CLUSTER_SECTORS 128u
#else
#define MAX_IMAGE_CLUSTER_SECTORS 8u
#endif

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

static int DecodeRunsWithFlags(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                               struct DataStream *stream, uint16_t flags)
{
    uint64_t lcn = 0, first = NTFSGet64(attribute + 16), vcn = first;
    uint32_t offset = NTFSGet16(attribute + 32);
    unsigned name_at = NTFSGet16(attribute + 10);
    unsigned name_bytes = 2u * attribute[9];
    const uint8_t *p, *end = attribute + bytes;

    if (offset < 64 || offset >= bytes || first >= image->geometry.clusters || NTFSGet16(attribute + 12) != flags ||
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

static int DecodeRuns(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                      struct DataStream *stream)
{
    return DecodeRunsWithFlags(attribute, bytes, image, stream, 0);
}

struct StreamExtentLayout {
    uint64_t bytes, clusters, next_vcn;
};

static int DecodeStreamExtent(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                             struct DataStream *runs, struct StreamExtentLayout *layout)
{
    uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t vcn = NTFSGet64(attr + 16), end;

    if (vcn != layout->next_vcn || !DecodeRuns(attr, bytes, image, runs))
        return 0;
    if (!vcn) {
        uint64_t allocated = NTFSGet64(attr + 40);

        layout->bytes = NTFSGet64(attr + 48);
        if (allocated % cluster || layout->bytes > allocated || layout->bytes != NTFSGet64(attr + 56))
            return 0;
        layout->clusters = allocated / cluster;
        if (layout->clusters > image->geometry.clusters)
            return 0;
    }
    end = NTFSGet64(attr + 24) + 1;
    if (end > layout->clusters)
        return 0;
    layout->next_vcn = end;
    return 1;
}

/* Decode a stream whose entire run list is in one attribute. */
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

static int LoadSystemData(const struct NTFSLogImage *image, uint8_t *record, unsigned id,
                          uint64_t boot_mft, struct DataStream *stream);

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
    if (!sectors_per_cluster || sectors_per_cluster > MAX_IMAGE_CLUSTER_SECTORS || (sectors_per_cluster & (sectors_per_cluster - 1)) ||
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
        !LoadSystemData(image, record, 0, mft, &image->mft) ||
        !ReadStream(image, &image->mft, LOG_FILE_RECORD * FILE_RECORD_BYTES, record, sizeof(record)) ||
        !LoadSystemData(image, record, LOG_FILE_RECORD, 0, &image->log))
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

static int AppendDataRuns(const struct NTFSLogImage *image, struct DataStream *stream,
                             const struct DataStream *extent)
{
    uint32_t cluster = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < extent->count; ++i) {
        const struct DataRun *run = &extent->runs[i];
        struct DataRun *previous = stream->count ? &stream->runs[stream->count - 1] : NULL;

        if (OverlapsStream(image, stream, run->lcn * cluster, run->clusters * cluster))
            return 0;
        if (previous && previous->lcn + previous->clusters == run->lcn) {
            previous->clusters += run->clusters;
        } else {
            if (stream->count == MAX_RUNS)
                return 0;
            stream->runs[stream->count++] = *run;
        }
    }
    return 1;
}

struct DataList {
    const uint8_t *base, *attr;
    uint64_t reference, boot_mft;
    unsigned first, used, attr_bytes, base_extents;
    int ordinary_file;
};

static int LoadListedData(const struct NTFSLogImage *image, const struct DataList *source,
                               struct DataStream *stream)
{
    uint8_t record[FILE_RECORD_BYTES], *storage = NULL;
    struct DataStream *extent;
    struct StreamExtentLayout layout = {0};
    uint32_t cluster = image->geometry.cluster_bytes;
    const uint8_t *list;
    unsigned pos, size, list_bytes, base_extents = 0;
    int ok = 0;

    if (!(source->reference >> 48) || !(extent = malloc(sizeof(*extent))))
        return 0;
    list = ReadAttributeList(image, source->attr, source->attr_bytes, extent, &storage, &list_bytes);
    if (!list)
        goto done;
    stream->count = 0;
    stream->size = 0;
    for (pos = 0; pos < list_bytes; pos += size) {
        const uint8_t *entry = list + pos, *attr;
        uint64_t owner, prefix;
        unsigned first, used, attr_bytes;

        size = AttributeListEntrySize(entry, list_bytes - pos);
        if (!size || (source->ordinary_file && NTFSGet32(entry) == ATTRIBUTE_REPARSE_POINT))
            goto done;
        if (NTFSGet32(entry) != ATTRIBUTE_DATA || entry[6])
            continue;
        owner = NTFSGet64(entry + 16);
        if (owner == source->reference) {
            attr = FindListExtent(source->base, source->first, source->used, entry, &attr_bytes);
            ++base_extents;
        } else {
            /* On bootstrap, ReadFileRecord can use only the MFT
             * prefix established by the previous list entries. */
            if (!ReadFileRecord(image, owner, record, &first, &used) ||
                NTFSGet64(record + 32) != source->reference)
                goto done;
            attr = FindListExtent(record, first, used, entry, &attr_bytes);
        }
        if (!attr || !attr[8] || !DecodeStreamExtent(image, attr, attr_bytes, extent, &layout) ||
            !AppendDataRuns(image, stream, extent))
            goto done;
        prefix = layout.next_vcn * cluster;
        stream->size = prefix < layout.bytes ? prefix : layout.bytes;
        if (source->boot_mft && (stream->size < FILE_RECORD_BYTES ||
            !StreamPlacement(image, stream, 0, source->boot_mft * cluster, FILE_RECORD_BYTES)))
            goto done;
    }
    ok = stream->size && base_extents == source->base_extents && layout.next_vcn == layout.clusters;
done:
    free(storage);
    free(extent);
    return ok;
}

static int LoadSystemData(const struct NTFSLogImage *image, uint8_t *record, unsigned id,
                          uint64_t boot_mft, struct DataStream *stream)
{
    struct DataList source = { .base = record, .boot_mft = boot_mft };
    const uint8_t *data = NULL;
    unsigned pos, size, data_bytes = 0;

    if (NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK ||
        !FileBounds(record, &source.first, &source.used) ||
        !(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) || NTFSGet64(record + 32))
        return 0;
    source.reference = id | (uint64_t)NTFSGet16(record + 16) << 48;
    for (pos = source.first; (size = AttributeSize(record + pos, source.used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST) {
            if (source.attr || attr[9])
                return 0;
            source.attr = attr;
            source.attr_bytes = size;
        } else if (type == ATTRIBUTE_DATA && !attr[9]) {
            data = attr;
            data_bytes = size;
            ++source.base_extents;
        }
    }
    if (source.used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (source.attr)
        return LoadListedData(image, &source, stream);
    return source.base_extents == 1 && data[8] && DecodeStream(data, data_bytes, image, stream) &&
        (!boot_mft || (stream->size >= FILE_RECORD_BYTES &&
         StreamPlacement(image, stream, 0, boot_mft * image->geometry.cluster_bytes, FILE_RECORD_BYTES)));
}

#ifdef NTFS_EFS_TOOL
#define EFS_ATTRIBUTE 0x100u
#define EFS_ENCRYPTED_DATA 0x4000u
#define EFS_METADATA_LIMIT (256u * 1024u)
#define EFS_SECTOR_BYTES 512u

enum EFSKind { EFS_DATA, EFS_METADATA, EFS_OTHER };
static const uint8_t efs_name[] = { '$', 0, 'E', 0, 'F', 0, 'S', 0 };

struct EFSRun {
    uint64_t physical, end;
};

struct EFSMap {
    struct EFSRun *runs;
    size_t count, capacity;
    uint64_t allocated, size, valid;
};

struct NTFSEFSStream {
    struct NTFSEFSInput input;
    struct EFSMap data;
    const struct NTFSLogImage *image;
    uint8_t *metadata;
};

static enum EFSKind EFSKindOf(uint32_t type, unsigned units, const uint8_t *name)
{
    if (type == ATTRIBUTE_DATA && !units)
        return EFS_DATA;
    if (type == EFS_ATTRIBUTE && units == sizeof(efs_name) / 2 && name &&
        !memcmp(name, efs_name, sizeof(efs_name)))
        return EFS_METADATA;
    return EFS_OTHER;
}

static int ReadEFSMap(const struct NTFSLogImage *image, const struct EFSMap *map,
                      uint64_t offset, uint8_t *out, uint32_t bytes)
{
    size_t i = 0, last = map->count;

    if (offset > map->allocated || bytes > map->allocated - offset)
        return 0;
    while (i < last) {
        size_t middle = i + (last - i) / 2;

        if (offset < map->runs[middle].end)
            last = middle;
        else
            i = middle + 1;
    }
    for (; bytes && i < map->count; ++i) {
        const struct EFSRun *run = &map->runs[i];
        uint64_t start = i ? map->runs[i - 1].end : 0;
        uint32_t part = run->end - offset < bytes ? run->end - offset : bytes;

        if (!ReadAt(&image->io.volume, run->physical + (offset - start), out, part))
            return 0;
        out += part;
        offset += part;
        bytes -= part;
    }
    return !bytes;
}

static int ReadEFSData(void *context, uint64_t offset, void *out, uint32_t bytes)
{
    const struct NTFSEFSStream *stream = context;
    uint64_t end = stream->input.encrypted.size;

    return offset <= end && bytes <= end - offset &&
        ReadEFSMap(stream->image, &stream->data, offset, out, bytes);
}

static int AddEFSExtent(struct NTFSEFSStream *stream, struct EFSMap *map, enum EFSKind kind,
                        const uint8_t *attr, unsigned bytes, struct DataStream *extent)
{
    const struct NTFSLogImage *image = stream->image;
    uint32_t cluster = image->geometry.cluster_bytes;
    uint16_t flags = kind == EFS_DATA ? EFS_ENCRYPTED_DATA : 0;
    uint64_t end = map->count ? map->runs[map->count - 1].end : 0;
    unsigned i;

    if (kind == EFS_METADATA && stream->metadata)
        return 0;
    if (!attr[8]) {
        const uint8_t *value;
        unsigned length;

        if (kind != EFS_METADATA || map->count || NTFSGet16(attr + 12) ||
            NTFSGet16(attr + 20) < NTFSGet16(attr + 10) + sizeof(efs_name))
            return 0;
        value = ResidentValue(attr, bytes, &length);
        if (!value || length < 4 || !(stream->metadata = malloc(length)))
            return 0;
        memcpy(stream->metadata, value, length);
        map->size = length;
        return 1;
    }

    if (NTFSGet64(attr + 16) != end / cluster ||
        !DecodeRunsWithFlags(attr, bytes, image, extent, flags))
        return 0;
    /* Stream sizes are defined only in the extent beginning at VCN zero. */
    if (!end) {
        map->allocated = NTFSGet64(attr + 40);
        map->size = NTFSGet64(attr + 48);
        map->valid = NTFSGet64(attr + 56);
        if (map->allocated > image->io.volume.size || map->allocated % cluster || map->size > map->allocated ||
            map->valid > map->size ||
            (kind == EFS_METADATA && (map->size > EFS_METADATA_LIMIT || map->valid != map->size)))
            return 0;
    }
    if (NTFSGet64(attr + 24) >= map->allocated / cluster)
        return 0;
    if (extent->count > map->capacity - map->count) {
        size_t capacity = map->capacity * 2 + extent->count;
        struct EFSRun *runs;

        if (capacity < map->capacity || capacity > SIZE_MAX / sizeof(*runs))
            return 0;
        runs = realloc(map->runs, capacity * sizeof(*runs));
        if (!runs)
            return 0;
        map->runs = runs;
        map->capacity = capacity;
    }
    for (i = 0; i < extent->count; ++i) {
        end += extent->runs[i].clusters * cluster;
        map->runs[map->count++] = (struct EFSRun){ extent->runs[i].lcn * cluster, end };
    }
    return 1;
}

static int LoadEFSList(struct NTFSEFSStream *stream, struct EFSMap maps[2],
                       uint64_t base_ref, const uint8_t *list, unsigned bytes,
                       struct DataStream *extent)
{
    uint8_t record[FILE_RECORD_BYTES];

    while (bytes) {
        unsigned size = AttributeListEntrySize(list, bytes);
        enum EFSKind kind;

        if (!size || NTFSGet32(list) == ATTRIBUTE_REPARSE_POINT)
            return 0;

        kind = EFSKindOf(NTFSGet32(list), list[6], list[6] ? list + list[7] : NULL);

        if (kind != EFS_OTHER) {
            uint64_t ref = NTFSGet64(list + 16);
            unsigned first, used, attr_bytes;
            const uint8_t *attr;

            if (!ReadFileRecord(stream->image, ref, record, &first, &used) ||
                NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
                NTFSGet64(record + 32) != (ref == base_ref ? 0 : base_ref))
                return 0;
            attr = FindListExtent(record, first, used, list, &attr_bytes);
            if (!attr || !AddEFSExtent(stream, &maps[kind], kind, attr, attr_bytes, extent))
                return 0;
        }
        list += size;
        bytes -= size;
    }
    return 1;
}

static int LoadEFSStreams(struct NTFSEFSStream *stream, struct EFSMap maps[2], uint64_t base_ref,
                          const uint8_t *record, unsigned first, unsigned used, struct DataStream *extent)
{
    const uint8_t *list_attr = NULL;
    unsigned list_bytes = 0, pos, bytes;

    for (pos = first; (bytes = AttributeSize(record + pos, used - pos)) != 0; pos += bytes) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_REPARSE_POINT)
            return 0;
        if (type == ATTRIBUTE_LIST) {
            if (list_attr || attr[9])
                return 0;
            list_attr = attr;
            list_bytes = bytes;
        }
    }
    if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (list_attr) {
        uint8_t *storage = NULL;
        const uint8_t *list = ReadAttributeList(stream->image, list_attr, list_bytes, extent,
                                                &storage, &bytes);
        int ok = list && LoadEFSList(stream, maps, base_ref, list, bytes, extent);

        free(storage);
        return ok;
    }

    for (pos = first; (bytes = AttributeSize(record + pos, used - pos)) != 0; pos += bytes) {
        const uint8_t *attr = record + pos, *name = NULL;
        unsigned at = NTFSGet16(attr + 10);
        enum EFSKind kind;

        if (attr[9] && at >= (attr[8] ? 64u : 24u) && at <= bytes && 2u * attr[9] <= bytes - at)
            name = attr + at;
        kind = EFSKindOf(NTFSGet32(attr), attr[9], name);
        if (kind != EFS_OTHER && !AddEFSExtent(stream, &maps[kind], kind, attr, bytes, extent))
            return 0;
    }
    return 1;
}

static int EFSMapComplete(const struct EFSMap *map)
{
    return map->count && map->runs[map->count - 1].end == map->allocated;
}

struct NTFSEFSStream *NTFSOpenEFSStream(const struct NTFSLogImage *image, uint64_t record_number)
{
    uint8_t record[FILE_RECORD_BYTES];
    struct EFSMap maps[2] = {0};
    struct EFSMap *data = &maps[EFS_DATA], *metadata = &maps[EFS_METADATA];
    struct DataStream *extent;
    struct NTFSEFSStream *stream;
    unsigned first, used;
    uint64_t base_ref, sector_end;

    if (record_number < 24 || record_number > NTFS_REFERENCE_RECORD ||
        !ReadStream(image, &image->mft, record_number * FILE_RECORD_BYTES, record, sizeof(record)) ||
        NTFSDecodeRecord(record, sizeof(record), "FILE") != NTFS_RECORD_OK ||
        !FileBounds(record, &first, &used) || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
        NTFSGet64(record + 32) ||
        (NTFSGet16(record + 4) != 42 && NTFSGet32(record + 44) != record_number))
        return NULL;

    stream = calloc(1, sizeof(*stream));
    if (!stream)
        return NULL;
    stream->image = image;
    extent = malloc(sizeof(*extent));
    base_ref = record_number | ((uint64_t)NTFSGet16(record + 16) << 48);
    if (!extent || !LoadEFSStreams(stream, maps, base_ref, record, first, used, extent) ||
        !EFSMapComplete(data) || data->valid > UINT64_MAX - (EFS_SECTOR_BYTES - 1))
        goto fail;
    sector_end = (data->valid + EFS_SECTOR_BYTES - 1) & ~(uint64_t)(EFS_SECTOR_BYTES - 1);
    if (sector_end > data->allocated || metadata->size < 4)
        goto fail;
    if (!stream->metadata) {
        if (!EFSMapComplete(metadata) || !(stream->metadata = malloc(metadata->size)) ||
            !ReadEFSMap(image, metadata, 0, stream->metadata, metadata->size))
            goto fail;
    }
    free(extent);
    free(metadata->runs);
    stream->data = *data;
    stream->input.encrypted = (struct NTFSLogSource){ stream, sector_end, ReadEFSData };
    stream->input.size = data->size;
    stream->input.valid = data->valid;
    stream->input.metadata = stream->metadata;
    stream->input.metadata_bytes = metadata->size;
    return stream;

fail:
    free(extent);
    free(data->runs);
    free(metadata->runs);
    NTFSCloseEFSStream(stream);
    return NULL;
}

const struct NTFSEFSInput *NTFSGetEFSInput(const struct NTFSEFSStream *stream)
{
    return &stream->input;
}

void NTFSCloseEFSStream(struct NTFSEFSStream *stream)
{
    if (stream) {
        free(stream->data.runs);
        free(stream->metadata);
        free(stream);
    }
}

#endif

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

int NTFSLogImageRecordBitmapClear(const struct NTFSLogImage *image, uint64_t id, uint64_t physical)
{
    uint8_t record[FILE_RECORD_BYTES];
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    int clear = bitmap && RecordBitmapClear(image, id, physical, FILE_RECORD_BYTES, record, bitmap);

    free(bitmap);
    return clear;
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
    uint64_t newest, index_continuations, listed_continuations;
};

static void IncludeLSN(struct LogLSNScan *scan, const uint8_t *record)
{
    uint64_t lsn = NTFSGet64(record + 8);

    if (lsn > scan->newest)
        scan->newest = lsn;
}

static int CheckSplitIndexLSNs(const struct NTFSLogImage *image, struct LogLSNScan *scan,
                               const uint8_t *file, uint64_t reference, const uint8_t *attr, unsigned bytes);
static const uint8_t *IndexAttributeName(const uint8_t *attr, unsigned bytes);

static int IncludeIndexLSN(struct LogLSNScan *scan)
{
    if (NTFSGet32(scan->page)) {
        if (NTFSDecodeRecord(scan->page, sizeof(scan->page), "INDX") != NTFS_RECORD_OK)
            return 0;
        IncludeLSN(scan, scan->page);
    }
    return 1; /* unused index blocks may be zero-initialized */
}

static int ReadIndexLSNs(const struct NTFSLogImage *image, struct LogLSNScan *scan)
{
    uint64_t at;

    if (scan->stream.size % sizeof(scan->page))
        return 0;
    for (at = 0; at < scan->stream.size; at += sizeof(scan->page)) {
        if (!ReadStream(image, &scan->stream, at, scan->page, sizeof(scan->page)) || !IncludeIndexLSN(scan))
            return 0;
    }
    return 1;
}

static int CheckIndexLSNs(const struct NTFSLogImage *image, struct LogLSNScan *scan,
                          const uint8_t *file, uint64_t reference, const uint8_t *attr, unsigned bytes)
{
    if (!attr[8])
        return 0;
    if (NTFSGet64(attr + 16)) {
        if (!IndexAttributeName(attr, bytes))
            return 0;
        ++scan->index_continuations;
        return 1;
    }
    if (!NTFSGet64(attr + 48) && !NTFSGet64(attr + 56) &&
        (!NTFSGet64(attr + 40) || (DecodeRuns(attr, bytes, image, &scan->stream) &&
         NTFSGet64(attr + 40) == (NTFSGet64(attr + 24) + 1) * image->geometry.cluster_bytes)))
        return 1; /* no initialized index blocks and no continuation */
    if (DecodeStream(attr, bytes, image, &scan->stream))
        return ReadIndexLSNs(image, scan);
    return CheckSplitIndexLSNs(image, scan, file, reference, attr, bytes);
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
                    !CheckIndexLSNs(image, scan, record, (at + i) / FILE_RECORD_BYTES |
                                    (uint64_t)NTFSGet16(record + 16) << 48, attr, size))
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
    /* Each accepted list resolves distinct continuations of its own
     * stream, so equality rules out any unlisted MFT continuation. */
    return version && (!scan || scan->index_continuations == scan->listed_continuations);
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

struct DirectoryLeaf {
    struct NTFSLogNameCollation *collation;
    const uint8_t *first, *last;
    uint64_t reference, vcn;
};

struct DirectoryIndexWalk {
    struct DataStream allocation;
    uint8_t page[LOG_INDEX_BYTES];
    uint64_t children[MOUNT_INDEX_PAGES];
    unsigned count;
    NTFSVisitIndexKey visit;
    void *context;
};

static int QueueIndexChild(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct DirectoryIndexWalk *walk = context;
    uint64_t vcn;
    unsigned i;

    if (walk->visit && !walk->visit(walk->context, key, bytes, child))
        return 0;
    if (!child)
        return 1;
    if (walk->count == MOUNT_INDEX_PAGES)
        return 0;
    vcn = NTFSGet64(child);
    for (i = 0; i < walk->count; ++i)
        if (walk->children[i] == vcn)
            return 0;
    walk->children[walk->count++] = vcn;
    return 1;
}

static int VisitRootKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    int *hibernated = context;

    (void)child;
    if (!bytes)
        return 1;
    if (bytes < FILE_NAME_BYTES || bytes < FILE_NAME_BYTES + 2u * key[64] ||
        (NTFSGet64(key) & NTFS_REFERENCE_RECORD) != ROOT_FILE_RECORD)
        return 0;
    if (HibernationFile(key, bytes)) {
        *hibernated = 1;
        return 0;
    }
    return 1;
}

static const uint8_t FilenameIndexName[] = { '$', 0, 'I', 0, '3', 0, '0', 0 };
static const uint8_t ReparseIndexName[] = { '$', 0, 'R', 0 };

static const uint8_t *IndexAttributeName(const uint8_t *attr, unsigned bytes)
{
    unsigned at = NTFSGet16(attr + 10);

    return attr[9] && at >= (attr[8] ? 64u : 24u) && at <= bytes &&
        2u * attr[9] <= bytes - at ? attr + at : NULL;
}

static int IndexNameMatches(const uint8_t *attr, unsigned bytes, const uint8_t *name, unsigned units)
{
    const uint8_t *value = IndexAttributeName(attr, bytes);

    return value && attr[9] == units && !memcmp(value, name, 2u * units);
}

static int HasFilenameIndexName(const uint8_t *attr, unsigned bytes)
{
    return IndexNameMatches(attr, bytes, FilenameIndexName, sizeof(FilenameIndexName) / 2);
}

static const uint8_t *ResidentIndexBitmap(const uint8_t *attr, unsigned attr_bytes, unsigned *value_bytes)
{
    unsigned name = NTFSGet16(attr + 10), start = NTFSGet16(attr + 20);

    if (NTFSGet16(attr + 12) || name > start || start - name < 2u * attr[9])
        return NULL;
    return ResidentValue(attr, attr_bytes, value_bytes);
}

struct IndexExtentProof {
    struct StreamExtentLayout layout;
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
    unsigned needed = bitmap ? 1 : block->bytes;

    if (p->resident || NTFSGet16(attr + 12))
        return 0;
    if (!attr[8]) {
        unsigned value_bytes;
        const uint8_t *value = ResidentIndexBitmap(attr, bytes, &value_bytes);

        if (!bitmap || p->layout.next_vcn || !value || offset >= value_bytes)
            return 0;
        p->resident = 1;
        p->found = (value[offset] >> (bit & 7)) & 1;
        return 1;
    }
    vcn = NTFSGet64(attr + 16);
    if (!DecodeStreamExtent(image, attr, bytes, runs, &p->layout) ||
        offset > p->layout.bytes || needed > p->layout.bytes - offset ||
        (bitmap && OverlapsStream(image, runs, block->physical, block->bytes)))
        return 0;
    end = p->layout.next_vcn;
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

typedef int (*IndexAttributeVisitor)(void *, const uint8_t *, unsigned, struct DataStream *, uint64_t, unsigned);

struct IndexListSource {
    uint64_t reference;
    const uint8_t *base, *list, *name;
    unsigned first, used, list_bytes, name_units;
};

static int SelectedIndexType(uint32_t type, int include_root, int include_bitmap)
{
    return type == ATTRIBUTE_INDEX_ALLOCATION ||
        (include_bitmap && type == ATTRIBUTE_BITMAP) || (include_root && type == ATTRIBUTE_INDEX_ROOT);
}

static int VisitIndexList(const struct NTFSLogImage *image, const struct IndexListSource *source,
                          struct DataStream *runs, int include_root, int include_bitmap,
                          IndexAttributeVisitor visit, void *context)
{
    uint8_t record[FILE_RECORD_BYTES], *storage = NULL;
    uint8_t listed_base[FILE_RECORD_BYTES / 8 / 8] = {0};
    unsigned i, size, list_bytes;
    const uint8_t *list = ReadAttributeList(image, source->list, source->list_bytes,
                                            runs, &storage, &list_bytes);
    int ok = 0;

    if (!list || !(source->reference >> 48))
        goto done;
    for (i = 0; i < list_bytes; i += size) {
        const uint8_t *entry = list + i, *owner_record, *attr;
        unsigned first, used, bytes;
        uint64_t owner;
        uint32_t type;

        size = AttributeListEntrySize(entry, list_bytes - i);
        if (!size)
            goto done;
        type = NTFSGet32(entry);
        if (!SelectedIndexType(type, include_root, include_bitmap) ||
            entry[6] != source->name_units || memcmp(entry + entry[7], source->name, 2u * entry[6]))
            continue;
        owner = NTFSGet64(entry + 16);
        if (owner == source->reference) {
            unsigned slot;

            owner_record = source->base;
            attr = FindListExtent(owner_record, source->first, source->used, entry, &bytes);
            if (!attr)
                goto done;
            slot = (attr - source->base) / 8;
            listed_base[slot / 8] |= 1u << (slot % 8);
        } else {
            if (!ReadFileRecord(image, owner, record, &first, &used) ||
                NTFSGet64(record + 32) != source->reference)
                goto done;
            owner_record = record;
            attr = FindListExtent(owner_record, first, used, entry, &bytes);
        }
        if (!attr || !visit(context, attr, bytes, runs, owner, attr - owner_record))
            goto done;
    }
    if (include_root) {
        /* A base stream omitted from the list cannot be used to
         * prove which version of the directory is authoritative. */
        for (i = source->first; (size = AttributeSize(source->base + i, source->used - i)) != 0; i += size) {
            const uint8_t *attr = source->base + i;

            if (SelectedIndexType(NTFSGet32(attr), include_root, include_bitmap) &&
                IndexNameMatches(attr, size, source->name, source->name_units) &&
                !(listed_base[i / 64] & (1u << (i / 8 % 8))))
                goto done;
        }
    }
    ok = 1;
done:
    free(storage);
    return ok;
}

struct SplitIndexLSNs {
    const struct NTFSLogImage *image;
    struct LogLSNScan *scan;
    struct StreamExtentLayout layout;
    uint64_t reference;
    unsigned offset, filled;
};

static int ScanListedIndexExtent(void *context, const uint8_t *attr, unsigned bytes, struct DataStream *extent,
                               uint64_t owner, unsigned offset)
{
    struct SplitIndexLSNs *split = context;
    struct LogLSNScan *scan = split->scan;
    uint32_t cluster = split->image->geometry.cluster_bytes;
    uint64_t start = split->layout.next_vcn * cluster, end, at;

    if (!attr[8] || (!start && (owner != split->reference || offset != split->offset)) ||
        !DecodeStreamExtent(split->image, attr, bytes, extent, &split->layout) ||
        (!start && split->layout.bytes % sizeof(scan->page)))
        return 0;
    if (start)
        ++scan->listed_continuations;
    end = split->layout.next_vcn * cluster;
    if (end > split->layout.bytes)
        end = split->layout.bytes;
    if (start >= end)
        return 1;
    extent->size = end - start;
    for (at = 0; at < extent->size;) {
        unsigned part = sizeof(scan->page) - split->filled;

        if (part > extent->size - at)
            part = extent->size - at;
        if (!ReadStream(split->image, extent, at, scan->page + split->filled, part))
            return 0;
        at += part;
        split->filled += part;
        if (split->filled == sizeof(scan->page)) {
            if (!IncludeIndexLSN(scan))
                return 0;
            split->filled = 0;
        }
    }
    return 1;
}

/* Scan a listed index when the MFT scan reaches its VCN-zero extent.
 * Keep an unfinished index block between extents so each attribute can
 * retain its own run-list limit and each initialized byte is read once. */
static int CheckSplitIndexLSNs(const struct NTFSLogImage *image, struct LogLSNScan *scan,
                               const uint8_t *file, uint64_t reference, const uint8_t *attr, unsigned bytes)
{
    uint8_t owner[FILE_RECORD_BYTES];
    const uint8_t *base = file, *list = NULL, *name = IndexAttributeName(attr, bytes);
    uint64_t base_ref = NTFSGet64(file + 32);
    unsigned first, used, pos, size, list_bytes = 0;
    struct SplitIndexLSNs split = {
        .image = image, .scan = scan, .reference = reference, .offset = attr - file
    };

    if (image->geometry.index_bytes != sizeof(scan->page) || !name)
        return 0;
    if (base_ref) {
        if (!ReadFileRecord(image, base_ref, owner, &first, &used) || NTFSGet64(owner + 32))
            return 0;
        base = owner;
    } else {
        if (!FileBounds(base, &first, &used))
            return 0;
        base_ref = reference;
    }
    if (HasFilenameIndexName(attr, bytes) && !(NTFSGet16(base + 22) & NTFS_RECORD_DIRECTORY))
        return 0;
    for (pos = first; (size = AttributeSize(base + pos, used - pos)) != 0; pos += size) {
        const uint8_t *candidate = base + pos;

        if (NTFSGet32(candidate) == ATTRIBUTE_LIST) {
            if (list || candidate[9])
                return 0;
            list = candidate;
            list_bytes = size;
        }
    }
    if (!list || used - pos < 4 || NTFSGet32(base + pos) != UINT32_MAX)
        return 0;
    const struct IndexListSource source = {
        .reference = base_ref, .base = base, .list = list, .name = name,
        .first = first, .used = used, .list_bytes = list_bytes, .name_units = attr[9]
    };

    return VisitIndexList(image, &source, &scan->stream, 0, 0, ScanListedIndexExtent, &split) &&
        split.layout.next_vcn && split.layout.next_vcn == split.layout.clusters && !split.filled;
}

static int ReparseIndexOwner(const struct NTFSLogImage *image, uint64_t reference, const uint8_t *record);

static int AllocatedReparseRoot(const uint8_t *attr, unsigned bytes, unsigned index_bytes)
{
    const uint8_t *root;
    unsigned size, name_at = NTFSGet16(attr + 10), value_at = NTFSGet16(attr + 20);

    return !attr[8] && !NTFSGet16(attr + 12) && value_at >= name_at + sizeof(ReparseIndexName) &&
        (root = ResidentValue(attr, bytes, &size)) && size >= 32 && !NTFSGet32(root) &&
        NTFSGet32(root + 4) == 0x13 && NTFSGet32(root + 8) == index_bytes && root[28] == 1;
}

struct IndexBlockProof {
    const struct NTFSLogImage *image;
    const struct TargetRange *range;
    struct IndexExtentProof *extents;
    int root;
};

static int CheckListedIndexExtent(void *context, const uint8_t *attr, unsigned bytes, struct DataStream *runs,
                                  uint64_t owner, unsigned offset)
{
    struct IndexBlockProof *proof = context;

    (void)owner;
    (void)offset;
    if (NTFSGet32(attr) == ATTRIBUTE_INDEX_ROOT) {
        if (proof->root || !AllocatedReparseRoot(attr, bytes, proof->range->bytes))
            return 0;
        proof->root = 1;
        return 1;
    }
    return CheckIndexExtent(proof->image, proof->range, attr, bytes, runs, proof->extents);
}

static int OwnsIndexBlock(const struct NTFSLogImage *image, uint64_t reference,
                          uint64_t at, uint64_t physical, unsigned bytes, int reparse)
{
    uint8_t record[FILE_RECORD_BYTES];
    const uint8_t *attrs[2] = {NULL, NULL}, *list = NULL;
    const uint8_t *name = reparse ? ReparseIndexName : FilenameIndexName;
    unsigned units = (reparse ? sizeof(ReparseIndexName) : sizeof(FilenameIndexName)) / 2;
    const struct TargetRange block = { .offset = at, .physical = physical, .bytes = bytes };
    struct IndexExtentProof proof[2] = {0};
    struct DataStream *runs;
    unsigned first, used, pos, size, sizes[2], list_bytes = 0;
    int ok, root = 0;

    if (!bytes || bytes != image->geometry.index_bytes || at % bytes ||
        !NTFSLogImageRange(image, physical, bytes) || OverlapsStream(image, &image->mft, physical, bytes) ||
        !ReadFileRecord(image, reference, record, &first, &used) || NTFSGet64(record + 32) ||
        (reparse ? !ReparseIndexOwner(image, reference, record) : !(NTFSGet16(record + 22) & NTFS_RECORD_DIRECTORY)))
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
        } else if (IndexNameMatches(attr, size, name, units)) {
            if (type == ATTRIBUTE_INDEX_ALLOCATION || bitmap) {
                if (attrs[bitmap])
                    return 0;
                attrs[bitmap] = attr;
                sizes[bitmap] = size;
            } else if (reparse && type == ATTRIBUTE_INDEX_ROOT) {
                if (root || !AllocatedReparseRoot(attr, size, bytes))
                    return 0;
                root = 1;
            }
        }
    }
    if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    runs = malloc(sizeof(*runs));
    if (!runs)
        return 0;
    if (list) {
        struct IndexBlockProof context = { .image = image, .range = &block, .extents = proof };
        const struct IndexListSource source = {
            .reference = reference, .base = record, .list = list, .name = name,
            .first = first, .used = used, .list_bytes = list_bytes, .name_units = units
        };

        ok = VisitIndexList(image, &source, runs, reparse, 1, CheckListedIndexExtent, &context);
        root = context.root;
    } else
        ok = attrs[0] && attrs[1] && CheckIndexExtent(image, &block, attrs[0], sizes[0], runs, proof) &&
            CheckIndexExtent(image, &block, attrs[1], sizes[1], runs, proof);
    free(runs);
    return ok && (!reparse || root) && proof[0].covered == bytes && proof[1].found &&
        proof[0].layout.next_vcn == proof[0].layout.clusters &&
        proof[1].layout.next_vcn == proof[1].layout.clusters;
}

int NTFSLogImageOwnsIndexBlock(const struct NTFSLogImage *image, uint64_t reference,
                               uint64_t at, uint64_t physical, unsigned bytes)
{
    return OwnsIndexBlock(image, reference, at, physical, bytes, 0);
}

int NTFSLogImageOwnsReparseIndexBlock(const struct NTFSLogImage *image, uint64_t reference,
                                      uint64_t at, uint64_t physical, unsigned bytes)
{
    return OwnsIndexBlock(image, reference, at, physical, bytes, 1);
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

struct DirectoryIndexBitmap {
    const uint8_t *resident;
    struct DataStream *stream;
    unsigned resident_bytes;
    uint64_t cached_at;
    uint8_t sector[BOOT_SECTOR_BYTES];
};

static int IndexSlotAllocated(const struct NTFSLogImage *image, struct DirectoryIndexBitmap *bitmap, uint64_t slot)
{
    uint64_t at = slot / 8;
    uint8_t value;

    if (bitmap->stream) {
        uint64_t sector = at & ~(uint64_t)(BOOT_SECTOR_BYTES - 1);
        uint64_t size = bitmap->stream->size;

        if (at >= size)
            return 0;
        if (sector != bitmap->cached_at) {
            int read;

            /* Device reads are sector-aligned, including the sector
             * containing the last initialized bitmap byte. */
            bitmap->stream->size = sector + sizeof(bitmap->sector);
            read = ReadStream(image, bitmap->stream, sector, bitmap->sector, sizeof(bitmap->sector));
            bitmap->stream->size = size;
            if (!read)
                return 0;
            bitmap->cached_at = sector;
        }
        value = bitmap->sector[at % BOOT_SECTOR_BYTES];
    } else {
        if (at >= bitmap->resident_bytes)
            return 0;
        value = bitmap->resident[at];
    }
    return (value & (1u << (slot % 8))) != 0;
}

static uint8_t *DirectoryRootValue(const uint8_t *attr, unsigned bytes, unsigned *root_bytes)
{
    uint8_t *root = (uint8_t *)ResidentValue(attr, bytes, root_bytes);

    return root && *root_bytes >= 32 && NTFSGet32(root) == ATTRIBUTE_NAME &&
        NTFSGet32(root + 4) == 1 && NTFSGet32(root + 8) == LOG_INDEX_BYTES ? root : NULL;
}

struct DirectoryLeafRoute {
    const struct DirectoryLeaf *leaf;
    const uint8_t *previous;
    uint64_t child;
    int selected;
};

static int ValidDirectoryKey(const struct DirectoryLeaf *leaf, const uint8_t *key, unsigned bytes)
{
    return bytes >= FILE_NAME_BYTES && key[64] && bytes == FILE_NAME_BYTES + 2u * key[64] &&
        key[65] <= 3 && NTFSGet64(key) == leaf->reference;
}

static int CompareDirectoryKeys(const struct DirectoryLeaf *leaf, const uint8_t *a, const uint8_t *b, int *order)
{
    return NTFSLogCompareIndexKeys(leaf->collation, a + FILE_NAME_BYTES, a[64], b + FILE_NAME_BYTES, b[64], order);
}

static int RouteDirectoryLeaf(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct DirectoryLeafRoute *route = context;
    const struct DirectoryLeaf *leaf = route->leaf;
    int order;

    if (!child)
        return 0;
    if (bytes) {
        if (!ValidDirectoryKey(leaf, key, bytes) ||
            (route->previous && (!CompareDirectoryKeys(leaf, route->previous, key, &order) || order >= 0)))
            return 0;
        route->previous = key;
        if (route->selected)
            return 1;
        if (!CompareDirectoryKeys(leaf, leaf->first, key, &order) || !order)
            return 0;
        if (order > 0)
            return 1;
        if (!CompareDirectoryKeys(leaf, leaf->last, key, &order) || order >= 0)
            return 0;
    }
    if (!route->selected) {
        route->child = NTFSGet64(child);
        route->selected = 1;
    }
    return 1;
}

static int ReadDirectoryIndexNode(const struct NTFSLogImage *image, struct DirectoryIndexWalk *walk,
                                  struct DirectoryIndexBitmap *bitmap, uint64_t vcn)
{
    uint64_t at;

    if (vcn >= image->geometry.clusters)
        return 0;
    at = vcn * image->geometry.cluster_bytes;
    return !(at % LOG_INDEX_BYTES) &&
        (!bitmap || IndexSlotAllocated(image, bitmap, at / LOG_INDEX_BYTES)) &&
        ReadStream(image, &walk->allocation, at, walk->page, sizeof(walk->page)) &&
        NTFSDecodeRecord(walk->page, sizeof(walk->page), "INDX") == NTFS_RECORD_OK &&
        NTFSGet64(walk->page + 16) == vcn;
}

/* A nonempty leaf's lowest and highest names must follow the same
 * branch at every separator. Empty leaves have no names to route. */
static int RouteIndexTree(const struct NTFSLogImage *image, uint8_t *root, unsigned root_bytes,
                          struct DirectoryIndexWalk *walk, struct DirectoryIndexBitmap *bitmap,
                          const struct DirectoryLeaf *leaf)
{
    struct DirectoryLeafRoute route = { .leaf = leaf };
    unsigned i, depth = 0;

    if (!NTFSLogVisitIndexKeys(root, root_bytes, 1, RouteDirectoryLeaf, &route))
        return 0;
    while (route.selected && depth < MOUNT_INDEX_PAGES) {
        uint64_t child = route.child;

        for (i = 0; i < depth; ++i)
            if (walk->children[i] == child)
                return 0;
        walk->children[depth++] = child;
        if (!ReadDirectoryIndexNode(image, walk, bitmap, child))
            return 0;
        if (child == leaf->vcn)
            return !walk->page[INDEX_NODE_FLAGS];
        route = (struct DirectoryLeafRoute){ .leaf = leaf };
        if (!NTFSLogVisitIndexKeys(walk->page, sizeof(walk->page), 0, RouteDirectoryLeaf, &route))
            return 0;
    }
    return 0;
}

static int WalkIndexTree(const struct NTFSLogImage *image, uint8_t *root, unsigned root_bytes,
                         struct DirectoryIndexWalk *walk, struct DirectoryIndexBitmap *bitmap,
                         NTFSVisitIndexKey visit, void *context, const struct DirectoryLeaf *leaf)
{
    unsigned i;

    if (!root[28])
        return !leaf && NTFSLogVisitIndexKeys(root, root_bytes, 1, visit, context);
    if (!walk || !walk->allocation.count || (bitmap && !bitmap->resident && !bitmap->stream))
        return 0;
    if (leaf && leaf->first)
        return RouteIndexTree(image, root, root_bytes, walk, bitmap, leaf);
    walk->count = 0;
    walk->context = context;
    walk->visit = visit;
    if (!NTFSLogVisitIndexKeys(root, root_bytes, 1, QueueIndexChild, walk))
        return 0;
    for (i = 0; i < walk->count; ++i) {
        uint64_t vcn = walk->children[i];

        if (!ReadDirectoryIndexNode(image, walk, bitmap, vcn) ||
            !NTFSLogVisitIndexKeys(walk->page, sizeof(walk->page), 0, QueueIndexChild, walk))
            return 0;
        if (leaf && vcn == leaf->vcn)
            return !walk->page[INDEX_NODE_FLAGS];
    }
    return !leaf;
}

struct ListedDirectoryIndex {
    const struct NTFSLogImage *image;
    struct DataStream *allocation;
    struct StreamExtentLayout layout[2];
    struct DirectoryIndexBitmap bitmap;
    unsigned root_bytes;
    uint8_t root[FILE_RECORD_BYTES];
    uint8_t resident[FILE_RECORD_BYTES];
};

static int AppendListedIndexExtent(void *context, const uint8_t *attr, unsigned bytes, struct DataStream *extent,
                                   uint64_t owner, unsigned offset)
{
    struct ListedDirectoryIndex *index = context;
    uint32_t type = NTFSGet32(attr);
    int bitmap = type == ATTRIBUTE_BITMAP;
    struct DataStream *stream = index->allocation;
    struct StreamExtentLayout *layout = &index->layout[bitmap];

    (void)owner;
    (void)offset;
    if (type == ATTRIBUTE_INDEX_ROOT) {
        const uint8_t *root;

        if (index->root_bytes || !(root = DirectoryRootValue(attr, bytes, &index->root_bytes)))
            return 0;
        memcpy(index->root, root, index->root_bytes);
        return 1;
    }
    if (bitmap) {
        if (index->bitmap.resident || NTFSGet16(attr + 12))
            return 0;
        if (!attr[8]) {
            const uint8_t *resident = ResidentIndexBitmap(attr, bytes, &index->bitmap.resident_bytes);

            if (index->bitmap.stream || !resident || !index->bitmap.resident_bytes)
                return 0;
            memcpy(index->resident, resident, index->bitmap.resident_bytes);
            index->bitmap.resident = index->resident;
            return 1;
        }
        if (!index->bitmap.stream) {
            index->bitmap.stream = calloc(1, sizeof(*index->bitmap.stream));
            if (!index->bitmap.stream)
                return 0;
        }
        stream = index->bitmap.stream;
    }
    if (!attr[8] || !DecodeStreamExtent(index->image, attr, bytes, extent, layout) ||
        extent->count > MAX_RUNS - stream->count)
        return 0;
    memcpy(stream->runs + stream->count, extent->runs, extent->count * sizeof(*extent->runs));
    stream->count += extent->count;
    return 1;
}

static int WalkListedDirectoryIndex(const struct NTFSLogImage *image, const struct IndexListSource *source,
                                    NTFSVisitIndexKey visit, void *context, int check_bitmap, const struct DirectoryLeaf *leaf)
{
    struct DirectoryIndexWalk *walk = calloc(1, sizeof(*walk));
    struct ListedDirectoryIndex *index = calloc(1, sizeof(*index));
    struct DataStream *extent = malloc(sizeof(*extent));
    int ok = 0;

    if (walk && index && extent) {
        index->image = image;
        index->allocation = &walk->allocation;
        index->bitmap.cached_at = UINT64_MAX;
        if (VisitIndexList(image, source, extent, 1, check_bitmap, AppendListedIndexExtent, index) &&
            index->root_bytes && index->layout[0].next_vcn == index->layout[0].clusters &&
            index->layout[1].next_vcn == index->layout[1].clusters) {
            walk->allocation.size = index->layout[0].bytes;
            if (index->bitmap.stream)
                index->bitmap.stream->size = index->layout[1].bytes;
            ok = WalkIndexTree(image, index->root, index->root_bytes, walk,
                               check_bitmap ? &index->bitmap : NULL, visit, context, leaf);
        }
    }
    if (index)
        free(index->bitmap.stream);
    free(index);
    free(extent);
    free(walk);
    return ok;
}

/* Root and rollback checks both walk from the resident index root.
 * Rollback also verifies each child's bit in the recovered $I30 bitmap. */
static int WalkDirectoryIndex(const struct NTFSLogImage *image, uint64_t reference,
                              uint8_t *record, unsigned first, unsigned used,
                              NTFSVisitIndexKey visit, void *context, int check_bitmap, const struct DirectoryLeaf *leaf)
{
    uint8_t *root = NULL;
    const uint8_t *allocation = NULL, *bitmap = NULL, *list = NULL;
    unsigned pos, size, root_bytes = 0, allocation_bytes = 0, bitmap_bytes = 0, list_bytes = 0;
    struct DirectoryIndexWalk *walk = NULL;
    struct DirectoryIndexBitmap slots = { .cached_at = UINT64_MAX };
    int ok = 0;

    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST) {
            if (!reference || list || attr[9])
                return 0;
            list = attr;
            list_bytes = size;
        }
        if (list || !HasFilenameIndexName(attr, size))
            continue;
        if (type == ATTRIBUTE_INDEX_ROOT) {
            if (root || !(root = DirectoryRootValue(attr, size, &root_bytes)))
                return 0;
        } else if (type == ATTRIBUTE_INDEX_ALLOCATION) {
            if (allocation || !attr[8])
                return 0;
            allocation = attr;
            allocation_bytes = size;
        } else if (type == ATTRIBUTE_BITMAP && check_bitmap) {
            if (bitmap || NTFSGet16(attr + 12))
                return 0;
            bitmap = attr;
            bitmap_bytes = size;
        }
    }
    if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (list) {
        const struct IndexListSource source = {
            .reference = reference, .base = record, .list = list, .name = FilenameIndexName,
            .first = first, .used = used, .list_bytes = list_bytes, .name_units = sizeof(FilenameIndexName) / 2
        };

        return WalkListedDirectoryIndex(image, &source, visit, context, check_bitmap, leaf);
    }
    if (!root)
        return 0;
    if (!root[28])
        return WalkIndexTree(image, root, root_bytes, NULL, NULL, visit, context, leaf);
    if (!allocation || (check_bitmap && !bitmap))
        return 0;

    walk = malloc(sizeof(*walk));
    if (!walk)
        return 0;
    if (!DecodeStream(allocation, allocation_bytes, image, &walk->allocation))
        goto done;
    if (bitmap) {
        if (bitmap[8]) {
            slots.stream = malloc(sizeof(*slots.stream));
            if (!slots.stream || !DecodeStream(bitmap, bitmap_bytes, image, slots.stream))
                goto done;
        } else {
            slots.resident = ResidentIndexBitmap(bitmap, bitmap_bytes, &slots.resident_bytes);
            if (!slots.resident)
                goto done;
        }
    }
    ok = WalkIndexTree(image, root, root_bytes, walk, check_bitmap ? &slots : NULL, visit, context, leaf);
done:
    free(slots.stream);
    free(walk);
    return ok;
}

static int CheckMountRoot(const struct NTFSLogImage *image, const uint8_t *saved)
{
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used;
    uint64_t reference = 0;
    int hibernated = 0, ok;

    /* A saved root contains only one record, so it cannot establish
     * the version of a listed extent or a nonresident attribute list. */
    if (saved) {
        memcpy(record, saved, sizeof(record));
        if (NTFSDecodeRecord(record, sizeof(record), "FILE") != NTFS_RECORD_OK ||
            !FileBounds(record, &first, &used) ||
            NTFSGet16(record + 22) != (NTFS_RECORD_IN_USE | NTFS_RECORD_DIRECTORY) || NTFSGet64(record + 32))
            return 0;
    } else {
        if (!ReadSystemRecord(image, ROOT_FILE_RECORD, record, &first, &used))
            return 0;
        reference = ROOT_FILE_RECORD | (uint64_t)NTFSGet16(record + 16) << 48;
    }
    ok = WalkDirectoryIndex(image, reference, record, first, used, VisitRootKey, &hibernated, 0, NULL);
    return hibernated ? -1 : ok;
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
    scan->newest = scan->index_continuations = scan->listed_continuations = 0;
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

static int PublishLogTailRepair(const struct NTFSLogImage *image, const struct NTFSLogTailRepair *repair)
{
    uint8_t erased[NTFS_LOG_SECTOR_BYTES];
    unsigned i, at;

    if (repair->prefix) {
        /* Keep the checked tail intact while installing the home.
         * The new tag only becomes visible with the first sector. */
        for (at = NTFS_LOG_SECTOR_BYTES; at < repair->page_bytes; at += NTFS_LOG_SECTOR_BYTES)
            if (!WriteStream(image, &image->log, repair->prefix_home + at,
                             repair->prefix + at, NTFS_LOG_SECTOR_BYTES))
                return 0;
        if (!NTFSLogImageFlush(image) ||
            !WriteStream(image, &image->log, repair->prefix_home, repair->prefix, NTFS_LOG_SECTOR_BYTES) ||
            !NTFSLogImageFlush(image))
            return 0;
    }
    if (repair->erase_count || repair->erase_authority) {
        memset(erased, 0xff, sizeof(erased));
        /* Until their first sectors are erased, interrupted fragments
         * still have the same LSN and can be identified on retry. */
        for (i = 0; i < repair->erase_count + repair->erase_authority; ++i) {
            uint64_t page = i < repair->erase_count ? repair->erase[i] : repair->authority;

            for (at = sizeof(erased); at < repair->page_bytes; at += sizeof(erased))
                if (!WriteStream(image, &image->log, page + at, erased, sizeof(erased)))
                    return 0;
        }
        if (!NTFSLogImageFlush(image))
            return 0;
        for (i = 0; i < repair->erase_count; ++i)
            if (!WriteStream(image, &image->log, repair->erase[i], erased, sizeof(erased)))
                return 0;
        if (repair->erase_count && !NTFSLogImageFlush(image))
            return 0;
    }
    /* The checked first fragment is retired last. When it shares a
     * page with the prefix, its other sectors and fixups stay intact. */
    return WriteStream(image, &image->log, repair->authority, repair->sector, sizeof(repair->sector)) &&
        NTFSLogImageFlush(image);
}

static int PublishLogAppend(const struct NTFSLogImage *image, const struct NTFSLogAppend *append)
{
    const struct NTFSLogAppendPage *page;
    unsigned at;

    for (page = append->first; page; page = page->next) {
        /* Each erased header stays invisible until the preceding page
         * and this page's body have reached the disk. */
        for (at = NTFS_LOG_SECTOR_BYTES; at < sizeof(page->data); at += NTFS_LOG_SECTOR_BYTES)
            if (!WriteStream(image, &image->log, page->home + at, page->data + at, NTFS_LOG_SECTOR_BYTES))
                return 0;
        if (!NTFSLogImageFlush(image) ||
            !WriteStream(image, &image->log, page->home, page->data, NTFS_LOG_SECTOR_BYTES) ||
            !NTFSLogImageFlush(image))
            return 0;
    }
    return 1;
}

int NTFSLogImageCloseMountRecovery(const struct NTFSLogImage *image, uint64_t newest, uint32_t newest_bytes,
                                  const struct NTFSLogHomeSector *homes, unsigned count,
                                  const struct NTFSLogTailRepair *repair, const struct NTFSLogAppend *append,
                                  int newest_compensation)
{
    uint8_t sectors[2][NTFS_LOG_SECTOR_BYTES], pending[NTFS_LOG_SECTOR_BYTES];
    uint32_t peer, authority, page_bytes;
    unsigned i;
    int advance;

    if (!NTFSLogImageNativePlacement(image) || !RecoveryMirrorCurrent(image))
        return 0;
    if (append) {
        newest = append->last;
        newest_bytes = append->last_bytes;
    }
    if (!NTFSBuildLogCloseSectors(&image->source, newest, newest_bytes, sectors, &peer,
                                 append || newest_compensation ? pending : NULL, &advance))
        return 0;
    for (i = 0; i < count; ++i)
        if (homes[i].at % NTFS_LOG_SECTOR_BYTES || !NTFSLogImageRange(image, homes[i].at, NTFS_LOG_SECTOR_BYTES))
            return 0;

    /* Leave the Windows journal pending through all home writes. A
     * FILE sector and its bitmap sector can reach disk in either order.
     * Both can be replayed until every home write has been flushed. */
    if (!NTFSLogImageFlush(image))
        return -1;
    if (append && !PublishLogAppend(image, append))
        return -1;
    /* On retry a durable compensation page may already be present
     * with an older restart. Advance it before publishing homes. */
    if (advance && (!WriteStream(image, &image->log, peer, pending, sizeof(pending)) || !NTFSLogImageFlush(image)))
        return -1;
    for (i = 0; i < count; ++i)
        if (!NTFSLogImageWrite(image, homes[i].at, homes[i].data, NTFS_LOG_SECTOR_BYTES))
            return -1;
    if (count && !NTFSLogImageFlush(image))
        return -1;
    if (repair && !PublishLogTailRepair(image, repair))
        return -1;

    /* Keep the pending authority until its peer is durably closed. */
    page_bytes = NTFSGet32(sectors[0] + 16);
    if (advance)
        peer = page_bytes - peer; /* the newer pending copy is now authoritative */
    authority = page_bytes - peer;
    if (!WriteStream(image, &image->log, peer, sectors[peer != 0], sizeof(sectors[0])) ||
        !NTFSLogImageFlush(image) ||
        !WriteStream(image, &image->log, authority, sectors[authority != 0], sizeof(sectors[0])) ||
        !NTFSLogImageFlush(image))
        return -1;
    return 1;
}

static int WriteRecoveryLog(void *context, uint64_t at, const uint8_t *data, unsigned bytes)
{
    const struct NTFSLogImage *image = context;

    return WriteStream(image, &image->log, at, data, bytes);
}

/* Check all physical log runs before writes, including aliases
 * within the log and overlaps with the MFT or its mirror. */
int NTFSLogImageNativePlacement(const struct NTFSLogImage *image)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    uint64_t mirror = image->mirror * cluster;
    unsigned i, j;

    if (OverlapsStream(image, &image->mft, mirror, 4 * FILE_RECORD_BYTES) ||
        OverlapsStream(image, &image->log, mirror, 4 * FILE_RECORD_BYTES))
        return 0;
    for (i = 0; i < image->log.count; ++i) {
        const struct DataRun *run = &image->log.runs[i];

        if (OverlapsStream(image, &image->mft, run->lcn * cluster, run->clusters * cluster))
            return 0;
        for (j = 0; j < i; ++j) {
            const struct DataRun *previous = &image->log.runs[j];

            if (run->lcn < previous->lcn + previous->clusters &&
                previous->lcn < run->lcn + run->clusters)
                return 0;
        }
    }
    return 1;
}

/* The caller must discard its private copy if any tail write fails. */
int NTFSLogImageApplyTailRepair(const struct NTFSLogImage *image, const struct NTFSLogTailRepair *repair)
{
    return NTFSLogImageNativePlacement(image) && PublishLogTailRepair(image, repair);
}

/* The caller must discard its private copy if any tail write fails. */
int NTFSLogImageDiscardTail(struct NTFSLogImage *image, struct NTFSLogWalk *walk)
{
    return NTFSLogImageNativePlacement(image) && NTFSDiscardUnpublishedLogTail(walk, WriteRecoveryLog, image);
}

/* The caller must discard its private copy if any write fails. */
int NTFSLogImageFinishRecovery(const struct NTFSLogImage *image, uint64_t newest, uint32_t newest_bytes)
{
    uint8_t header[BOOT_SECTOR_BYTES], *buffer = NULL;
    uint64_t cluster_bytes = image->geometry.cluster_bytes;
    uint64_t mirror = image->mirror * cluster_bytes;
    struct DataStream *mirror_stream = malloc(sizeof(*mirror_stream));
    uint32_t scratch_bytes, page_bytes;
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
        !NTFSLogImageNativePlacement(image))
        goto done;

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

    if (id < 16 || id > UINT32_MAX)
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

unsigned NTFSLogResidentDirectoryIndexOffset(uint8_t *record, uint64_t reference)
{
    uint8_t *index = ResidentDirectoryIndex(record, reference);

    return index ? (unsigned)(index - record) : 0;
}

struct DirectoryRecordSearch {
    uint64_t reference, parent;
    int found, stale;
};

static int FindDirectoryRecord(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct DirectoryRecordSearch *search = context;

    (void)child;
    if (bytes && (bytes < FILE_NAME_BYTES || bytes != FILE_NAME_BYTES + 2u * key[64] ||
                  key[65] > 3 || NTFSGet64(key) != search->parent))
        return 0;
    if (bytes) {
        uint64_t reference = NTFSGet64(key - 16);

        if (reference == search->reference)
            search->found = 1;
        else if ((reference & NTFS_REFERENCE_RECORD) == (search->reference & NTFS_REFERENCE_RECORD))
            search->stale = 1;
    }
    return 1;
}

int NTFSLogImageDirectoryOmitsRecord(const struct NTFSLogImage *image, uint64_t parent, uint64_t reference)
{
    struct DirectoryRecordSearch search = { .reference = reference, .parent = parent };
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used;

    if (!ReadFileRecord(image, parent, record, &first, &used) ||
        !DirectoryRecordMatches(record, parent, &first, &used) ||
        !WalkDirectoryIndex(image, parent, record, first, used, FindDirectoryRecord, &search, 1, NULL))
        return -1;
    if (search.found)
        return 0;
    return search.stale ? -1 : 1;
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

struct NTFSLogNameCollation {
    const struct NTFSLogImage *image;
    struct DataStream upcase;
    uint8_t sector[BOOT_SECTOR_BYTES];
    uint32_t offset;
};

struct RenameIndexScan {
    struct NTFSLogNameCollation collation;
    const struct NTFSNativeName *name;
    uint64_t reference;
    const uint8_t *insert;
    unsigned ordinal;
    int conflict;
};

static int InitLogCollation(struct NTFSLogNameCollation *collation, const struct NTFSLogImage *image)
{
    uint8_t record[FILE_RECORD_BYTES];

    collation->image = image;
    collation->offset = UINT32_MAX;
    return ReadStream(image, &image->mft, UPCASE_FILE_RECORD * FILE_RECORD_BYTES, record, sizeof(record)) &&
        FindData(record, image, &collation->upcase) && collation->upcase.size == 2u * 65536;
}

struct NTFSLogNameCollation *NTFSLogImageOpenCollation(const struct NTFSLogImage *image)
{
    struct NTFSLogNameCollation *collation = malloc(sizeof(*collation));

    if (collation && !InitLogCollation(collation, image)) {
        free(collation);
        collation = NULL;
    }
    return collation;
}

static int ReadLogUpcase(struct NTFSLogNameCollation *collation, uint16_t *unit)
{
    uint32_t at = 2u * *unit, aligned = at & ~(BOOT_SECTOR_BYTES - 1);

    if (aligned != collation->offset) {
        if (!ReadStream(collation->image, &collation->upcase, aligned, collation->sector, sizeof(collation->sector)))
            return 0;
        collation->offset = aligned;
    }
    *unit = NTFSGet16(collation->sector + at - aligned);
    return 1;
}

int NTFSLogCompareIndexNames(void *context, const uint8_t *a, unsigned left,
                              const uint8_t *b, unsigned right, int *order)
{
    struct NTFSLogNameCollation *collation = context;
    unsigned i;

    *order = (int)left - (int)right;
    for (i = 0; i < left && i < right; ++i) {
        uint16_t first = NTFSGet16(a + 2 * i), second = NTFSGet16(b + 2 * i);

        if (first == second)
            continue;
        if (!ReadLogUpcase(collation, &first) || !ReadLogUpcase(collation, &second))
            return 0;
        if (first != second) {
            *order = (int)first - second;
            break;
        }
    }
    return 1;
}

int NTFSLogCompareIndexKeys(void *context, const uint8_t *a, unsigned left,
                             const uint8_t *b, unsigned right, int *order)
{
    unsigned i;

    if (!NTFSLogCompareIndexNames(context, a, left, b, right, order))
        return 0;
    /* Case-sensitive names can share their folded spelling. Break
     * those ties by the original UTF-16 units for on-disk key order. */
    for (i = 0; !*order && i < left; ++i)
        *order = (int)NTFSGet16(a + 2 * i) - NTFSGet16(b + 2 * i);
    return 1;
}

static int LeafNameRange(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct DirectoryLeaf *leaf = context;
    int order;

    if (child)
        return 0;
    if (!bytes)
        return 1;
    if (!ValidDirectoryKey(leaf, key, bytes) ||
        (leaf->last && (!CompareDirectoryKeys(leaf, leaf->last, key, &order) || order >= 0)))
        return 0;
    if (!leaf->first)
        leaf->first = key;
    leaf->last = key;
    return 1;
}

/* Use the final view, since the same transaction can change a parent
 * separator. The caller has already proved the leaf's physical mapping. */
int NTFSLogImageCheckDirectoryLeaf(struct NTFSLogNameCollation *collation, uint64_t reference,
                                   const uint8_t *leaf_page, unsigned bytes)
{
    const struct NTFSLogImage *image = collation->image;
    uint8_t record[FILE_RECORD_BYTES], page[LOG_INDEX_BYTES];
    struct DirectoryLeaf leaf = { .collation = collation, .reference = reference };
    unsigned first, used;

    if (bytes != sizeof(page) || !ReadFileRecord(image, reference, record, &first, &used) ||
        !DirectoryRecordMatches(record, reference, &first, &used))
        return 0;
    memcpy(page, leaf_page, sizeof(page));
    if (NTFSDecodeRecord(page, sizeof(page), "INDX") != NTFS_RECORD_OK || page[INDEX_NODE_FLAGS])
        return 0;
    leaf.vcn = NTFSGet64(page + 16);
    return NTFSLogVisitIndexKeys(page, sizeof(page), 0, LeafNameRange, &leaf) &&
        WalkDirectoryIndex(image, reference, record, first, used, NULL, NULL, 1, &leaf);
}

static int FindRenamePosition(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct RenameIndexScan *scan = context;
    int order;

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
    if (!NTFSLogCompareIndexNames(&scan->collation, scan->name->text, scan->name->units,
                                  key + FILE_NAME_BYTES, key[64], &order))
        return 0;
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

#define REPARSE_ATTRIBUTE 0xc0u
#define FILE_ATTR_REPARSE_POINT 0x0400u
#define FILE_NAME_FLAGS_OFFSET 56u
#define FILE_NAME_REPARSE_OFFSET 60u

static int NativeReparsePoint(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                              const uint8_t *name)
{
    const uint32_t tag = NTFSGet32(name + FILE_NAME_REPARSE_OFFSET);
    uint8_t sector[BOOT_SECTOR_BYTES];
    const uint8_t *data;
    unsigned length;

    if (!(NTFSGet32(name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) ||
        (tag != NTFS_REPARSE_SYMLINK && tag != NTFS_REPARSE_MOUNT_POINT) ||
        attr[9] || NTFSGet16(attr + 12))
        return 0;

    if (attr[8]) {
        struct DataStream *stream = malloc(sizeof(*stream));

        /* The device requires a sector-aligned read. A decoded stream
         * has at least one allocated run and is fully initialized. */
        int ok = stream && DecodeStream(attr, bytes, image, stream) && stream->size <= 16384 &&
            NTFSLogImageRead(image, stream->runs[0].lcn * image->geometry.cluster_bytes, sector, sizeof(sector));

        length = ok ? (unsigned)stream->size : 0;
        free(stream);
        if (!ok)
            return 0;
        data = sector;
    } else {
        data = ResidentValue(attr, bytes, &length);
        if (!data)
            return 0;
    }
    return length >= (tag == NTFS_REPARSE_SYMLINK ? 20u : 16u) && length <= 16384 &&
        NTFSGet32(data) == tag && NTFSGet16(data + 4) == length - 8u;
}

static int ReparseNameMatches(const uint8_t *name, const uint8_t *key)
{
    return (NTFSGet32(key + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) &&
        NTFSGet32(name + FILE_NAME_REPARSE_OFFSET) == NTFSGet32(key + FILE_NAME_REPARSE_OFFSET);
}

static int NativeFileRecord(const struct NTFSLogImage *image, const uint8_t *record, uint64_t id,
                             const uint8_t *reparse_name)
{
    unsigned first, used, pos, size;
    int info_found = 0, reparse_found = 0, reparse_flag = 0;
    unsigned flags = NTFSGet16(record + 22);

    if (id < 16 || id > UINT32_MAX || !FileBounds(record, &first, &used) ||
        (flags & ~NTFS_RECORD_DIRECTORY) != NTFS_RECORD_IN_USE ||
        NTFSGet16(record + 18) != 1 || !FileRecordNumberMatches(record, id) || NTFSGet64(record + 32))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr), bytes;

        if (type == REPARSE_ATTRIBUTE) {
            /* Only namespace planners handle reparse points. */
            if (!reparse_name || reparse_found || !NativeReparsePoint(image, attr, size, reparse_name))
                return 0;
            reparse_found = 1;
        }
        if (type == 0x10) { /* $STANDARD_INFORMATION */
            const uint8_t *info = ResidentValue(attr, size, &bytes);

            if (info_found || !info || bytes < 36 || NTFSGet32(info + 32) & 0x7c044u)
                return 0;
            reparse_flag = (NTFSGet32(info + 32) & FILE_ATTR_REPARSE_POINT) != 0;
            info_found = 1;
        }
    }
    return info_found && (!reparse_name || (reparse_found == reparse_flag &&
        reparse_found == !!(NTFSGet32(reparse_name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT)));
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

static int DescribeAllocatedStream(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                                   struct NTFSNativeAllocation *plan)
{
    struct DataStream *runs = malloc(sizeof(*runs));
    unsigned i;
    int ok;

    if (!runs)
        return 0;
    ok = DecodeStream(attr, bytes, image, runs);
    if (ok) {
        plan->size = runs->size;
        for (i = 0; i < runs->count && ok; ++i)
            ok = AppendAllocationRun(plan, runs->runs[i].lcn, runs->runs[i].clusters,
                                     image->geometry.cluster_bytes * 8);
    }
    free(runs);
    return ok;
}

static int DescribeAllocation(const struct NTFSLogImage *image, const uint8_t *record,
                              struct NTFSNativeAllocation *plan, unsigned *attr_at, unsigned *attr_bytes)
{
    const uint8_t *attr = AllocationData(record, attr_bytes), *value;
    unsigned bytes;

    if (!attr)
        return 0;
    *attr_at = attr - record;
    if (attr[8])
        return DescribeAllocatedStream(image, attr, *attr_bytes, plan);
    value = ResidentValue(attr, *attr_bytes, &bytes);
    if (!value)
        return 0;
    plan->size = bytes;
    plan->resident_offset = value - record;
    return 1;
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

static int LoadOverwriteData(const struct NTFSLogImage *image, uint64_t reference, struct DataStream *stream)
{
    uint8_t record[FILE_RECORD_BYTES];
    struct DataList source = { .base = record, .reference = reference, .ordinary_file = 1 };
    uint64_t id = reference & NTFS_REFERENCE_RECORD;
    unsigned pos, size;
    int have_info = 0;

    if (id < 16 || !(reference >> 48) ||
        !ReadFileRecord(image, reference, record, &source.first, &source.used) ||
        !FileRecordNumberMatches(record, id) || NTFSGet16(record + 18) != 1 ||
        NTFSGet16(record + 22) != NTFS_RECORD_IN_USE || NTFSGet64(record + 32))
        return 0;

    for (pos = source.first; (size = AttributeSize(record + pos, source.used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_REPARSE_POINT)
            return 0;
        if (type == ATTRIBUTE_STANDARD_INFO) {
            unsigned bytes;
            const uint8_t *value = ResidentValue(attr, size, &bytes);

            if (have_info || !value || bytes < 36 || NTFSGet32(value + 32) & FILE_ATTRIBUTES_SPECIAL)
                return 0;
            have_info = 1;
        } else if (type == ATTRIBUTE_LIST) {
            if (source.attr || attr[9])
                return 0;
            source.attr = attr;
            source.attr_bytes = size;
        } else if (type == ATTRIBUTE_DATA && !attr[9]) {
            ++source.base_extents;
        }
    }
    return have_info && source.attr && source.used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX &&
        LoadListedData(image, &source, stream);
}

static int ValidateOverwriteRange(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                  uint64_t at, uint32_t bytes)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    uint64_t lcn = at / cluster, end = (at + bytes + cluster - 1) / cluster;

    while (lcn < end) {
        uint64_t count = cluster * 8 - lcn % (cluster * 8);

        if (count > end - lcn)
            count = end - lcn;
        if (!AllocationRange(image, bitmap, lcn, count) || AllocationBits(image, bitmap, lcn, count, 1) != 1)
            return 0;
        lcn += count;
    }
    return 1;
}

int NTFSLogImageOverwriteRanges(const struct NTFSLogImage *image, uint64_t reference, uint64_t size,
                               uint64_t offset, uint32_t bytes, int (*write)(void *, uint64_t, uint32_t),
                               void *context)
{
    struct OverwriteRange {
        uint64_t at;
        uint32_t bytes;
    };
    struct DataStream *stream = malloc(sizeof(*stream)), *bitmap = malloc(sizeof(*bitmap));
    struct OverwriteRange *ranges = NULL;
    const uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t bitmap_ref;
    unsigned i, count = 0;
    int ok = 0;

    if (!stream || !bitmap || !LoadOverwriteData(image, reference, stream) || size != stream->size ||
        offset > size || bytes > size - offset || !LoadVolumeBitmap(image, bitmap, &bitmap_ref))
        goto done;
    ranges = malloc(stream->count * sizeof(*ranges));
    if (!ranges)
        goto done;
    /* Resolve and verify every destination before changing any file data. */
    for (i = 0; i < stream->count && bytes; ++i) {
        uint64_t run_bytes = stream->runs[i].clusters * cluster, at;
        uint32_t part;

        if (offset >= run_bytes) {
            offset -= run_bytes;
            continue;
        }
        at = stream->runs[i].lcn * cluster + offset;
        part = bytes < run_bytes - offset ? bytes : (uint32_t)(run_bytes - offset);
        if (!ValidateOverwriteRange(image, bitmap, at, part))
            goto done;
        ranges[count++] = (struct OverwriteRange){ at, part };
        offset = 0;
        bytes -= part;
    }
    if (bytes)
        goto done;
    for (i = 0; i < count; ++i)
        if (!write(context, ranges[i].at, ranges[i].bytes))
            goto done;
    ok = 1;
done:
    free(ranges);
    free(bitmap);
    free(stream);
    return ok;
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

/* Windows can extend EOF without initializing the new bytes. The
 * allocation proof still needs a complete plain, non-sparse run list. */
static int RecoveryAllocation(const struct NTFSLogImage *image, const uint8_t *record,
                              struct DataStream *runs, struct NTFSNativeAllocation *plan)
{
    unsigned length, i;
    const uint8_t *attr = AllocationData(record, &length);
    uint64_t allocated, size;

    if (!attr || !attr[8] || attr[34] || NTFSGet64(attr + 16) || !DecodeRuns(attr, length, image, runs))
        return 0;
    allocated = NTFSGet64(attr + 40);
    size = NTFSGet64(attr + 48);
    if (allocated != (NTFSGet64(attr + 24) + 1) * image->geometry.cluster_bytes ||
        NTFSGet64(attr + 56) > size || size > allocated)
        return 0;
    for (i = 0; i < runs->count; ++i)
        if (!AppendAllocationRun(plan, runs->runs[i].lcn, runs->runs[i].clusters,
                                 image->geometry.cluster_bytes * 8))
            return 0;
    return 1;
}

struct ReplayBitmap {
    const struct NTFSLogImage *image;
    const struct DataStream *stream;
    uint64_t reference;
    NTFSLogBitmapProof logged;
    const void *context;
};

static int CheckReplayAllocationTail(const struct ReplayBitmap *bitmap,
                                     const struct NTFSNativeAllocation *plan, uint64_t keep, int allocated)
{
    unsigned i;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &plan->runs[i];
        struct NTFSNativeBitmap change;
        uint64_t lcn, clusters;

        if (keep >= run->clusters) {
            keep -= run->clusters;
            continue;
        }
        lcn = run->lcn + keep;
        clusters = run->clusters - keep;
        if (!VolumeBitmapRange(bitmap->image, bitmap->stream, bitmap->reference, lcn, clusters, allocated, &change) ||
            !bitmap->logged(bitmap->context, change.at, change.bit, change.count) ||
            AllocationBits(bitmap->image, bitmap->stream, lcn, clusters, allocated) != 1)
            return 0;
        keep = 0;
    }
    return 1;
}

/* Validate the two mappings and their retained prefix. On-disk changes
 * to allocation require matching bitmap operations in the Windows log. */
int NTFSLogImageCheckAllocationReplay(const struct NTFSLogImage *updated, uint64_t vbo, const uint8_t *before,
                                      NTFSLogBitmapProof logged, const void *context)
{
    struct NTFSNativeAllocation old = {0}, next = {0};
    struct DataStream *stream = malloc(sizeof(*stream));
    struct ReplayBitmap bitmap = { .image = updated, .stream = stream, .logged = logged, .context = context };
    uint8_t after[FILE_RECORD_BYTES];
    uint64_t keep;
    int ok = 0;

    if (!stream)
        return 0;
    if (ReadStream(updated, &updated->mft, vbo, after, sizeof(after)) &&
        NTFSDecodeRecord(after, sizeof(after), "FILE") == NTFS_RECORD_OK &&
        RecoveryAllocation(updated, before, stream, &old) &&
        RecoveryAllocation(updated, after, stream, &next) &&
        LoadVolumeBitmap(updated, stream, &bitmap.reference) &&
        CheckAllocationRuns(updated, stream, &old) && CheckAllocationRuns(updated, stream, &next)) {
        keep = old.clusters < next.clusters ? old.clusters : next.clusters;
        ok = CheckAllocationPrefix(updated, stream, &old, &next) &&
            CheckReplayAllocationTail(&bitmap, &old, keep, 0) &&
            CheckReplayAllocationTail(&bitmap, &next, keep, 1);
    }
    free(stream);
    return ok;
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

    if (!NativeFileRecord(image, edit->before[0], id, NULL) ||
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

struct DeleteAttributes {
    const uint8_t *allocated;
    unsigned allocated_bytes;
    int reparse;
};

static int FindDeleteAttributes(const uint8_t *record, struct DeleteAttributes *attrs)
{
    unsigned first, used, pos, size;
    const int directory = (NTFSGet16(record + 22) & NTFS_RECORD_DIRECTORY) != 0;

    if (!FileBounds(record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (NTFSGet16(attr + 12))
            return 0;
        if (attr[8]) {
            if (attr[9] || attrs->allocated ||
                (type != REPARSE_ATTRIBUTE && (type != ATTRIBUTE_DATA || directory)))
                return 0;
            attrs->allocated = attr;
            attrs->allocated_bytes = size;
        }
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
            break;
        case ATTRIBUTE_INDEX_ROOT:
            if (!directory || !HasFilenameIndexName(attr, size))
                return 0;
            break;
        case REPARSE_ATTRIBUTE:
            if (attrs->reparse)
                return 0;
            attrs->reparse = 1;
            break;
        default:
            return 0;
        }
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX;
}

unsigned NTFSLogImageDeleteRecordCount(const uint8_t *record)
{
    struct DeleteAttributes attrs = {0};

    return FindDeleteAttributes(record, &attrs) ? NTFS_RESIZE_RECORDS + attrs.reparse : 0;
}

struct ReparseFileLookup {
    uint64_t parent, reference;
};

static int IsReparseFileName(const uint8_t *name, unsigned bytes)
{
    static const uint8_t reparse[] = { '$', 0, 'R', 0, 'e', 0, 'p', 0, 'a', 0, 'r', 0, 's', 0, 'e', 0 };

    return bytes == FILE_NAME_BYTES + sizeof(reparse) && name[64] == sizeof(reparse) / 2 &&
        !memcmp(name + FILE_NAME_BYTES, reparse, sizeof(reparse));
}

static int FindReparseFileKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct ReparseFileLookup *lookup = context;
    uint64_t reference, id;

    if (child || !IsReparseFileName(key, bytes))
        return !child;
    reference = NTFSGet64(key - 16);
    id = reference & NTFS_REFERENCE_RECORD;
    if (lookup->reference || NTFSGet64(key) != lookup->parent || !(reference >> 48) ||
        id < 16 || id > UINT32_MAX)
        return 0;
    lookup->reference = reference;
    return 1;
}

static int FindReparseFile(const struct NTFSLogImage *image, struct ReparseFileLookup *lookup)
{
    const unsigned extend = 11;
    uint8_t record[FILE_RECORD_BYTES], *index;
    unsigned first, used;

    if (!ReadSystemRecord(image, extend, record, &first, &used) || !NTFSGet16(record + 16))
        return 0;
    *lookup = (struct ReparseFileLookup){ .parent = extend | (uint64_t)NTFSGet16(record + 16) << 48 };
    index = ResidentDirectoryIndex(record, lookup->parent);
    return index && NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16),
                                         1, FindReparseFileKey, lookup) && lookup->reference;
}

static int ReparseFileRecordMatches(const uint8_t *record, uint64_t reference)
{
    return FileRecordNumberMatches(record, reference & NTFS_REFERENCE_RECORD) &&
        NTFSGet16(record + 16) == (reference >> 48) &&
        (NTFSGet16(record + 22) & (NTFS_RECORD_IN_USE | NTFS_RECORD_DIRECTORY)) == NTFS_RECORD_IN_USE &&
        !NTFSGet64(record + 32);
}

static int ReparseIndexOwner(const struct NTFSLogImage *image, uint64_t reference, const uint8_t *record)
{
    struct ReparseFileLookup lookup;

    /* The $Extend entry identifies the base record even when its
     * own $FILE_NAME lives in a listed extension record. */
    return ReparseFileRecordMatches(record, reference) && FindReparseFile(image, &lookup) &&
        lookup.reference == reference;
}

static uint8_t *ResidentReparseIndex(uint8_t *record, const struct ReparseFileLookup *lookup)
{
    const uint8_t *name;
    unsigned first, used, pos, size, name_bytes;
    uint8_t *index = NULL;

    if (!FileBounds(record, &first, &used) || !ReparseFileRecordMatches(record, lookup->reference) ||
        !(name = SingleFileName(record, &name_bytes, NULL)) || !IsReparseFileName(name, name_bytes) ||
        NTFSGet64(name) != lookup->parent)
        return NULL;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr), root_bytes;
        unsigned at = NTFSGet16(attr + 10), value_at = NTFSGet16(attr + 20);
        const uint8_t *root;

        if (type == ATTRIBUTE_LIST || type == ATTRIBUTE_INDEX_ALLOCATION || type == ATTRIBUTE_BITMAP)
            return NULL;
        if (type != ATTRIBUTE_INDEX_ROOT)
            continue;
        if (index || attr[9] != 2 || at < 24 || value_at < at + sizeof(ReparseIndexName) || value_at > size ||
            memcmp(attr + at, ReparseIndexName, sizeof(ReparseIndexName)) || NTFSGet16(attr + 12) ||
            !(root = ResidentValue(attr, size, &root_bytes)) || root_bytes < 32 ||
            NTFSGet32(root) || NTFSGet32(root + 4) != 0x13 || root[28])
            return NULL;
        index = attr;
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX ? index : NULL;
}

struct ReparseDeleteKey {
    uint64_t reference;
    uint32_t tag;
    const uint8_t *entry;
};

static int FindReparseDeleteKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct ReparseDeleteKey *match = context;
    uint64_t reference;

    if (child || (bytes && (bytes != 12 || NTFSGet16(key - 14))))
        return 0;
    if (!bytes)
        return 1;
    reference = NTFSGet64(key + 4);
    if ((reference & NTFS_REFERENCE_RECORD) != (match->reference & NTFS_REFERENCE_RECORD))
        return 1;
    if (match->entry || reference != match->reference || NTFSGet32(key) != match->tag)
        return 0;
    match->entry = key - 16;
    return 1;
}

static int PlanReparseDelete(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                             uint64_t reference, uint32_t tag, int replay)
{
    struct ReparseFileLookup lookup;
    struct ReparseDeleteKey match = { .reference = reference, .tag = tag };
    uint8_t *record = edit->after[2], *index;
    struct NTFSLogPatch patch;
    unsigned first, used;

    if (!FindReparseFile(image, &lookup) ||
        (lookup.reference & NTFS_REFERENCE_RECORD) == (reference & NTFS_REFERENCE_RECORD) ||
        (!replay && !ReadFileRecord(image, lookup.reference, edit->before[2], &first, &used)))
        return 0;
    /* Replay checks the logged preimage, even if $Reparse was already
     * updated before the interruption. $Extend itself is unchanged. */
    memcpy(record, edit->before[2], FILE_RECORD_BYTES);
    index = ResidentReparseIndex(record, &lookup);
    if (!index || !NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16), 1,
                                       FindReparseDeleteKey, &match) || !match.entry)
        return 0;
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_DELETE_ROOT_ENTRY, .record_offset = index - record,
        .attribute_offset = match.entry - index
    };
    if (!NTFSLogPatchFile(record, FILE_RECORD_BYTES, &patch) ||
        !DescribeLogFileRecord(image, &edit->changes[2], edit->before[2], lookup.reference & NTFS_REFERENCE_RECORD))
        return 0;
    edit->changes[2].after_record = record;
    return 1;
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
                                             uint64_t id, struct NTFSNativeBitmaps *bitmaps, int replay)
{
    uint8_t *file = edit->after[0], *parent = edit->after[1], *key, *index;
    const uint8_t *name;
    uint64_t parent_ref, parent_id, reference;
    unsigned bytes;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16);
    int directory = (NTFSGet16(edit->before[0] + 22) & NTFS_RECORD_DIRECTORY) != 0;
    struct DeleteAttributes attrs = {0};
    struct NTFSLogPatch patch;

    if (!sequence || !FindDeleteAttributes(edit->before[0], &attrs) ||
        !(name = SingleFileName(edit->before[0], &bytes, NULL)) || name[65] == 2 ||
        !NativeFileRecord(image, edit->before[0], id, attrs.reparse ? name : NULL))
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
    if (!index || !(key = FindDirectoryKey(index, name, bytes, reference)) ||
        (attrs.reparse && (!ReparseNameMatches(name, key) ||
                           !PlanReparseDelete(image, edit, reference, NTFSGet32(name + FILE_NAME_REPARSE_OFFSET), replay))))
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
    if (attrs.allocated) {
        struct NTFSNativeAllocation plan = {0};
        struct DataStream *bitmap = malloc(sizeof(*bitmap));
        uint64_t bitmap_ref;
        unsigned at;
        int ok = bitmap &&
            (attrs.reparse ? DescribeAllocatedStream(image, attrs.allocated, attrs.allocated_bytes, &plan) :
                DescribeAllocation(image, edit->before[0], &plan, &at, &bytes)) &&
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
    const uint8_t *old;
    uint64_t old_parent, reference;
    unsigned bytes, name_at, value, entry_bytes, to, i;
    struct RenameIndexScan *scan = NULL;
    struct NTFSLogPatch patch;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    if (!ValidRenameName(name->text, name->units) ||
        !(old = SingleFileName(edit->before[0], &bytes, &name_at)) || old[65] == 2 ||
        !NativeFileRecord(image, edit->before[0], id, old))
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
    if ((NTFSGet32(old + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) && !ReparseNameMatches(old, old_key))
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
    scan->name = name;
    scan->reference = reference;
    if (!InitLogCollation(&scan->collation, image) ||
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
    scan->name = &file->name;
    scan->reference = id | (uint64_t)sequence << 48;
    if (!InitLogCollation(&scan->collation, image) ||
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
static int ClearLogRange(const struct NTFSLogImage *image, uint64_t at, uint64_t end)
{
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

int NTFSLogImageWriteLog(const struct NTFSLogImage *image, const uint8_t *restart, uint8_t *pages,
                         unsigned count, const uint8_t *previous, unsigned preceding, int reuse)
{
    uint32_t bytes = count * NTFS_WRITE_LOG_PAGE;
    unsigned major = NTFSGet16(restart + 28);
    uint64_t home = NTFSNativeLogHome(major), end = home + bytes;
    uint8_t *page;
    uint64_t lsn;
    int tails_written;

    if ((major != 1 && major != 2) || !count || count > NTFS_STAGE_MAX_WRITES + 1 ||
        !preceding || preceding > NTFS_NATIVE_RECORDS || image->log.size < end + preceding * NTFS_WRITE_LOG_PAGE ||
        !NTFSLogImageNativePlacement(image) ||
        (reuse && (!ClearLogRange(image, end, image->log.size - NTFS_WRITE_LOG_PAGE) ||
                   (major == 2 && !ClearLogRange(image, 2 * NTFS_WRITE_LOG_PAGE, home)))) ||
        !WriteStream(image, &image->log, image->log.size - preceding * NTFS_WRITE_LOG_PAGE,
                           previous, preceding * NTFS_WRITE_LOG_PAGE))
        return 0;

    /* The 1.1 tail copies carry the home offset where the home page
     * carries its LSN. This field is outside the protected trailers. */
    page = pages + bytes - NTFS_WRITE_LOG_PAGE;
    lsn = NTFSGet64(page + 8);
    if (major == 1)
        NTFSPut64(page + 8, end - NTFS_WRITE_LOG_PAGE);
    tails_written = WriteStream(image, &image->log, NTFSNativeLogTail(major, 0), page, NTFS_WRITE_LOG_PAGE) &&
        WriteStream(image, &image->log, NTFSNativeLogTail(major, 1), page, NTFS_WRITE_LOG_PAGE);
    NTFSPut64(page + 8, lsn);
    if (!tails_written || !WriteStream(image, &image->log, home, pages, bytes))
        return 0;
    if (image->io.flush)
        return NTFSLogImageFlush(image) && NTFSLogImagePublishRestarts(image, restart);
    return WriteStream(image, &image->log, 0, restart, NTFS_WRITE_LOG_PAGE) &&
        WriteStream(image, &image->log, NTFS_WRITE_LOG_PAGE, restart, NTFS_WRITE_LOG_PAGE);
}
