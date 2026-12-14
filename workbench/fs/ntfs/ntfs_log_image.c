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
#include "ntfs_journal_disk.h"

#include "ntfs_log_write.h"

#define BOOT_SECTOR_BYTES 512u
#define FILE_RECORD_BYTES NTFS_NATIVE_FILE_BYTES
#define MAX_RUNS (FILE_RECORD_BYTES / 3)
#define LOG_FILE_RECORD 2u
#define VOLUME_FILE_RECORD 3u
#define ROOT_FILE_RECORD 5u
#define BITMAP_FILE_RECORD 6u
#define BOOT_FILE_RECORD 7u
#define BADCLUS_FILE_RECORD 8u
#define SECURE_FILE_RECORD 9u
#define UPCASE_FILE_RECORD 10u
#define EXTEND_FILE_RECORD 11u
#define FILE_NAME_BYTES 66u
#define FILE_NAME_FLAGS_OFFSET 56u
#define INDEX_ROUTE_DEPTH 512u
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
#define FILE_ATTRIBUTE_SPARSE 0x0200u
#define ATTRIBUTE_SPARSE_DATA 0x8000u
#define ATTRIBUTE_COMPRESSED_DATA 1u
#define FILE_ATTRIBUTE_COMPRESSED 0x0800u
#define FILE_ATTRIBUTE_OFFLINE 0x1000u
#define FILE_ATTRIBUTE_ENCRYPTED 0x4000u
#define FILE_ATTRIBUTES_SPECIAL 0x5e55u /* read-only, system, directory, device and special streams */
#define NTFS_REFERENCE_RECORD 0xffffffffffffULL
#define NTFS_RECORD_IN_USE 0x01u
#define NTFS_RECORD_DIRECTORY 0x02u
#define NTFS_FLAG_ALLOWED (NTFS_VOLUME_FLAG_WINDOWS | 0x0001u)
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
    uint64_t boot_clusters; /* Used only by the validated volume bitmap. */
    unsigned count;
    struct DataRun runs[MAX_RUNS];
};

/* Clusters no native operation may give to another stream. The $MFT
 * data and $LogFile streams are checked separately. Native operations
 * never change the system files' mappings, so that set holds during
 * replay too. The root directory and record zero can be mid-transaction
 * then, so only choices made outside replay check those. */
enum GuardSet { GUARD_SYSTEM, GUARD_ROOT, GUARD_MFT, GUARD_SETS };
#define GUARD_STABLE (1u << GUARD_SYSTEM)
#define GUARD_LIVE ((1u << GUARD_SETS) - 1)
/* Aged volumes fragment $Secure and the root index heavily, but a set
 * past this size is more likely a corrupt mapping than a real one, and
 * refusing allocations is the safe answer to either. */
#define GUARD_MAX_RUNS 65536u

/* Sorted by LCN, with overlapping and adjacent runs merged. */
struct GuardRuns {
    struct DataRun *runs;
    unsigned count, capacity;
};

struct MetadataGuard {
    int state[GUARD_SETS]; /* 0 until first use, then 1 or -1 */
    struct GuardRuns sets[GUARD_SETS];
};

struct NTFSLogImage {
    struct NTFSLogSource source;
    struct NTFSImageIO io;
    int (*read_log)(void *, uint64_t, void *, uint32_t);
    struct NTFSLogGeometry geometry;
    uint64_t mirror;
    struct DataStream mft;
    struct DataStream log;
    struct MetadataGuard *guard;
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

static int DecodeMappingPairs(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                              struct DataStream *stream, uint16_t flags, int sparse, int boot)
{
    uint64_t lcn = 0, first = NTFSGet64(attribute + 16), vcn = first;
    uint32_t offset = NTFSGet16(attribute + 32);
    unsigned name_at = NTFSGet16(attribute + 10);
    unsigned name_bytes = 2u * attribute[9];
    const uint8_t *p, *end = attribute + bytes;

    if (offset < (sparse && !first ? 72u : 64u) || offset >= bytes || first >= image->geometry.clusters || NTFSGet16(attribute + 12) != flags ||
        (name_bytes && (name_at < 64 || name_at > offset || name_bytes > offset - name_at)))
        return 0;
    stream->count = 0;

    for (p = attribute + offset; p < end && *p;) {
        unsigned sizes = *p++, count_bytes = sizes & 15, lcn_bytes = sizes >> 4;
        uint64_t count, delta;

        if (!count_bytes || count_bytes > 8 || (!lcn_bytes && !sparse) || lcn_bytes > 8 ||
            (size_t)(end - p) < count_bytes + lcn_bytes || (p[count_bytes - 1] & 0x80))
            return 0;
        count = RunInteger(p, count_bytes);
        p += count_bytes;
        if (!count || count > image->geometry.clusters - vcn || stream->count == MAX_RUNS)
            return 0;
        if (!lcn_bytes) {
            stream->runs[stream->count++] = (struct DataRun){ 0, count };
            vcn += count;
            continue;
        }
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
        if ((!lcn && (!boot || vcn)) || count > image->geometry.clusters - lcn)
            return 0;
        stream->runs[stream->count++] = (struct DataRun){ lcn, count };
        vcn += count;
        p += lcn_bytes;
    }
    return p < end && vcn > first && NTFSGet64(attribute + 24) == vcn - 1;
}

static int DecodeRunsWithFlags(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                               struct DataStream *stream, uint16_t flags, int sparse)
{
    return DecodeMappingPairs(attribute, bytes, image, stream, flags, sparse, 0);
}

static int DecodeRuns(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                      struct DataStream *stream)
{
    return DecodeRunsWithFlags(attribute, bytes, image, stream, 0, 0);
}

struct StreamExtentLayout {
    uint64_t bytes, clusters, next_vcn, initialized;
    int ends_in_hole, partial;
};

static int DecodeStreamExtentFlags(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                                  struct DataStream *runs, struct StreamExtentLayout *layout, uint16_t data_flags)
{
    uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t vcn = NTFSGet64(attr + 16), end;

    uint16_t flags = data_flags ? NTFSGet16(attr + 12) : 0;

    /* Sparse and compressed continuations can leave the flags clear.
     * The first extent supplies the layout and physical allocation. */
    if ((data_flags && flags != data_flags && (!vcn || flags)) ||
        vcn != layout->next_vcn || !DecodeRunsWithFlags(attr, bytes, image, runs, flags, data_flags != 0))
        return 0;
    if (data_flags == ATTRIBUTE_COMPRESSED_DATA) {
        const uint16_t unit = NTFSGet16(attr + 34);

        if (unit != 4 && (!vcn || unit))
            return 0;
    }
    if (!vcn) {
        uint64_t allocated = NTFSGet64(attr + 40);

        layout->bytes = NTFSGet64(attr + 48);
        layout->initialized = NTFSGet64(attr + 56);
        if (allocated % cluster || layout->bytes > allocated || layout->initialized > layout->bytes ||
            (!data_flags && !layout->partial && layout->initialized != layout->bytes) ||
            (data_flags == ATTRIBUTE_COMPRESSED_DATA &&
             allocated % (cluster * NTFS_NATIVE_COMPRESSION_CLUSTERS)))
            return 0;
        layout->clusters = allocated / cluster;
        if (layout->clusters > image->geometry.clusters)
            return 0;
    }
    end = NTFSGet64(attr + 24) + 1;
    if (end > layout->clusters)
        return 0;
    if (data_flags == ATTRIBUTE_COMPRESSED_DATA) {
        unsigned i;

        for (i = 0; i < runs->count; ++i) {
            const struct DataRun *run = &runs->runs[i];

            if (run->lcn && layout->ends_in_hole && vcn % NTFS_NATIVE_COMPRESSION_CLUSTERS)
                return 0;
            layout->ends_in_hole = !run->lcn;
            vcn += run->clusters;
        }
    }
    layout->next_vcn = end;
    return 1;
}

static int DecodeStreamExtent(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                              struct DataStream *runs, struct StreamExtentLayout *layout)
{
    return DecodeStreamExtentFlags(image, attr, bytes, runs, layout, 0);
}

/* Decode a file data stream whose entire run list is in one attribute.
 * Windows can leave the valid length below the size. */
static int DecodeFileData(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                          struct DataStream *stream)
{
    uint64_t allocated = NTFSGet64(attribute + 40);

    stream->size = NTFSGet64(attribute + 48);
    return !NTFSGet64(attribute + 16) && stream->size && stream->size <= allocated &&
        NTFSGet64(attribute + 56) <= stream->size && DecodeRuns(attribute, bytes, image, stream) &&
        allocated == (NTFSGet64(attribute + 24) + 1) * image->geometry.cluster_bytes;
}

/* Decode a stream whose entire run list is in one attribute. */
static int DecodeStream(const uint8_t *attribute, uint32_t bytes, const struct NTFSLogImage *image,
                        struct DataStream *stream)
{
    return DecodeFileData(attribute, bytes, image, stream) && NTFSGet64(attribute + 56) == stream->size;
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
    image->guard = calloc(1, sizeof(*image->guard));
    if (!image->guard)
        goto fail;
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
    image->source = (struct NTFSLogSource){ image, NTFSLogBytes(image->log.size), ReadLog };
    return image;

fail:
    free(image->guard);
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
    unsigned i;

    if (image && image->guard) {
        for (i = 0; i < GUARD_SETS; ++i)
            free(image->guard->sets[i].runs);
        free(image->guard);
    }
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

        if (!run->lcn)
            continue;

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

static const uint8_t *ReadAttributeValue(const struct NTFSLogImage *image, const uint8_t *attr,
                                         unsigned attr_bytes, struct DataStream *stream,
                                         uint8_t **storage, unsigned *bytes, unsigned limit)
{
    unsigned read_bytes;

    if (NTFSGet16(attr + 12))
        return NULL;
    if (!attr[8])
        return ResidentValue(attr, attr_bytes, bytes);
    if (!DecodeStream(attr, attr_bytes, image, stream) || stream->size > limit)
        return NULL;
    *bytes = stream->size;
    /* Device reads are sector-aligned. Parse only the initialized value. */
    read_bytes = (*bytes + BOOT_SECTOR_BYTES - 1) & ~(BOOT_SECTOR_BYTES - 1u);
    stream->size = read_bytes;
    *storage = malloc(read_bytes);
    return *storage && ReadStream(image, stream, 0, *storage, read_bytes) ? *storage : NULL;
}

static const uint8_t *ReadAttributeList(const struct NTFSLogImage *image, const uint8_t *attr,
                                        unsigned attr_bytes, struct DataStream *stream,
                                        uint8_t **storage, unsigned *bytes)
{
    return ReadAttributeValue(image, attr, attr_bytes, stream, storage, bytes, ATTRIBUTE_LIST_MAX_BYTES);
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

static int AppendDataRun(struct DataStream *map, uint64_t lcn, uint64_t clusters)
{
    struct DataRun *last = map->count ? &map->runs[map->count - 1] : NULL;

    if (!clusters)
        return 1;
    if (last && (lcn ? last->lcn && lcn == last->lcn + last->clusters : !last->lcn)) {
        last->clusters += clusters;
    } else {
        if (map->count == MAX_RUNS)
            return 0;
        map->runs[map->count++] = (struct DataRun){ lcn, clusters };
    }
    return 1;
}

static int AppendDataRuns(const struct NTFSLogImage *image, struct DataStream *stream,
                          const struct DataStream *extent)
{
    uint32_t cluster = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < extent->count; ++i) {
        const struct DataRun *run = &extent->runs[i];

        if ((run->lcn && OverlapsStream(image, stream, run->lcn * cluster, run->clusters * cluster)) ||
            !AppendDataRun(stream, run->lcn, run->clusters))
            return 0;
    }
    return 1;
}

struct DataList {
    const uint8_t *base, *attr;
    const struct NTFSNativeResizeIndexes *saved_resize;
    uint64_t reference, boot_mft;
    unsigned first, used, attr_bytes, base_extents;
    uint32_t type;
    uint16_t data_flags;
    int ordinary_file, saved_after;
    uint64_t *initialized;
};

struct ListedDataTail {
    uint64_t reference, first_vcn, end_vcn, select_vcn, select_owner;
    unsigned offset, bytes;
    uint8_t *record;
    int select;
};

static int AppendAllocationRun(struct NTFSNativeAllocation *, uint64_t, uint64_t, unsigned);

static const uint8_t *SavedResizeExtent(const struct DataList *source, uint64_t reference)
{
    const struct NTFSNativeResizeIndexes *indexes = source->saved_resize;
    unsigned i;

    for (i = 0; indexes && i < indexes->data_extent_count; ++i) {
        const struct NTFSNativeResizeExtent *extent = indexes->data_extents[i];

        if (extent->reference == reference)
            return source->saved_after ? extent->after : extent->before;
    }
    return NULL;
}

static int LoadListedDataWithTail(const struct NTFSLogImage *image, const struct DataList *source,
                                  struct DataStream *stream, struct ListedDataTail *tail,
                                  struct NTFSNativeAllocation *allocation)
{
    uint8_t record[FILE_RECORD_BYTES], *storage = NULL;
    struct DataStream *extent;
    struct StreamExtentLayout layout = {0};
    uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t allocated = 0, mapped = 0;
    const uint8_t *list;
    unsigned pos, size, list_bytes, base_extents = 0;
    int ok = 0;

    if (!(source->reference >> 48) || !(extent = malloc(sizeof(*extent))))
        return 0;
    list = ReadAttributeList(image, source->attr, source->attr_bytes, extent, &storage, &list_bytes);
    if (!list)
        goto done;
    layout.partial = source->ordinary_file;
    stream->count = 0;
    stream->size = 0;
    for (pos = 0; pos < list_bytes; pos += size) {
        const uint8_t *entry = list + pos, *attr, *owner_record = source->base;
        uint64_t owner, prefix;
        unsigned first, used, attr_bytes, i;

        size = AttributeListEntrySize(entry, list_bytes - pos);
        if (!size || (source->ordinary_file && NTFSGet32(entry) == ATTRIBUTE_REPARSE_POINT))
            goto done;
        if (NTFSGet32(entry) != source->type || entry[6])
            continue;
        owner = NTFSGet64(entry + 16);
        if (owner == source->reference) {
            attr = FindListExtent(source->base, source->first, source->used, entry, &attr_bytes);
            ++base_extents;
        } else {
            /* On bootstrap, ReadFileRecord can use only the MFT
             * prefix established by the previous list entries. */
            owner_record = SavedResizeExtent(source, owner);
            if (owner_record) {
                if (!FileBounds(owner_record, &first, &used) || NTFSGet16(owner_record + 22) != NTFS_RECORD_IN_USE ||
                    NTFSGet16(owner_record + 16) != owner >> 48)
                    goto done;
            } else {
                owner_record = record;
                if (!ReadFileRecord(image, owner, record, &first, &used))
                    goto done;
            }
            if (NTFSGet64(owner_record + 32) != source->reference)
                goto done;
            attr = FindListExtent(owner_record, first, used, entry, &attr_bytes);
        }
        if (!attr || !attr[8] || !DecodeStreamExtentFlags(image, attr, attr_bytes, extent, &layout, source->data_flags))
            goto done;
        if (allocation) {
            /* The resize planner validates the combined physical map
             * before staging any data or bitmap changes. */
            for (i = 0; i < extent->count; ++i)
                if (!AppendAllocationRun(allocation, extent->runs[i].lcn, extent->runs[i].clusters, cluster * 8))
                    goto done;
        } else if (!AppendDataRuns(image, stream, extent)) {
            goto done;
        }
        if (source->data_flags) {
            if (!NTFSGet64(attr + 16))
                allocated = NTFSGet64(attr + 64);
            for (i = 0; i < extent->count; ++i)
                if (extent->runs[i].lcn)
                    mapped += extent->runs[i].clusters;
        }
        if (tail && (!tail->select || (tail->select_owner ? owner == tail->select_owner :
            (NTFSGet64(attr + 16) <= tail->select_vcn && tail->select_vcn < layout.next_vcn)))) {
            if (tail->select && tail->reference)
                goto done;
            tail->reference = owner;
            tail->first_vcn = NTFSGet64(attr + 16);
            tail->end_vcn = layout.next_vcn;
            tail->offset = attr - owner_record;
            tail->bytes = attr_bytes;
            if (tail->record)
                memcpy(tail->record, owner_record, FILE_RECORD_BYTES);
        }
        prefix = layout.next_vcn * cluster;
        stream->size = prefix < layout.bytes ? prefix : layout.bytes;
        if (source->boot_mft && (stream->size < FILE_RECORD_BYTES ||
            !StreamPlacement(image, stream, 0, source->boot_mft * cluster, FILE_RECORD_BYTES)))
            goto done;
    }
    if (source->data_flags && allocated != mapped * cluster)
        goto done;
    if (source->initialized)
        *source->initialized = layout.initialized;
    ok = stream->size && base_extents == source->base_extents && layout.next_vcn == layout.clusters;
done:
    free(storage);
    free(extent);
    return ok;
}

static int LoadListedData(const struct NTFSLogImage *image, const struct DataList *source, struct DataStream *stream)
{
    return LoadListedDataWithTail(image, source, stream, NULL, NULL);
}

static int LoadSystemData(const struct NTFSLogImage *image, uint8_t *record, unsigned id,
                          uint64_t boot_mft, struct DataStream *stream)
{
    struct DataList source = { .base = record, .boot_mft = boot_mft, .type = ATTRIBUTE_DATA };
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
        !DecodeRunsWithFlags(attr, bytes, image, extent, flags, 0))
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

static int StreamClear(const struct NTFSLogImage *, unsigned, const struct DataStream *);

static int ReadRecordBitmap(const struct NTFSLogImage *image, uint8_t *record, struct DataStream *stream,
                            uint64_t *reference, const uint8_t **resident, unsigned *value_bytes)
{
    struct DataList source = { .base = record, .type = ATTRIBUTE_BITMAP };
    const uint8_t *bitmap = NULL;
    unsigned pos, size, bitmap_bytes = 0;
    int ok;

    if (resident)
        *resident = NULL;
    if (!ReadSystemRecord(image, 0, record, &source.first, &source.used))
        return 0;
    source.reference = (uint64_t)NTFSGet16(record + 16) << 48;
    for (pos = source.first; (size = AttributeSize(record + pos, source.used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST) {
            if (source.attr || attr[9])
                return 0;
            source.attr = attr;
            source.attr_bytes = size;
        } else if (type == ATTRIBUTE_BITMAP && !attr[9]) {
            if (NTFSGet16(attr + 12))
                return 0;
            bitmap = attr;
            bitmap_bytes = size;
            ++source.base_extents;
        }
    }
    if (source.used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    *reference = source.reference;
    if (source.base_extents == 1 && !bitmap[8]) {
        if (resident)
            *resident = ResidentValue(bitmap, bitmap_bytes, value_bytes);
        return resident && *resident;
    }
    if (source.attr)
        ok = LoadListedData(image, &source, stream);
    else
        ok = source.base_extents == 1 && DecodeStream(bitmap, bitmap_bytes, image, stream);
    /* Setting a record bit writes wherever this mapping points. */
    return ok && StreamClear(image, GUARD_STABLE, stream);
}

static int RecordBitmapClear(const struct NTFSLogImage *image, uint64_t id, uint64_t physical,
                             unsigned bytes, uint8_t *record, struct DataStream *bitmap)
{
    uint64_t reference;
    const uint8_t *value;
    unsigned size;

    if (!ReadRecordBitmap(image, record, bitmap, &reference, &value, &size))
        return 0;
    if (value)
        return id / 8 < size && !(value[id / 8] & (1u << (id % 8)));
    return !OverlapsStream(image, bitmap, physical, bytes) &&
        BitmapRangeClear(image, bitmap, id, 1, record);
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
                        (NTFSGet16(value + 10) & ~(scan ? NTFS_VOLUME_FLAG_WINDOWS : NTFS_FLAG_ALLOWED)))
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

/* An AROS-formatted partition keeps its journal after the volume. It
 * publishes a transaction with a nonzero token and clears the token
 * once every home is durable. Windows log replay stays within the
 * volume and runs only while that journal has nothing to publish. */
int NTFSAROSJournalIdle(const struct NTFSLogSource *partition, uint64_t volume_sectors)
{
    static const struct {
        unsigned units, tail;
        const char *magic;
    } layouts[] = {
        { NTFS_JOURNAL_UNITS, NTFS_JOURNAL_TAIL_UNITS, NTFS_JOURNAL_OWNER },
        { NTFS_JOURNAL_V4_UNITS, NTFS_JOURNAL_V4_UNITS, NTFS_JOURNAL_V4_OWNER },
        { NTFS_JOURNAL_V3_UNITS, NTFS_JOURNAL_V3_UNITS, NTFS_JOURNAL_V3_OWNER }
    };
    const unsigned unit_bytes = NTFS_JOURNAL_SECTORS * BOOT_SECTOR_BYTES;
    uint64_t sectors = partition->size / BOOT_SECTOR_BYTES;
    uint8_t *unit;
    unsigned i, at;
    int idle = 1;

    if (sectors <= volume_sectors || partition->size % BOOT_SECTOR_BYTES)
        return 0;
    if (sectors == volume_sectors + 1)
        return 1;
    if (!(unit = malloc(unit_bytes)))
        return 0;
    for (i = 0; idle && i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        uint64_t tail = (uint64_t)layouts[i].tail * NTFS_JOURNAL_SECTORS;
        uint64_t owner = (sectors - tail) * BOOT_SECTOR_BYTES;

        if (sectors <= tail || sectors - tail <= volume_sectors)
            continue;
        if (!ReadAt(partition, owner, unit, unit_bytes)) {
            idle = 0;
            break;
        }
        if (memcmp(unit, layouts[i].magic, 8))
            continue;
        /* Even a journal owned by another volume blocks a mount while its token is set. */
        if (!ReadAt(partition, owner + (uint64_t)(layouts[i].units - 1) * unit_bytes, unit, unit_bytes)) {
            idle = 0;
            break;
        }
        for (at = 0; at < unit_bytes; ++at)
            if (unit[at])
                idle = 0;
    }
    free(unit);
    return idle;
}

int NTFSLogImageCanRecover(const struct NTFSLogImage *image)
{
    uint64_t sectors;
    uint8_t boot[BOOT_SECTOR_BYTES], backup[BOOT_SECTOR_BYTES];

    if (!image->mirror || image->mirror >= image->geometry.clusters ||
        image->geometry.index_bytes != 4096 || !ReadAt(&image->io.volume, 0, boot, sizeof(boot)))
        return 0;
    sectors = NTFSGet64(boot + 40);
    /* A native volume image ends with its backup boot sector. Callers
     * bound a partition with an idle AROS journal tail to the volume. */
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
    int lookup, allow_separator;
};

struct DirectoryIndexWalk {
    struct DataStream allocation;
    uint8_t page[LOG_INDEX_BYTES];
    uint64_t ancestors[INDEX_ROUTE_DEPTH];
};

struct DirectoryIndexQueue {
    uint64_t *children;
    size_t count, capacity;
    uint64_t clusters;
    NTFSVisitIndexKey visit;
    void *context;
};

static uint64_t *QueuedIndexSlot(uint64_t *seen, size_t slots, uint64_t marker)
{
    uint64_t hash = marker * UINT64_C(0x9e3779b97f4a7c15);
    size_t at = (hash ^ (hash >> 32)) & (slots - 1);

    while (seen[at] && seen[at] != marker)
        at = (at + 1) & (slots - 1);
    return &seen[at];
}

static int QueueIndexChild(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct DirectoryIndexQueue *queue = context;
    uint64_t vcn, *slot;

    if (queue->visit && !queue->visit(queue->context, key, bytes, child))
        return 0;
    if (!child)
        return 1;
    vcn = NTFSGet64(child);
    if (vcn >= queue->clusters)
        return 0;
    if (queue->count == queue->capacity) {
        size_t cap = queue->capacity ? 2 * queue->capacity : 16, i;
        uint64_t *children;

        /* Store the queue and a half-full hash table in one allocation.
         * Memory depends on the keys reached, not the stream capacity. */
        if (cap > SIZE_MAX / (3 * sizeof(*children)) || !(children = calloc(cap, 3 * sizeof(*children))))
            return 0;
        if (queue->count)
            memcpy(children, queue->children, queue->count * sizeof(*children));
        for (i = 0; i < queue->count; ++i)
            *QueuedIndexSlot(children + cap, 2 * cap, children[i] + 1) = children[i] + 1;
        free(queue->children);
        queue->children = children;
        queue->capacity = cap;
    }
    slot = QueuedIndexSlot(queue->children + queue->capacity, 2 * queue->capacity, vcn + 1);
    if (*slot)
        return 0;
    *slot = vcn + 1;
    queue->children[queue->count++] = vcn;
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
                          uint64_t at, uint64_t physical, unsigned bytes, int reparse,
                          const uint8_t *preimage)
{
    uint8_t current[FILE_RECORD_BYTES];
    const uint8_t *record = preimage ? preimage : current;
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
        (preimage ? (!FileBounds(record, &first, &used) || NTFSGet16(record + 16) != reference >> 48 ||
                     !(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE)) :
                    !ReadFileRecord(image, reference, current, &first, &used)) ||
        NTFSGet64(record + 32) ||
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
    return OwnsIndexBlock(image, reference, at, physical, bytes, 0, NULL);
}

int NTFSLogImageOwnsReparseIndexBlock(const struct NTFSLogImage *image, uint64_t reference,
                                      uint64_t at, uint64_t physical, unsigned bytes)
{
    return OwnsIndexBlock(image, reference, at, physical, bytes, 1, NULL);
}

/* Resolve a bitmap block in one view. Report the number of real bits
 * in the whole bitmap, excluding the padding in its final byte. */
static int BitmapHome(const struct NTFSLogImage *image, uint64_t reference, uint32_t type,
                      uint64_t at, uint64_t physical, unsigned bytes, uint64_t *limit)
{
    uint64_t id = reference & NTFS_REFERENCE_RECORD, bitmap_bytes;
    uint8_t record[FILE_RECORD_BYTES];
    unsigned first, used, pos, size, bitmap_size = 0, index_size = 0;
    const uint8_t *bitmap = NULL, *index = NULL;
    int directory = id != 0 && id != BITMAP_FILE_RECORD;
    struct DataStream *stream;
    int placed = 0;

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
        *limit = NTFSGet64(index + 48) / image->geometry.index_bytes;
    } else {
        *limit = id == BITMAP_FILE_RECORD ? image->geometry.clusters : image->mft.size / FILE_RECORD_BYTES;
    }
    bitmap_bytes = NTFSGet64(bitmap + 48);
    if (bitmap_bytes < (*limit + 7) / 8)
        return 0;
    stream = malloc(sizeof(*stream));
    placed = stream && (!directory || (DecodeStream(index, index_size, image, stream) &&
        !OverlapsStream(image, stream, physical, bytes))) &&
        DecodeStream(bitmap, bitmap_size, image, stream) && StreamPlacement(image, stream, at, physical, bytes);
    free(stream);
    return placed;
}

/* Resolve the original allocation bitmap independently of the verified
 * post-replay mapping. Windows redo can grow $MFT or an index first and
 * then set the bits for the new records or blocks, so count the real
 * bits in this block from the recovered sizes, excluding the padding in
 * the final byte or cluster. */
unsigned NTFSLogImageBitmapBits(const struct NTFSLogImage *image, const struct NTFSLogImage *updated,
                                uint64_t reference, uint32_t type, uint64_t at, uint64_t physical, unsigned bytes)
{
    uint64_t before, after, remaining;

    if (!BitmapHome(image, reference, type, at, physical, bytes, &before) ||
        !BitmapHome(updated, reference, type, at, physical, bytes, &after) ||
        at >= (after + 7) / 8)
        return 0;
    remaining = after - at * 8;
    return remaining < 8u * bytes ? (unsigned)remaining : 8u * bytes;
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
                return -1;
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
    int selected, matched;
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

static int CompareLeafBoundary(const struct DirectoryLeaf *leaf, const uint8_t *name,
                                const uint8_t *key, int *order)
{
    if (leaf->lookup)
        return NTFSLogCompareIndexNames(leaf->collation, name + FILE_NAME_BYTES, name[64],
                                        key + FILE_NAME_BYTES, key[64], order);
    return CompareDirectoryKeys(leaf, name, key, order);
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
        if (!CompareLeafBoundary(leaf, leaf->first, key, &order))
            return 0;
        if (!order) {
            if (!leaf->allow_separator)
                return 0;
            route->selected = route->matched = 1;
            return 1;
        }
        if (order > 0)
            return 1;
        if (leaf->first != leaf->last &&
            (!CompareLeafBoundary(leaf, leaf->last, key, &order) || order >= 0))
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
        (!bitmap || IndexSlotAllocated(image, bitmap, at / LOG_INDEX_BYTES) > 0) &&
        ReadStream(image, &walk->allocation, at, walk->page, sizeof(walk->page)) &&
        NTFSDecodeRecord(walk->page, sizeof(walk->page), "INDX") == NTFS_RECORD_OK &&
        NTFSGet64(walk->page + 16) == vcn;
}

/* A nonempty leaf's lowest and highest names must follow the same
 * branch at every separator. Empty leaves have no names to route. */
static int RouteIndexLeaf(const struct NTFSLogImage *image, uint8_t *root, unsigned root_bytes,
                          struct DirectoryIndexWalk *walk, struct DirectoryIndexBitmap *bitmap,
                          const struct DirectoryLeaf *leaf, uint64_t *vcn)
{
    struct DirectoryLeafRoute route = { .leaf = leaf };
    unsigned i, depth = 0;

    if (!NTFSLogVisitIndexKeys(root, root_bytes, 1, RouteDirectoryLeaf, &route) || route.matched)
        return 0;
    while (route.selected && depth < INDEX_ROUTE_DEPTH) {
        uint64_t child = route.child;

        for (i = 0; i < depth; ++i)
            if (walk->ancestors[i] == child)
                return 0;
        walk->ancestors[depth++] = child;
        if (!ReadDirectoryIndexNode(image, walk, bitmap, child))
            return 0;
        if (!walk->page[INDEX_NODE_FLAGS]) {
            *vcn = child;
            return 1;
        }
        route = (struct DirectoryLeafRoute){ .leaf = leaf };
        if (!NTFSLogVisitIndexKeys(walk->page, sizeof(walk->page), 0, RouteDirectoryLeaf, &route))
            return 0;
        if (route.matched) {
            *vcn = child;
            return 1;
        }
    }
    return 0;
}

static int WalkIndexTree(const struct NTFSLogImage *image, uint8_t *root, unsigned root_bytes,
                         struct DirectoryIndexWalk *walk, struct DirectoryIndexBitmap *bitmap,
                         NTFSVisitIndexKey visit, void *context, const struct DirectoryLeaf *leaf)
{
    struct DirectoryIndexQueue queue = { .visit = visit, .context = context };
    size_t i;
    int ok = 0;

    if (!root[28])
        return !leaf && NTFSLogVisitIndexKeys(root, root_bytes, 1, visit, context);
    if (!walk || !walk->allocation.count || (bitmap && !bitmap->resident && !bitmap->stream))
        return 0;
    if (leaf && leaf->first) {
        uint64_t vcn;

        return RouteIndexLeaf(image, root, root_bytes, walk, bitmap, leaf, &vcn) && vcn == leaf->vcn;
    }
    queue.clusters = walk->allocation.size / image->geometry.cluster_bytes;
    if (!NTFSLogVisitIndexKeys(root, root_bytes, 1, QueueIndexChild, &queue))
        goto done;
    for (i = 0; i < queue.count; ++i) {
        uint64_t vcn = queue.children[i];

        if (!ReadDirectoryIndexNode(image, walk, bitmap, vcn) ||
            !NTFSLogVisitIndexKeys(walk->page, sizeof(walk->page), 0, QueueIndexChild, &queue))
            goto done;
        if (leaf && vcn == leaf->vcn) {
            ok = !walk->page[INDEX_NODE_FLAGS];
            goto done;
        }
    }
    ok = !leaf;
done:
    free(queue.children);
    return ok;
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

static void FreeListedDirectoryIndex(struct ListedDirectoryIndex *index)
{
    if (index)
        free(index->bitmap.stream);
    free(index);
}

static struct ListedDirectoryIndex *LoadListedDirectoryIndex(const struct NTFSLogImage *image,
                                                             const struct IndexListSource *source,
                                                             struct DataStream *allocation, int check_bitmap)
{
    struct ListedDirectoryIndex *index = calloc(1, sizeof(*index));
    struct DataStream *extent = malloc(sizeof(*extent));
    int ok = 0;

    if (index && extent) {
        index->image = image;
        index->allocation = allocation;
        index->bitmap.cached_at = UINT64_MAX;
        ok = VisitIndexList(image, source, extent, 1, check_bitmap, AppendListedIndexExtent, index) &&
            index->root_bytes && index->layout[0].next_vcn == index->layout[0].clusters &&
            index->layout[1].next_vcn == index->layout[1].clusters;
        if (ok) {
            allocation->size = index->layout[0].bytes;
            if (index->bitmap.stream)
                index->bitmap.stream->size = index->layout[1].bytes;
        }
    }
    free(extent);
    if (ok)
        return index;
    FreeListedDirectoryIndex(index);
    return NULL;
}

static int WalkListedDirectoryIndex(const struct NTFSLogImage *image, const struct IndexListSource *source,
                                    NTFSVisitIndexKey visit, void *context, int check_bitmap, const struct DirectoryLeaf *leaf)
{
    struct DirectoryIndexWalk *walk = calloc(1, sizeof(*walk));
    struct ListedDirectoryIndex *index = NULL;
    int ok = 0;

    if (walk && (index = LoadListedDirectoryIndex(image, source, &walk->allocation, check_bitmap)))
        ok = WalkIndexTree(image, index->root, index->root_bytes, walk,
                           check_bitmap ? &index->bitmap : NULL, visit, context, leaf);
    FreeListedDirectoryIndex(index);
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
    return CheckMountVolume(image, NTFS_VOLUME_FLAG_WINDOWS, saved_root);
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

/* In-place recovery replays no home within the mirror. Resolve its
 * mapping first. Once the homes are durable, rebuild the mirror from
 * the recovered records: a log of MFT growth carries record zero alone,
 * as Windows writes it, so the mirror can still hold the older copy. */
static int RecoveryMirror(const struct NTFSLogImage *image, int rebuild)
{
    const unsigned mirrored = 4 * FILE_RECORD_BYTES;
    uint64_t mirror = image->mirror * image->geometry.cluster_bytes;
    struct DataStream *stream = malloc(sizeof(*stream));
    uint8_t *pages = malloc(2 * mirrored);
    unsigned i;
    int ok = stream && pages &&
        ReadStream(image, &image->mft, FILE_RECORD_BYTES, pages, FILE_RECORD_BYTES) &&
        FindData(pages, image, stream) &&
        StreamPlacement(image, stream, 0, mirror, mirrored);

    if (ok && rebuild &&
        (ok = ReadStream(image, &image->mft, 0, pages, mirrored) &&
              NTFSLogImageRead(image, mirror, pages + mirrored, mirrored)) &&
        memcmp(pages, pages + mirrored, mirrored)) {
        /* Never replace the mirror with a record that is not whole. */
        for (i = 0; ok && i < 4; ++i) {
            memcpy(pages + mirrored, pages + i * FILE_RECORD_BYTES, FILE_RECORD_BYTES);
            ok = NTFSDecodeRecord(pages + mirrored, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK;
        }
        ok = ok && NTFSLogImageWrite(image, mirror, pages, mirrored) && NTFSLogImageFlush(image);
    }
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

/* The physical sector at a stream offset, or zero. */
static uint64_t StreamSector(const struct NTFSLogImage *image, const struct DataStream *stream, uint64_t at)
{
    unsigned i;

    for (i = 0; i < stream->count; ++i) {
        uint64_t extent = stream->runs[i].clusters * image->geometry.cluster_bytes;

        if (at < extent)
            return stream->runs[i].lcn * image->geometry.cluster_bytes + at;
        at -= extent;
    }
    return 0;
}

/* Windows rewrites the mirror when its replay changes one of the first
 * four FILE records. A record whose home is already final is skipped,
 * so give the mirror the final records before any home is written. */
static int PublishFinalMirror(const struct NTFSLogImage *image, const struct NTFSLogHomeSector *homes,
                              unsigned count, const struct NTFSLogImageHome *staged, unsigned staged_count)
{
    const unsigned mirrored = 4 * FILE_RECORD_BYTES;
    uint64_t mirror = image->mirror * image->geometry.cluster_bytes;
    uint8_t *pages = malloc(2 * mirrored);
    unsigned at, i;
    int ok = pages && ReadStream(image, &image->mft, 0, pages, mirrored) &&
        NTFSLogImageRead(image, mirror, pages + mirrored, mirrored);

    for (at = 0; ok && at < mirrored; at += NTFS_LOG_SECTOR_BYTES) {
        uint64_t physical = StreamSector(image, &image->mft, at);

        for (i = 0; physical && i < count; ++i)
            if (homes[i].at == physical)
                memcpy(pages + at, homes[i].data, NTFS_LOG_SECTOR_BYTES);
        for (i = 0; physical && i < staged_count; ++i)
            if (physical >= staged[i].at && physical - staged[i].at < staged[i].bytes)
                memcpy(pages + at, staged[i].data + (physical - staged[i].at), NTFS_LOG_SECTOR_BYTES);
    }
    if (ok && memcmp(pages, pages + mirrored, mirrored)) {
        /* Never replace the mirror with a record that is not whole. */
        for (i = 0; ok && i < 4; ++i) {
            memcpy(pages + mirrored, pages + i * FILE_RECORD_BYTES, FILE_RECORD_BYTES);
            ok = NTFSDecodeRecord(pages + mirrored, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK;
        }
        ok = ok && NTFSLogImageWrite(image, mirror, pages, mirrored) && NTFSLogImageFlush(image);
    }
    free(pages);
    return ok;
}

int NTFSLogImageCloseMountRecovery(const struct NTFSLogImage *image, uint64_t newest, uint32_t newest_bytes,
                                  const struct NTFSLogHomeSector *homes, unsigned count,
                                  const struct NTFSLogImageHome *staged, unsigned staged_count,
                                  const struct NTFSLogTailRepair *repair, const struct NTFSLogAppend *append,
                                  int newest_compensation)
{
    uint8_t sectors[2][NTFS_LOG_SECTOR_BYTES], pending[NTFS_LOG_SECTOR_BYTES];
    uint32_t peer, authority, page_bytes;
    unsigned i;
    int advance;

    if (!NTFSLogImageNativePlacement(image) || !RecoveryMirror(image, 0))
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
    for (i = 0; i < staged_count; ++i)
        if (staged[i].at % NTFS_LOG_SECTOR_BYTES || !NTFSLogImageRange(image, staged[i].at, staged[i].bytes))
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
    if (!PublishFinalMirror(image, homes, count, staged, staged_count))
        return -1;
    /* With the images durable in the log, first make both replays skip
     * the older records for each staged home. */
    for (i = 0; i < staged_count; ++i)
        if (!NTFSLogImageWrite(image, staged[i].at, staged[i].first, NTFS_LOG_SECTOR_BYTES))
            return -1;
    if (staged_count && !NTFSLogImageFlush(image))
        return -1;
    for (i = 0; i < count; ++i)
        if (!NTFSLogImageWrite(image, homes[i].at, homes[i].data, NTFS_LOG_SECTOR_BYTES))
            return -1;
    for (i = 0; i < staged_count; ++i) {
        unsigned at;

        for (at = 1; at < staged[i].bytes / NTFS_LOG_SECTOR_BYTES; ++at)
            if ((staged[i].sectors & (1u << at)) &&
                !NTFSLogImageWrite(image, staged[i].at + at * NTFS_LOG_SECTOR_BYTES,
                                   staged[i].data + at * NTFS_LOG_SECTOR_BYTES, NTFS_LOG_SECTOR_BYTES))
                return -1;
    }
    if ((count || staged_count) && !NTFSLogImageFlush(image))
        return -1;
    /* Each new first sector replaces the stamped one only after the rest
     * of its home is durable, so a home is never left on the new LSN
     * with old trailing sectors. */
    for (i = 0; i < staged_count; ++i)
        if (!NTFSLogImageWrite(image, staged[i].at, staged[i].data, NTFS_LOG_SECTOR_BYTES))
            return -1;
    if ((staged_count && !NTFSLogImageFlush(image)) || !RecoveryMirror(image, 1))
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

/* ReadStream makes one volume read for each run a range touches. */
static unsigned StreamReads(const struct NTFSLogImage *image, const struct DataStream *stream,
                            uint64_t offset, uint32_t bytes)
{
    unsigned i, reads = 0;

    for (i = 0; bytes && i < stream->count; ++i) {
        uint64_t extent = stream->runs[i].clusters * image->geometry.cluster_bytes;
        uint32_t part;

        if (offset >= extent) {
            offset -= extent;
            continue;
        }
        part = extent - offset < bytes ? extent - offset : bytes;
        ++reads;
        bytes -= part;
        offset = 0;
    }
    return reads;
}

/* The reads NTFSLogImageCloseMountRecovery makes on its way to success:
 * - RecoveryMirror(0) reads FILE record 1 from $MFT.
 * - NTFSBuildLogCloseSectors reads the log header sector, both restart
 *   pages to select one, the selected page again (either page; count the
 *   one with more runs), then both pages to check its peer.
 * - PublishFinalMirror reads the first four FILE records from $MFT and
 *   from the mirror.
 * - RecoveryMirror(1) reads record 1, then the first four records from
 *   $MFT and from the mirror.
 * The mirror is one physical read. Writes and flushes read nothing. */
void NTFSLogImageCloseReads(const struct NTFSLogImage *image, uint32_t page_bytes,
                            uint32_t *calls, uint32_t *bytes)
{
    const unsigned mirrored = 4 * FILE_RECORD_BYTES;
    unsigned first = StreamReads(image, &image->log, 0, page_bytes);
    unsigned second = StreamReads(image, &image->log, page_bytes, page_bytes);

    *calls = 2 * StreamReads(image, &image->mft, FILE_RECORD_BYTES, FILE_RECORD_BYTES) +
        StreamReads(image, &image->log, 0, NTFS_LOG_SECTOR_BYTES) + 2 * (first + second) +
        (first > second ? first : second) + 2 * (StreamReads(image, &image->mft, 0, mirrored) + 1);
    *bytes = 2 * FILE_RECORD_BYTES + NTFS_LOG_SECTOR_BYTES + 5 * page_bytes + 4 * mirrored;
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
 * only unnamed $DATA entry points to this base record. */
static int UnnamedDataInBaseList(const struct NTFSLogImage *image, const uint8_t *attr,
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
    unsigned first, used, pos, length, list_bytes = 0, resident_bytes = 0, attribute_offset = 0;
    uint16_t instance = 0;
    const uint8_t *resident = NULL, *list = NULL;
    int have_info = 0;

    if (id < 16 || id > UINT32_MAX)
        return 0;
    if (!FileBounds(record, &first, &used) || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
        !NTFSGet16(record + 18) || NTFSGet32(record + 44) != id || NTFSGet64(record + 32))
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
            /* read-only, system, device, reparse, offline and special streams */
            const uint32_t unsupported = 0x7d445u;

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
        attribute_offset = pos;
        instance = NTFSGet16(attr + 14);
    }
    if (!have_info || !resident || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX ||
        (list && !UnnamedDataInBaseList(image, list, list_bytes,
                                         id | ((uint64_t)NTFSGet16(record + 16) << 48), instance)))
        return 0;

    if (!DescribeLogFileRecord(image, change, record, id))
        return 0;
    change->attribute_offset = attribute_offset;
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

static const uint8_t *FileNames(const uint8_t *record, unsigned *bytes, unsigned *attribute,
                                const uint8_t **short_name)
{
    unsigned first, used, pos, size;
    const uint8_t *name = NULL, *alias = NULL;

    if (!FileBounds(record, &first, &used))
        return NULL;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos, *value;
        unsigned value_bytes;

        if (NTFSGet32(attr) == ATTRIBUTE_LIST)
            return NULL;
        if (NTFSGet32(attr) != ATTRIBUTE_NAME)
            continue;
        if (attr[9] || NTFSGet16(attr + 12))
            return NULL;
        value = ResidentValue(attr, size, &value_bytes);
        if (!value || value_bytes < FILE_NAME_BYTES || FILE_NAME_BYTES + 2u * value[64] != value_bytes ||
            !value[64] || value[65] > 3)
            return NULL;
        if (short_name && value[65] == 2) {
            if (alias)
                return NULL;
            alias = value;
            continue;
        }
        if (name)
            return NULL;
        name = value;
        *bytes = value_bytes;
        if (attribute)
            *attribute = pos;
    }
    if (!name || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return NULL;
    if (alias && (name[65] != 1 || NTFSGet64(alias) != NTFSGet64(name)))
        return NULL;
    if (short_name)
        *short_name = alias;
    return name;
}

static const uint8_t *SingleFileName(const uint8_t *record, unsigned *bytes, unsigned *attribute)
{
    return FileNames(record, bytes, attribute, NULL);
}

#define NATIVE_SIZE_NAMES NTFS_NATIVE_NAME_EDITS
_Static_assert(NATIVE_SIZE_NAMES < 32, "native filename list mask");

struct NativeFileNames {
    const uint8_t *values[NATIVE_SIZE_NAMES];
    unsigned offsets[NATIVE_SIZE_NAMES];
    unsigned count;
};

static int ReadNativeFileNames(const uint8_t *record, struct NativeFileNames *names)
{
    unsigned first, used, pos, size, i, links = NTFSGet16(record + 18);

    if (!links || links > NATIVE_SIZE_NAMES || NTFSGet64(record + 32) || !FileBounds(record, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos, *value;
        unsigned bytes, type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST)
            return 0;
        if (type != ATTRIBUTE_NAME)
            continue;
        value = ResidentValue(attr, size, &bytes);
        if (names->count == links || attr[9] || NTFSGet16(attr + 12) || !value ||
            bytes < FILE_NAME_BYTES || !value[64] || value[65] > 3 ||
            bytes != FILE_NAME_BYTES + 2u * value[64])
            return 0;
        for (i = 0; i < names->count; ++i)
            if (NTFSGet16(record + names->offsets[i] + 14) == NTFSGet16(attr + 14))
                return 0;
        names->offsets[names->count] = pos;
        names->values[names->count++] = value;
    }
    if (names->count != links || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    for (i = 0; i < names->count; ++i) {
        const uint8_t *alias = names->values[i];
        unsigned j, win32 = 0, dos = 0;

        if (alias[65] != 2)
            continue;
        for (j = 0; j < names->count; ++j) {
            const uint8_t *name = names->values[j];

            if (NTFSGet64(name) != NTFSGet64(alias))
                continue;
            win32 += name[65] == 1;
            dos += name[65] == 2;
        }
        /* Every short name needs a distinct long name. Whether the
         * pairing is unique matters only when operating on that pair. */
        if (dos > win32)
            return 0;
    }
    return 1;
}

/* Match a DOS alias to its Win32 name only when the pair is unique
 * within the directory. POSIX and Win32-and-DOS names are standalone. */
static const uint8_t *NamespaceFileName(const uint8_t *record, unsigned instance, unsigned *bytes,
                                      unsigned *attribute, const uint8_t **alias)
{
    struct NativeFileNames names = {0};
    unsigned i, selected, win32 = 0, dos = 0, primary = 0, short_name = 0;
    uint64_t parent;

    if (instance == UINT32_MAX)
        return FileNames(record, bytes, attribute, alias);
    *alias = NULL;
    if (NTFSGet16(record + 22) != NTFS_RECORD_IN_USE || !ReadNativeFileNames(record, &names))
        return NULL;
    for (selected = 0; selected < names.count; ++selected)
        if (NTFSGet16(record + names.offsets[selected] + 14) == instance)
            break;
    if (selected == names.count)
        return NULL;
    if (names.values[selected][65] == 1 || names.values[selected][65] == 2) {
        parent = NTFSGet64(names.values[selected]);
        for (i = 0; i < names.count; ++i) {
            const uint8_t *name = names.values[i];

            if (NTFSGet64(name) != parent)
                continue;
            if (name[65] == 1) {
                ++win32;
                primary = i;
            } else if (name[65] == 2) {
                ++dos;
                short_name = i;
            }
        }
        if (dos) {
            if (win32 != 1 || dos != 1)
                return NULL;
            selected = primary;
            *alias = names.values[short_name];
        }
    }
    *bytes = FILE_NAME_BYTES + 2u * names.values[selected][64];
    if (attribute)
        *attribute = names.offsets[selected];
    return names.values[selected];
}

unsigned NTFSNativeDOSAlias(const uint8_t *record, uint64_t parent, uint8_t *text)
{
    struct NativeFileNames names = {0};
    const uint8_t *primary = NULL;
    unsigned i, aliases = 0;

    if (!ReadNativeFileNames(record, &names))
        return 0;
    for (i = 0; i < names.count; ++i) {
        const uint8_t *name = names.values[i];

        if (NTFSGet64(name) != parent)
            continue;
        if (name[65] == 1) {
            if (primary)
                return 0;
            primary = name;
        } else if (name[65] == 2) {
            ++aliases;
        }
    }
    if (!primary || aliases != 1)
        return 0;
    memcpy(text, primary + FILE_NAME_BYTES, 2u * primary[64]);
    return primary[64];
}

static int MatchesFileName(const uint8_t *key, unsigned bytes, const uint8_t *name)
{
    return bytes == FILE_NAME_BYTES + 2u * name[64] && NTFSGet64(key) == NTFSGet64(name) &&
        !memcmp(key + 64, name + 64, bytes - 64);
}

struct ResidentIndexKey {
    const uint8_t *name;
    uint64_t reference;
    unsigned name_bytes;
    int allow_children, shared_reference;
    uint8_t *key;
};

static int FindResidentKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct ResidentIndexKey *match = context;

    if (child && !match->allow_children)
        return 0;
    if (!bytes || NTFSGet64(key - 16) != match->reference)
        return 1;
    if (bytes != match->name_bytes || NTFSGet64(key) != NTFSGet64(match->name) ||
        memcmp(key + 64, match->name + 64, bytes - 64))
        return match->shared_reference;
    if (match->key)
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

static uint8_t *DirectoryIndexRoot(uint8_t *parent, uint64_t reference, int allow_children)
{
    unsigned first, used, pos, size;
    uint8_t *index = NULL;
    int allocation = 0, children = 0;

    if (!DirectoryRecordMatches(parent, reference, &first, &used))
        return NULL;
    for (pos = first; (size = AttributeSize(parent + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = parent + pos;
        uint32_t type = NTFSGet32(attr), root_bytes;
        const uint8_t *root;

        if (type == ATTRIBUTE_LIST)
            return NULL;
        if (type == ATTRIBUTE_INDEX_ALLOCATION) {
            if (!allow_children || allocation || !attr[8] || NTFSGet16(attr + 12) ||
                !HasFilenameIndexName(attr, size))
                return NULL;
            allocation = 1;
        }
        if (type != ATTRIBUTE_INDEX_ROOT || !HasFilenameIndexName(attr, size))
            continue;
        /* The resident root can carry the compression inheritance flag. */
        if (index || (NTFSGet16(attr + 12) & ~ATTRIBUTE_COMPRESSED_DATA) ||
            !(root = ResidentValue(attr, size, &root_bytes)) || root_bytes < 32 ||
            NTFSGet32(root) != ATTRIBUTE_NAME || NTFSGet32(root + 4) != 1 || root[28] > allow_children)
            return NULL;
        index = attr;
        children = root[28];
    }
    return allocation == children && used - pos >= 4 && NTFSGet32(parent + pos) == UINT32_MAX ? index : NULL;
}

static uint8_t *ResidentDirectoryIndex(uint8_t *parent, uint64_t reference)
{
    return DirectoryIndexRoot(parent, reference, 0);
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

static uint8_t *FindIndexKey(uint8_t *index, int allocated, const uint8_t *name, unsigned bytes,
                             uint64_t reference, int allow_children, int shared_reference)
{
    struct ResidentIndexKey match = { .name = name, .reference = reference, .name_bytes = bytes,
        .allow_children = allow_children, .shared_reference = shared_reference };
    uint8_t *value = allocated ? index : index + NTFSGet16(index + 20);
    unsigned size = allocated ? NTFS_NATIVE_INDEX_BYTES : NTFSGet32(index + 16);

    return NTFSLogVisitIndexKeys(value, size, !allocated, FindResidentKey, &match) ? match.key : NULL;
}

static uint8_t *FindDirectoryKey(uint8_t *index, const uint8_t *name, unsigned bytes,
                                 uint64_t reference, int allow_children)
{
    return FindIndexKey(index, 0, name, bytes, reference, allow_children, 0);
}

/* Each directory home in a resize holds at least one name from
 * the file's base record. Those names bound the transaction size. */
struct NativeSizeNames {
    const uint8_t *record;
    const uint8_t *name[NATIVE_SIZE_NAMES];
    uint64_t parents[NATIVE_SIZE_NAMES];
    unsigned count, parent_count;
};

/* Standard information stays in the base, and all names must be in the
 * record whose copies will be updated together with the directory keys. */
static int ValidateNativeNameList(const struct NTFSLogImage *image, const uint8_t *attr,
                                 unsigned attr_bytes, uint64_t reference, uint64_t names_ref, uint16_t info,
                                 const uint16_t *instances, unsigned count)
{
    struct DataStream *stream = malloc(sizeof(*stream));
    const uint8_t *list;
    uint8_t *storage = NULL;
    unsigned at = 0, bytes, found = 0;
    int have_info = 0, ok = 0;

    if (!stream || !(list = ReadAttributeList(image, attr, attr_bytes, stream, &storage, &bytes)))
        goto done;
    while (at < bytes) {
        const uint8_t *entry = list + at;
        unsigned length = AttributeListEntrySize(entry, bytes - at), i;
        uint32_t type;

        if (!length)
            goto done;
        type = NTFSGet32(entry);
        if (type == ATTRIBUTE_REPARSE_POINT)
            goto done;
        at += length;
        if (type != ATTRIBUTE_NAME && type != ATTRIBUTE_STANDARD_INFO)
            continue;
        if (entry[6] || NTFSGet64(entry + 8) || NTFSGet64(entry + 16) != (type == ATTRIBUTE_NAME ? names_ref : reference))
            goto done;
        if (type == ATTRIBUTE_STANDARD_INFO) {
            if (have_info || NTFSGet16(entry + 24) != info)
                goto done;
            have_info = 1;
            continue;
        }
        for (i = 0; i < count && instances[i] != NTFSGet16(entry + 24); ++i)
            ;
        if (i == count || (found & (1u << i)))
            goto done;
        found |= 1u << i;
    }
    ok = have_info && found == (1u << count) - 1;
done:
    free(storage);
    free(stream);
    return ok;
}

static int AppendNativeSizeName(struct NativeSizeNames *names, const uint8_t *attr, unsigned bytes, unsigned links)
{
    unsigned size, i;
    const uint8_t *name = ResidentValue(attr, bytes, &size);

    if (names->count == links || attr[9] || NTFSGet16(attr + 12) || !name ||
        size < FILE_NAME_BYTES || !name[64] || name[65] > 3 ||
        (links == 1 && name[65] == 2) || size != FILE_NAME_BYTES + 2u * name[64])
        return 0;
    for (i = 0; i < names->parent_count && names->parents[i] != NTFSGet64(name); ++i)
        ;
    if (i == names->parent_count)
        names->parents[names->parent_count++] = NTFSGet64(name);
    for (i = 0; i < names->count; ++i)
        if (MatchesFileName(name, size, names->name[i]))
            return 0;
    names->name[names->count++] = name;
    return 1;
}

static uint64_t ListedNameOwner(const struct NTFSLogImage *image, const uint8_t *attr, unsigned attr_bytes)
{
    struct DataStream *stream = malloc(sizeof(*stream));
    uint8_t *storage = NULL;
    const uint8_t *list;
    unsigned bytes, at = 0, size;
    uint64_t owner = 0;

    if (stream && (list = ReadAttributeList(image, attr, attr_bytes, stream, &storage, &bytes))) {
        for (; at < bytes && (size = AttributeListEntrySize(list + at, bytes - at)) != 0; at += size) {
            if (NTFSGet32(list + at) == ATTRIBUTE_NAME) {
                owner = NTFSGet64(list + at + 16);
                break;
            }
        }
    }
    free(storage);
    free(stream);
    return owner;
}

int NTFSLogImageIsNameExtent(const uint8_t *record)
{
    unsigned first, used, at, bytes;

    if (!FileBounds(record, &first, &used))
        return 0;
    for (at = first; (bytes = AttributeSize(record + at, used - at)) != 0; at += bytes)
        if (NTFSGet32(record + at) == ATTRIBUTE_NAME)
            return 1;
    return 0;
}

static int ReadNativeSizeNames(const struct NTFSLogImage *image, const uint8_t *record,
                               struct NativeSizeNames *names, struct NTFSNativeResizeIndexes *indexes, int read_extent)
{
    const uint8_t *list = NULL;
    uint16_t info = 0, instances[NATIVE_SIZE_NAMES];
    unsigned info_count = 0, list_bytes = 0;
    unsigned first, used, at, bytes, links = NTFSGet16(record + 18);
    uint64_t reference, names_ref;

    if (!links || links > NATIVE_SIZE_NAMES || !FileBounds(record, &first, &used))
        return 0;
    names->record = record;
    for (at = first; (bytes = AttributeSize(record + at, used - at)) != 0; at += bytes) {
        const uint8_t *attr = record + at;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST) {
            if (!image || list || attr[9] || NTFSGet16(record + 4) < 48)
                return 0;
            list = attr;
            list_bytes = bytes;
        } else if (type == ATTRIBUTE_STANDARD_INFO) {
            ++info_count;
            info = NTFSGet16(attr + 14);
        } else if (type == ATTRIBUTE_NAME) {
            if (!AppendNativeSizeName(names, attr, bytes, links))
                return 0;
            instances[names->count - 1] = NTFSGet16(attr + 14);
        }
    }
    if (used - at < 4 || NTFSGet32(record + at) != UINT32_MAX)
        return 0;
    if (!list)
        return names->count == links && (!indexes || !indexes->name_extent);

    reference = NTFSGet32(record + 44) | (uint64_t)NTFSGet16(record + 16) << 48;
    names_ref = reference;
    if (!names->count && indexes) {
        struct NTFSNativeResizeExtent *extension = indexes->name_extent;
        const uint8_t *owner;

        if (!extension && read_extent) {
            names_ref = ListedNameOwner(image, list, list_bytes);
            if ((names_ref & NTFS_REFERENCE_RECORD) < 16 || names_ref == reference ||
                !(extension = malloc(sizeof(*extension))))
                return 0;
            indexes->name_extent = extension;
            extension->reference = names_ref;
            if (!ReadFileRecord(image, names_ref, extension->before, &first, &used))
                return 0;
        }
        if (!extension)
            return 0;
        names_ref = extension->reference;
        owner = extension->before;
        if (!(names_ref >> 48) || NTFSGet16(owner + 16) != names_ref >> 48 ||
            NTFSGet16(owner + 4) < 48 || NTFSGet32(owner + 44) != (names_ref & NTFS_REFERENCE_RECORD) ||
            NTFSGet16(owner + 22) != NTFS_RECORD_IN_USE || NTFSGet64(owner + 32) != reference ||
            !FileBounds(owner, &first, &used))
            return 0;
        names->record = owner;
        for (at = first; (bytes = AttributeSize(owner + at, used - at)) != 0; at += bytes) {
            if (NTFSGet32(owner + at) != ATTRIBUTE_NAME)
                continue;
            if (!AppendNativeSizeName(names, owner + at, bytes, links))
                return 0;
            instances[names->count - 1] = NTFSGet16(owner + at + 14);
        }
        if (used - at < 4 || NTFSGet32(owner + at) != UINT32_MAX)
            return 0;
    } else if (indexes && indexes->name_extent) {
        return 0;
    }

    return names->count == links && info_count == 1 &&
        ValidateNativeNameList(image, list, list_bytes, reference, names_ref, info, instances, links);
}

struct SizeIndexKeys {
    const struct NativeSizeNames *names;
    uint64_t reference, parent;
    uint8_t **keys;
    struct NTFSNativeIndexEdit *leaf;
};

static int FindSizeIndexKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct SizeIndexKeys *match = context;
    unsigned i;

    (void)child;
    if (!bytes || NTFSGet64(key - 16) != match->reference)
        return 1;
    if (bytes < FILE_NAME_BYTES || NTFSGet64(key) != match->parent)
        return 0;
    for (i = 0; i < match->names->count; ++i) {
        if (!MatchesFileName(key, bytes, match->names->name[i]))
            continue;
        if (match->keys[i])
            return 0;
        match->keys[i] = (uint8_t *)key;
        if (match->leaf && match->leaf->compact) {
            struct NTFSNativeIndexEdit *leaf = match->leaf;

            if (leaf->name_count == NTFS_NATIVE_NAME_EDITS)
                return 0;
            leaf->name_offsets[leaf->name_count++] = key - leaf->after - 16;
        }
        return 1;
    }
    return 0;
}

static int CollectResizeKeys(uint8_t *parent, struct NTFSNativeIndexEdit *leaf, const struct NativeSizeNames *names,
                              unsigned group, uint64_t reference, uint8_t **keys)
{
    const uint64_t owner = names->parents[group];
    struct SizeIndexKeys match = { .names = names, .reference = reference, .parent = owner, .keys = keys, .leaf = leaf };
    uint8_t *index = leaf ? leaf->after : DirectoryIndexRoot(parent, owner, 1);
    unsigned bytes;

    if (!index || (leaf && leaf->reference != owner))
        return 0;
    bytes = leaf ? sizeof(leaf->after) : NTFSGet32(index + 16);
    if (!leaf)
        index += NTFSGet16(index + 20);
    return NTFSLogVisitIndexKeys(index, bytes, !leaf, FindSizeIndexKey, &match);
}

static int UserDirectoryNumber(uint64_t number)
{
    return number == ROOT_FILE_RECORD || (number >= 16 && number <= UINT32_MAX);
}

static int PrepareResizeDirectories(const struct NTFSLogImage *image,
                                     const struct NativeSizeNames *names, uint64_t id,
                                     struct NTFSNativeResizeIndexes *indexes, unsigned count)
{
    unsigned i;

    for (i = 0; i < names->parent_count; ++i) {
        uint64_t number = names->parents[i] & NTFS_REFERENCE_RECORD;
        struct NTFSNativeResizeRoot *root = indexes->roots[i];

        if (!UserDirectoryNumber(number) || number == id)
            return 0;
        if (root) {
            if (count == NTFS_NATIVE_RESIZE_PAGES || !DescribeLogFileRecord(image, &indexes->changes[count], root->before, number))
                return 0;
            memcpy(root->after, root->before, FILE_RECORD_BYTES);
            indexes->changes[count++].after_record = root->after;
        }
    }
    return count;
}

static int PrepareResizeNameExtent(const struct NTFSLogImage *image, struct NTFSNativeResizeIndexes *indexes)
{
    struct NTFSNativeResizeExtent *owner = indexes->name_extent;
    struct NTFSResidentWrite *change = &indexes->changes[1];

    if (!owner)
        return 1;
    if (!DescribeLogFileRecord(image, change, owner->before, owner->reference & NTFS_REFERENCE_RECORD))
        return 0;
    memcpy(owner->after, owner->before, FILE_RECORD_BYTES);
    change->after_record = owner->after;
    return 1;
}

static void UpdateNativeNameField(uint8_t *name, unsigned field, const uint8_t *value, unsigned length, uint8_t mask)
{
    if (mask)
        name[field] = (name[field] & ~mask) | (*value & mask);
    else
        memcpy(name + field, value, length);
}

static int UpdateNativeNames(struct NTFSNativeFileEdit *edit, const struct NTFSNativeResizeIndexes *indexes,
                             const struct NativeSizeNames *names, uint64_t reference, unsigned limit,
                             unsigned field, const uint8_t *value, unsigned length, uint8_t mask)
{
    uint8_t *keys[NATIVE_SIZE_NAMES] = {0};
    uint8_t *file = indexes->name_extent ? indexes->name_extent->after : edit->after[0];
    unsigned offsets[NATIVE_SIZE_NAMES], i, j;

    for (j = 0; j < indexes->leaf_count; ++j)
        indexes->leaves[j]->name_count = 0;
    for (i = 0; i < names->parent_count; ++i) {
        if (indexes->roots[i]) {
            if (!CollectResizeKeys(indexes->roots[i]->after, NULL, names, i, reference, keys))
                return 0;
            for (j = 0; j < names->count; ++j)
                if (NTFSGet64(names->name[j]) == names->parents[i] && keys[j])
                    break;
            if (j == names->count)
                return 0;
        }
        for (j = 0; j < indexes->leaf_count; ++j) {
            struct NTFSNativeIndexEdit *leaf = indexes->leaves[j];

            if (leaf->reference == names->parents[i] &&
                !CollectResizeKeys(NULL, leaf, names, i, reference, keys))
                return 0;
        }
    }
    for (i = 0; i < names->count; ++i) {
        unsigned bytes = FILE_NAME_BYTES + 2u * names->name[i][64];

        offsets[i] = names->name[i] - names->record;
        if (!keys[i] || offsets[i] > limit || bytes > limit - offsets[i])
            return 0;
    }
    for (i = 0; i < names->count; ++i)
        UpdateNativeNameField(file + offsets[i], field, value, length, mask);
    if (names->count > 1) {
        uint8_t scratch[FILE_RECORD_BYTES];

        if (!NTFSOrderFileNames(file, scratch, sizeof(scratch)))
            return 0;
    }
    for (i = 0; i < names->count; ++i)
        UpdateNativeNameField(keys[i], field, value, length, mask);
    return 1;
}

static int UpdateNativeNameSizes(struct NTFSNativeFileEdit *edit, const struct NTFSNativeResizeIndexes *indexes,
                                 const struct NativeSizeNames *names, uint64_t reference, unsigned data_offset,
                                 uint64_t allocated, uint64_t size)
{
    uint8_t value[16];

    NTFSPut64(value, allocated);
    NTFSPut64(value + 8, size);
    return UpdateNativeNames(edit, indexes, names, reference, data_offset, 40, value, sizeof(value), 0);
}

static int PatchDirectoryEntry(uint8_t *parent, uint8_t *index, int allocated,
                               const uint8_t *at, const uint8_t *entry, unsigned bytes)
{
    const struct NTFSLogPatch patch = {
        .operation = entry ?
            (allocated ? NTFS_LOG_INSERT_INDEX_ENTRY : NTFS_LOG_INSERT_ROOT_ENTRY) :
            (allocated ? NTFS_LOG_DELETE_INDEX_ENTRY : NTFS_LOG_DELETE_ROOT_ENTRY),
        .record_offset = allocated ? 0 : index - parent,
        .attribute_offset = at - index, .data = entry, .bytes = bytes
    };

    return allocated ? NTFSLogPatchIndex(index, NTFS_NATIVE_INDEX_BYTES, &patch) :
        NTFSLogPatchFile(parent, FILE_RECORD_BYTES, &patch);
}

static int ReadNativeFile(const struct NTFSLogImage *image, uint8_t *record, uint64_t id)
{
    return id >= 16 && id <= UINT32_MAX &&
        ReadStream(image, &image->mft, id * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES) &&
        NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") == NTFS_RECORD_OK;
}

int NTFSLogImagePlanResize(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *resize, unsigned size,
                           struct NTFSNativeResizeIndexes *indexes)
{
    struct NTFSResidentWrite *file = &indexes->changes[0];
    uint8_t *record = resize->after[0];
    struct NativeSizeNames names = {0};
    uint64_t id = NTFSGet32(resize->before[0] + 44), reference;
    unsigned pos, first, used;
    struct NTFSLogPatch patch;

    if (size > FILE_RECORD_BYTES || NTFSGet16(resize->before[0] + 4) < 48 ||
        !NTFSLogImageDescribeResident(image, file, resize->before[0], id) ||
        !ReadNativeSizeNames(image, resize->before[0], &names, indexes, 0) ||
        !PrepareResizeNameExtent(image, indexes) ||
        !PrepareResizeDirectories(image, &names, id, indexes, 1 + (indexes->name_extent != NULL)))
        return 0;
    reference = id | ((uint64_t)NTFSGet16(resize->before[0] + 16) << 48);
    memcpy(record, resize->before[0], FILE_RECORD_BYTES);
    if (!FileBounds(record, &first, &used))
        return 0;
    for (pos = first; pos < file->value_offset; pos += NTFSGet32(record + pos + 4))
        if (NTFSGet32(record + pos) == ATTRIBUTE_DATA && !record[pos + 9])
            break;
    if (pos >= file->value_offset)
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
    if (!UpdateNativeNameSizes(resize, indexes, &names, reference,
                               indexes->name_extent ? FILE_RECORD_BYTES : pos, (size + 7u) & ~7u, size))
        return 0;
    file->after_record = record;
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

static struct NTFSNativeName NativeNameFromValue(const uint8_t *name)
{
    return (struct NTFSNativeName){ NTFSGet64(name), name + FILE_NAME_BYTES, name[64], name[65] };
}

/* The attribute instance stays with the selected link when its name
 * changes or the filename attributes are reordered. */
static const uint8_t *FindRenamedLink(const uint8_t *before, const uint8_t *after,
                                      unsigned *instance, const uint8_t **old, unsigned *old_bytes,
                                      unsigned *new_bytes)
{
    struct NativeFileNames names = {0}, after_names = {0};
    unsigned i, removed_alias = 0;
    unsigned links = NTFSGet16(before + 18), after_links = NTFSGet16(after + 18);
    const uint8_t *changed = NULL;

    if (links < after_links || links - after_links > 1 ||
        !ReadNativeFileNames(before, &names) || !ReadNativeFileNames(after, &after_names))
        return NULL;
    for (i = 0; i < names.count; ++i) {
        const uint8_t *original = names.values[i], *name, *old_alias, *new_alias;
        unsigned id, j, bytes, original_bytes;

        if (original[65] == 2)
            continue;
        id = NTFSGet16(before + names.offsets[i] + 14);
        for (j = 0; j < after_names.count; ++j)
            if (NTFSGet16(after + after_names.offsets[j] + 14) == id)
                break;
        if (j == after_names.count)
            return NULL;
        name = after_names.values[j];
        bytes = FILE_NAME_BYTES + 2u * name[64];
        original_bytes = FILE_NAME_BYTES + 2u * original[64];
        if (MatchesFileName(name, bytes, original))
            continue;
        if (changed || name[65] > NTFS_NAME_WIN32 ||
            (name[65] == NTFS_NAME_WIN32 && (!NamespaceFileName(after, id, &bytes, NULL, &new_alias) || new_alias)) ||
            !NamespaceFileName(before, id, &original_bytes, NULL, &old_alias))
            return NULL;
        changed = name;
        removed_alias = old_alias != NULL;
        *instance = id;
        *old = original;
        *old_bytes = original_bytes;
        *new_bytes = bytes;
    }
    if (links - after_links != removed_alias)
        return NULL;
    return changed;
}

/* Reconstruct the requested name from the redo record. All other bytes,
 * including the directory updates, must match the independent plan. */
int NTFSLogImageRenameTarget(struct NTFSNativeFileEdit *edit, const uint8_t *after,
                             struct NTFSNativeName *target, unsigned *count)
{
    unsigned old_bytes, new_bytes;
    const uint8_t *before = edit->before[0], *alias;
    const uint8_t *old = FileNames(before, &old_bytes, NULL, &alias);
    const uint8_t *name = SingleFileName(after, &new_bytes, NULL);

    edit->source_instance = UINT32_MAX;
    if (!old)
        name = FindRenamedLink(before, after, &edit->source_instance, &old, &old_bytes, &new_bytes);
    if (!old || !name || name[65] > NTFS_NAME_WIN32 ||
        (NTFSGet64(old) == NTFSGet64(name) && old_bytes == new_bytes &&
         !memcmp(old + FILE_NAME_BYTES, name + FILE_NAME_BYTES, new_bytes - FILE_NAME_BYTES)))
        return 0;
    *target = NativeNameFromValue(name);
    *count = NTFSGet64(old) == target->parent ? 2 : 3;
    return 1;
}

int NTFSLogImageLoadRenameParent(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                 uint64_t parent, uint64_t *reference)
{
    unsigned bytes, first, used;
    const uint8_t *alias, *name = NamespaceFileName(edit->before[0], edit->source_instance, &bytes, NULL, &alias);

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
    int conflict, shared_reference;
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
        NTFSGet64(key) != scan->name->parent ||
        (!scan->shared_reference && NTFSGet64(key - 16) == scan->reference))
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

static int NativeRecord(const struct NTFSLogImage *image, const uint8_t *record, uint64_t id,
                        const uint8_t *reparse_name, unsigned links, uint32_t unsupported)
{
    unsigned first, used, pos, size;
    int info_found = 0, reparse_found = 0, reparse_flag = 0;
    unsigned flags = NTFSGet16(record + 22);

    /* The rename planner preserves $DATA and $EFS verbatim. */
    if (reparse_name && !(NTFSGet32(reparse_name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT))
        unsupported &= ~FILE_ATTRIBUTE_ENCRYPTED;
    if (id < 16 || id > UINT32_MAX || !FileBounds(record, &first, &used) ||
        (flags & ~NTFS_RECORD_DIRECTORY) != NTFS_RECORD_IN_USE ||
        NTFSGet16(record + 18) != links || !FileRecordNumberMatches(record, id) || NTFSGet64(record + 32))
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

            if (info_found || !info || bytes < 36 || NTFSGet32(info + 32) & unsupported)
                return 0;
            reparse_flag = (NTFSGet32(info + 32) & FILE_ATTR_REPARSE_POINT) != 0;
            info_found = 1;
        }
    }
    return info_found && (!reparse_name || (reparse_found == reparse_flag &&
        reparse_found == !!(NTFSGet32(reparse_name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT)));
}

static int NativeFileRecord(const struct NTFSLogImage *image, const uint8_t *record, uint64_t id,
                            const uint8_t *reparse_name, unsigned links)
{
    return NativeRecord(image, record, id, reparse_name, links, 0x7c044u);
}

/* The in-place path refuses to write an offline file, whose data is
 * held by remote storage. So do native edits of its stream. Its names
 * and times can still change. */
static int NativeDataRecord(const struct NTFSLogImage *image, const uint8_t *record, uint64_t id, unsigned links)
{
    return NativeRecord(image, record, id, NULL, links, 0x7c044u | FILE_ATTRIBUTE_OFFLINE);
}

#define CREATE_SECURITY_BYTES NTFS_NATIVE_SECURITY_BYTES
#define CREATE_PARENT_SECURITY_BYTES 8192u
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
    unsigned first, used, pos, size, bytes = 0, attr_bytes = 0, info_bytes = 0;
    const uint8_t *attr_security = NULL, *descriptor = NULL, *info = NULL;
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
            if (attr_security || attr[9] || NTFSGet16(attr + 12) ||
                (!attr[8] && !(descriptor = ResidentValue(attr, size, &bytes))))
                return 0;
            attr_security = attr;
            attr_bytes = size;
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
    } else if (attr_security && attr_security[8]) {
        struct DataStream *stream = malloc(sizeof(*stream));
        uint8_t *buffer = NULL;
        unsigned output = 0;

        /* A parent may reserve more space in its ACL than the child's
         * descriptor needs. Keep this read bounded independently. */
        if (stream)
            descriptor = ReadAttributeValue(image, attr_security, attr_bytes, stream, &buffer,
                                            &bytes, CREATE_PARENT_SECURITY_BYTES);
        if (descriptor)
            output = BuildChildSecurity(security, descriptor, bytes, file->directory);
        free(buffer);
        free(stream);
        return output;
    }
    return descriptor ? BuildChildSecurity(security, descriptor, bytes, file->directory) : 0;
}


static int LoadRecordBitmap(const struct NTFSLogImage *image, struct DataStream *stream, uint64_t *reference)
{
    uint8_t record[FILE_RECORD_BYTES];

    return ReadRecordBitmap(image, record, stream, reference, NULL, NULL);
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

static const uint8_t *FindAllocationData(const uint8_t *record, unsigned *bytes, struct DataList *source,
                                         uint16_t data_flags)
{
    const uint8_t *data = NULL;
    unsigned first, used, pos, len, links = NTFSGet16(record + 18);
    int info = 0;

    if (!FileBounds(record, &first, &used) || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
        (!links || links > NATIVE_SIZE_NAMES) || NTFSGet64(record + 32))
        return NULL;
    for (pos = first; (len = AttributeSize(record + pos, used - pos)) != 0; pos += len) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_REPARSE_POINT)
            return NULL;
        if (type == ATTRIBUTE_LIST) {
            if (!source || source->attr || attr[9] || NTFSGet16(record + 4) < 48)
                return NULL;
            source->attr = attr;
            source->attr_bytes = len;
        }
        if (type == 0x10) {
            unsigned n;
            const uint8_t *value = ResidentValue(attr, len, &n);

            uint32_t unsupported = 0x7ce45u;
            uint32_t flags;

            if (info || !value || n < 36)
                return NULL;
            flags = NTFSGet32(value + 32);
            if (data_flags == ATTRIBUTE_SPARSE_DATA)
                unsupported &= ~FILE_ATTRIBUTE_SPARSE;
            if (data_flags == ATTRIBUTE_COMPRESSED_DATA)
                unsupported &= ~FILE_ATTRIBUTE_COMPRESSED;
            if ((flags & unsupported) || (!!(flags & FILE_ATTRIBUTE_SPARSE) != (data_flags == ATTRIBUTE_SPARSE_DATA)) ||
                (!!(flags & FILE_ATTRIBUTE_COMPRESSED) != (data_flags == ATTRIBUTE_COMPRESSED_DATA)))
                return NULL;
            info = 1;
        }
        if (type != ATTRIBUTE_DATA || attr[9])
            continue;
        if (data || (NTFSGet16(attr + 12) != data_flags &&
                     (attr[8] || data_flags != ATTRIBUTE_COMPRESSED_DATA || NTFSGet16(attr + 12))))
            return NULL;
        data = attr;
        *bytes = len;
    }
    if (!info || !data || used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return NULL;
    if (source && source->attr) {
        source->base = record;
        source->first = first;
        source->used = used;
        source->type = ATTRIBUTE_DATA;
        source->ordinary_file = 1;
        source->base_extents = 1;
        source->reference = NTFSGet32(record + 44) | (uint64_t)NTFSGet16(record + 16) << 48;
    }
    return data;
}

static const uint8_t *AllocationData(const struct NTFSLogImage *image, const uint8_t *record, unsigned *bytes)
{
    struct DataList source = {0};
    const uint8_t *data = FindAllocationData(record, bytes, image ? &source : NULL, 0);

    if (data && source.attr && !UnnamedDataInBaseList(image, source.attr, source.attr_bytes,
                                                      source.reference, NTFSGet16(data + 14)))
        return NULL;
    return data;
}

int NTFSLogImageAllocationEdit(const struct NTFSLogImage *image, const uint8_t *before, const uint8_t *after)
{
    unsigned bytes;
    const uint8_t *old = AllocationData(image, before, &bytes), *next = AllocationData(image, after, &bytes);

    return old && next && (old[8] || next[8]);
}

/* Each bitmap update can address only one bitmap cluster. */
static int AppendAllocationRun(struct NTFSNativeAllocation *plan, uint64_t lcn, uint64_t count,
                                unsigned window)
{
    struct NTFSNativeDataRun *runs = plan->extended_runs ? plan->extended_runs : plan->runs;
    unsigned limit = plan->extended_runs ? NTFS_NATIVE_FILE_RUNS : NTFS_NATIVE_DATA_RUNS;

    while (count) {
        struct NTFSNativeDataRun *last = plan->count ? &runs[plan->count - 1] : NULL;
        uint64_t span = lcn ? window - lcn % window : count;

        if (span > count)
            span = count;
        if (last && (lcn ? last->lcn && last->lcn + last->clusters == lcn &&
                     last->lcn / window == lcn / window : !last->lcn)) {
            last->clusters += span;
        } else {
            if (plan->count == limit)
                return 0;
            runs[plan->count++] = (struct NTFSNativeDataRun){ lcn, span };
        }
        plan->clusters += span;
        if (lcn)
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
    ok = NTFSGet32(attr) == ATTRIBUTE_DATA ? DecodeFileData(attr, bytes, image, runs) :
        DecodeStream(attr, bytes, image, runs);
    if (ok) {
        plan->size = runs->size;
        plan->valid = NTFSGet64(attr + 56);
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
    const uint8_t *attr = AllocationData(image, record, attr_bytes), *value;
    unsigned bytes;

    if (!attr)
        return 0;
    *attr_at = attr - record;
    if (attr[8])
        return DescribeAllocatedStream(image, attr, *attr_bytes, plan);
    value = ResidentValue(attr, *attr_bytes, &bytes);
    if (!value)
        return 0;
    plan->size = plan->valid = bytes;
    plan->resident_offset = value - record;
    return 1;
}

/* The base extent owns the size fields. For a listed stream, keep
 * every extent position and rewrite just the last mapping-pairs array. */
static int DescribeListedAllocation(const struct NTFSLogImage *image, const uint8_t *record,
                                    struct NTFSNativeAllocation *plan, unsigned *attr_at, unsigned *attr_bytes,
                                    struct ListedDataTail *tail, const struct NTFSNativeResizeIndexes *saved, int after)
{
    struct DataList source = { .saved_resize = saved, .saved_after = after };
    const uint8_t *attr = FindAllocationData(record, attr_bytes, &source, 0);
    struct DataStream *stream;
    uint64_t tail_id;
    int ok;

    if (!attr || !attr[8] || NTFSGet64(attr + 16) || !source.attr || !(stream = malloc(sizeof(*stream))))
        return 0;
    plan->clusters = 0;
    plan->count = 0;
    ok = LoadListedDataWithTail(image, &source, stream, tail, plan) && tail->first_vcn &&
         (tail->reference & NTFS_REFERENCE_RECORD) >= 16 &&
         (tail->reference & NTFS_REFERENCE_RECORD) <= UINT32_MAX;
    if (ok && tail->record) {
        const uint8_t *extension = tail->record;

        tail_id = tail->reference & NTFS_REFERENCE_RECORD;
        ok = NTFSGet16(extension + 4) >= 48 && NTFSGet32(extension + 44) == tail_id &&
             NTFSGet16(extension + 22) == NTFS_RECORD_IN_USE && !NTFSGet16(extension + 18) &&
             !NTFSLogImageIsNameExtent(extension);
    }
    if (ok) {
        *attr_at = attr - record;
        plan->size = stream->size;
        plan->valid = NTFSGet64(attr + 56);
    }
    free(stream);
    return ok;
}

/* Collect one system file's mapped clusters, including extents an
 * attribute list places in other records. The $MFT data stream is
 * image->mft, which callers check on its own. */
static int AppendGuardRuns(const struct NTFSLogImage *image, unsigned id, const uint8_t *attr, unsigned bytes,
                           struct DataStream *extent, struct GuardRuns *set)
{
    unsigned i;

    if (!attr[8] || (!id && NTFSGet32(attr) == ATTRIBUTE_DATA && !attr[9]))
        return 1;
    /* Only $BadClus maps holes, and only $Boot starts at cluster zero. */
    if (!DecodeMappingPairs(attr, bytes, image, extent, NTFSGet16(attr + 12), id == BADCLUS_FILE_RECORD,
                            id == BOOT_FILE_RECORD))
        return 0;
    for (i = 0; i < extent->count; ++i) {
        if (!extent->runs[i].lcn && id != BOOT_FILE_RECORD)
            continue;
        if (set->count == set->capacity) {
            unsigned capacity = set->capacity ? 2 * set->capacity : 64;
            struct DataRun *runs;

            if (set->capacity == GUARD_MAX_RUNS)
                return 0;
            if (capacity > GUARD_MAX_RUNS)
                capacity = GUARD_MAX_RUNS;
            runs = realloc(set->runs, capacity * sizeof(*runs));
            if (!runs)
                return 0;
            set->runs = runs;
            set->capacity = capacity;
        }
        set->runs[set->count++] = extent->runs[i];
    }
    return 1;
}

static int AppendRecordGuard(const struct NTFSLogImage *image, unsigned id, uint8_t *record,
                             struct DataStream *extent, struct GuardRuns *set)
{
    uint8_t *other = record + FILE_RECORD_BYTES, *storage = NULL;
    const uint8_t *list = NULL, *value;
    uint64_t reference;
    unsigned pos, used, size, list_bytes = 0, value_bytes, first, other_used, bytes;
    int ok = 0;

    if (!ReadSystemRecord(image, id, record, &pos, &used) || !FileRecordNumberMatches(record, id))
        return 0;
    reference = id | (uint64_t)NTFSGet16(record + 16) << 48;
    for (; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;

        if (NTFSGet32(attr) == ATTRIBUTE_LIST) {
            if (list)
                return 0;
            list = attr;
            list_bytes = size;
        }
        if (!AppendGuardRuns(image, id, attr, size, extent, set))
            return 0;
    }
    if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (!list)
        return 1;
    value = ReadAttributeList(image, list, list_bytes, extent, &storage, &value_bytes);
    if (!value)
        goto done;
    for (pos = 0; pos < value_bytes; pos += size) {
        const uint8_t *entry = value + pos, *attr;
        uint64_t owner;

        size = AttributeListEntrySize(entry, value_bytes - pos);
        if (!size)
            goto done;
        owner = NTFSGet64(entry + 16);
        if (owner == reference)
            continue;
        if (!ReadFileRecord(image, owner, other, &first, &other_used) || NTFSGet64(other + 32) != reference ||
            !(attr = FindListExtent(other, first, other_used, entry, &bytes)) ||
            !AppendGuardRuns(image, id, attr, bytes, extent, set))
            goto done;
    }
    ok = 1;
done:
    free(storage);
    return ok;
}

static int CompareGuardRuns(const void *a, const void *b)
{
    const struct DataRun *x = a, *y = b;

    return x->lcn < y->lcn ? -1 : x->lcn > y->lcn;
}

static void SortGuardRuns(struct GuardRuns *set)
{
    unsigned i, used = 0;

    if (!set->count)
        return;
    qsort(set->runs, set->count, sizeof(*set->runs), CompareGuardRuns);
    for (i = 1; i < set->count; ++i) {
        struct DataRun *last = &set->runs[used];
        const struct DataRun *run = &set->runs[i];

        if (run->lcn <= last->lcn + last->clusters) {
            if (run->lcn + run->clusters > last->lcn + last->clusters)
                last->clusters = run->lcn + run->clusters - last->lcn;
        } else {
            set->runs[++used] = *run;
        }
    }
    set->count = used + 1;
}

static int GuardRunsOverlap(const struct GuardRuns *set, uint64_t cluster, uint64_t at, uint64_t bytes)
{
    unsigned low = 0, high = set->count;

    /* Find the first run that starts at or past the end of the range.
     * The runs are disjoint, so only the one before it can reach back. */
    while (low < high) {
        unsigned middle = low + (high - low) / 2;

        if (set->runs[middle].lcn * cluster < at + bytes)
            low = middle + 1;
        else
            high = middle;
    }
    return low && (set->runs[low - 1].lcn + set->runs[low - 1].clusters) * cluster > at;
}

static int GuardSetClear(const struct NTFSLogImage *image, const struct GuardRuns *set,
                         const struct GuardRuns *other)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < set->count; ++i) {
        const struct DataRun *run = &set->runs[i];

        if (OverlapsStream(image, &image->mft, run->lcn * cluster, run->clusters * cluster) ||
            OverlapsStream(image, &image->log, run->lcn * cluster, run->clusters * cluster) ||
            (other && GuardRunsOverlap(other, cluster, run->lcn * cluster, run->clusters * cluster)))
            return 0;
    }
    return 1;
}

/* Each set is read once per image, when first needed. */
static int LoadGuardSet(const struct NTFSLogImage *image, unsigned which)
{
    static const uint8_t system[] = {
        1, VOLUME_FILE_RECORD, 4, BITMAP_FILE_RECORD, BOOT_FILE_RECORD, BADCLUS_FILE_RECORD,
        SECURE_FILE_RECORD, UPCASE_FILE_RECORD, EXTEND_FILE_RECORD
    };
    struct MetadataGuard *guard = image->guard;
    struct GuardRuns *set = &guard->sets[which], *system_set = &guard->sets[GUARD_SYSTEM];
    struct DataStream *extent;
    uint8_t *record;
    unsigned i;
    int ok;

    if (guard->state[which])
        return guard->state[which] > 0;
    if (which != GUARD_SYSTEM && !LoadGuardSet(image, GUARD_SYSTEM))
        return 0;
    extent = malloc(sizeof(*extent));
    record = malloc(2 * FILE_RECORD_BYTES);
    set->count = 0;
    ok = extent && record;
    if (which == GUARD_SYSTEM) {
        for (i = 0; ok && i < sizeof(system); ++i)
            ok = AppendRecordGuard(image, system[i], record, extent, set);
    } else {
        ok = ok && AppendRecordGuard(image, which == GUARD_ROOT ? ROOT_FILE_RECORD : 0, record, extent, set);
    }
    if (ok)
        SortGuardRuns(set);
    guard->state[which] = ok && GuardSetClear(image, set, which == GUARD_SYSTEM ? NULL : system_set) ? 1 : -1;
    free(record);
    free(extent);
    return guard->state[which] > 0;
}

static int MetadataClear(const struct NTFSLogImage *image, unsigned sets, uint64_t at, uint64_t bytes)
{
    unsigned i;

    for (i = 0; i < GUARD_SETS; ++i) {
        if (!(sets & (1u << i)))
            continue;
        if (!LoadGuardSet(image, i) ||
            GuardRunsOverlap(&image->guard->sets[i], image->geometry.cluster_bytes, at, bytes))
            return 0;
    }
    return 1;
}

/* Check a stream against the guard, the log and, unless it is that
 * stream, the $MFT data. */
static int StreamClear(const struct NTFSLogImage *image, unsigned sets, const struct DataStream *stream)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];

        if (run->lcn && ((stream != &image->mft &&
                          OverlapsStream(image, &image->mft, run->lcn * cluster, run->clusters * cluster)) ||
                         OverlapsStream(image, &image->log, run->lcn * cluster, run->clusters * cluster) ||
                         !MetadataClear(image, sets, run->lcn * cluster, run->clusters * cluster)))
            return 0;
    }
    return 1;
}

static int AllocationRange(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                            uint64_t lcn, uint64_t count)
{
    const uint64_t cluster = image->geometry.cluster_bytes;

    return lcn && lcn >= bitmap->boot_clusters && lcn < image->geometry.clusters && count && count <= cluster * 8 &&
        count <= image->geometry.clusters - lcn &&
        lcn % (cluster * 8) + count <= cluster * 8 &&
        NTFSLogImageRange(image, lcn * cluster, count * cluster) &&
        !OverlapsStream(image, &image->mft, lcn * cluster, count * cluster) &&
        !OverlapsStream(image, bitmap, lcn * cluster, count * cluster) &&
        MetadataClear(image, GUARD_STABLE, lcn * cluster, count * cluster);
}

/* For clusters chosen for a new allocation or written as file data. */
static int LiveAllocationRange(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                               uint64_t lcn, uint64_t count)
{
    const uint64_t cluster = image->geometry.cluster_bytes;

    return AllocationRange(image, bitmap, lcn, count) &&
        MetadataClear(image, GUARD_LIVE, lcn * cluster, count * cluster);
}

static int CheckNativeMapping(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                const struct NTFSNativeAllocation *plan, int sparse)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    unsigned i, j;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &runs[i];

        if (sparse && !run->lcn)
            continue;
        if (!AllocationRange(image, bitmap, run->lcn, run->clusters))
            return 0;
        for (j = 0; j < i; ++j)
            if (runs[j].lcn && run->lcn < runs[j].lcn + runs[j].clusters &&
                runs[j].lcn < run->lcn + run->clusters)
                return 0;
    }
    return 1;
}

static int CheckAllocationRuns(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                const struct NTFSNativeAllocation *plan)
{
    return CheckNativeMapping(image, bitmap, plan, 0);
}

struct VolumeBitmapPage {
    uint64_t at;
    uint8_t data[LOG_INDEX_BYTES];
};

static int MetadataAllocated(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                             uint64_t lcn, uint64_t count, struct VolumeBitmapPage *page)
{
    const unsigned page_bytes = sizeof(page->data);
    uint64_t end;

    if (!count || lcn >= image->geometry.clusters || count > image->geometry.clusters - lcn)
        return 0;
    end = lcn + count;
    while (lcn < end) {
        uint64_t at = lcn / (page_bytes * 8) * page_bytes;
        unsigned bit = lcn - at * 8, stop = page_bytes * 8;

        if (at != page->at) {
            uint64_t available = bitmap->size - at;
            unsigned bytes = available < page_bytes ? available : page_bytes;

            if (!ReadStream(image, bitmap, at, page->data, bytes))
                return 0;
            page->at = at;
        }
        if (end - at * 8 < stop)
            stop = end - at * 8;
        while (bit < stop) {
            unsigned span = 8 - bit % 8;
            unsigned mask;

            if (span > stop - bit)
                span = stop - bit;
            mask = ((1u << span) - 1) << (bit % 8);
            if ((page->data[bit / 8] & mask) != mask)
                return 0;
            bit += span;
        }
        lcn = at * 8 + stop;
    }
    return 1;
}

static int CheckMetadataRuns(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                             const struct DataStream *stream, struct VolumeBitmapPage *page)
{
    uint64_t cluster = image->geometry.cluster_bytes;
    unsigned i;

    for (i = 0; i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];

        if (OverlapsStream(image, bitmap, run->lcn * cluster, run->clusters * cluster) ||
            !MetadataAllocated(image, bitmap, run->lcn, run->clusters, page))
            return 0;
    }
    return 1;
}

static int ValidateVolumeBitmap(const struct NTFSLogImage *image, struct DataStream *bitmap)
{
    /* Native operations do not change these mappings. Directory indexes
     * and the MFT record bitmap can be mid-transaction during replay. */
    static const uint8_t files[] = { 1, 4, BOOT_FILE_RECORD, 9, UPCASE_FILE_RECORD };
    struct VolumeBitmapPage page;
    struct DataStream *stream = malloc(sizeof(*stream));
    uint8_t record[FILE_RECORD_BYTES];
    unsigned i, pos, used, bytes;
    int ok = 0;

    page.at = UINT64_MAX;
    if (!stream || !CheckMetadataRuns(image, bitmap, &image->mft, &page) ||
        !CheckMetadataRuns(image, bitmap, &image->log, &page))
        goto done;
    for (i = 0; i < sizeof(files); ++i) {
        int boot = files[i] == BOOT_FILE_RECORD, have_data = 0;

        if (!ReadSystemRecord(image, files[i], record, &pos, &used) ||
            !FileRecordNumberMatches(record, files[i]))
            goto done;
        for (; (bytes = AttributeSize(record + pos, used - pos)) != 0; pos += bytes) {
            const uint8_t *attr = record + pos;

            if (!attr[8])
                continue;
            if (!DecodeMappingPairs(attr, bytes, image, stream, 0, 0, boot) ||
                !CheckMetadataRuns(image, bitmap, stream, &page))
                goto done;
            if (NTFSGet32(attr) == ATTRIBUTE_DATA && !attr[9]) {
                if (have_data || (boot && (stream->count != 1 || stream->runs[0].lcn)) ||
                    (files[i] == 1 && stream->runs[0].lcn != image->mirror))
                    goto done;
                have_data = 1;
                if (boot)
                    bitmap->boot_clusters = stream->runs[0].clusters;
            }
        }
        if (used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX ||
            ((boot || files[i] == 1) && !have_data))
            goto done;
    }
    for (i = 0; i < bitmap->count; ++i) {
        const struct DataRun *run = &bitmap->runs[i];
        unsigned j;

        for (j = 0; j < i; ++j) {
            const struct DataRun *prior = &bitmap->runs[j];

            if (run->lcn < prior->lcn + prior->clusters && prior->lcn < run->lcn + run->clusters)
                goto done;
        }
        if (!MetadataAllocated(image, bitmap, run->lcn, run->clusters, &page))
            goto done;
    }
    ok = 1;
done:
    free(stream);
    return ok;
}

static int LoadVolumeBitmap(const struct NTFSLogImage *image, struct DataStream *bitmap, uint64_t *reference)
{
    static const uint8_t bitmap_name[] = { '$', 0, 'B', 0, 'i', 0, 't', 0, 'm', 0, 'a', 0, 'p', 0 };
    uint8_t record[FILE_RECORD_BYTES];
    const uint8_t *name;
    unsigned pos, used, bytes;
    uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t needed = (image->geometry.clusters + 7) / 8;
    int have_data = 0;

    if (!ReadSystemRecord(image, BITMAP_FILE_RECORD, record, &pos, &used) ||
        NTFSGet16(record + 22) != NTFS_RECORD_IN_USE || !NTFSGet16(record + 16) ||
        !FileRecordNumberMatches(record, BITMAP_FILE_RECORD) ||
        !(name = SingleFileName(record, &bytes, NULL)) ||
        (NTFSGet64(name) & NTFS_REFERENCE_RECORD) != ROOT_FILE_RECORD ||
        bytes != FILE_NAME_BYTES + sizeof(bitmap_name) ||
        memcmp(name + FILE_NAME_BYTES, bitmap_name, sizeof(bitmap_name)))
        return 0;
    for (; (bytes = AttributeSize(record + pos, used - pos)) != 0; pos += bytes) {
        const uint8_t *attr = record + pos;

        if (NTFSGet32(attr) != ATTRIBUTE_DATA)
            continue;
        if (have_data || attr[9] || !attr[8] || !DecodeStream(attr, bytes, image, bitmap))
            return 0;
        have_data = 1;
    }
    if (!have_data || bitmap->size < needed)
        return 0;
    bitmap->size = (bitmap->size + cluster - 1) & ~(uint64_t)(cluster - 1);
    bitmap->boot_clusters = 0;
    if (!ValidateVolumeBitmap(image, bitmap))
        return 0;
    *reference = BITMAP_FILE_RECORD | (uint64_t)NTFSGet16(record + 16) << 48;
    return 1;
}

/* Locate the bits of a range within one volume bitmap cluster. */
static int BitmapRangeChange(const struct NTFSLogImage *image, const struct DataStream *bitmap, uint64_t ref,
                             uint64_t lcn, uint64_t count, int allocate, struct NTFSNativeBitmap *change)
{
    const uint64_t cluster = image->geometry.cluster_bytes, vcn = lcn / (cluster * 8);
    uint64_t run_offset = vcn;
    unsigned i;

    if (!count || lcn % (cluster * 8) + count > cluster * 8)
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

static int VolumeBitmapRange(const struct NTFSLogImage *image, const struct DataStream *bitmap, uint64_t ref,
                              uint64_t lcn, uint64_t count, int allocate, struct NTFSNativeBitmap *change)
{
    return AllocationRange(image, bitmap, lcn, count) &&
        BitmapRangeChange(image, bitmap, ref, lcn, count, allocate, change);
}

static int AllocationBits(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                           uint64_t lcn, uint64_t clusters, int allocated)
{
    uint8_t page[LOG_INDEX_BYTES];
    const unsigned cluster = image->geometry.cluster_bytes, bits = cluster * 8;
    const unsigned bytes = cluster < sizeof(page) ? cluster : sizeof(page);
    const uint64_t base = lcn / bits * cluster;
    unsigned first = lcn % bits, end;

    if (clusters > bits - first)
        return -1;
    end = first + clusters;
    while (first < end) {
        unsigned offset = first / (bytes * 8) * bytes;
        unsigned stop = (offset + bytes) * 8;

        if (!ReadStream(image, bitmap, base + offset, page, bytes))
            return -1;
        if (stop > end)
            stop = end;
        for (; first < stop; ++first)
            if (!!(page[first / 8 - offset] & (1u << (first % 8))) != allocated)
                return 0;
    }
    return 1;
}

static int DecodeSparseData(const uint8_t *data, unsigned bytes, const struct NTFSLogImage *image,
                            struct DataStream *stream)
{
    uint64_t mapped = 0;
    unsigned i;

    if (bytes < 72)
        return 0;
    stream->size = NTFSGet64(data + 48);
    if (!stream->size) {
        unsigned pairs = NTFSGet16(data + 32);

        /* Windows keeps a sparse stream truncated to zero nonresident,
         * without clusters or runs. */
        stream->count = 0;
        return !NTFSGet64(data + 16) && NTFSGet64(data + 24) == UINT64_MAX && !NTFSGet64(data + 40) &&
            !NTFSGet64(data + 56) && !NTFSGet64(data + 64) && NTFSGet16(data + 12) == ATTRIBUTE_SPARSE_DATA &&
            pairs >= 72 && pairs < bytes && !data[pairs];
    }
    if (NTFSGet64(data + 16) || NTFSGet64(data + 56) > stream->size ||
        !DecodeRunsWithFlags(data, bytes, image, stream, ATTRIBUTE_SPARSE_DATA, 1) ||
        NTFSGet64(data + 40) != (NTFSGet64(data + 24) + 1) * image->geometry.cluster_bytes ||
        stream->size > NTFSGet64(data + 40))
        return 0;
    for (i = 0; i < stream->count; ++i)
        if (stream->runs[i].lcn)
            mapped += stream->runs[i].clusters;
    return NTFSGet64(data + 64) == mapped * image->geometry.cluster_bytes;
}

static int LoadOverwriteData(const struct NTFSLogImage *image, uint64_t reference,
                             struct DataStream *stream, struct NTFSNativeAllocation *allocation,
                             uint64_t *initialized)
{
    uint8_t record[FILE_RECORD_BYTES];
    struct DataList source = { .base = record, .reference = reference, .type = ATTRIBUTE_DATA, .ordinary_file = 1 };
    const uint8_t *data = NULL;
    uint64_t id = reference & NTFS_REFERENCE_RECORD;
    unsigned pos, size, data_bytes = 0, i, j;
    int have_info = 0, sparse = 0;

    if (id < 16 || !(reference >> 48) ||
        !ReadFileRecord(image, reference, record, &source.first, &source.used) ||
        !FileRecordNumberMatches(record, id) || !NTFSGet16(record + 18) ||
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

            if (have_info || !value || bytes < 36 || (NTFSGet32(value + 32) & (FILE_ATTRIBUTES_SPECIAL & ~FILE_ATTRIBUTE_SPARSE)))
                return 0;
            sparse = (NTFSGet32(value + 32) & FILE_ATTRIBUTE_SPARSE) != 0;
            have_info = 1;
        } else if (type == ATTRIBUTE_LIST) {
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
    if (!have_info || source.used - pos < 4 || NTFSGet32(record + pos) != UINT32_MAX)
        return 0;
    if (source.attr) {
        source.data_flags = sparse ? ATTRIBUTE_SPARSE_DATA : 0;
        source.initialized = initialized;
        allocation->extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*allocation->extended_runs));
        return allocation->extended_runs && LoadListedDataWithTail(image, &source, stream, NULL, allocation);
    }
    if (source.base_extents != 1 || !data[8] ||
        !(sparse ? DecodeSparseData(data, data_bytes, image, stream) : DecodeFileData(data, data_bytes, image, stream)))
        return 0;
    *initialized = NTFSGet64(data + 56);
    for (i = 0; i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];

        if (!run->lcn)
            continue;
        for (j = 0; j < i; ++j) {
            const struct DataRun *prev = &stream->runs[j];

            if (prev->lcn && run->lcn < prev->lcn + prev->clusters && prev->lcn < run->lcn + run->clusters)
                return 0;
        }
    }
    return 1;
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
        if (!LiveAllocationRange(image, bitmap, lcn, count) || AllocationBits(image, bitmap, lcn, count, 1) != 1)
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
    struct NTFSNativeAllocation allocation = {0};
    struct OverwriteRange *ranges = NULL;
    const uint32_t cluster = image->geometry.cluster_bytes;
    uint64_t bitmap_ref, initialized;
    unsigned i, count = 0, runs;
    int ok = 0;

    if (!stream || !bitmap || !LoadOverwriteData(image, reference, stream, &allocation, &initialized) ||
        size != stream->size || offset > initialized || bytes > initialized - offset ||
        !LoadVolumeBitmap(image, bitmap, &bitmap_ref))
        goto done;
    if (allocation.extended_runs && !CheckNativeMapping(image, bitmap, &allocation, 1))
        goto done;
    runs = allocation.extended_runs ? allocation.count : stream->count;
    ranges = malloc(runs * sizeof(*ranges));
    if (!ranges)
        goto done;
    /* Resolve and verify every destination before changing any file data. */
    for (i = 0; i < runs && bytes; ++i) {
        uint64_t lcn = allocation.extended_runs ? allocation.extended_runs[i].lcn : stream->runs[i].lcn;
        uint64_t clusters = allocation.extended_runs ? allocation.extended_runs[i].clusters : stream->runs[i].clusters;
        uint64_t run_bytes = clusters * cluster, at;
        uint32_t part;

        if (offset >= run_bytes) {
            offset -= run_bytes;
            continue;
        }
        /* Filling a hole requires an allocation and a metadata transaction. */
        if (!lcn)
            goto done;
        at = lcn * cluster + offset;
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
    free(allocation.extended_runs);
    free(ranges);
    free(bitmap);
    free(stream);
    return ok;
}

static int ReservedClusters(const struct NTFSNativeBitmaps *reserved, uint64_t reference,
                            unsigned window, uint64_t lcn, uint64_t clusters)
{
    unsigned i;

    for (i = 0; reserved && i < reserved->count; ++i) {
        const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(reserved, i);
        uint64_t first = map->vcn * window + map->bit;

        if (map->allocate && map->reference == reference && map->type == ATTRIBUTE_DATA &&
            first < lcn + clusters && lcn < first + map->count)
            return 1;
    }
    return 0;
}

/* Read one bitmap page. The on-disk bitmap does not show clusters
 * selected earlier in this transaction, so mark those as used too. */
static int ReadPlannedBitmap(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                             const struct NTFSNativeAllocation *plan, const struct NTFSNativeBitmaps *reserved,
                             uint64_t reference, uint64_t base, unsigned limit, uint8_t *page)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    const unsigned cluster = image->geometry.cluster_bytes, bits = cluster * 8;
    unsigned j;

    if (!ReadStream(image, bitmap, base / 8, page, cluster))
        return 0;
    for (j = 0; j < plan->count; ++j) {
        const struct NTFSNativeDataRun *run = &runs[j];
        unsigned bit, end;

        if (run->lcn < base || run->lcn >= base + limit)
            continue;
        bit = run->lcn - base;
        end = bit + run->clusters;
        for (; bit < end; ++bit)
            page[bit / 8] |= 1u << (bit % 8);
    }
    for (j = 0; reserved && j < reserved->count; ++j) {
        const struct NTFSNativeBitmap *map = NTFSNativeBitmapAt(reserved, j);
        unsigned bit, end;

        if (!map->allocate || map->type != ATTRIBUTE_DATA || map->reference != reference ||
            map->vcn != base / bits)
            continue;
        end = map->bit + map->count;
        for (bit = map->bit; bit < end; ++bit)
            page[bit / 8] |= 1u << (bit % 8);
    }
    return 1;
}

/* Count the free clusters this transaction has not claimed, up to
 * wanted. Returns -1 if the bitmap cannot be read. */
static int64_t PlannedFreeClusters(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                   const struct NTFSNativeAllocation *plan, uint64_t wanted,
                                   const struct NTFSNativeBitmaps *reserved, uint64_t reference)
{
    uint8_t page[LOG_INDEX_BYTES];
    const unsigned bits = image->geometry.cluster_bytes * 8;
    uint64_t base, found = 0;

    for (base = 0; base < image->geometry.clusters && found < wanted; base += bits) {
        uint64_t left = image->geometry.clusters - base;
        unsigned limit = left < bits ? (unsigned)left : bits, j;

        if (!ReadPlannedBitmap(image, bitmap, plan, reserved, reference, base, limit, page))
            return -1;
        for (j = 0; j < limit; ++j)
            found += !(page[j / 8] & (1u << (j % 8)));
    }
    return found < wanted ? (int64_t)found : (int64_t)wanted;
}

static int ChooseAllocation(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                            const struct NTFSNativeAllocation *plan, uint64_t wanted,
                            const struct NTFSNativeBitmaps *reserved, uint64_t reference,
                            const struct DataRun *mft_space, uint64_t *lcn, uint64_t *count)
{
    uint8_t page[LOG_INDEX_BYTES];
    const unsigned cluster = image->geometry.cluster_bytes, bits = cluster * 8;
    uint64_t base;

    *count = 0;
    for (base = 0; base < image->geometry.clusters; base += bits) {
        uint64_t left = image->geometry.clusters - base;
        unsigned limit = left < bits ? (unsigned)left : bits;
        unsigned j, free = 0;

        if (!ReadPlannedBitmap(image, bitmap, plan, reserved, reference, base, limit, page))
            return 0;
        if (mft_space) {
            uint64_t bit = mft_space->lcn > base ? mft_space->lcn : base;
            uint64_t end = mft_space->lcn + mft_space->clusters;

            if (end > base + limit)
                end = base + limit;
            for (; bit < end; ++bit) {
                unsigned offset = bit - base;

                page[offset / 8] |= 1u << (offset % 8);
            }
        }
        for (j = 0; j <= limit; ++j) {
            if (j < limit && !(page[j / 8] & (1u << (j % 8)))) {
                ++free;
                if (free >= wanted && LiveAllocationRange(image, bitmap, base + j + 1 - wanted, wanted)) {
                    *lcn = base + j + 1 - wanted;
                    *count = wanted;
                    return 1;
                }
                continue;
            }
            if (free > *count && free < wanted && LiveAllocationRange(image, bitmap, base + j - free, free)) {
                *lcn = base + j - free;
                *count = free;
            }
            free = 0;
        }
    }
    return 1;
}

/* Leave an eighth of the volume after $MFT for its growth, the zone
 * other NTFS drivers keep by default. $MFT can describe only the runs
 * that fit in its first sector, so other files must not split it.
 * The disk bitmap stays unchanged and allocations can use this space
 * when there are no free runs elsewhere. */
static struct DataRun MFTSpace(const struct NTFSLogImage *image, const struct DataStream *mft)
{
    const struct DataRun *tail = &mft->runs[mft->count - 1];
    struct DataRun space = { .lcn = tail->lcn + tail->clusters, .clusters = image->geometry.clusters / 8 };

    if (space.lcn >= image->geometry.clusters)
        space.clusters = 0;
    else if (space.clusters > image->geometry.clusters - space.lcn)
        space.clusters = image->geometry.clusters - space.lcn;
    return space;
}

static enum NTFSNativeResize ResizeAllocation(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                              struct NTFSNativeAllocation *plan, uint64_t clusters,
                                              const struct NTFSNativeBitmaps *reserved, uint64_t reference)
{
    struct NTFSNativeDataRun *runs = plan->extended_runs ? plan->extended_runs : plan->runs;
    unsigned limit = plan->extended_runs ? NTFS_NATIVE_FILE_RUNS : NTFS_NATIVE_DATA_RUNS;
    const unsigned cluster = image->geometry.cluster_bytes, window = cluster * 8;
    const struct DataRun mft_space = MFTSpace(image, &image->mft);

    if (clusters > image->geometry.clusters)
        return NTFS_NATIVE_RESIZE_NO_SPACE;
    while (clusters > plan->clusters) {
        const struct NTFSNativeDataRun *last = plan->count ? &runs[plan->count - 1] : NULL;
        uint64_t add = clusters - plan->clusters, lcn = last ? last->lcn + last->clusters : 0;
        int adjacent = last && LiveAllocationRange(image, bitmap, lcn, add) &&
            lcn / window == last->lcn / window &&
            !ReservedClusters(reserved, reference, window, lcn, add);
        int available = adjacent ? AllocationBits(image, bitmap, lcn, add, 0) : 0;
        int use_mft_space = mft_space.clusters && lcn < mft_space.lcn + mft_space.clusters &&
            mft_space.lcn < lcn + add;

        if (available < 0)
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
        if (!available || (use_mft_space && plan->count + 1 < limit)) {
            uint64_t preferred, found;

            if (plan->count == limit) {
                /* Without another run the request can only fail. Say
                 * so plainly when the volume could not hold it anyway. */
                int64_t left = PlannedFreeClusters(image, bitmap, plan, add, reserved, reference);

                return left >= 0 && (uint64_t)left < add ? NTFS_NATIVE_RESIZE_NO_SPACE :
                    NTFS_NATIVE_RESIZE_UNSUPPORTED;
            }
            if (!ChooseAllocation(image, bitmap, plan, add, reserved, reference,
                                  mft_space.clusters ? &mft_space : NULL, &preferred, &found)) {
                if (!available)
                    return NTFS_NATIVE_RESIZE_UNSUPPORTED;
                found = 0;
            }
            if (found == add || !available) {
                if (mft_space.clusters && found < add && (!found || add <= window || plan->count + 1 == limit)) {
                    uint64_t fallback, space;

                    if (!ChooseAllocation(image, bitmap, plan, add, reserved, reference, NULL, &fallback, &space))
                        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
                    if (space > found) {
                        preferred = fallback;
                        found = space;
                    }
                }
                if (!found)
                    return NTFS_NATIVE_RESIZE_NO_SPACE;
                lcn = preferred;
                add = found;
            }
        }
        if (!AppendAllocationRun(plan, lcn, add, window))
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    }
    while (clusters < plan->clusters) {
        struct NTFSNativeDataRun *last = &runs[plan->count - 1];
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
    const struct NTFSNativeDataRun *before = NTFSNativeRunList(old), *after = NTFSNativeRunList(next);
    uint64_t left = old->clusters < next->clusters ? old->clusters : next->clusters;
    unsigned i;

    for (i = 0; left; ++i) {
        const struct NTFSNativeDataRun *a = &before[i], *b = &after[i];
        uint64_t keep = a->clusters < left ? a->clusters : left;

        if (a->lcn != b->lcn || b->clusters < keep || (left > keep && b->clusters != keep) ||
            AllocationBits(image, bitmap, a->lcn, keep, 1) != 1)
            return 0;
        left -= keep;
    }
    return 1;
}

/* The unnamed $DATA of $MFT, mapped entirely by record zero. */
static const uint8_t *MftData(const uint8_t *record, unsigned *bytes)
{
    const uint8_t *data = NULL;
    unsigned first, used, pos, len;

    if (!FileBounds(record, &first, &used) || !(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE) ||
        NTFSGet64(record + 32))
        return NULL;
    for (pos = first; (len = AttributeSize(record + pos, used - pos)) != 0; pos += len) {
        const uint8_t *attr = record + pos;

        if (NTFSGet32(attr) == ATTRIBUTE_LIST)
            return NULL;
        if (NTFSGet32(attr) != ATTRIBUTE_DATA || attr[9])
            continue;
        if (data || NTFSGet16(attr + 12))
            return NULL;
        data = attr;
        *bytes = len;
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX ? data : NULL;
}

/* Windows can extend EOF without initializing the new bytes. The
 * allocation proof still needs a complete plain, non-sparse run list. */
static int RecoveryAllocation(const struct NTFSLogImage *image, const uint8_t *record, int mft,
                              struct DataStream *runs, struct NTFSNativeAllocation *plan)
{
    unsigned length, i;
    const uint8_t *attr = mft ? MftData(record, &length) : AllocationData(NULL, record, &length);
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
    int mft; /* CheckMftGrowth has checked the ranges */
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
        if (!(bitmap->mft ? BitmapRangeChange : VolumeBitmapRange)(bitmap->image, bitmap->stream, bitmap->reference,
                                                                   lcn, clusters, allocated, &change) ||
            !bitmap->logged(bitmap->context, change.at, change.bit, change.count) ||
            AllocationBits(bitmap->image, bitmap->stream, lcn, clusters, allocated) != 1)
            return 0;
        keep = 0;
    }
    return 1;
}

/* $MFT only grows. Its runs cannot overlap one another, and the
 * clusters Windows added must lie clear of the boot area, $LogFile and
 * the other system streams. The log must allocate them. */
static int CheckMftGrowth(const struct NTFSLogImage *updated, const struct DataStream *bitmap,
                          const struct NTFSNativeAllocation *old, const struct NTFSNativeAllocation *next)
{
    const uint64_t cluster = updated->geometry.cluster_bytes;
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(next);
    uint64_t vcn = 0;
    unsigned i, j;

    if (next->clusters < old->clusters)
        return 0;
    for (i = 0; i < next->count; ++i) {
        const struct NTFSNativeDataRun *run = &runs[i];

        if (!run->lcn || run->lcn < bitmap->boot_clusters || run->lcn >= updated->geometry.clusters ||
            run->clusters > updated->geometry.clusters - run->lcn)
            return 0;
        for (j = 0; j < i; ++j)
            if (run->lcn < runs[j].lcn + runs[j].clusters && runs[j].lcn < run->lcn + run->clusters)
                return 0;
        if (vcn + run->clusters > old->clusters &&
            (OverlapsStream(updated, &updated->log, run->lcn * cluster, run->clusters * cluster) ||
             !MetadataClear(updated, GUARD_STABLE, run->lcn * cluster, run->clusters * cluster)))
            return 0;
        vcn += run->clusters;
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
    int mft = !vbo, ok = 0;

    if (!stream)
        return 0;
    bitmap.mft = mft;
    if (ReadStream(updated, &updated->mft, vbo, after, sizeof(after)) &&
        NTFSDecodeRecord(after, sizeof(after), "FILE") == NTFS_RECORD_OK &&
        RecoveryAllocation(updated, before, mft, stream, &old) &&
        RecoveryAllocation(updated, after, mft, stream, &next) &&
        LoadVolumeBitmap(updated, stream, &bitmap.reference) &&
        (mft ? CheckMftGrowth(updated, stream, &old, &next) :
         CheckAllocationRuns(updated, stream, &old) && CheckAllocationRuns(updated, stream, &next))) {
        keep = old.clusters < next.clusters ? old.clusters : next.clusters;
        ok = CheckAllocationPrefix(updated, stream, &old, &next) &&
            CheckReplayAllocationTail(&bitmap, &old, keep, 0) &&
            CheckReplayAllocationTail(&bitmap, &next, keep, 1);
    }
    free(stream);
    return ok;
}

static int AppendNativeBitmap(struct NTFSNativeBitmaps *changes, const struct NTFSNativeBitmap *map)
{
    unsigned index = changes->count;

    if (index == NTFS_NATIVE_BITMAPS)
        return 0;
    if (index < NTFS_NATIVE_BITMAPS_LOCAL) {
        changes->maps[index] = *map;
    } else {
        index -= NTFS_NATIVE_BITMAPS_LOCAL;
        if (index == changes->extra_capacity) {
            const unsigned limit = NTFS_NATIVE_BITMAPS - NTFS_NATIVE_BITMAPS_LOCAL;
            unsigned capacity = changes->extra_capacity ? 2 * changes->extra_capacity : NTFS_NATIVE_BITMAPS_LOCAL;
            struct NTFSNativeBitmap *extra;

            if (capacity > limit)
                capacity = limit;
            extra = realloc(changes->extra, capacity * sizeof(*extra));
            if (!extra)
                return 0;
            changes->extra = extra;
            changes->extra_capacity = capacity;
        }
        changes->extra[index] = *map;
    }
    ++changes->count;
    return 1;
}

static int ChangeAllocationTail(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                                 uint64_t reference, const struct NTFSNativeAllocation *plan, uint64_t keep,
                                 int allocate, struct NTFSNativeBitmaps *changes)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    unsigned i;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &runs[i];
        struct NTFSNativeBitmap map;

        if (keep >= run->clusters) {
            keep -= run->clusters;
            continue;
        }
        if (!VolumeBitmapRange(image, bitmap, reference, run->lcn + keep, run->clusters - keep, allocate, &map) ||
            !AppendNativeBitmap(changes, &map))
            return 0;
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

static unsigned EncodeAllocationRun(uint8_t *bytes, unsigned capacity,
                                    uint64_t lcn, uint64_t clusters, uint64_t previous)
{
    uint64_t delta = lcn - previous;
    unsigned count_bytes = PositiveRunWidth(clusters);
    unsigned delta_bytes = lcn ? PositiveRunWidth(lcn < previous ? ~delta : delta) : 0;
    unsigned pos = 0, n;

    if (1 + count_bytes + delta_bytes > capacity)
        return 0;
    bytes[pos++] = count_bytes | (delta_bytes << 4);
    for (n = 0; n < count_bytes; ++n)
        bytes[pos++] = clusters >> (8 * n);
    for (n = 0; n < delta_bytes; ++n)
        bytes[pos++] = delta >> (8 * n);
    return pos;
}

static unsigned EncodeAllocationRuns(uint8_t *bytes, unsigned capacity, const struct NTFSNativeAllocation *plan,
                                     uint64_t skip, uint64_t end)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    uint64_t previous = 0, left;
    unsigned pos = 0, i;

    if (skip > end)
        return 0;
    left = end - skip;
    for (i = 0; i < plan->count && left; ++i) {
        const struct NTFSNativeDataRun *run = &runs[i];
        uint64_t lcn, length;
        unsigned used;

        if (skip >= run->clusters) {
            skip -= run->clusters;
            continue;
        }
        lcn = run->lcn + skip;
        length = run->clusters - skip;
        if (length > left)
            length = left;
        used = EncodeAllocationRun(bytes + pos, capacity - pos - 1, lcn, length, previous);
        skip = 0;

        if (!used)
            return 0;
        pos += used;
        left -= length;
        previous = lcn;
    }
    if (left)
        return 0;
    bytes[pos++] = 0;
    return pos;
}

static int ReplacePlainAttribute(uint8_t *record, unsigned at, unsigned old_bytes,
                                 unsigned cluster, uint64_t first, uint64_t clusters, uint64_t size,
                                 const uint8_t *runs, unsigned run_bytes)
{
    uint8_t *attr = record + at;
    unsigned used = NTFSGet32(record + 24), len = run_bytes ? (64 + run_bytes + 7u) & ~7u : 24;
    uint16_t instance = NTFSGet16(attr + 14);
    uint32_t type = NTFSGet32(attr);

    if (len > FILE_RECORD_BYTES - (used - old_bytes))
        return 0;
    memmove(attr + len, attr + old_bytes, used - at - old_bytes);
    memset(attr, 0, len);
    NTFSPut32(attr, type);
    NTFSPut32(attr + 4, len);
    NTFSPut16(attr + 14, instance);
    NTFSPut32(record + 24, used - old_bytes + len);
    if (len < old_bytes)
        memset(record + used - old_bytes + len, 0, old_bytes - len);
    if (!run_bytes) {
        NTFSPut16(attr + 20, 24);
        return 1;
    }
    attr[8] = 1;
    NTFSPut64(attr + 16, first);
    NTFSPut64(attr + 24, clusters - 1);
    NTFSPut16(attr + 32, 64);
    if (!first) {
        NTFSPut64(attr + 40, clusters * cluster);
        NTFSPut64(attr + 48, size);
        NTFSPut64(attr + 56, size);
    }
    memcpy(attr + 64, runs, run_bytes);
    return 1;
}

static int ReplaceAllocationAttribute(uint8_t *record, unsigned at, unsigned old_bytes,
                                      const struct NTFSNativeAllocation *plan, unsigned cluster, uint64_t first)
{
    uint8_t runs[FILE_RECORD_BYTES - 64];
    unsigned run_bytes = plan->clusters ? EncodeAllocationRuns(runs, sizeof(runs), plan, first, plan->clusters) : 0;

    if (plan->clusters && !run_bytes)
        return 0;

    return ReplacePlainAttribute(record, at, old_bytes, cluster, first, plan->clusters, plan->size, runs, run_bytes);
}

static int AllocationsDisjoint(const struct NTFSNativeAllocation *first, const struct NTFSNativeAllocation *second)
{
    const struct NTFSNativeDataRun *a = NTFSNativeRunList(first), *b = NTFSNativeRunList(second);
    unsigned i, j;

    for (i = 0; i < first->count; ++i)
        for (j = 0; j < second->count; ++j)
            if (a[i].lcn && b[j].lcn && a[i].lcn < b[j].lcn + b[j].clusters && b[j].lcn < a[i].lcn + a[i].clusters)
                return 0;
    return 1;
}

/* Stage a nonresident list in free clusters before publishing its FILE
 * record. The old value remains available until the transaction commits. */
static enum NTFSNativeResize StoreResizedList(const struct NTFSLogImage *image, uint8_t *file,
                             unsigned at, unsigned old_bytes, const uint8_t *value, unsigned size,
                             const struct NTFSNativeAllocation *data, const struct NTFSNativeAllocation *old,
                             const struct DataStream *bitmap, uint64_t bitmap_ref, struct NTFSNativeBitmaps *changes,
                             struct NTFSNativeResizeIndexes *indexes, const uint8_t *logged_after)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    unsigned used = NTFSGet32(file + 24), length = (24 + size + 7u) & ~7u;
    uint8_t *attr = file + at;

    if (length <= FILE_RECORD_BYTES - (used - old_bytes)) {
        uint16_t instance = NTFSGet16(attr + 14);

        memmove(attr + length, attr + old_bytes, used - at - old_bytes);
        memset(attr, 0, length);
        if (length < old_bytes)
            memset(file + used - old_bytes + length, 0, old_bytes - length);
        NTFSPut32(file + 24, used - old_bytes + length);
        NTFSPut32(attr, ATTRIBUTE_LIST);
        NTFSPut32(attr + 4, length);
        NTFSPut16(attr + 14, instance);
        NTFSPut32(attr + 16, size);
        NTFSPut16(attr + 20, 24);
        memcpy(attr + 24, value, size);
    } else {
        const uint64_t clusters = (size + cluster - 1) / cluster;
        struct NTFSNativeListReplacement *replacement = calloc(1, sizeof(*replacement) + size);
        struct NTFSNativeAllocation *plan;

        if (!replacement)
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
        indexes->replacement_list = replacement;
        plan = &replacement->allocation;
        memcpy(replacement->value, value, size);
        if (logged_after) {
            struct DataList saved = {0};
            struct DataStream *stream = malloc(sizeof(*stream));
            uint8_t *storage = NULL;
            const uint8_t *saved_value = NULL;
            unsigned ignored, saved_bytes;
            int match;

            if (stream && FindAllocationData(logged_after, &ignored, &saved, 0) && saved.attr && saved.attr[8] &&
                DescribeAllocatedStream(image, saved.attr, saved.attr_bytes, plan))
                saved_value = ReadAttributeList(image, saved.attr, saved.attr_bytes, stream, &storage, &saved_bytes);
            match = saved_value && saved_bytes == size && !memcmp(value, saved_value, size);
            free(storage);
            free(stream);
            if (!match)
                return NTFS_NATIVE_RESIZE_UNSUPPORTED;
        } else {
            enum NTFSNativeResize result = ResizeAllocation(image, bitmap, plan, clusters, changes, bitmap_ref);

            if (result != NTFS_NATIVE_RESIZE_COMPLETE)
                return result;
        }
        plan->size = size;
        if (plan->clusters != clusters || !CheckAllocationRuns(image, bitmap, plan) ||
            !AllocationsDisjoint(plan, data) || !AllocationsDisjoint(plan, old) ||
            !ReplaceAllocationAttribute(file, at, old_bytes, plan, cluster, 0) ||
            !ChangeAllocationTail(image, bitmap, bitmap_ref, plan, 0, 1, changes))
            return NTFS_NATIVE_RESIZE_UNSUPPORTED;
        indexes->list_cluster_delta += (int64_t)plan->clusters;
    }
    if (!ChangeAllocationTail(image, bitmap, bitmap_ref, old, 0, 0, changes))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    indexes->list_cluster_delta -= (int64_t)old->clusters;
    return NTFS_NATIVE_RESIZE_COMPLETE;
}

static struct NTFSNativeResizeExtent *ResizeDataExtent(const struct NTFSLogImage *image,
                                      struct NTFSNativeResizeIndexes *indexes, unsigned slot,
                                      uint64_t reference, const uint8_t *record, int replay)
{
    struct NTFSNativeResizeExtent *extent;
    unsigned i, first, used;
    uint64_t number = reference & NTFS_REFERENCE_RECORD;

    if (slot == NTFS_NATIVE_NAME_EDITS || number < 16 || number > UINT32_MAX ||
        (indexes->name_extent && (indexes->name_extent->reference & NTFS_REFERENCE_RECORD) == number))
        return NULL;
    for (i = 0; i < slot; ++i)
        if ((indexes->data_extents[i]->reference & NTFS_REFERENCE_RECORD) == number)
            return NULL;
    if (replay) {
        if (slot >= indexes->data_extent_count || indexes->data_extents[slot]->reference != reference)
            return NULL;
        extent = indexes->data_extents[slot];
    } else {
        if (!(extent = malloc(sizeof(*extent))))
            return NULL;
        indexes->data_extents[indexes->data_extent_count++] = extent;
        extent->reference = reference;
        if (record)
            memcpy(extent->before, record, FILE_RECORD_BYTES);
        else if (!ReadFileRecord(image, reference, extent->before, &first, &used))
            return NULL;
    }
    memcpy(extent->after, extent->before, FILE_RECORD_BYTES);
    return extent;
}

static int RemoveListedData(const uint8_t *list, unsigned bytes, const uint8_t *entry,
                            struct NTFSNativeResizeExtent *extent, uint64_t base)
{
    unsigned first, used, at, length, attr_bytes;
    const uint8_t *attr;
    uint16_t sequence;
    struct NTFSLogPatch patch = { .operation = NTFS_LOG_DELETE_ATTRIBUTE };

    if (!FileBounds(extent->before, &first, &used) ||
        !FileRecordNumberMatches(extent->before, extent->reference & NTFS_REFERENCE_RECORD) ||
        NTFSGet16(extent->before + 22) != NTFS_RECORD_IN_USE || NTFSGet16(extent->before + 18) ||
        NTFSGet64(extent->before + 32) != base ||
        !(attr = FindListExtent(extent->before, first, used, entry, &attr_bytes)))
        return 0;
    for (at = 0; at < bytes; at += length) {
        uint64_t owner;

        length = AttributeListEntrySize(list + at, bytes - at);
        if (!length)
            return 0;
        owner = NTFSGet64(list + at + 16);
        if ((owner & NTFS_REFERENCE_RECORD) == (extent->reference & NTFS_REFERENCE_RECORD) &&
            (owner != extent->reference || !FindListExtent(extent->before, first, used, list + at, &attr_bytes)))
            return 0;
    }
    patch.record_offset = attr - extent->before;
    if (!NTFSLogPatchFile(extent->after, FILE_RECORD_BYTES, &patch))
        return 0;
    if (NTFSGet32(extent->after + first) == UINT32_MAX) {
        sequence = NTFSGet16(extent->before + 16);
        NTFSPut16(extent->after + 16, sequence == UINT16_MAX ? 1 : sequence + 1);
        NTFSPut16(extent->after + 22, 0);
        NTFSPut64(extent->after + 32, 0);
        memset(extent->after + first, 0, FILE_RECORD_BYTES - first);
        NTFSPut32(extent->after + first, UINT32_MAX);
        NTFSPut32(extent->after + 24, first + 8);
    }
    return 1;
}

/* Remove every continuation beyond the new EOF, retaining unrelated
 * attributes in those records. The last retained extent may also shrink. */
static enum NTFSNativeResize RetireDataExtents(const struct NTFSLogImage *image, const uint8_t *before, uint8_t *file,
                             uint64_t reference, unsigned data_at, unsigned data_bytes,
                             const struct NTFSNativeAllocation *old, const struct NTFSNativeAllocation *plan,
                             const struct DataStream *bitmap, uint64_t bitmap_ref, struct NTFSNativeBitmaps *changes,
                             struct NTFSNativeResizeIndexes *indexes, const uint8_t *logged_after)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    struct DataList source = {0};
    struct NTFSNativeAllocation allocation = {0};
    struct DataStream *stream = NULL;
    uint8_t *storage = NULL, *value = NULL;
    const uint8_t *list, *retained = NULL;
    uint64_t first_removed = UINT64_MAX, retained_vcn;
    unsigned ignored, at, bytes, length, size = 0, count = 0, i;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (!FindAllocationData(before, &ignored, &source, 0) || !source.attr ||
        !(stream = malloc(sizeof(*stream))))
        goto done;
    list = ReadAttributeList(image, source.attr, source.attr_bytes, stream, &storage, &bytes);
    if (!list || !(value = malloc(bytes)))
        goto done;
    for (at = 0; at < bytes; at += length) {
        const uint8_t *entry = list + at;

        length = AttributeListEntrySize(entry, bytes - at);
        if (!length)
            goto done;
        if (NTFSGet32(entry) == ATTRIBUTE_DATA && !entry[6]) {
            uint64_t vcn = NTFSGet64(entry + 8);

            if (vcn && vcn >= plan->clusters) {
                struct NTFSNativeResizeExtent *extent = ResizeDataExtent(image, indexes, count, NTFSGet64(entry + 16),
                                                                         NULL, logged_after != NULL);
                if (!extent || !RemoveListedData(list, bytes, entry, extent, reference))
                    goto done;
                if (!count)
                    first_removed = vcn;
                ++count;
                continue;
            }
            retained = entry;
        }
        memcpy(value + size, entry, length);
        size += length;
    }
    if (!count || !retained)
        goto done;
    retained_vcn = NTFSGet64(retained + 8);
    if (!retained_vcn) {
        if (!ReplaceAllocationAttribute(file, data_at, data_bytes, plan, cluster, 0))
            goto done;
    } else {
        if (plan->clusters != first_removed) {
            struct NTFSNativeResizeExtent *extent = ResizeDataExtent(image, indexes, count, NTFSGet64(retained + 16),
                                                                     NULL, logged_after != NULL);
            const uint8_t *attr;
            unsigned first, used, len;

            if (!extent || !FileBounds(extent->before, &first, &used) ||
                !(attr = FindListExtent(extent->before, first, used, retained, &len)) ||
                !ReplaceAllocationAttribute(extent->after, attr - extent->before, len, plan, cluster, retained_vcn))
                goto done;
            ++count;
        }
        NTFSPut64(file + data_at + 40, plan->clusters * cluster);
        NTFSPut64(file + data_at + 48, plan->size);
        NTFSPut64(file + data_at + 56, plan->size);
    }
    if (count != indexes->data_extent_count)
        goto done;
    if (source.attr[8] &&
        (!DescribeAllocatedStream(image, source.attr, source.attr_bytes, &allocation) ||
         !CheckAllocationRuns(image, bitmap, &allocation) || !AllocationsDisjoint(old, &allocation)))
        goto done;
    at = source.attr - before;
    if (source.attr[8] && !memcmp(list, value, size) &&
        ((24 + size + 7u) & ~7u) > FILE_RECORD_BYTES - (NTFSGet32(file + 24) - source.attr_bytes)) {
        /* A shorter trailing list needs no allocation, even on a full disk. */
        NTFSPut64(file + at + 48, size);
        NTFSPut64(file + at + 56, size);
    } else {
        result = StoreResizedList(image, file, at, source.attr_bytes, value, size, old,
                                  &allocation, bitmap, bitmap_ref, changes, indexes, logged_after);
        if (result != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    }
    for (i = 0; i < count; ++i) {
        const struct NTFSNativeResizeExtent *extent = indexes->data_extents[i];
        struct NTFSNativeBitmap map;

        if (NTFSGet16(extent->after + 22) & NTFS_RECORD_IN_USE)
            continue;
        if (!DescribeRecordBitmap(image, extent->reference & NTFS_REFERENCE_RECORD, &map) ||
            !AppendNativeBitmap(changes, &map))
            goto done;
    }
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(value);
    free(storage);
    free(stream);
    return result;
}

static int FreeCreateRecord(const uint8_t *record, uint64_t number);
static enum NTFSNativeCreate FindFreeRecord(const struct NTFSLogImage *image, uint8_t *record, uint64_t *id);

static unsigned WriteListEntry(uint8_t *entry, uint32_t type, uint64_t vcn, uint64_t reference,
                               uint16_t instance, const uint8_t *name, unsigned name_bytes)
{
    unsigned length = (ATTRIBUTE_LIST_ENTRY_BYTES + name_bytes + 7u) & ~7u;

    memset(entry, 0, length);
    NTFSPut32(entry, type);
    NTFSPut16(entry + 4, length);
    entry[6] = name_bytes / 2;
    entry[7] = ATTRIBUTE_LIST_ENTRY_BYTES;
    NTFSPut64(entry + 8, vcn);
    NTFSPut64(entry + 16, reference);
    NTFSPut16(entry + 24, instance);
    if (name_bytes)
        memcpy(entry + ATTRIBUTE_LIST_ENTRY_BYTES, name, name_bytes);
    return length;
}

/* Before inserting the first list attribute, list every existing
 * attribute in the same order as it appears in the base record. */
static int ListBaseAttributes(const uint8_t *record, uint8_t *value, uint64_t reference,
                              unsigned *list_at, unsigned *data_end, unsigned *size)
{
    unsigned first, used, at, length;

    if (!FileBounds(record, &first, &used))
        return 0;
    for (at = first; (length = AttributeSize(record + at, used - at)) != 0; at += length) {
        const uint8_t *attr = record + at;
        unsigned name_bytes = 2u * attr[9], name_at = NTFSGet16(attr + 10);
        uint32_t type = NTFSGet32(attr);

        if (name_bytes && (name_at < (attr[8] ? 64u : 24u) ||
                           name_at > length || name_bytes > length - name_at))
            return 0;
        if (!*list_at && type > ATTRIBUTE_LIST)
            *list_at = at;
        *size += WriteListEntry(value + *size, type, attr[8] ? NTFSGet64(attr + 16) : 0,
                               reference, NTFSGet16(attr + 14), name_bytes ? attr + name_at : NULL, name_bytes);
        if (type == ATTRIBUTE_DATA && !name_bytes)
            *data_end = *size;
    }
    return *list_at && *data_end && used - at >= 4 && NTFSGet32(record + at) == UINT32_MAX;
}

static int SplitDataMapping(uint8_t *file, unsigned at, unsigned bytes, unsigned list_reserve,
                            const struct NTFSNativeAllocation *plan, unsigned cluster, uint64_t *split)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(plan);
    unsigned room = FILE_RECORD_BYTES - NTFSGet32(file + 24) + bytes;
    uint8_t encoded[FILE_RECORD_BYTES - 64];
    uint64_t end = plan->clusters;
    unsigned i = plan->count;

    if (room < 72 + list_reserve)
        return 0;
    room = ((room - list_reserve) & ~7u) - 64;
    while (i && end - runs[i - 1].clusters >= plan->old_clusters)
        end -= runs[--i].clusters;
    *split = plan->old_clusters;
    while (*split) {
        unsigned length = EncodeAllocationRuns(encoded, room, plan, 0, *split);

        if (length) {
            if (!ReplacePlainAttribute(file, at, bytes, cluster, 0, *split, plan->size, encoded, length))
                return 0;
            NTFSPut64(file + at + 40, plan->clusters * cluster);
            return 1;
        }
        if (!i)
            break;
        end -= runs[--i].clusters;
        *split = end;
    }
    return 0;
}

static enum NTFSNativeResize AddDataExtent(const struct NTFSLogImage *image, const uint8_t *before, uint8_t *file,
                            uint64_t reference, unsigned at, unsigned bytes, int listed, const struct NTFSNativeAllocation *plan,
                            const struct DataStream *bitmap, uint64_t bitmap_ref, struct NTFSNativeBitmaps *changes,
                            struct NTFSNativeResizeIndexes *indexes, const uint8_t *logged_after, uint64_t saved_split)
{
    struct DataList source = {0};
    struct NTFSNativeAllocation old_list = {0};
    struct NTFSNativeResizeExtent *extension = indexes->data_extents[0];
    struct DataStream *stream = NULL;
    uint8_t *storage = NULL, *value = NULL, *record;
    unsigned size = 0, list_at = 0, data_end = 0, ignored, list_bytes;
    const unsigned entry_bytes = (ATTRIBUTE_LIST_ENTRY_BYTES + 7u) & ~7u;
    uint64_t split, number;
    uint16_t sequence;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    /* Listed DATA requires a base record with the record number in its
     * header. Shorter legacy headers can still use the single-record path. */
    if (NTFSGet16(before + 4) < 48 || !FindAllocationData(before, &ignored, &source, 0))
        return result;
    if (source.attr) {
        const uint8_t *list;
        unsigned pos, length;

        stream = malloc(sizeof(*stream));
        if (!stream || !(list = ReadAttributeList(image, source.attr, source.attr_bytes, stream, &storage, &size)) ||
            size > ATTRIBUTE_LIST_MAX_BYTES - entry_bytes ||
            !(value = malloc(size + entry_bytes)))
            goto done;
        memcpy(value, list, size);
        for (pos = 0; pos < size; pos += length) {
            const uint8_t *entry = value + pos;

            length = AttributeListEntrySize(entry, size - pos);
            if (!length)
                goto done;
            if (NTFSGet32(entry) == ATTRIBUTE_DATA && !entry[6])
                data_end = pos + length;
        }
        if (!data_end || (source.attr[8] &&
            (!DescribeAllocatedStream(image, source.attr, source.attr_bytes, &old_list) ||
             !CheckAllocationRuns(image, bitmap, &old_list) || !AllocationsDisjoint(plan, &old_list))))
            goto done;
        list_at = source.attr - before;
    } else {
        value = malloc(2 * FILE_RECORD_BYTES);
        if (!value || !ListBaseAttributes(before, value, reference, &list_at, &data_end, &size))
            goto done;
    }
    list_bytes = source.attr_bytes > 72 ? source.attr_bytes : 72;
    if (listed) {
        /* The previous continuation already ends at the old EOF. Keep
         * its record and every earlier mapping-pairs array untouched. */
        split = plan->old_clusters;
    } else if (!SplitDataMapping(file, at, bytes, list_bytes - source.attr_bytes, plan,
                                 image->geometry.cluster_bytes, &split)) {
        /* The base record has no room for the list and a first mapping. */
        result = NTFS_NATIVE_RESIZE_NO_SPACE;
        goto done;
    }
    if (logged_after && split != saved_split)
        goto done;
    if (!logged_after) {
        enum NTFSNativeCreate found;

        if (!extension) {
            extension = calloc(1, sizeof(*extension));
            if (!extension)
                goto done;
            indexes->data_extents[indexes->data_extent_count++] = extension;
        }
        found = FindFreeRecord(image, extension->before, &number);
        if (found != NTFS_NATIVE_CREATE_COMPLETE) {
            if (found == NTFS_NATIVE_CREATE_MFT_FULL)
                result = NTFS_NATIVE_RESIZE_MFT_FULL;
            else if (found == NTFS_NATIVE_CREATE_NO_SPACE)
                result = NTFS_NATIVE_RESIZE_NO_SPACE;
            goto done;
        }
    } else {
        if (!extension)
            goto done;
        number = extension->reference & NTFS_REFERENCE_RECORD;
        if (number < 24 || number > UINT32_MAX || !FreeCreateRecord(extension->before, number))
            goto done;
    }
    sequence = NTFSGet16(extension->before + 16) + 1;
    if (!sequence)
        sequence = 1;
    if (logged_after && (extension->reference >> 48) != sequence)
        goto done;
    extension->reference = number | (uint64_t)sequence << 48;

    record = extension->after;
    memset(record, 0, FILE_RECORD_BYTES);
    memcpy(record, "FILE", 4);
    NTFSPut16(record + 4, 48);
    NTFSPut16(record + 6, 3);
    NTFSPut16(record + 16, sequence);
    NTFSPut16(record + 20, 56);
    NTFSPut16(record + 22, NTFS_RECORD_IN_USE);
    NTFSPut32(record + 24, 88);
    NTFSPut32(record + 28, FILE_RECORD_BYTES);
    NTFSPut64(record + 32, reference);
    NTFSPut16(record + 40, 1);
    NTFSPut32(record + 44, number);
    if (!memcmp(extension->before, "FILE", 4))
        NTFSPut16(record + 48, NTFSGet16(extension->before + NTFSGet16(extension->before + 4)));
    NTFSPut32(record + 56, ATTRIBUTE_DATA);
    NTFSPut32(record + 60, 24);
    NTFSPut32(record + 80, UINT32_MAX);
    if (!ReplaceAllocationAttribute(record, 56, 24, plan, image->geometry.cluster_bytes, split))
        goto done;

    memmove(value + data_end + entry_bytes, value + data_end, size - data_end);
    WriteListEntry(value + data_end, ATTRIBUTE_DATA, split, extension->reference, 0, NULL, 0);
    list_bytes = source.attr_bytes;
    if (!list_bytes) {
        unsigned used = NTFSGet32(file + 24);
        uint16_t instance = NTFSGet16(file + 40);

        if (instance == UINT16_MAX)
            goto done;
        list_bytes = 24;
        memmove(file + list_at + list_bytes, file + list_at, used - list_at);
        memset(file + list_at, 0, list_bytes);
        NTFSPut32(file + list_at, ATTRIBUTE_LIST);
        NTFSPut32(file + list_at + 4, list_bytes);
        NTFSPut16(file + list_at + 14, instance);
        NTFSPut16(file + 40, instance + 1);
        NTFSPut32(file + 24, used + list_bytes);
    }
    {
        struct NTFSNativeBitmap map;

        if (!DescribeRecordBitmap(image, number, &map))
            goto done;
        map.allocate = 1;
        if (!AppendNativeBitmap(changes, &map))
            goto done;
    }
    result = StoreResizedList(image, file, list_at, list_bytes, value, size + entry_bytes, plan, &old_list,
                              bitmap, bitmap_ref, changes, indexes, logged_after);
done:
    free(value);
    free(storage);
    free(stream);
    return result;
}

/* The valid length is in the base extent of the unnamed data stream. */
static int StoreDataValid(uint8_t *file, uint64_t valid)
{
    unsigned first, used, pos, size;

    if (!FileBounds(file, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(file + pos, used - pos)) != 0; pos += size) {
        uint8_t *attr = file + pos;

        if (NTFSGet32(attr) != ATTRIBUTE_DATA || attr[9])
            continue;
        if (!attr[8])
            return 1;
        if (NTFSGet64(attr + 16) || valid > NTFSGet64(attr + 48))
            return 0;
        NTFSPut64(attr + 56, valid);
        return 1;
    }
    return 0;
}

/* written is the end of the data a write stores, or zero. An extension
 * writes zeros from the old valid length to the end of its allocation.
 * A write inside the stream makes the bytes up to its end valid, and a
 * shrink keeps the old valid length below the new size. */
enum NTFSNativeResize NTFSLogImagePlanAllocation(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                uint64_t id, uint64_t size, uint64_t written,
                                                const uint8_t *logged_after, struct NTFSNativeAllocation *plan,
                                                struct NTFSNativeBitmaps *changes, struct NTFSNativeResizeIndexes *indexes)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    const uint8_t *before = edit->before[0];
    uint8_t *file = edit->after[0], previous_tail[FILE_RECORD_BYTES];
    struct NativeSizeNames names = {0};
    struct NTFSNativeResizeExtent *extension = indexes->data_extents[0];
    struct ListedDataTail tail = { .record = previous_tail }, saved_tail = { .record = file };
    unsigned attr_at, attr_bytes, files, first, i;
    uint64_t reference, bitmap_ref, clusters, valid;
    struct DataStream *bitmap = NULL;
    struct NTFSNativeAllocation old = {0};
    int retire, create = 0;
    int logged_create = logged_after && extension && !(NTFSGet16(extension->before + 22) & NTFS_RECORD_IN_USE);
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (!ReadNativeSizeNames(image, before, &names, indexes, 0) ||
        !NativeDataRecord(image, before, id, names.count))
        return result;
    indexes->allocation_runs = malloc(2 * NTFS_NATIVE_FILE_RUNS * sizeof(*indexes->allocation_runs));
    if (!indexes->allocation_runs)
        return result;
    old.extended_runs = indexes->allocation_runs;
    if (DescribeAllocation(image, before, &old, &attr_at, &attr_bytes)) {
        if (extension && !logged_create)
            return result;
    } else if (!DescribeListedAllocation(image, before, &old, &attr_at, &attr_bytes, &tail,
                                         logged_after ? indexes : NULL, 0)) {
        return result;
    }
    *plan = (struct NTFSNativeAllocation){ .extended_runs = old.extended_runs + NTFS_NATIVE_FILE_RUNS };
    if (logged_after) {
        unsigned at, bytes;

        if (!DescribeAllocation(image, logged_after, plan, &at, &bytes)) {
            if (!extension || !DescribeListedAllocation(image, logged_after, plan, &at, &bytes, &saved_tail,
                                                        indexes, 1))
                return result;
        } else if (plan->resident_offset && (old.resident_offset || plan->size)) {
            return result;
        }
        size = plan->size;
    } else {
        plan->size = old.size;
        plan->clusters = old.clusters;
        plan->count = old.count;
        memcpy(plan->extended_runs, old.extended_runs, old.count * sizeof(*old.extended_runs));
    }
    if (size > INT64_MAX || (old.resident_offset && size <= old.size))
        return result;
    valid = size > old.size ? size : size < old.valid ? size : old.valid;
    if (written > valid && size == old.size && written <= size)
        valid = written;
    if (logged_after ? plan->valid != valid && !(size == old.size && plan->valid > old.valid &&
                                                 plan->valid <= size && !old.resident_offset) :
        written > valid)
        return result;
    reference = id | (uint64_t)NTFSGet16(before + 16) << 48;
    memcpy(file, before, FILE_RECORD_BYTES);
    clusters = (size + cluster - 1) / cluster;
    retire = tail.first_vcn && clusters <= tail.first_vcn;
    if (logged_after && !retire && tail.first_vcn &&
        (!extension || (!logged_create && saved_tail.first_vcn != tail.first_vcn)))
        return result;
    bitmap = malloc(sizeof(*bitmap));
    if (!bitmap || !LoadVolumeBitmap(image, bitmap, &bitmap_ref) || !CheckAllocationRuns(image, bitmap, &old))
        goto done;
    if (!logged_after) {
        result = ResizeAllocation(image, bitmap, plan, clusters, NULL, 0);
        if (result != NTFS_NATIVE_RESIZE_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    }
    plan->size = size;
    plan->resident_offset = old.resident_offset;
    plan->old_size = old.size;
    plan->old_clusters = old.clusters;
    plan->old_valid = old.valid;
    if (!logged_after)
        plan->valid = valid;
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

    if (tail.first_vcn && !retire) {
        uint8_t *record = previous_tail;

        if (!logged_create) {
            extension = ResizeDataExtent(image, indexes, 0, tail.reference, previous_tail, logged_after != NULL);
            if (!extension)
                goto done;
            record = extension->after;
        }
        create = !ReplaceAllocationAttribute(record, tail.offset, tail.bytes, plan, cluster, tail.first_vcn);
        NTFSPut64(file + attr_at + 40, clusters * cluster);
        NTFSPut64(file + attr_at + 48, size);
        NTFSPut64(file + attr_at + 56, size);
    } else if (!retire) {
        create = !ReplaceAllocationAttribute(file, attr_at, attr_bytes, plan, cluster, 0);
    }
    if (create && (old.resident_offset || !old.clusters || clusters <= old.clusters)) {
        /* Only an extension record could hold this mapping, and none
         * can be added here. The FILE record is out of space. */
        result = NTFS_NATIVE_RESIZE_NO_SPACE;
        goto done;
    }
    if (logged_after && (create != logged_create || (!retire && indexes->data_extent_count > 1)))
        goto done;

    /* Update name values before the attribute list moves them. Reserve
     * the directory FILE pages here and move their descriptors down
     * after the exact number of data extension records is known. */
    first = 1 + (indexes->name_extent != NULL);
    files = PrepareResizeDirectories(image, &names, id, indexes, first);
    if (!files || !PrepareResizeNameExtent(image, indexes) ||
        !DescribeLogFileRecord(image, &indexes->changes[0], before, id) ||
        !UpdateNativeNameSizes(edit, indexes, &names, reference,
                               indexes->name_extent ? FILE_RECORD_BYTES : attr_at, clusters * cluster, size))
        goto done;
    if (create) {
        if (logged_after && (!extension || saved_tail.reference != extension->reference))
            goto done;
        result = AddDataExtent(image, before, file, reference, attr_at, attr_bytes, tail.first_vcn != 0,
                               plan, bitmap, bitmap_ref, changes, indexes, logged_after, saved_tail.first_vcn);
    } else if (retire) {
        result = RetireDataExtents(image, before, file, reference, attr_at, attr_bytes, &old, plan,
                                   bitmap, bitmap_ref, changes, indexes, logged_after);
    } else {
        result = NTFS_NATIVE_RESIZE_COMPLETE;
    }
    if (result != NTFS_NATIVE_RESIZE_COMPLETE)
        goto done;
    result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
    if (files + indexes->data_extent_count + indexes->leaf_count > NTFS_NATIVE_RESIZE_PAGES ||
        !StoreDataValid(file, plan->valid))
        goto done;
    memmove(&indexes->changes[first + indexes->data_extent_count], &indexes->changes[first],
            (files - first) * sizeof(indexes->changes[0]));
    for (i = 0; i < indexes->data_extent_count; ++i) {
        const struct NTFSNativeResizeExtent *extent = indexes->data_extents[i];
        struct NTFSResidentWrite *change = &indexes->changes[first + i];

        if (!DescribeLogFileRecord(image, change, extent->before, extent->reference & NTFS_REFERENCE_RECORD))
            goto done;
        change->after_record = extent->after;
    }
    indexes->changes[0].after_record = file;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(bitmap);
    return result;
}

static const uint8_t *FindSparseResizeData(const uint8_t *record, unsigned *bytes, struct DataList *source)
{
    const uint8_t *data = FindAllocationData(record, bytes, source, ATTRIBUTE_SPARSE_DATA);

    source->data_flags = ATTRIBUTE_SPARSE_DATA;

    return data && data[8] && *bytes > 72 && !NTFSGet64(data + 16) &&
        NTFSGet16(data + 32) >= 72 && NTFSGet16(data + 32) < *bytes ? data : NULL;
}

int NTFSLogImageCanFillSparse(const uint8_t *record)
{
    unsigned bytes;

    struct DataList source = {0};

    return FindSparseResizeData(record, &bytes, &source) != NULL;
}

/* A sparse write fills holes, grows the stream or moves its valid
 * length, and never shrinks anything. Pure growth is a separate edit. */
int NTFSLogImageSparseFillEdit(const uint8_t *before, const uint8_t *after)
{
    unsigned bytes;
    struct DataList old_source = {0}, new_source = {0};
    const uint8_t *old = FindSparseResizeData(before, &bytes, &old_source);
    const uint8_t *next = FindSparseResizeData(after, &bytes, &new_source);

    return old && next && !old_source.attr == !new_source.attr &&
        NTFSGet64(next + 40) >= NTFSGet64(old + 40) && NTFSGet64(next + 48) >= NTFSGet64(old + 48) &&
        NTFSGet64(next + 56) >= NTFSGet64(old + 56) && NTFSGet64(next + 56) <= NTFSGet64(next + 48) &&
        NTFSGet64(next + 64) >= NTFSGet64(old + 64) &&
        (NTFSGet64(next + 64) != NTFSGet64(old + 64) || NTFSGet64(next + 56) != NTFSGet64(old + 56));
}

static uint64_t HoleClusters(const struct DataStream *map, uint64_t first, uint64_t end)
{
    uint64_t at = 0, holes = 0;
    unsigned i;

    for (i = 0; i < map->count && at < end; ++i) {
        uint64_t next = at + map->runs[i].clusters;
        uint64_t lo = at > first ? at : first, hi = next < end ? next : end;

        if (!map->runs[i].lcn && lo < hi)
            holes += hi - lo;
        at = next;
    }
    return holes;
}

/* Give the hole clusters in [first, end) the added clusters, in order. */
static int FillSparseMap(const struct DataStream *before, struct DataStream *after,
                         uint64_t first, uint64_t end, const struct NTFSNativeAllocation *added)
{
    const struct NTFSNativeDataRun *runs = NTFSNativeRunList(added);
    uint64_t at = 0, used = 0;
    unsigned i, j = 0;

    after->count = 0;
    after->size = before->size;
    for (i = 0; i < before->count; ++i) {
        const struct DataRun *run = &before->runs[i];
        uint64_t next = at + run->clusters;
        uint64_t lo = at > first ? at : first, hi = next < end ? next : end, left;

        if (run->lcn || lo >= hi) {
            if (!AppendDataRun(after, run->lcn, run->clusters))
                return 0;
            at = next;
            continue;
        }
        if (!AppendDataRun(after, 0, lo - at))
            return 0;
        for (left = hi - lo; left;) {
            uint64_t take;

            if (j == added->count)
                return 0;
            take = runs[j].clusters - used < left ? runs[j].clusters - used : left;
            if (!AppendDataRun(after, runs[j].lcn + used, take))
                return 0;
            used += take;
            left -= take;
            if (used == runs[j].clusters) {
                ++j;
                used = 0;
            }
        }
        if (!AppendDataRun(after, 0, next - hi))
            return 0;
        at = next;
    }
    return j == added->count && at >= end;
}

/* A write only gives hole clusters below the new valid length clusters
 * of their own. Compare both maps at each run boundary so replay can
 * recover the allocation. */
static int ReplaySparseFill(const struct NTFSLogImage *image, const struct DataStream *before,
                            const struct DataStream *after, uint64_t limit, struct NTFSNativeAllocation *added)
{
    uint64_t a = 0, b = 0, vcn = 0;
    unsigned i = 0, j = 0;

    while (i < before->count && j < after->count) {
        const struct DataRun *old = &before->runs[i], *next = &after->runs[j];
        uint64_t count = old->clusters - a, remaining = next->clusters - b;

        if (remaining < count)
            count = remaining;
        if (!old->lcn && next->lcn) {
            if (vcn + count > limit ||
                !AppendAllocationRun(added, next->lcn + b, count, image->geometry.cluster_bytes * 8))
                return 0;
        } else if (!!old->lcn != !!next->lcn || (old->lcn && old->lcn + a != next->lcn + b)) {
            return 0;
        }
        vcn += count;
        a += count;
        b += count;
        if (a == old->clusters) {
            ++i;
            a = 0;
        }
        if (b == next->clusters) {
            ++j;
            b = 0;
        }
    }
    return i == before->count && j == after->count;
}

static unsigned EncodeSparseFillRuns(uint8_t *out, unsigned capacity, const struct DataStream *map)
{
    uint64_t previous = 0;
    unsigned i, pos = 0;

    for (i = 0; i < map->count; ++i) {
        const struct DataRun *run = &map->runs[i];

        unsigned bytes = EncodeAllocationRun(out + pos, capacity - pos - 1, run->lcn, run->clusters, previous);

        if (!bytes)
            return 0;
        pos += bytes;
        /* Hole lengths do not alter the physical delta chain. */
        if (run->lcn)
            previous = run->lcn;
    }
    out[pos++] = 0;
    return pos;
}

static int StoreSparseFill(uint8_t *file, unsigned at, unsigned bytes, const struct DataStream *map, uint64_t allocated)
{
    uint8_t pairs[FILE_RECORD_BYTES - 64], *attr = file + at;
    unsigned used = NTFSGet32(file + 24), mapping = NTFSGet16(attr + 32);
    unsigned encoded = EncodeSparseFillRuns(pairs, sizeof(pairs), map);
    unsigned length = (mapping + encoded + 7u) & ~7u;

    if (!encoded || length > FILE_RECORD_BYTES - (used - bytes))
        return 0;
    memmove(attr + length, attr + bytes, used - at - bytes);
    memset(attr + mapping, 0, length - mapping);
    memcpy(attr + mapping, pairs, encoded);
    if (length < bytes)
        memset(file + used - bytes + length, 0, bytes - length);
    NTFSPut32(file + 24, used - bytes + length);
    NTFSPut32(attr + 4, length);
    if (!NTFSGet64(attr + 16))
        NTFSPut64(attr + 64, allocated);
    return 1;
}

static int CheckMappedStream(const struct NTFSLogImage *image, const struct DataStream *bitmap,
                             const struct DataStream *map)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    unsigned i, j;

    for (i = 0; i < map->count; ++i) {
        const struct DataRun *run = &map->runs[i];

        if (!run->lcn)
            continue;
        uint64_t lcn = run->lcn, left = run->clusters;

        while (left) {
            uint64_t count = cluster * 8 - lcn % (cluster * 8);

            if (count > left)
                count = left;
            if (!AllocationRange(image, bitmap, lcn, count))
                return 0;
            lcn += count;
            left -= count;
        }
        for (j = 0; j < i; ++j) {
            const struct DataRun *prior = &map->runs[j];

            if (prior->lcn && prior->lcn < run->lcn + run->clusters && run->lcn < prior->lcn + prior->clusters)
                return 0;
        }
    }
    return 1;
}

static int DecodeSparseFillExtent(const struct NTFSLogImage *image, const struct ListedDataTail *span,
                                 const uint8_t *record, struct DataStream *map)
{
    unsigned first, used, bytes;
    const uint8_t *attr;

    if (!FileBounds(record, &first, &used) || span->offset < first || span->offset >= used)
        return 0;
    attr = record + span->offset;
    bytes = AttributeSize(attr, used - span->offset);
    return bytes && NTFSGet32(attr) == ATTRIBUTE_DATA && attr[8] && !attr[9] &&
        NTFSGet64(attr + 16) == span->first_vcn && NTFSGet64(attr + 24) == span->end_vcn - 1 &&
        DecodeRunsWithFlags(attr, bytes, image, map, NTFSGet16(span->record + span->offset + 12), 1);
}

/* Clusters a sparse stream of the given size has, growing from clusters.
 * Windows allocates a stream with compression unit 4 in whole units. */
static uint64_t SparseClusters(uint64_t size, uint64_t clusters, unsigned unit, unsigned cluster)
{
    uint64_t total = (size + cluster - 1) / cluster;

    total = (total + (1u << unit) - 1) & ~((uint64_t)(1u << unit) - 1);
    return total > clusters ? total : clusters;
}

/* Append the runs of map from vcn up to end, holes included. */
static int AppendSparseRuns(struct NTFSNativeAllocation *plan, const struct NTFSNativeDataRun *runs, unsigned count,
                            const struct DataStream *map, uint64_t end, unsigned window)
{
    uint64_t vcn = plan->clusters;
    unsigned i;

    for (i = 0; i < (runs ? count : map->count) && vcn < end; ++i) {
        uint64_t lcn = runs ? runs[i].lcn : map->runs[i].lcn;
        uint64_t clusters = runs ? runs[i].clusters : map->runs[i].clusters;

        if (clusters > end - vcn)
            clusters = end - vcn;
        if (!AppendAllocationRun(plan, lcn, clusters, window))
            return 0;
        vcn += clusters;
    }
    return 1;
}

/* Plan a write to a sparse stream. Holes under the write get clusters of
 * their own, a write past the end grows the stream like a sparse
 * extension, and the valid length moves to the end of the write. Clusters
 * already allocated between the old valid length and the write hold no
 * data; the writer zeroes them before the FILE record is logged. The map
 * lists the stream after the write up to its end, holes included. */
enum NTFSNativeResize NTFSLogImagePlanSparseFill(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                uint64_t id, uint64_t offset, unsigned bytes, const uint8_t *replayed,
                                                struct NTFSNativeAllocation *added, struct NTFSNativeAllocation *map,
                                                struct NTFSNativeBitmaps *changes,
                                                struct NTFSNativeResizeIndexes *indexes)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    const uint8_t *record = edit->before[0], *attr;
    uint64_t reference = id | (uint64_t)NTFSGet16(record + 16) << 48;
    uint8_t *file = edit->after[0], saved_record[FILE_RECORD_BYTES];
    struct NativeSizeNames names = {0};
    struct DataList source = { .saved_resize = replayed ? indexes : NULL };
    struct ListedDataTail span = { .record = saved_record, .select = 1, .select_vcn = offset / cluster };
    struct NTFSNativeAllocation listed = {0};
    struct NTFSNativeResizeExtent *extent = NULL;
    struct DataStream *maps, *before, *after, *bitmap;
    uint64_t bitmap_ref, allocated, initialized, valid, old_size, size, clusters, total, holes = 0;
    unsigned attr_bytes, attr_at, unit, next_file = 1 + (indexes->name_extent != NULL), files;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    attr = FindSparseResizeData(record, &attr_bytes, &source);
    if (!attr || indexes->data_extent_count > 1 ||
        !ReadNativeSizeNames(image, record, &names, indexes, 0) ||
        !NativeDataRecord(image, record, id, names.count) || !PrepareResizeNameExtent(image, indexes))
        return result;
    unit = NTFSGet16(attr + 34);
    if (unit && unit != 4)
        return result;
    maps = calloc(3, sizeof(*maps));
    if (!maps)
        return result;
    before = maps;
    after = maps + 1;
    bitmap = maps + 2;
    if (!LoadVolumeBitmap(image, bitmap, &bitmap_ref))
        goto done;
    if (source.attr) {
        if (replayed)
            span.select_owner = indexes->data_extent_count ? indexes->data_extents[0]->reference : reference;
        listed.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*listed.extended_runs));
        if (!listed.extended_runs || !LoadListedDataWithTail(image, &source, before, &span, &listed) || !span.reference ||
            !CheckNativeMapping(image, bitmap, &listed, 1) || !DecodeSparseFillExtent(image, &span, saved_record, before))
            goto done;
    } else if (!DecodeSparseData(attr, attr_bytes, image, before)) {
        goto done;
    }
    initialized = valid = NTFSGet64(attr + 56);
    old_size = size = NTFSGet64(attr + 48);
    clusters = NTFSGet64(attr + 40) / cluster;
    if (replayed) {
        struct DataList saved = {0};
        unsigned bytes_after;
        const uint8_t *next = FindSparseResizeData(replayed, &bytes_after, &saved);
        const uint8_t *saved_extent = indexes->data_extent_count ? indexes->data_extents[0]->after : replayed;
        uint64_t limit;

        if (!next || !NTFSLogImageSparseFillEdit(record, replayed))
            goto done;
        size = NTFSGet64(next + 48);
        valid = NTFSGet64(next + 56);
        total = NTFSGet64(next + 40) / cluster;
        limit = (valid + cluster - 1) / cluster;
        if ((source.attr && size != old_size) ||
            total != (size > old_size ? SparseClusters(size, clusters, unit, cluster) : clusters) ||
            !AppendDataRun(before, 0, total - clusters))
            goto done;
        if (source.attr && span.reference != reference && !indexes->data_extent_count)
            *after = *before;
        else if (!(source.attr ? DecodeSparseFillExtent(image, &span, saved_extent, after) :
                                 DecodeSparseData(next, bytes_after, image, after)))
            goto done;
        if (!ReplaySparseFill(image, before, after, limit > span.first_vcn ? limit - span.first_vcn : 0, added))
            goto done;
        holes = added->clusters;
    } else {
        uint64_t end = offset + bytes, first = offset / cluster, last = (end + cluster - 1) / cluster;

        if (!bytes || end > image->geometry.clusters * cluster)
            goto done;
        if (end > old_size) {
            if (source.attr)
                goto done;
            size = end;
        }
        total = size > old_size ? SparseClusters(size, clusters, unit, cluster) : clusters;
        if (total > image->geometry.clusters || !AppendDataRun(before, 0, total - clusters) ||
            (source.attr && (first < span.first_vcn || last > span.end_vcn)))
            goto done;
        holes = HoleClusters(before, first - span.first_vcn, last - span.first_vcn);
        if (end > valid)
            valid = end;
        if (!holes && size == old_size && valid == initialized)
            goto done;
        if (holes) {
            result = ResizeAllocation(image, bitmap, added, holes, NULL, 0);
            if (result != NTFS_NATIVE_RESIZE_COMPLETE)
                goto done;
            result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
        }
        if (!FillSparseMap(before, after, first - span.first_vcn, last - span.first_vcn, added))
            goto done;
    }
    if (!CheckMappedStream(image, bitmap, after) || !AllocationsDisjoint(added, &listed) ||
        (holes && !ChangeAllocationTail(image, bitmap, bitmap_ref, added, 0, 1, changes)))
        goto done;
    allocated = NTFSGet64(attr + 64) + holes * cluster;
    attr_at = attr - record;
    memcpy(file, record, FILE_RECORD_BYTES);

    if (source.attr && span.reference != reference) {
        if (next_file == NTFS_NATIVE_RESIZE_PAGES ||
            !(extent = ResizeDataExtent(image, indexes, 0, span.reference, saved_record, replayed != NULL)) ||
            !StoreSparseFill(extent->after, span.offset, span.bytes, after, allocated) ||
            !DescribeLogFileRecord(image, &indexes->changes[next_file], extent->before,
                                   span.reference & NTFS_REFERENCE_RECORD))
            goto done;
        indexes->changes[next_file++].after_record = extent->after;
        NTFSPut64(file + attr_at + 64, allocated);
    }
    files = PrepareResizeDirectories(image, &names, id, indexes, next_file);
    if (!files || files + indexes->leaf_count > NTFS_NATIVE_RESIZE_PAGES ||
        (!!extent != !!indexes->data_extent_count) ||
        (!extent && !StoreSparseFill(file, attr_at, attr_bytes, after, allocated)) ||
        !DescribeLogFileRecord(image, &indexes->changes[0], record, id) ||
        !UpdateNativeNameSizes(edit, indexes, &names, reference,
                               indexes->name_extent ? FILE_RECORD_BYTES : attr_at, allocated, size))
        goto done;
    if (total != clusters) {
        NTFSPut64(file + attr_at + 24, total - 1);
        NTFSPut64(file + attr_at + 40, total * cluster);
    }
    NTFSPut64(file + attr_at + 48, size);
    NTFSPut64(file + attr_at + 56, valid);
    if (map) {
        const uint64_t end = (offset + bytes + cluster - 1) / cluster;
        const unsigned window = cluster * 8;

        map->count = 0;
        map->clusters = 0;
        if ((source.attr && !AppendSparseRuns(map, NTFSNativeRunList(&listed), listed.count, NULL,
                                              span.first_vcn, window)) ||
            !AppendSparseRuns(map, NULL, 0, after, end, window) || map->clusters != end)
            goto done;
        map->old_size = old_size;
        map->size = size;
        map->old_valid = initialized;
        map->valid = valid;
    }
    indexes->changes[0].after_record = file;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(listed.extended_runs);
    free(maps);
    return result;
}

int NTFSLogImageSparseGrowth(const uint8_t *before, const uint8_t *after, uint64_t *size)
{
    struct DataList old_source = {0}, new_source = {0};
    unsigned bytes;
    const uint8_t *old = FindSparseResizeData(before, &bytes, &old_source);
    const uint8_t *next = FindSparseResizeData(after, &bytes, &new_source);

    if (!old || !next || old_source.attr || new_source.attr ||
        NTFSGet64(next + 48) <= NTFSGet64(old + 48) || memcmp(old + 56, next + 56, 16))
        return 0;
    *size = NTFSGet64(next + 48);
    return 1;
}

int NTFSLogImagePlanSparseGrowth(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, uint64_t id,
                                 uint64_t size, struct NTFSNativeResizeIndexes *indexes, int *changed)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    const uint8_t *record = edit->before[0], *attr;
    uint8_t *file = edit->after[0];
    struct NativeSizeNames names = {0};
    struct DataList source = {0};
    struct DataStream *map;
    uint64_t clusters, total, allocated, reference;
    unsigned offset, bytes, unit;
    int ok = 0;

    attr = FindSparseResizeData(record, &bytes, &source);
    if (!attr || source.attr || indexes->name_extent || indexes->data_extent_count ||
        size > image->geometry.clusters * cluster || size <= NTFSGet64(attr + 48) ||
        !ReadNativeSizeNames(image, record, &names, NULL, 0) ||
        !NativeDataRecord(image, record, id, names.count) ||
        !PrepareResizeDirectories(image, &names, id, indexes, 1))
        return 0;
    unit = NTFSGet16(attr + 34);
    if (unit && unit != 4)
        return 0;
    clusters = NTFSGet64(attr + 40) / cluster;
    /* ntfs-3g allocates by cluster even with compression unit 4. */
    total = SparseClusters(size, clusters, unit, cluster);
    if (total > image->geometry.clusters)
        return 0;
    map = malloc(sizeof(*map));
    if (!map)
        return 0;
    allocated = NTFSGet64(attr + 64);
    offset = attr - record;
    memcpy(file, record, FILE_RECORD_BYTES);
    reference = id | (uint64_t)NTFSGet16(record + 16) << 48;
    if (DecodeSparseData(attr, bytes, image, map) && AppendDataRun(map, 0, total - clusters) &&
        StoreSparseFill(file, offset, bytes, map, allocated) &&
        DescribeLogFileRecord(image, &indexes->changes[0], record, id) &&
        UpdateNativeNameSizes(edit, indexes, &names, reference, offset, allocated, size)) {
        /* A larger EOF exposes zeros through valid_size, which stays
         * unchanged. No new clusters or volume bitmap writes are needed. */
        NTFSPut64(file + offset + 24, total - 1);
        NTFSPut64(file + offset + 40, total * cluster);
        NTFSPut64(file + offset + 48, size);
        indexes->changes[0].after_record = file;
        *changed = 1;
        ok = 1;
    }
    free(map);
    return ok;
}

/* Only the size shrinks, and the valid length with it if it was larger. */
int NTFSLogImageSparseShrinkEdit(const uint8_t *before, const uint8_t *after)
{
    unsigned bytes;
    struct DataList old_source = {0}, new_source = {0};
    const uint8_t *old = FindSparseResizeData(before, &bytes, &old_source);
    const uint8_t *next = FindSparseResizeData(after, &bytes, &new_source);
    uint64_t size = next ? NTFSGet64(next + 48) : 0, valid = old ? NTFSGet64(old + 56) : 0;

    return old && next && !old_source.attr && !new_source.attr && size < NTFSGet64(old + 48) &&
        NTFSGet64(next + 56) == (valid < size ? valid : size) &&
        NTFSGet64(next + 40) <= NTFSGet64(old + 40) && NTFSGet64(next + 64) <= NTFSGet64(old + 64);
}

/* Truncate a sparse stream. Windows keeps the allocation rounded up to the
 * compression unit, and a stream of size zero nonresident without runs.
 * Clusters past the new allocation are released; bytes past the new size
 * in the clusters that stay need no zeroing, as the valid length ends
 * there at most. */
enum NTFSNativeResize NTFSLogImagePlanSparseShrink(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                  uint64_t id, uint64_t size, const uint8_t *replayed,
                                                  struct NTFSNativeAllocation *freed, struct NTFSNativeBitmaps *changes,
                                                  struct NTFSNativeResizeIndexes *indexes)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    const uint8_t *record = edit->before[0], *attr;
    uint8_t *file = edit->after[0];
    struct NativeSizeNames names = {0};
    struct DataList source = {0};
    struct DataStream *maps, *before, *kept, *bitmap;
    uint64_t clusters, keep, allocated, valid, bitmap_ref, vcn = 0;
    unsigned attr_at, bytes, unit, i;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    attr = FindSparseResizeData(record, &bytes, &source);
    if (!attr || source.attr || indexes->name_extent || indexes->data_extent_count ||
        (replayed && !NTFSLogImageSparseShrinkEdit(record, replayed)) ||
        !ReadNativeSizeNames(image, record, &names, NULL, 0) ||
        !NativeDataRecord(image, record, id, names.count) ||
        !PrepareResizeDirectories(image, &names, id, indexes, 1))
        return result;
    if (replayed) {
        struct DataList saved = {0};
        unsigned next_bytes;

        size = NTFSGet64(FindSparseResizeData(replayed, &next_bytes, &saved) + 48);
    }
    unit = NTFSGet16(attr + 34);
    if ((unit && unit != 4) || size >= NTFSGet64(attr + 48))
        return result;
    clusters = NTFSGet64(attr + 40) / cluster;
    keep = SparseClusters(size, 0, unit, cluster);
    if (keep > clusters)
        keep = clusters;
    maps = calloc(3, sizeof(*maps));
    if (!maps)
        return result;
    before = maps;
    kept = maps + 1;
    bitmap = maps + 2;
    if (!DecodeSparseData(attr, bytes, image, before) || !LoadVolumeBitmap(image, bitmap, &bitmap_ref) ||
        !CheckMappedStream(image, bitmap, before))
        goto done;
    for (i = 0; i < before->count; ++i) {
        const struct DataRun *run = &before->runs[i];
        uint64_t stay = vcn < keep ? (keep - vcn < run->clusters ? keep - vcn : run->clusters) : 0;

        if (!AppendDataRun(kept, run->lcn, stay) ||
            (run->lcn && stay < run->clusters &&
             !AppendAllocationRun(freed, run->lcn + stay, run->clusters - stay, cluster * 8)))
            goto done;
        vcn += run->clusters;
    }
    if (freed->clusters && !ChangeAllocationTail(image, bitmap, bitmap_ref, freed, 0, 0, changes))
        goto done;
    allocated = NTFSGet64(attr + 64) - freed->clusters * cluster;
    valid = NTFSGet64(attr + 56) < size ? NTFSGet64(attr + 56) : size;
    attr_at = attr - record;
    memcpy(file, record, FILE_RECORD_BYTES);
    if (!StoreSparseFill(file, attr_at, bytes, kept, allocated) ||
        !DescribeLogFileRecord(image, &indexes->changes[0], record, id) ||
        !UpdateNativeNameSizes(edit, indexes, &names, id | (uint64_t)NTFSGet16(record + 16) << 48,
                               attr_at, allocated, size))
        goto done;
    NTFSPut64(file + attr_at + 24, keep - 1);
    NTFSPut64(file + attr_at + 40, keep * cluster);
    NTFSPut64(file + attr_at + 48, size);
    NTFSPut64(file + attr_at + 56, valid);
    indexes->changes[0].after_record = file;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(maps);
    return result;
}

struct NativeCompressedStream {
    const uint8_t *attribute;
    unsigned bytes;
    uint64_t size, initialized, clusters, physical;
};

static const uint8_t *NativeCompressedData(const uint8_t *record, unsigned *bytes)
{
    const uint8_t *attr = FindAllocationData(record, bytes, NULL, ATTRIBUTE_COMPRESSED_DATA);

    return attr && (!attr[8] || (*bytes > 72 && !NTFSGet64(attr + 16) &&
        NTFSGet16(attr + 32) >= 72 && NTFSGet16(attr + 34) == 4)) ? attr : NULL;
}

int NTFSLogImageIsCompressed(const uint8_t *record)
{
    unsigned bytes;

    return NativeCompressedData(record, &bytes) != NULL;
}

int NTFSLogImageCompressedEdit(const uint8_t *before, const uint8_t *after)
{
    unsigned bytes;
    const uint8_t *attr = NativeCompressedData(after, &bytes);

    /* Older builds could resize a resident DATA attribute with flags 0
     * through the ordinary path. Let that path replay those records. */
    return attr && NTFSGet16(attr + 12) == ATTRIBUTE_COMPRESSED_DATA && NTFSLogImageIsCompressed(before);
}

static int DecodeNativeCompressed(const struct NTFSLogImage *image, const uint8_t *attr, unsigned bytes,
                                  struct DataStream *map)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    uint64_t logical = NTFSGet64(attr + 40), mapped = 0, vcn = 0;
    unsigned i;
    int hole = 0;

    map->size = NTFSGet64(attr + 48);
    if (!map->size || NTFSGet64(attr + 56) > map->size || map->size > logical ||
        logical % (cluster * NTFS_NATIVE_COMPRESSION_CLUSTERS) ||
        !DecodeRunsWithFlags(attr, bytes, image, map, ATTRIBUTE_COMPRESSED_DATA, 1))
        return 0;
    for (i = 0; i < map->count; ++i) {
        const struct DataRun *run = &map->runs[i];

        /* A packed unit has an allocated prefix and a hole at its end. */
        if (run->lcn) {
            if (hole && vcn % NTFS_NATIVE_COMPRESSION_CLUSTERS)
                return 0;
            mapped += run->clusters;
        }
        hole = !run->lcn;
        vcn += run->clusters;
    }
    return vcn * cluster == logical && mapped * cluster == NTFSGet64(attr + 64);
}

/* Find the affected unit from the redo. Compare by physical position
 * so different encodings of a retained run cannot hide a second edit. */
static int CompressedReplayUnit(const struct DataStream *before, const struct DataStream *after, uint64_t *unit)
{
    uint64_t a = 0, b = 0, vcn = 0;
    unsigned i = 0, j = 0;
    int changed = 0;

    while (i < before->count && j < after->count) {
        const struct DataRun *old = &before->runs[i], *next = &after->runs[j];
        uint64_t count = old->clusters - a, remaining = next->clusters - b;
        uint64_t old_lcn = old->lcn ? old->lcn + a : 0, new_lcn = next->lcn ? next->lcn + b : 0;

        if (remaining < count)
            count = remaining;
        if (old_lcn != new_lcn) {
            if (!changed)
                *unit = vcn & ~(uint64_t)(NTFS_NATIVE_COMPRESSION_CLUSTERS - 1);
            if (vcn + count > *unit + NTFS_NATIVE_COMPRESSION_CLUSTERS)
                return 0;
            changed = 1;
        }
        vcn += count;
        a += count;
        b += count;
        if (a == old->clusters) {
            ++i;
            a = 0;
        }
        if (b == next->clusters) {
            ++j;
            b = 0;
        }
    }
    return changed && i == before->count && j == after->count;
}

static int CopyCompressedRange(const struct DataStream *source, uint64_t first, uint64_t end,
                               struct DataStream *map, struct NTFSNativeAllocation *allocation, unsigned window)
{
    uint64_t vcn = 0;
    unsigned i;

    for (i = 0; i < source->count && first < end; ++i) {
        const struct DataRun *run = &source->runs[i];
        uint64_t next = vcn + run->clusters;

        if (first < next) {
            uint64_t count = (end < next ? end : next) - first;
            uint64_t lcn = run->lcn ? run->lcn + first - vcn : 0;

            if (map && !AppendDataRun(map, lcn, count))
                return 0;
            if (allocation && lcn && !AppendAllocationRun(allocation, lcn, count, window))
                return 0;
            first += count;
        }
        vcn = next;
    }
    return first == end;
}

static int LoadCompressedStream(const struct NTFSLogImage *image, const uint8_t *record,
                                struct DataStream *map, struct NativeCompressedStream *stream)
{
    const uint8_t *attr = NativeCompressedData(record, &stream->bytes);
    unsigned resident;

    if (!attr)
        return 0;
    stream->attribute = attr;
    if (!attr[8]) {
        if (!ResidentValue(attr, stream->bytes, &resident))
            return 0;
        stream->size = stream->initialized = resident;
        return 1;
    }
    if (!DecodeNativeCompressed(image, attr, stream->bytes, map))
        return 0;
    stream->size = map->size;
    stream->initialized = NTFSGet64(attr + 56);
    stream->clusters = NTFSGet64(attr + 40) / image->geometry.cluster_bytes;
    stream->physical = NTFSGet64(attr + 64);
    return 1;
}

static int StoreCompressedResident(uint8_t *file, unsigned at, const struct NativeCompressedStream *old, uint64_t size)
{
    unsigned used = NTFSGet32(file + 24), length, at_value;
    uint8_t *attr = file + at;

    if (!size) {
        if (!ReplacePlainAttribute(file, at, old->bytes, 0, 0, 0, 0, NULL, 0))
            return 0;
        NTFSPut16(attr + 12, ATTRIBUTE_COMPRESSED_DATA);
        return 1;
    }
    if (old->attribute[8] || size > FILE_RECORD_BYTES)
        return 0;
    at_value = NTFSGet16(attr + 20);
    length = (at_value + size + 7u) & ~7u;
    if (length > FILE_RECORD_BYTES - (used - old->bytes))
        return 0;
    memmove(attr + length, attr + old->bytes, used - at - old->bytes);
    if (size > old->size)
        memset(attr + at_value + old->size, 0, size - old->size);
    memset(attr + at_value + size, 0, length - at_value - size);
    if (length < old->bytes)
        memset(file + used - old->bytes + length, 0, old->bytes - length);
    NTFSPut32(attr + 4, length);
    NTFSPut16(attr + 12, ATTRIBUTE_COMPRESSED_DATA);
    NTFSPut32(attr + 16, size);
    NTFSPut32(file + 24, used - old->bytes + length);
    return 1;
}

static int StoreCompressedMapping(uint8_t *file, unsigned at, const struct NativeCompressedStream *old,
                                  const struct DataStream *map, uint64_t total, uint64_t size,
                                  uint64_t initialized, uint64_t physical, unsigned cluster)
{
    uint8_t *attr = file + at;
    unsigned bytes = old->bytes;

    if (!old->attribute[8]) {
        /* Install the nonresident header before replacing its mapping pairs. */
        const unsigned header = 72;
        unsigned used = NTFSGet32(file + 24);
        uint16_t instance = NTFSGet16(attr + 14);

        if (header > FILE_RECORD_BYTES - (used - bytes))
            return 0;
        memmove(attr + header, attr + bytes, used - at - bytes);
        memset(attr, 0, header);
        NTFSPut32(attr, ATTRIBUTE_DATA);
        NTFSPut32(attr + 4, header);
        attr[8] = 1;
        NTFSPut16(attr + 12, ATTRIBUTE_COMPRESSED_DATA);
        NTFSPut16(attr + 14, instance);
        NTFSPut16(attr + 32, header);
        NTFSPut16(attr + 34, 4);
        NTFSPut32(file + 24, used - bytes + header);
        if (header < bytes)
            memset(file + used - bytes + header, 0, bytes - header);
        bytes = header;
    }
    if (!StoreSparseFill(file, at, bytes, map, physical))
        return 0;
    NTFSPut64(attr + 24, total - 1);
    NTFSPut64(attr + 40, total * cluster);
    NTFSPut64(attr + 48, size);
    NTFSPut64(attr + 56, initialized);
    return 1;
}

enum NTFSNativeResize NTFSLogImagePlanCompressedWrite(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                           uint64_t id, const struct NTFSNativeCompressedChange *request, const uint8_t *logged_after,
                           struct NTFSNativeAllocation *added, struct NTFSNativeBitmaps *changes,
                           struct NTFSNativeResizeIndexes *indexes, int64_t *cluster_delta)
{
    const unsigned cluster = image->geometry.cluster_bytes, window = cluster * 8;
    const unsigned unit_clusters = NTFS_NATIVE_COMPRESSION_CLUSTERS, unit_bytes = cluster * unit_clusters;
    const uint8_t *record = edit->before[0];
    uint8_t *file = edit->after[0];
    struct NTFSNativeAllocation retired = {0};
    struct NativeSizeNames names = {0};
    struct NativeCompressedStream old = {0}, saved = {0};
    struct DataStream *streams, *before, *after, *bitmap;
    uint64_t size, initialized, unit = 0, first, end, total, keep, bitmap_ref, physical;
    unsigned at, i;
    int resize, resident, convert;
    enum NTFSNativeResize result = NTFS_NATIVE_RESIZE_UNSUPPORTED;

    if (cluster != NTFS_WRITE_LOG_PAGE || indexes->data_extent_count || indexes->name_extent ||
        (!logged_after && (!request || request->stored > unit_clusters)) ||
        !ReadNativeSizeNames(image, record, &names, NULL, 0) ||
        !NativeDataRecord(image, record, id, names.count) || !PrepareResizeDirectories(image, &names, id, indexes, 1))
        return result;
    streams = calloc(3, sizeof(*streams));
    if (!streams)
        return result;
    before = streams;
    after = streams + 1;
    bitmap = streams + 2;
    if (!LoadCompressedStream(image, record, before, &old) || !LoadVolumeBitmap(image, bitmap, &bitmap_ref) ||
        !CheckMappedStream(image, bitmap, before))
        goto done;

    if (logged_after) {
        if (!LoadCompressedStream(image, logged_after, after, &saved))
            goto done;
        size = saved.size;
        initialized = saved.initialized;
        resize = size < old.size || !saved.attribute[8] || (size != old.size && initialized == old.initialized);
    } else {
        resize = request->offset == UINT64_MAX;
        if (resize) {
            size = request->end;
            initialized = size < old.initialized ? size : old.initialized;
        } else {
            if (request->offset % unit_bytes || request->end <= request->offset ||
                request->end - request->offset > unit_bytes)
                goto done;
            unit = request->offset / cluster;
            size = request->end > old.size ? request->end : old.size;
            initialized = request->end > old.initialized ? request->end : old.initialized;
        }
    }
    if (size > INT64_MAX || initialized > size)
        goto done;
    at = old.attribute - record;
    memcpy(file, record, FILE_RECORD_BYTES);
    if (resize && (!size || !old.attribute[8])) {
        if (StoreCompressedResident(file, at, &old, size)) {
            resident = 1;
            initialized = size;
        } else {
            resident = 0;
        }
    } else {
        resident = 0;
    }
    if (logged_after && (resident == !!saved.attribute[8] || initialized != saved.initialized))
        goto done;
    total = resident ? 0 : (size + unit_bytes - 1) / unit_bytes * unit_clusters;
    if (!resident && size >= old.size && total < old.clusters)
        total = old.clusters;
    if (total > image->geometry.clusters)
        goto done;

    /* If a resident value no longer fits, stage it as the first unit
     * while keeping the initialized length at the old end of file. */
    convert = resize && !resident && !old.attribute[8] && old.size;
    if (logged_after) {
        if (!resize || convert) {
            if (initialized > old.initialized)
                unit = ((initialized - 1) / unit_bytes) * unit_clusters;
            else if (initialized != old.initialized ||
                     (old.attribute[8] && !CompressedReplayUnit(before, after, &unit)))
                goto done;
            if (!CopyCompressedRange(after, unit, unit + unit_clusters, NULL, added, window))
                goto done;
        }
        after->count = 0;
    }

    if (resize && !convert) {
        if (!resident && initialized != (size < old.initialized ? size : old.initialized))
            goto done;
        first = total < old.clusters ? total : old.clusters;
        end = old.clusters;
        keep = end;
    } else {
        uint64_t unit_at = unit * cluster;

        if (unit + unit_clusters > total || (old.size && !old.attribute[8] && unit) ||
            (!convert && initialized <= old.initialized && (size != old.size || unit_at >= old.initialized)) ||
            (initialized > old.initialized &&
             (initialized <= unit_at || initialized - unit_at > unit_bytes ||
              (old.initialized < unit_at && old.initialized % unit_bytes))))
            goto done;
        first = old.initialized < unit_at ? old.initialized / cluster : unit;
        if (first > old.clusters)
            first = old.clusters;
        end = unit + unit_clusters;
        keep = end < old.clusters ? end : old.clusters;
        if (!logged_after) {
            result = ResizeAllocation(image, bitmap, added, request->stored, NULL, 0);
            if (result != NTFS_NATIVE_RESIZE_COMPLETE)
                goto done;
            result = NTFS_NATIVE_RESIZE_UNSUPPORTED;
        }
    }
    if (convert && !added->clusters) {
        const uint8_t *value = old.attribute + NTFSGet16(old.attribute + 20);

        for (i = 0; i < old.size; ++i)
            if (value[i])
                goto done;
    }
    if (keep - first > NTFS_NATIVE_DATA_RUNS) {
        retired.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*retired.extended_runs));
        if (!retired.extended_runs)
            goto done;
    }
    if (!CopyCompressedRange(before, first, keep, NULL, &retired, window) ||
        !CopyCompressedRange(before, 0, first, after, NULL, window) ||
        !AllocationsDisjoint(added, &retired))
        goto done;
    if (!resize || convert) {
        if (added->clusters > unit_clusters || !AppendDataRun(after, 0, unit - first))
            goto done;
        for (i = 0; i < added->count; ++i)
            if (!AppendDataRun(after, added->runs[i].lcn, added->runs[i].clusters))
                goto done;
        if (!AppendDataRun(after, 0, unit_clusters - added->clusters) ||
            !CopyCompressedRange(before, keep, old.clusters, after, NULL, window))
            goto done;
        if (end < old.clusters)
            end = old.clusters;
    } else {
        end = first;
    }
    if (!AppendDataRun(after, 0, total - end) ||
        !CheckMappedStream(image, bitmap, after) ||
        !ChangeAllocationTail(image, bitmap, bitmap_ref, added, 0, 1, changes) ||
        !ChangeAllocationTail(image, bitmap, bitmap_ref, &retired, 0, 0, changes))
        goto done;

    added->size = added->clusters * cluster;
    physical = old.physical - retired.clusters * cluster + added->size;
    if ((!resident && !StoreCompressedMapping(file, at, &old, after, total, size, initialized, physical, cluster)) ||
        !DescribeLogFileRecord(image, &indexes->changes[0], record, id) ||
        !UpdateNativeNameSizes(edit, indexes, &names, id | (uint64_t)NTFSGet16(record + 16) << 48,
                               at, physical, size))
        goto done;
    if (cluster_delta)
        *cluster_delta = (int64_t)added->clusters - (int64_t)retired.clusters;
    indexes->changes[0].after_record = file;
    result = NTFS_NATIVE_RESIZE_COMPLETE;
done:
    free(retired.extended_runs);
    free(streams);
    return result;
}

/* $STANDARD_INFORMATION is the authoritative timestamp. Index keys
 * and filename attributes carry a copy for directory enumeration. */
static const uint8_t *NativeModifiedTime(const uint8_t *record)
{
    const uint8_t *mtime = NULL;
    unsigned first, used, pos, size;

    if (!FileBounds(record, &first, &used))
        return NULL;
    for (pos = first; (size = AttributeSize(record + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = record + pos;
        uint32_t type = NTFSGet32(attr);
        unsigned bytes;

        if (type == ATTRIBUTE_LIST)
            return NULL;
        if (type != ATTRIBUTE_STANDARD_INFO)
            continue;
        if (mtime || attr[9] || !(mtime = ResidentValue(attr, size, &bytes)) || bytes < 36)
            return NULL;
        mtime += 8;
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX ? mtime : NULL;
}

int NTFSLogImageDateEdit(const uint8_t *before, const uint8_t *after, uint64_t *time)
{
    const uint8_t *old = NativeModifiedTime(before), *next = NativeModifiedTime(after);

    if (!old || !next || !memcmp(old, next, 8))
        return 0;
    *time = NTFSGet64(next);
    return 1;
}

int NTFSLogImagePlanDate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, uint64_t id,
                         uint64_t time, struct NTFSNativeResizeIndexes *indexes, int *changed)
{
    const uint8_t *before = edit->before[0], *mtime = NativeModifiedTime(before);
    uint8_t *after = edit->after[0], value[8];
    struct NativeSizeNames names = {0};
    uint64_t reference = id | (uint64_t)NTFSGet16(before + 16) << 48;

    if (!mtime || !ReadNativeSizeNames(NULL, before, &names, NULL, 0) ||
        !NativeFileRecord(image, before, id, NULL, names.count) || time > INT64_MAX)
        return 0;
    *changed = NTFSGet64(mtime) != time;
    if (!*changed)
        return 1;
    if (!PrepareResizeDirectories(image, &names, id, indexes, 1) ||
        !DescribeLogFileRecord(image, &indexes->changes[0], before, id))
        return 0;
    memcpy(after, before, FILE_RECORD_BYTES);
    NTFSPut64(value, time);
    memcpy(after + (mtime - before), value, sizeof(value));
    if (!UpdateNativeNames(edit, indexes, &names, reference, FILE_RECORD_BYTES, 16, value, sizeof(value), 0))
        return 0;
    indexes->changes[0].after_record = after;
    return 1;
}

static const uint8_t NativeMetadataName[] = {
    'A', 0, 'R', 0, 'O', 0, 'S', 0, '.', 0, 'M', 0, 'e', 0,
    't', 0, 'a', 0, 'd', 0, 'a', 0, 't', 0, 'a', 0
};
static const uint8_t NativeProtectionName[] = {
    'A', 0, 'R', 0, 'O', 0, 'S', 0, '.', 0, 'P', 0, 'r', 0, 'o', 0,
    't', 0, 'e', 0, 'c', 0, 't', 0, 'i', 0, 'o', 0, 'n', 0
};

struct NativeDOSStream {
    const uint8_t *name;
    unsigned name_bytes, value_limit;
};

static const struct NativeDOSStream MetadataStream = {
    NativeMetadataName, sizeof(NativeMetadataName), 4 + NTFS_NATIVE_COMMENT_MAX
};
static const struct NativeDOSStream ProtectionStream = {
    NativeProtectionName, sizeof(NativeProtectionName), 4
};

struct NativeMetadata {
    const uint8_t *value;
    unsigned offset, bytes, length;
};

static int LocateNativeMetadata(const struct NTFSLogImage *image, const uint8_t *record, uint64_t id,
                                 const struct NativeDOSStream *stream, struct NativeMetadata *metadata)
{
    struct NTFSLogNameCollation *collation = NULL;
    unsigned first, used, at, bytes;
    int ok = 0;

    if (!FileBounds(record, &first, &used) || !NTFSGet16(record + 18) ||
        !NativeFileRecord(image, record, id, NULL, NTFSGet16(record + 18)))
        return 0;
    for (at = first; (bytes = AttributeSize(record + at, used - at)) != 0; at += bytes) {
        const uint8_t *attr = record + at, *other;
        uint32_t type = NTFSGet32(attr);
        int order;

        if (type == ATTRIBUTE_LIST)
            goto done;
        if (type > ATTRIBUTE_DATA && !metadata->offset)
            metadata->offset = at;
        if (type != ATTRIBUTE_DATA || !attr[9])
            continue;
        other = IndexAttributeName(attr, bytes);
        if (!collation)
            collation = NTFSLogImageOpenCollation(image);
        if (!other || !collation || !NTFSLogCompareIndexNames(collation, stream->name, stream->name_bytes / 2,
                                                            other, attr[9], &order))
            goto done;
        if (order < 0 && !metadata->offset)
            metadata->offset = at;
        if (order)
            continue;
        if (2u * attr[9] != stream->name_bytes || memcmp(stream->name, other, stream->name_bytes) ||
            NTFSGet16(attr + 12) || metadata->value ||
            !(metadata->value = ResidentValue(attr, bytes, &metadata->length)) ||
            metadata->length < 4 || metadata->length > stream->value_limit ||
            memchr(metadata->value + 4, 0, metadata->length - 4))
            goto done;
        metadata->offset = at;
        metadata->bytes = bytes;
    }
    if (!metadata->offset)
        metadata->offset = at;
    ok = used - at >= 4 && NTFSGet32(record + at) == UINT32_MAX;
done:
    free(collation);
    return ok;
}

static enum NTFSNativeResize StoreNativeMetadata(const struct NTFSLogImage *image, uint64_t id,
                                                 struct NTFSResidentWrite *change, const uint8_t *before,
                                                 uint8_t *after, const struct NativeMetadata *metadata,
                                                 const struct NativeDOSStream *stream,
                                                 const uint8_t *value, unsigned length)
{
    const unsigned value_offset = (24 + stream->name_bytes + 7u) & ~7u;
    unsigned new_bytes = length ? (value_offset + length + 7u) & ~7u : 0;
    unsigned used = NTFSGet32(before + 24);
    unsigned instance = metadata->bytes ? NTFSGet16(before + metadata->offset + 14) : NTFSGet16(before + 40);
    uint8_t *attr = after + metadata->offset;

    if (new_bytes > FILE_RECORD_BYTES - (used - metadata->bytes) ||
        (new_bytes && !metadata->bytes && instance == UINT16_MAX))
        return NTFS_NATIVE_RESIZE_NO_SPACE;
    if (!DescribeLogFileRecord(image, change, before, id))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    memcpy(after, before, FILE_RECORD_BYTES);
    memmove(attr + new_bytes, attr + metadata->bytes, used - metadata->offset - metadata->bytes);
    if (new_bytes < metadata->bytes)
        memset(after + used - (metadata->bytes - new_bytes), 0, metadata->bytes - new_bytes);
    if (new_bytes) {
        memset(attr, 0, new_bytes);
        NTFSPut32(attr, ATTRIBUTE_DATA);
        NTFSPut32(attr + 4, new_bytes);
        attr[9] = stream->name_bytes / 2;
        NTFSPut16(attr + 10, 24);
        NTFSPut16(attr + 14, instance);
        NTFSPut32(attr + 16, length);
        NTFSPut16(attr + 20, value_offset);
        memcpy(attr + 24, stream->name, stream->name_bytes);
        memcpy(attr + value_offset, value, length);
        if (!metadata->bytes)
            NTFSPut16(after + 40, instance + 1);
    }
    NTFSPut32(after + 24, used - metadata->bytes + new_bytes);
    change->after_record = after;
    return NTFS_NATIVE_RESIZE_COMPLETE;
}

enum NTFSNativeResize NTFSLogImagePlanDOSMetadata(const struct NTFSLogImage *image, uint64_t id, uint16_t sequence,
                                                 const uint8_t *comment, unsigned length, uint32_t owner,
                                                 struct NTFSResidentWrite *change, uint8_t *before, uint8_t *after)
{
    uint8_t value[4 + NTFS_NATIVE_COMMENT_MAX];
    struct NativeMetadata metadata = {0};

    if (length > NTFS_NATIVE_COMMENT_MAX || (comment && memchr(comment, 0, length)) ||
        !ReadNativeFile(image, before, id) || NTFSGet16(before + 16) != sequence ||
        !LocateNativeMetadata(image, before, id, &MetadataStream, &metadata))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    if (!comment) {
        length = metadata.value ? metadata.length - 4 : 0;
        if (length)
            comment = metadata.value + 4;
    } else {
        owner = metadata.value ? NTFSGet32(metadata.value) : 0;
    }
    NTFSPut32(value, owner);
    if (length)
        memcpy(value + 4, comment, length);
    length = (owner || length) ? length + 4 : 0;
    if (length == metadata.length && (!length || !memcmp(value, metadata.value, length))) {
        change->after_record = NULL;
        return NTFS_NATIVE_RESIZE_COMPLETE;
    }
    return StoreNativeMetadata(image, id, change, before, after, &metadata, &MetadataStream, value, length);
}

int NTFSLogImageRecoverDOSMetadata(const struct NTFSLogImage *image, uint64_t id, struct NTFSResidentWrite *change,
                               const uint8_t *before, const uint8_t *logged, uint8_t *after)
{
    struct NativeMetadata old = {0}, next = {0};

    if (!LocateNativeMetadata(image, before, id, &MetadataStream, &old) || !LocateNativeMetadata(image, logged, id, &MetadataStream, &next) ||
        (old.length == next.length && (!old.length || !memcmp(old.value, next.value, old.length))))
        return 0;
    return StoreNativeMetadata(image, id, change, before, after, &old, &MetadataStream, next.value, next.length) ==
        NTFS_NATIVE_RESIZE_COMPLETE;
}

int NTFSLogImageProtectionEdit(const struct NTFSLogImage *image, const uint8_t *before, const uint8_t *after,
                               uint64_t id, uint32_t *protection)
{
    struct NativeMetadata old = {0}, next = {0};
    const uint8_t *old_mtime = NativeModifiedTime(before), *next_mtime = NativeModifiedTime(after);

    if (!old_mtime || !next_mtime ||
        !LocateNativeMetadata(image, before, id, &ProtectionStream, &old) ||
        !LocateNativeMetadata(image, after, id, &ProtectionStream, &next) || !next.value ||
        (old.value && !memcmp(old.value, next.value, 4) && !((old_mtime[24] ^ next_mtime[24]) & 1)))
        return 0;
    *protection = NTFSGet32(next.value);
    return 1;
}

enum NTFSNativeResize NTFSLogImagePlanProtection(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                  uint64_t id, uint32_t protection,
                                                  struct NTFSNativeResizeIndexes *indexes, int *changed)
{
    const uint8_t *before = edit->before[0], *mtime = NativeModifiedTime(before);
    uint8_t *after = edit->after[0], mask[4], read_only;
    struct NativeMetadata metadata = {0};
    struct NativeSizeNames names = {0};
    uint64_t reference = id | (uint64_t)NTFSGet16(before + 16) << 48;
    enum NTFSNativeResize result;
    unsigned flags_at;
    uint32_t original_mask;

    if (!mtime || !ReadNativeSizeNames(NULL, before, &names, NULL, 0) ||
        !LocateNativeMetadata(image, before, id, &ProtectionStream, &metadata))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    read_only = (protection & NTFS_NATIVE_DELETE_WRITE_MASK) == NTFS_NATIVE_DELETE_WRITE_MASK;
    flags_at = (mtime - before) + 24; /* $STANDARD_INFORMATION flags are at offset 32. */
    original_mask = metadata.value ? NTFSGet32(metadata.value) :
        ((before[flags_at] & 1) ? NTFS_NATIVE_DELETE_WRITE_MASK : 0) |
        ((before[flags_at] & 0x20) ? NTFS_NATIVE_ARCHIVE_MASK : 0);
    *changed = original_mask != protection || (before[flags_at] & 1) != read_only;
    if (!*changed)
        return NTFS_NATIVE_RESIZE_COMPLETE;
    if (!PrepareResizeDirectories(image, &names, id, indexes, 1))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    NTFSPut32(mask, protection);
    result = StoreNativeMetadata(image, id, &indexes->changes[0], before, after, &metadata,
                                  &ProtectionStream, mask, sizeof(mask));
    if (result != NTFS_NATIVE_RESIZE_COMPLETE)
        return result;
    after[flags_at] = (after[flags_at] & ~1u) | read_only;
    if (!UpdateNativeNames(edit, indexes, &names, reference, metadata.offset,
                            FILE_NAME_FLAGS_OFFSET, &read_only, sizeof(read_only), 1))
        return NTFS_NATIVE_RESIZE_UNSUPPORTED;
    return NTFS_NATIVE_RESIZE_COMPLETE;
}

struct DeleteAttributes {
    /* Every nonresident stream needs at least one run. */
    struct {
        const uint8_t *attribute;
        unsigned bytes;
    } allocated[NTFS_NATIVE_DATA_RUNS];
    const uint8_t *index_allocation, *index_bitmap;
    uint8_t *index_root;
    unsigned allocated_count, index_root_bytes, index_bitmap_bytes;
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
        uint16_t flags = NTFSGet16(attr + 12);

        if (flags && (type != ATTRIBUTE_DATA ||
                      (flags != ATTRIBUTE_COMPRESSED_DATA && flags != ATTRIBUTE_SPARSE_DATA)))
            return 0;
        if (attr[8]) {
            if (attrs->allocated_count == NTFS_NATIVE_DATA_RUNS ||
                (type != ATTRIBUTE_DATA && type != ATTRIBUTE_INDEX_ALLOCATION &&
                 (type != REPARSE_ATTRIBUTE || attr[9]) && (type != 0x50 || attr[9])))
                return 0;
            attrs->allocated[attrs->allocated_count].attribute = attr;
            attrs->allocated[attrs->allocated_count].bytes = size;
            ++attrs->allocated_count;
        }
        switch (type) {
        case 0x10: /* $STANDARD_INFORMATION */
        case ATTRIBUTE_NAME:
        case 0x50: /* $SECURITY_DESCRIPTOR */
        case 0xd0: /* $EA_INFORMATION */
        case 0xe0: /* Resident $EA */
            break;
        case ATTRIBUTE_DATA:
            if (directory) {
                unsigned value_bytes;

                /* DOS comments, owner and protection can be named data
                 * on an otherwise empty directory. */
                if (!attr[9] || !IndexAttributeName(attr, size) || !ResidentValue(attr, size, &value_bytes))
                    return 0;
            }
            break;
        case ATTRIBUTE_INDEX_ROOT:
            if (!directory || attrs->index_root || !HasFilenameIndexName(attr, size) ||
                !(attrs->index_root = DirectoryRootValue(attr, size, &attrs->index_root_bytes)))
                return 0;
            break;
        case ATTRIBUTE_INDEX_ALLOCATION:
            if (!directory || !attr[8] || attrs->index_allocation || !HasFilenameIndexName(attr, size))
                return 0;
            attrs->index_allocation = attr;
            break;
        case ATTRIBUTE_BITMAP:
            if (!directory || attr[8] || attrs->index_bitmap || !HasFilenameIndexName(attr, size) ||
                !(attrs->index_bitmap = ResidentIndexBitmap(attr, size, &attrs->index_bitmap_bytes)))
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
    if (directory && (!attrs->index_root ||
        (attrs->index_root[28] != (attrs->index_bitmap != NULL)) ||
        ((attrs->index_allocation != NULL) != (attrs->index_bitmap != NULL))))
        return 0;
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
    (void)child;
    if (bytes)
        *found = 1;
    return 1;
}

static int SingleIndexChild(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    (void)context;
    (void)key;
    return !bytes && child && NTFSGet64(child) == 0;
}

static enum NTFSNativeDelete CheckEmptyDeleteDirectory(const struct NTFSLogImage *image, uint8_t *record,
                                                        uint64_t reference, const struct DeleteAttributes *attrs)
{
    unsigned first, used, i;
    int nonempty = 0;
    uint64_t bytes;

    if (!attrs->index_bitmap) {
        uint8_t *index = ResidentDirectoryIndex(record, reference);

        if (!index || !NTFSLogVisitIndexKeys(index + NTFSGet16(index + 20), NTFSGet32(index + 16), 1,
                                           CheckDeleteDirectoryKey, &nonempty))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        return nonempty ? NTFS_NATIVE_DELETE_NOT_EMPTY : NTFS_NATIVE_DELETE_COMPLETE;
    }
    bytes = NTFSGet64(attrs->index_allocation + 48);
    if (!bytes || bytes % LOG_INDEX_BYTES ||
        !DirectoryRecordMatches(record, reference, &first, &used) ||
        !WalkDirectoryIndex(image, reference, record, first, used, CheckDeleteDirectoryKey, &nonempty, 1, NULL))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    if (nonempty)
        return NTFS_NATIVE_DELETE_NOT_EMPTY;

    /* An empty allocated directory can retain its first INDX block.
     * Prove that the root owns that one block and that there are no
     * detached allocated slots before releasing the entire stream. */
    if (!attrs->index_bitmap_bytes || attrs->index_bitmap[0] != 1 ||
        !NTFSLogVisitIndexKeys(attrs->index_root, attrs->index_root_bytes, 1, SingleIndexChild, NULL))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    for (i = 1; i < attrs->index_bitmap_bytes; ++i)
        if (attrs->index_bitmap[i])
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
    return NTFS_NATIVE_DELETE_COMPLETE;
}

static enum NTFSNativeRename RewriteNativeSeparator(const struct NTFSLogImage *, uint8_t *, const uint8_t *,
                                                       unsigned, uint64_t, struct NTFSNativeBitmaps *,
                                                       struct NTFSNativeIndexReplacement **, const uint8_t *,
                                                       const struct NTFSNativeName *, const uint8_t *, unsigned *);

static enum NTFSNativeRename RewriteNativeTree(const struct NTFSLogImage *, uint8_t *, const uint8_t *,
                                                  unsigned, uint64_t, struct NTFSNativeBitmaps *,
                                                  struct NTFSNativeIndexReplacement **, const uint8_t *,
                                                  const struct NTFSNativeName *, const uint8_t *, unsigned *,
                                                  const struct NTFSNativeIndexPreimage *, int, const uint8_t *, int);

static enum NTFSNativeRename RewriteNativeIndex(const struct NTFSLogImage *image, uint8_t *parent, const uint8_t *name,
                                                  unsigned name_bytes, uint64_t reference,
                                                  struct NTFSNativeBitmaps *bitmaps,
                                                  struct NTFSNativeIndexReplacement **rewrite,
                                                  const uint8_t *saved_parent, const struct NTFSNativeName *target,
                                                  const uint8_t *entry, unsigned *ordinal)
{
    enum NTFSNativeRename result = RewriteNativeSeparator(image, parent, name, name_bytes, reference,
                                                            bitmaps, rewrite, saved_parent, target, entry, ordinal);

    /* The compact planner leaves the parent and bitmap alone until
     * it owns a replacement. Only fall back from that unmodified state. */
    if (result == NTFS_NATIVE_RENAME_UNSUPPORTED && !*rewrite)
        result = RewriteNativeTree(image, parent, name, name_bytes, reference, bitmaps, rewrite,
                                    saved_parent, target, entry, ordinal, NULL, entry == NULL, NULL, 0);
    return result;
}

static int ReadIndexAllocation(const struct NTFSLogImage *, const uint8_t *, uint64_t,
                                struct NTFSNativeAllocation *);

static enum NTFSNativeRename DeleteNativeSeparator(const struct NTFSLogImage *, uint8_t *, const uint8_t *,
                                                      unsigned, uint64_t, struct NTFSNativeIndexReplacement **,
                                                      const struct NTFSNativeIndexPreimage *, int, int);

int NTFSLogImageLoadDeleteParent(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, unsigned instance)
{
    unsigned bytes, first, used;
    const uint8_t *alias, *name = NamespaceFileName(edit->before[0], instance, &bytes, NULL, &alias);

    return name && ReadFileRecord(image, NTFSGet64(name), edit->before[1], &first, &used);
}

int NTFSLogImageLoadNamespaceFile(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                uint64_t id, unsigned instance)
{
    edit->source_instance = instance;
    return ReadNativeFile(image, edit->before[0], id) && NTFSLogImageLoadDeleteParent(image, edit, instance);
}

/* A surviving file gains no log format fields. Identify the removed
 * attribute by comparing the two FILE images, then reconstruct the edit. */
int NTFSLogImageUnlinkInstance(const uint8_t *before, const uint8_t *after, unsigned *instance)
{
    unsigned pos, first, used, after_first, after_used, size;
    unsigned links = NTFSGet16(before + 18);

    const unsigned remaining = NTFSGet16(after + 18);

    if (!remaining || links <= remaining || links - remaining > 2 ||
        NTFSGet16(after + 22) != NTFS_RECORD_IN_USE ||
        !FileBounds(before, &first, &used) || !FileBounds(after, &after_first, &after_used) ||
        first != after_first || used <= after_used)
        return 0;
    if (links - remaining == 2) {
        struct NativeFileNames names = {0};
        unsigned i;

        if (!ReadNativeFileNames(before, &names))
            return 0;
        for (i = 0; i < names.count; ++i) {
            const uint8_t *alias;
            unsigned j, other = first, bytes, id = NTFSGet16(before + names.offsets[i] + 14);

            if (names.values[i][65] != 1 || !NamespaceFileName(before, id, &bytes, NULL, &alias) || !alias)
                continue;
            for (pos = first; (size = AttributeSize(before + pos, used - pos)) != 0; pos += size) {
                const uint8_t *attr = before + pos;

                if (pos == names.offsets[i] ||
                    (NTFSGet32(attr) == ATTRIBUTE_NAME && ResidentValue(attr, size, &j) == alias))
                    continue;
                if (size > after_used - other || memcmp(attr, after + other, size))
                    break;
                other += size;
            }
            if (used - pos == after_used - other && !memcmp(before + pos, after + other, used - pos)) {
                *instance = id;
                return 1;
            }
        }
        return 0;
    }
    for (pos = first; (size = AttributeSize(before + pos, used - pos)) != 0; pos += size) {
        if (pos > after_used)
            break;
        if (NTFSGet32(before + pos) == ATTRIBUTE_NAME && size == used - after_used &&
            !memcmp(before + pos + size, after + pos, after_used - pos)) {
            *instance = NTFSGet16(before + pos + 14);
            return 1;
        }
        if (size > after_used - pos || memcmp(before + pos, after + pos, size))
            break;
    }
    return 0;
}

static int PlanDeleteAllocation(const struct NTFSLogImage *image, const uint8_t *record,
                                const struct DeleteAttributes *attrs, struct NTFSNativeBitmaps *bitmaps)
{
    struct NTFSNativeAllocation plan = {0};
    struct DataStream *map;
    uint64_t reference;
    unsigned i, j;
    int ok = 0;

    plan.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*plan.extended_runs));
    map = malloc(sizeof(*map));
    if (!plan.extended_runs || !map)
        goto done;
    for (i = 0; i < attrs->allocated_count; ++i) {
        const uint8_t *attr = attrs->allocated[i].attribute;
        unsigned size = attrs->allocated[i].bytes, bytes;
        uint16_t flags = NTFSGet16(attr + 12);

        if (!attrs->reparse && NTFSGet32(attr) == ATTRIBUTE_DATA && !attr[9] &&
            FindAllocationData(record, &bytes, NULL, flags) != attr)
            goto done;
        if (!flags) {
            if (!DescribeAllocatedStream(image, attr, size, &plan))
                goto done;
            continue;
        }
        if (flags == ATTRIBUTE_COMPRESSED_DATA ?
            (NTFSGet16(attr + 34) != 4 || NTFSGet64(attr + 16) || !DecodeNativeCompressed(image, attr, size, map)) :
            !DecodeSparseData(attr, size, image, map))
            goto done;
        for (j = 0; j < map->count; ++j) {
            const struct DataRun *run = &map->runs[j];

            if (run->lcn && !AppendAllocationRun(&plan, run->lcn, run->clusters, image->geometry.cluster_bytes * 8))
                goto done;
        }
    }
    /* Check all runs together so different streams cannot release a
     * cluster twice, and publish the releases with the directory edit. */
    ok = LoadVolumeBitmap(image, map, &reference) && CheckAllocationRuns(image, map, &plan) &&
        ChangeAllocationTail(image, map, reference, &plan, 0, 0, bitmaps);
done:
    free(map);
    free(plan.extended_runs);
    return ok;
}

static int CountLeafKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    (void)key;
    if (child)
        return 0;
    if (bytes)
        ++*(unsigned *)context;
    return 1;
}

/* Windows frees an index block with its last entry, and chkdsk rejects
 * an empty leaf. Removing a key in place must leave another behind;
 * otherwise the caller rewrites the tree, which drops the block. */
static int LeafKeepsEntry(uint8_t *leaf)
{
    unsigned keys = 0;

    return NTFSLogVisitIndexKeys(leaf, NTFS_NATIVE_INDEX_BYTES, 0, CountLeafKey, &keys) && keys > 1;
}

struct NativeDeletePair {
    const uint8_t *names[2], *keys[2];
    uint64_t reference;
    int other_entries, shared;
};

static int FindDeletePair(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct NativeDeletePair *pair = context;
    unsigned i;

    if (child)
        return 0;
    if (!bytes)
        return 1;
    if (NTFSGet64(key - 16) != pair->reference) {
        pair->other_entries = 1;
        return 1;
    }
    for (i = 0; i < 2; ++i) {
        if (!MatchesFileName(key, bytes, pair->names[i]))
            continue;
        if (pair->keys[i])
            return 0;
        pair->keys[i] = key - 16;
        return 1;
    }
    pair->other_entries = 1;
    return pair->shared;
}

static int DeleteIndexPair(uint8_t *parent, uint8_t *index, int allocated,
                           const uint8_t *name, const uint8_t *alias, uint64_t reference, int shared)
{
    struct NativeDeletePair pair = { .names = {name, alias}, .reference = reference, .shared = shared };
    uint8_t *value = allocated ? index : index + NTFSGet16(index + 20);
    unsigned bytes = allocated ? NTFS_NATIVE_INDEX_BYTES : NTFSGet32(index + 16);
    unsigned last;

    if (!NTFSLogVisitIndexKeys(value, bytes, !allocated, FindDeletePair, &pair) ||
        !pair.keys[0] || !pair.keys[1] || (allocated && !pair.other_entries))
        return 0;
    last = pair.keys[1] > pair.keys[0];
    return PatchDirectoryEntry(parent, index, allocated, pair.keys[last], NULL, 0) &&
        PatchDirectoryEntry(parent, index, allocated, pair.keys[!last], NULL, 0);
}

static int RemoveFileAlias(uint8_t *, const uint8_t *, const uint8_t *, unsigned *);
static enum NTFSNativeRename MoveRenamedSecurity(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                 unsigned, unsigned, struct NTFSNativeBitmaps *);
static enum NTFSNativeRename RepackRenamedIndex(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t,
                                                unsigned, unsigned, struct NTFSNativeBitmaps *,
                                                struct NTFSNativeIndexReplacement **);

enum NTFSNativeDelete NTFSLogImagePlanDelete(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, unsigned instance, struct NTFSNativeBitmaps *bitmaps, int replay,
                                             struct NTFSNativeIndexEdit *leaf,
                                             struct NTFSNativeIndexReplacement **rewrite, const uint8_t *saved_parent,
                                             const struct NTFSNativeIndexPreimage *retained)
{
    uint8_t *file = edit->after[0], *parent = edit->after[1], *key, *index;
    const uint8_t *name, *alias;
    uint64_t parent_ref, parent_id, reference;
    unsigned bytes, name_at, removed, links = NTFSGet16(edit->before[0] + 18);
    int unlink;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16);
    int directory = (NTFSGet16(edit->before[0] + 22) & NTFS_RECORD_DIRECTORY) != 0;
    struct DeleteAttributes attrs = {0};

    name = NamespaceFileName(edit->before[0], instance, &bytes, &name_at, &alias);
    if (!name || !sequence || !FindDeleteAttributes(edit->before[0], &attrs))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    removed = alias ? 2 : 1;
    unlink = instance != UINT32_MAX && links > removed;
    if ((attrs.reparse && (leaf || unlink)) || (alias && (retained || attrs.reparse)) ||
        !NativeFileRecord(image, edit->before[0], id, attrs.reparse ? name : NULL, unlink ? links : removed))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    parent_ref = NTFSGet64(name);
    parent_id = parent_ref & NTFS_REFERENCE_RECORD;
    if (!UserDirectoryNumber(parent_id) || parent_id == id)
        return NTFS_NATIVE_DELETE_UNSUPPORTED;

    memcpy(file, edit->before[0], FILE_RECORD_BYTES);
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    reference = id | (uint64_t)sequence << 48;
    if (directory) {
        enum NTFSNativeDelete status = CheckEmptyDeleteDirectory(image, edit->before[0], reference, &attrs);

        if (status != NTFS_NATIVE_DELETE_COMPLETE)
            return status;
    }
    index = leaf ? leaf->after : ResidentDirectoryIndex(parent, parent_ref);
    key = NULL;
    if (index && !alias)
        key = FindIndexKey(index, leaf != NULL, name, bytes, reference, 0, unlink);
    if (attrs.reparse && (!key || !ReparseNameMatches(name, key) ||
        !PlanReparseDelete(image, edit, reference, NTFSGet32(name + FILE_NAME_REPARSE_OFFSET), replay)))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        (!leaf && !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id)))
        return NTFS_NATIVE_DELETE_UNSUPPORTED;
    bitmaps->count = 0;
    if (unlink) {
        struct NTFSLogPatch patch = { .operation = NTFS_LOG_DELETE_ATTRIBUTE };

        if (alias && !RemoveFileAlias(file, edit->before[0], alias, &name_at))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        patch.record_offset = name_at;
        if (!NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        NTFSPut16(file + 18, links - removed);
    } else {
        if (!DescribeRecordBitmap(image, id, &bitmaps->maps[0]))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        bitmaps->count = 1;
        if (attrs.allocated_count && !PlanDeleteAllocation(image, edit->before[0], &attrs, bitmaps))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        NTFSPut16(file + 16, sequence == UINT16_MAX ? 1 : sequence + 1);
        NTFSPut16(file + 18, 0);
        NTFSPut16(file + 22, NTFSGet16(file + 22) & ~NTFS_RECORD_IN_USE);
    }
    if (alias) {
        /* A Win32 name and its DOS alias are one directory link. */
        if (index) {
            if (!DeleteIndexPair(parent, index, leaf != NULL, name, alias, reference, unlink))
                return leaf ? NTFS_NATIVE_DELETE_REPACK : NTFS_NATIVE_DELETE_UNSUPPORTED;
        } else {
            /* The replacement blocks are staged before the log is
             * published. Replay uses the saved parent mapping. */
            if (!rewrite || RewriteNativeTree(image, parent, name, bytes, reference, bitmaps, rewrite, saved_parent,
                                              NULL, NULL, NULL, NULL, 1, alias, unlink) != NTFS_NATIVE_RENAME_COMPLETE)
                return NTFS_NATIVE_DELETE_UNSUPPORTED;
        }
    } else if (key) {
        /* Replay rebuilds what the log recorded, so only a new commit
         * is steered to the tree rewrite. */
        if (leaf && !replay && !LeafKeepsEntry(index))
            return NTFS_NATIVE_DELETE_REPACK;
        if (!PatchDirectoryEntry(parent, index, leaf != NULL, key - 16, NULL, 0))
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
    } else {
        enum NTFSNativeRename status;
        unsigned bitmap_count = bitmaps->count;
        const struct NTFSNativeIndexPreimage no_workspace = {0};

        if (leaf || !rewrite)
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
        status = retained ? NTFS_NATIVE_RENAME_NO_SPACE :
            RewriteNativeIndex(image, parent, name, bytes, reference, bitmaps, rewrite, saved_parent, NULL, NULL, NULL);
        if (status == NTFS_NATIVE_RENAME_NO_SPACE && (!saved_parent || retained)) {
            struct NTFSNativeAllocation saved = {0};

            if (*rewrite)
                free((*rewrite)->positions);
            free(*rewrite);
            *rewrite = NULL;
            bitmaps->count = bitmap_count;
            memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
            /* A retained merge publishes a one-block mapping. The
             * separator substitution keeps the old stream in place. */
            if (!retained || (!retained->second && saved_parent &&
                ReadIndexAllocation(image, saved_parent, parent_ref, &saved) &&
                saved.size == NTFS_NATIVE_INDEX_BYTES)) {
                status = RewriteNativeTree(image, parent, name, bytes, reference, bitmaps, rewrite, saved_parent,
                                           NULL, NULL, NULL, retained ? retained : &no_workspace, 1, NULL, 0);
            }
            if (status != NTFS_NATIVE_RENAME_COMPLETE) {
                if (*rewrite) {
                    free((*rewrite)->in_place);
                    free((*rewrite)->positions);
                }
                free(*rewrite);
                *rewrite = NULL;
                bitmaps->count = bitmap_count;
                memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
                status = DeleteNativeSeparator(image, parent, name, bytes, reference, rewrite, retained, unlink,
                                               replay);
            }
        }
        if (status != NTFS_NATIVE_RENAME_COMPLETE)
            return NTFS_NATIVE_DELETE_UNSUPPORTED;
    }
    edit->changes[0].after_record = file;
    edit->changes[1].after_record = parent;
    return NTFS_NATIVE_DELETE_COMPLETE;
}

/* Room for a leaf or branch image which the log updates in place. */
static unsigned IndexPrefix(const struct NTFSLogImage *image)
{
    return NTFSNativeIndexLimit(NTFS_NATIVE_INDEX_PREFIX, image->geometry.cluster_bytes);
}

/* The same, for an image which must fit in an early-page backup. */
static unsigned EarlyIndexPrefix(const struct NTFSLogImage *image)
{
    return NTFSNativeIndexLimit(NTFS_NATIVE_EARLY_INDEX_PREFIX, image->geometry.cluster_bytes);
}

/* Repack the tree when a deletion empties a leaf. With a single
 * allocated leaf, also check whether the remaining keys fit in FILE. */
int NTFSLogImageCompactAfterDelete(struct NTFSNativeFileEdit *edit, const struct NTFSNativeIndexEdit *leaf)
{
    uint8_t *parent = edit->after[1], *index, *root, *allocation, *bitmap;
    unsigned end = NTFSGet32(leaf->after + 28), first = NTFSGet32(leaf->after + 24);
    unsigned used = NTFSGet32(parent + 24), bytes, length;

    if (end > NTFS_NATIVE_INDEX_PREFIX - 24 || first > end || end - first < 16)
        return 0;
    if (end - first == 16)
        return 1;
    if (leaf->vcn ||
        !(index = DirectoryIndexRoot(parent, leaf->reference, 1)) ||
        !(root = DirectoryRootValue(index, NTFSGet32(index + 4), &bytes)) ||
        root[28] != 1 || NTFSGet32(root + 20) != 40)
        return 0;

    allocation = index + NTFSGet32(index + 4);
    length = AttributeSize(allocation, parent + used - allocation);
    if (length < 64 || NTFSGet32(allocation) != ATTRIBUTE_INDEX_ALLOCATION ||
        !allocation[8] || NTFSGet64(allocation + 48) != NTFS_NATIVE_INDEX_BYTES)
        return 0;
    bitmap = allocation + length;
    length = AttributeSize(bitmap, parent + used - bitmap);
    return length && NTFSGet32(bitmap) == ATTRIBUTE_BITMAP &&
        80 + (end - first - 16) <= FILE_RECORD_BYTES - (used - (bitmap + length - index));
}

static enum NTFSNativeRename CheckNativeMove(const struct NTFSLogImage *image, const struct NTFSNativeFileEdit *edit,
                                            uint64_t id, uint64_t from, uint64_t target)
{
    uint8_t storage[FILE_RECORD_BYTES];
    uint64_t remaining = image->mft.size / FILE_RECORD_BYTES, parent = target;

    while (remaining--) {
        uint64_t number = parent & NTFS_REFERENCE_RECORD;
        const uint8_t *record, *name, *alias;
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
        name = FileNames(record, &bytes, NULL, &alias);
        if (!name)
            break;
        parent = NTFSGet64(name);
    }
    return NTFS_NATIVE_RENAME_UNSUPPORTED;
}

static int ResolveNativeLeaf(const struct NTFSLogImage *, const uint8_t *, const struct NTFSNativeName *,
                              uint64_t *, uint64_t *, unsigned *, int, const uint8_t *);

static enum NTFSNativeRename RepackRenameDestination(const struct NTFSLogImage *, uint8_t *,
                                                       const struct NTFSNativeName *, uint64_t, const uint8_t *,
                                                       struct NTFSNativeBitmaps *, struct NTFSNativeIndexReplacement **,
                                                       const uint8_t *, unsigned *);

static int RemoveFileAlias(uint8_t *file, const uint8_t *before, const uint8_t *alias, unsigned *primary)
{
    unsigned first, used, pos, size, bytes;

    if (!FileBounds(before, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(before + pos, used - pos)) != 0; pos += size) {
        if (NTFSGet32(before + pos) == ATTRIBUTE_NAME && ResidentValue(before + pos, size, &bytes) == alias) {
            const struct NTFSLogPatch patch = {
                .operation = NTFS_LOG_DELETE_ATTRIBUTE, .record_offset = pos
            };

            if (!NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch))
                return 0;
            if (pos < *primary)
                *primary -= size;
            NTFSPut16(file + 18, NTFSGet16(before + 18) - 1);
            return 1;
        }
    }
    return 0;
}

enum NTFSNativeRename NTFSLogImagePlanRename(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, const struct NTFSNativeName *name, unsigned *count,
                                             unsigned *ordinal, struct NTFSNativeIndexEdit *source_leaf,
                                             struct NTFSNativeIndexEdit *target_leaf,
                                             struct NTFSNativeBitmaps *bitmaps, struct NTFSNativeIndexReplacement **rewrite,
                                             const uint8_t *saved_parent,
                                             struct NTFSNativeIndexReplacement **target_rewrite, const uint8_t *saved_target,
                                             struct NTFSNativeIndexReplacement **own_rewrite)
{
    uint8_t *file = edit->after[0], *parent = edit->after[1], *destination;
    uint8_t *source_index, *target_index, *old_key, *fname;
    uint8_t entry[16 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    const uint8_t *old, *alias;
    uint64_t old_parent, reference;
    unsigned bytes, name_at, value, entry_bytes, to;
    int repack_source, shared;
    unsigned links = NTFSGet16(edit->before[0] + 18);
    struct RenameIndexScan *scan = NULL;
    struct NTFSLogPatch patch;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    /* Each planner attempt rebuilds its bitmap edits. */
    memset(&edit->security, 0, sizeof(edit->security));
    if (bitmaps)
        bitmaps->count = 0;
    if (!ValidRenameName(name->text, name->units) ||
        !(old = NamespaceFileName(edit->before[0], edit->source_instance, &bytes, &name_at, &alias)))
        return result;
    shared = edit->source_instance != UINT32_MAX && links > (alias ? 2 : 1);
    if (((alias || shared) && (NTFSGet32(old + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT)) ||
        !NativeFileRecord(image, edit->before[0], id, old, shared ? links : alias ? 2 : 1))
        return result;
    old_parent = NTFSGet64(old);
    to = old_parent == name->parent ? 1 : 2;
    if (to == 1 && bytes == FILE_NAME_BYTES + 2u * name->units &&
        !memcmp(old + FILE_NAME_BYTES, name->text, 2 * name->units))
        return NTFS_NATIVE_RENAME_UNCHANGED;
    /* The first of two logged leaves must also fit in a backup page.
     * Let the caller replan the move before either leaf is changed. */
    if (source_leaf && target_leaf && source_leaf != target_leaf &&
        source_leaf->bytes > EarlyIndexPrefix(image))
        return result;
    if ((target_rewrite && (to != 2 || target_leaf || !rewrite || !bitmaps)) ||
        (source_leaf && source_leaf->reference != old_parent) ||
        (target_leaf && target_leaf->reference != name->parent) || !UserDirectoryNumber(old_parent & NTFS_REFERENCE_RECORD) ||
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
    source_index = source_leaf ? source_leaf->after : ResidentDirectoryIndex(parent, old_parent);
    target_index = target_leaf ? target_leaf->after :
        target_rewrite ? NULL : ResidentDirectoryIndex(destination, name->parent);
    old_key = source_index && !alias ? FindIndexKey(source_index, source_leaf != NULL, old, bytes, reference, 0, shared) : NULL;
    repack_source = rewrite && !source_index && (to == 1 || target_index || target_rewrite);
    if ((!repack_source && (!source_index || (!alias && !old_key))) ||
        (!target_index && !target_rewrite && !(repack_source && to == 1)))
        return result;
    if (!repack_source && (NTFSGet32(old + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) &&
        !ReparseNameMatches(old, old_key))
        return result;

    if (!repack_source) {
        if (alias) {
            if (!DeleteIndexPair(parent, source_index, source_leaf != NULL, old, alias, reference, shared))
                return result;
        } else if (!PatchDirectoryEntry(parent, source_index, source_leaf != NULL, old_key - 16, NULL, 0)) {
            return result;
        }
    }
    if (target_index) {
        scan = calloc(1, sizeof(*scan));
        if (!scan)
            goto done;
        scan->name = name;
        scan->reference = reference;
        scan->shared_reference = shared;
        if (!InitLogCollation(&scan->collation, image) ||
            !(target_leaf ? NTFSLogVisitIndexKeys(target_index, sizeof(target_leaf->after), 0, FindRenamePosition, scan) :
              NTFSLogVisitIndexKeys(target_index + NTFSGet16(target_index + 20), NTFSGet32(target_index + 16), 1,
                                    FindRenamePosition, scan))) {
            if (scan->conflict)
                result = NTFS_NATIVE_RENAME_EXISTS;
            goto done;
        }
    }

    fname = entry + 16;
    memcpy(fname, old, FILE_NAME_BYTES);
    NTFSPut64(fname, name->parent);
    fname[64] = name->units;
    fname[65] = name->name_space;
    memcpy(fname + FILE_NAME_BYTES, name->text, 2 * name->units);
    entry_bytes = FILE_NAME_BYTES + 2u * name->units;
    NTFSPut64(entry, reference);
    NTFSPut16(entry + 8, (16 + entry_bytes + 7u) & ~7u);
    NTFSPut16(entry + 10, entry_bytes);
    /* Like Windows, drop the old short alias when the long name moves.
     * The new name uses the same namespace as an ordinary native rename. */
    if (alias && !RemoveFileAlias(file, edit->before[0], alias, &name_at))
        goto done;
    result = MoveRenamedSecurity(image, edit, name_at, entry_bytes, bitmaps);
    if (result == NTFS_NATIVE_RENAME_COMPLETE)
        result = RepackRenamedIndex(image, edit, reference, name_at, entry_bytes, bitmaps, own_rewrite);
    if (result != NTFS_NATIVE_RENAME_COMPLETE)
        goto done;
    result = NTFS_NATIVE_RENAME_UNSUPPORTED;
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
    if (shared) {
        uint8_t scratch[FILE_RECORD_BYTES];

        if (!NTFSOrderFileNames(file, scratch, sizeof(scratch)))
            goto done;
    }
    if (repack_source) {
        result = (target_rewrite || alias || shared) ?
            RewriteNativeTree(image, parent, old, bytes, reference, bitmaps, rewrite, saved_parent,
                              to == 1 ? name : NULL, to == 1 ? entry : NULL, to == 1 ? ordinal : NULL,
                              NULL, 0, alias, shared) :
            RewriteNativeIndex(image, parent, old, bytes, reference, bitmaps, rewrite, saved_parent,
                               to == 1 ? name : NULL, entry, ordinal);
        if (result != NTFS_NATIVE_RENAME_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RENAME_UNSUPPORTED;
    }
    if (target_rewrite) {
        result = RepackRenameDestination(image, destination, name, reference, entry, bitmaps,
                                          target_rewrite, saved_target, ordinal);
        if (result != NTFS_NATIVE_RENAME_COMPLETE)
            goto done;
        result = NTFS_NATIVE_RENAME_UNSUPPORTED;
    }
    if (target_index &&
        !PatchDirectoryEntry(destination, target_index, target_leaf != NULL, scan->insert, entry, NTFSGet16(entry + 8))) {
        result = NTFS_NATIVE_RENAME_NO_SPACE;
        goto done;
    }
    if (target_leaf) {
        unsigned used = 24 + NTFSGet32(target_leaf->after + 28);

        if (used > IndexPrefix(image))
            goto done;
        if (used > target_leaf->bytes)
            target_leaf->bytes = used;
    }
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id))
        goto done;
    edit->changes[0].after_record = file;
    *count = 1;
    if (!source_leaf) {
        if (!DescribeLogFileRecord(image, &edit->changes[*count], edit->before[1], old_parent & NTFS_REFERENCE_RECORD))
            goto done;
        edit->changes[(*count)++].after_record = parent;
    }
    if (to == 2 && !target_leaf) {
        if (!DescribeLogFileRecord(image, &edit->changes[*count], edit->before[2], name->parent & NTFS_REFERENCE_RECORD))
            goto done;
        edit->changes[(*count)++].after_record = destination;
    }
    if (scan)
        *ordinal = (target_leaf ? target_leaf->ordinal_base : 0) + scan->ordinal;
    /* DOS lists allocated blocks in VCN order. The caller removes the
     * old ordinal before inserting the new one, shifting later blocks. */
    if (to == 1 && source_leaf && target_leaf && source_leaf->vcn < target_leaf->vcn &&
        target_leaf->ordinal_base)
        --*ordinal;
    result = NTFS_NATIVE_RENAME_COMPLETE;
done:
    free(scan);
    return result;
}

/* Windows clears only the in-use flag when it deletes a file, so a free
 * record may keep its directory flag, link count and base reference. */
static int FreeCreateRecord(const uint8_t *record, uint64_t number)
{
    static const uint8_t blank[FILE_RECORD_BYTES];
    unsigned first, used;

    return !memcmp(record, blank, sizeof(blank)) ||
        (FileBounds(record, &first, &used) && FileRecordNumberMatches(record, number) &&
         !(NTFSGet16(record + 22) & NTFS_RECORD_IN_USE));
}

static enum NTFSNativeCreate FindFreeRecord(const struct NTFSLogImage *image, uint8_t *record, uint64_t *id)
{
    static const uint8_t blank[FILE_RECORD_BYTES];
    const uint64_t records = image->mft.size / FILE_RECORD_BYTES;
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    uint8_t sector[BOOT_SECTOR_BYTES];
    uint64_t at, reference, limit;
    int invalid_free_slot = 0;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!bitmap || !LoadRecordBitmap(image, bitmap, &reference) || (records + 7) / 8 > bitmap->size ||
        !StreamClear(image, GUARD_LIVE & ~(1u << GUARD_MFT), bitmap))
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
            if (sector[number / 8 - at] & (1u << (number & 7)))
                continue;
            if (!ReadStream(image, &image->mft, number * FILE_RECORD_BYTES, record, FILE_RECORD_BYTES))
                goto done;
            if ((memcmp(record, blank, sizeof(blank)) &&
                 NTFSDecodeRecord(record, FILE_RECORD_BYTES, "FILE") != NTFS_RECORD_OK) ||
                !FreeCreateRecord(record, number)) {
                invalid_free_slot = 1;
                continue;
            }
            *id = number;
            result = NTFS_NATIVE_CREATE_COMPLETE;
            goto done;
        }
    }
    /* An invalid record marked free needs repair. Extending the table
     * would let creation bypass that inconsistency. */
    result = invalid_free_slot ? NTFS_NATIVE_CREATE_NO_SPACE : NTFS_NATIVE_CREATE_MFT_FULL;
done:
    free(bitmap);
    return result;
}

enum NTFSNativeCreate NTFSLogImageFindCreateSlot(const struct NTFSLogImage *image,
                                                 struct NTFSNativeFileEdit *edit, uint64_t *id)
{
    return FindFreeRecord(image, edit->before[0], id);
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

/* A promoted $I30 needs a root with a child pointer, a one-run
 * allocation and its $BITMAP. */
#define PROMOTED_INDEX_BYTES (88u + 80u + 40u)

static int CheckStagedSecurity(const struct NTFSLogImage *image, const struct NTFSNativeAllocation *plan,
                               const uint8_t *data, unsigned bytes)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    uint8_t *raw = malloc(2 * cluster), *expected = raw + cluster;
    uint64_t at = 0, j;
    unsigned i;
    int ok = raw != NULL;

    for (i = 0; ok && i < plan->count; ++i) {
        for (j = 0; ok && j < plan->runs[i].clusters; ++j, at += cluster) {
            memset(expected, 0, cluster);
            if (at < bytes)
                memcpy(expected, data + at, bytes - at < cluster ? bytes - at : cluster);
            ok = NTFSLogImageRead(image, (plan->runs[i].lcn + j) * cluster, raw, cluster) &&
                !memcmp(raw, expected, cluster);
        }
    }
    free(raw);
    return ok;
}

/* A resident descriptor beside a long directory name can leave no
 * room to promote the index. Such a directory keeps its descriptor in
 * new clusters, staged before the transaction like a new index block. */
static enum NTFSNativeCreate PlaceSecurity(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                  unsigned bytes, struct NTFSNativeBitmaps *bitmaps)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    struct NTFSNativeAllocation *plan = &edit->security;
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    uint64_t reference, clusters = (bytes + cluster - 1u) / cluster;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    unsigned i;

    if (!bitmap || !LoadVolumeBitmap(image, bitmap, &reference))
        goto done;
    if (edit->saved_file) {
        const uint8_t *saved = edit->saved_file, *attr = NULL;
        unsigned first, used, pos, size;

        if (!FileBounds(saved, &first, &used))
            goto done;
        for (pos = first; (size = AttributeSize(saved + pos, used - pos)) != 0; pos += size)
            if (NTFSGet32(saved + pos) == 0x50) {
                attr = saved + pos;
                break;
            }
        if (!attr || !attr[8] || attr[9] || NTFSGet16(attr + 12) ||
            !DescribeAllocatedStream(image, attr, size, plan) || plan->size != bytes || plan->clusters != clusters)
            goto done;
    } else {
        enum NTFSNativeResize allocated = ResizeAllocation(image, bitmap, plan, clusters, bitmaps, reference);

        if (allocated != NTFS_NATIVE_RESIZE_COMPLETE) {
            if (allocated == NTFS_NATIVE_RESIZE_NO_SPACE)
                result = NTFS_NATIVE_CREATE_NO_SPACE;
            goto done;
        }
        plan->size = bytes;
    }
    if (!CheckAllocationRuns(image, bitmap, plan))
        goto done;
    for (i = 0; i < plan->count; ++i)
        if (ReservedClusters(bitmaps, reference, cluster * 8, plan->runs[i].lcn, plan->runs[i].clusters))
            goto done;
    if (!ChangeAllocationTail(image, bitmap, reference, plan, 0, 1, bitmaps) ||
        (edit->saved_file && !CheckStagedSecurity(image, plan, edit->security_data, bytes)))
        goto done;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(bitmap);
    return result;
}

/* Describe the staged clusters as mkntfs does, with no name and the
 * mapping pairs at offset 64. */
static unsigned BuildStoredSecurity(const struct NTFSLogImage *image, const struct NTFSNativeAllocation *plan,
                                    unsigned bytes, unsigned instance, uint8_t *attr, unsigned capacity)
{
    unsigned run_bytes;

    if (capacity < 64u)
        return 0;
    memset(attr, 0, capacity);
    run_bytes = EncodeAllocationRuns(attr + 64, capacity - 64u, plan, 0, plan->clusters);
    if (!run_bytes || 64u + run_bytes + 7u > capacity)
        return 0;
    NTFSPut32(attr, 0x50);
    NTFSPut32(attr + 4, (64u + run_bytes + 7u) & ~7u);
    attr[8] = 1;
    NTFSPut16(attr + 10, 64);
    NTFSPut16(attr + 14, instance);
    NTFSPut64(attr + 24, plan->clusters - 1);
    NTFSPut16(attr + 32, 64);
    NTFSPut64(attr + 40, plan->clusters * image->geometry.cluster_bytes);
    NTFSPut64(attr + 48, bytes);
    NTFSPut64(attr + 56, bytes);
    return NTFSGet32(attr + 4);
}

/* A rename can lengthen a directory's name past the room it needs to
 * promote its index. Move a resident descriptor out, as create does. */
static enum NTFSNativeRename MoveRenamedSecurity(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                 unsigned name_at, unsigned name_bytes,
                                                 struct NTFSNativeBitmaps *bitmaps)
{
    uint8_t *file = edit->after[0];
    uint8_t attr[64 + 17 * NTFS_NATIVE_DATA_RUNS + 8];
    const uint8_t *value = NULL;
    unsigned first, used, pos, size, kept, at = 0, bytes = 0, stored;
    struct NTFSLogPatch patch = { .operation = NTFS_LOG_DELETE_ATTRIBUTE };
    enum NTFSNativeCreate placed;

    if (!(NTFSGet16(file + 22) & NTFS_RECORD_DIRECTORY))
        return NTFS_NATIVE_RENAME_COMPLETE;
    if (!FileBounds(file, &first, &used))
        return NTFS_NATIVE_RENAME_UNSUPPORTED;
    kept = used - NTFSGet32(file + name_at + 4) + ((NTFSGet16(file + name_at + 20) + name_bytes + 7u) & ~7u);
    for (pos = first; (size = AttributeSize(file + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attribute = file + pos;
        unsigned type = NTFSGet32(attribute);

        if ((type == ATTRIBUTE_INDEX_ROOT || type == ATTRIBUTE_INDEX_ALLOCATION || type == ATTRIBUTE_BITMAP) &&
            HasFilenameIndexName(attribute, size))
            kept -= size;
        else if (type == 0x50 && !attribute[8] && !attribute[9] && !NTFSGet16(attribute + 12)) {
            at = pos;
            value = ResidentValue(attribute, size, &bytes);
        }
    }
    if (kept + PROMOTED_INDEX_BYTES <= FILE_RECORD_BYTES || !value || !bytes || bytes > NTFS_NATIVE_SECURITY_BYTES)
        return NTFS_NATIVE_RENAME_COMPLETE;
    if (!bitmaps)
        return NTFS_NATIVE_RENAME_UNSUPPORTED;
    memcpy(edit->security_data, value, bytes);
    placed = PlaceSecurity(image, edit, bytes, bitmaps);
    if (placed != NTFS_NATIVE_CREATE_COMPLETE)
        return placed == NTFS_NATIVE_CREATE_NO_SPACE ? NTFS_NATIVE_RENAME_NO_SPACE : NTFS_NATIVE_RENAME_UNSUPPORTED;
    stored = BuildStoredSecurity(image, &edit->security, bytes, NTFSGet16(file + at + 14), attr, sizeof(attr));
    patch.record_offset = at;
    if (!stored || !NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch))
        return NTFS_NATIVE_RENAME_UNSUPPORTED;
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_CREATE_ATTRIBUTE, .record_offset = at, .data = attr, .bytes = stored
    };
    return NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch) ?
        NTFS_NATIVE_RENAME_COMPLETE : NTFS_NATIVE_RENAME_UNSUPPORTED;
}

/* The staged descriptor and the record bitmap home must be independent. */
static int DescribeCreatedBitmap(const struct NTFSLogImage *image, const struct NTFSNativeFileEdit *edit,
                                 uint64_t id, struct NTFSNativeBitmaps *bitmaps)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    const struct NTFSNativeAllocation *plan = &edit->security;
    unsigned i;

    if (!DescribeRecordBitmap(image, id, &bitmaps->maps[0]))
        return 0;
    for (i = 0; i < plan->count; ++i)
        if (bitmaps->maps[0].at / cluster >= plan->runs[i].lcn &&
            bitmaps->maps[0].at / cluster < plan->runs[i].lcn + plan->runs[i].clusters)
            return 0;
    return 1;
}

static uint8_t *BuildCreatedRecord(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                   uint64_t id, const struct NTFSNativeNewFile *file, uint16_t sequence,
                                   unsigned key_bytes, struct NTFSNativeBitmaps *bitmaps,
                                   enum NTFSNativeCreate *result)
{
    uint8_t *security = edit->security_data, *record = edit->after[0], *next = record + 56;
    uint8_t stored_security[64 + 17 * NTFS_NATIVE_DATA_RUNS + 8];
    unsigned size, named, stored;
    uint8_t *info, *key, *root;
    unsigned i;

    /* Each planner attempt rebuilds the bitmap edits after the record's own. */
    memset(&edit->security, 0, sizeof(edit->security));
    bitmaps->count = 1;
    size = ReadChildSecurity(image, edit->before[1], file, security);
    if (!size)
        return NULL;
    named = 56u + 72u + ((24u + key_bytes + 7u) & ~7u) + 8u;
    stored = (24u + size + 7u) & ~7u;
    if (file->directory && named + stored + PROMOTED_INDEX_BYTES > FILE_RECORD_BYTES) {
        enum NTFSNativeCreate placed = PlaceSecurity(image, edit, size, bitmaps);

        if (placed != NTFS_NATIVE_CREATE_COMPLETE) {
            *result = placed;
            return NULL;
        }
        stored = BuildStoredSecurity(image, &edit->security, size, 2, stored_security, sizeof(stored_security));
        if (!stored)
            return NULL;
    }
    if (named + stored + (file->directory ? 80u : 24u) > FILE_RECORD_BYTES)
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
    if (edit->security.count) {
        memcpy(next, stored_security, stored);
        next += stored;
    } else {
        memcpy(AppendCreateAttribute(&next, 0x50, 2, size, 0), security, size);
    }
    NTFSPut64(key, file->name.parent);
    for (i = 0; i < 4; ++i) {
        NTFSPut64(info + i * 8, file->time);
        NTFSPut64(key + 8 + i * 8, file->time);
    }
    NTFSPut32(info + 32, 0x20); /* Archive. */
    NTFSPut32(key + 56, file->directory ? 0x10000020u : 0x20u);
    key[64] = file->name.units;
    key[65] = file->name.name_space;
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

    if (!name || name[65] > NTFS_NAME_WIN32 || (flags & ~NTFS_RECORD_DIRECTORY) != NTFS_RECORD_IN_USE)
        return 0;
    file->name = NativeNameFromValue(name);
    file->time = NTFSGet64(name + 8);
    file->directory = (flags & NTFS_RECORD_DIRECTORY) != 0;
    return 1;
}

static int ReadIndexAllocation(const struct NTFSLogImage *image, const uint8_t *record, uint64_t reference,
                                struct NTFSNativeAllocation *plan)
{
    unsigned first, used, at, size;

    if (!DirectoryRecordMatches(record, reference, &first, &used))
        return 0;
    for (at = first; (size = AttributeSize(record + at, used - at)) != 0; at += size) {
        const uint8_t *attr = record + at;
        unsigned type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST)
            return 0;
        if (type == ATTRIBUTE_INDEX_ALLOCATION && HasFilenameIndexName(attr, size)) {
            if (!attr[8] || NTFSGet16(attr + 12) || plan->count ||
                !DescribeAllocatedStream(image, attr, size, plan))
                return 0;
        }
    }
    return used - at >= 4 && NTFSGet32(record + at) == UINT32_MAX && plan->count;
}

int NTFSLogImageRenameTargetRepacked(const struct NTFSLogImage *image, const uint8_t *before,
                                     const uint8_t *after, uint64_t reference)
{
    struct NTFSNativeAllocation old = {0}, next = {0};

    return ReadIndexAllocation(image, after, reference, &next) &&
        (!ReadIndexAllocation(image, before, reference, &old) ||
         old.count != next.count || memcmp(old.runs, next.runs, next.count * sizeof(next.runs[0])));
}

static uint64_t IndexCluster(const struct NTFSNativeAllocation *plan, uint64_t vcn)
{
    unsigned i;

    for (i = 0; i < plan->count; ++i) {
        if (vcn < plan->runs[i].clusters)
            return plan->runs[i].lcn + vcn;
        vcn -= plan->runs[i].clusters;
    }
    return 0;
}

/* An INDX block spans whole clusters. Its VCN counts clusters, while
 * the $I30 bitmap has one bit per block. */
static unsigned IndexStride(const struct NTFSLogImage *image)
{
    const unsigned cluster = image->geometry.cluster_bytes;

    return image->geometry.index_bytes == NTFS_NATIVE_INDEX_BYTES && cluster <= NTFS_NATIVE_INDEX_BYTES ?
        NTFS_NATIVE_INDEX_BYTES / cluster : 0;
}

/* Index writes and their log records address a block as consecutive
 * clusters. Return the volume offset, or 0 if the block is split. */
static uint64_t IndexBlockHome(const struct NTFSLogImage *image, const struct NTFSNativeAllocation *plan,
                               uint64_t vcn)
{
    const unsigned stride = IndexStride(image);
    uint64_t lcn = stride && !(vcn % stride) ? IndexCluster(plan, vcn) : 0;
    unsigned i;

    for (i = 1; lcn && i < stride; ++i)
        if (IndexCluster(plan, vcn + i) != lcn + i)
            return 0;
    return lcn * image->geometry.cluster_bytes;
}

/* New blocks stay unallocated until the parent and bitmap transaction.
 * Replay takes the new run list from the redo and proves the staged data. */
static enum NTFSNativeCreate AllocateIndexReplacement(const struct NTFSLogImage *image,
                                                       const uint8_t *saved_parent, uint64_t reference,
                                                       struct NTFSNativeAllocation *plan, unsigned blocks,
                                                       const struct NTFSNativeAllocation *retired,
                                                       struct NTFSNativeBitmaps *bitmaps)
{
    const unsigned cluster = image->geometry.cluster_bytes, stride = IndexStride(image);
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    uint64_t bitmap_ref;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    unsigned i, j;

    if (!stride || !bitmap || !LoadVolumeBitmap(image, bitmap, &bitmap_ref))
        goto done;
    if (saved_parent) {
        if (blocks && (!ReadIndexAllocation(image, saved_parent, reference, plan) ||
            plan->clusters != (uint64_t)blocks * stride || plan->size != (uint64_t)blocks * NTFS_NATIVE_INDEX_BYTES))
            goto done;
    } else {
        enum NTFSNativeResize allocated = ResizeAllocation(image, bitmap, plan, (uint64_t)blocks * stride,
                                                           bitmaps, bitmap_ref);

        for (i = 0; allocated == NTFS_NATIVE_RESIZE_COMPLETE && i < blocks; ++i)
            if (!IndexBlockHome(image, plan, (uint64_t)i * stride))
                break;
        /* A block must not span two extents. If the clusters chosen for
         * the whole stream do that, take consecutive clusters per block. */
        if (allocated == NTFS_NATIVE_RESIZE_COMPLETE && i < blocks) {
            *plan = (struct NTFSNativeAllocation){0};
            for (i = 0; allocated == NTFS_NATIVE_RESIZE_COMPLETE && i < blocks; ++i) {
                allocated = ResizeAllocation(image, bitmap, plan, (uint64_t)(i + 1) * stride, bitmaps, bitmap_ref);
                if (allocated == NTFS_NATIVE_RESIZE_COMPLETE && !IndexBlockHome(image, plan, (uint64_t)i * stride))
                    allocated = NTFS_NATIVE_RESIZE_NO_SPACE;
            }
        }
        if (allocated != NTFS_NATIVE_RESIZE_COMPLETE) {
            if (allocated == NTFS_NATIVE_RESIZE_NO_SPACE)
                result = NTFS_NATIVE_CREATE_NO_SPACE;
            goto done;
        }
        plan->size = (uint64_t)blocks * NTFS_NATIVE_INDEX_BYTES;
    }
    for (i = 0; i < blocks; ++i)
        if (!IndexBlockHome(image, plan, (uint64_t)i * stride))
            goto done;
    if (!CheckAllocationRuns(image, bitmap, plan) ||
        (retired && !CheckAllocationRuns(image, bitmap, retired)))
        goto done;
    for (i = 0; i < plan->count; ++i)
        if (ReservedClusters(bitmaps, bitmap_ref, cluster * 8, plan->runs[i].lcn, plan->runs[i].clusters))
            goto done;
    for (i = 0; retired && i < retired->count; ++i) {
        const struct NTFSNativeDataRun *old = &retired->runs[i];

        for (j = 0; j < plan->count; ++j) {
            const struct NTFSNativeDataRun *replacement = &plan->runs[j];

            if (old->lcn < replacement->lcn + replacement->clusters &&
                replacement->lcn < old->lcn + old->clusters)
                goto done;
        }
    }
    if (!ChangeAllocationTail(image, bitmap, bitmap_ref, plan, 0, 1, bitmaps) ||
        (retired && !ChangeAllocationTail(image, bitmap, bitmap_ref, retired, 0, 0, bitmaps)))
        goto done;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(bitmap);
    return result;
}

static int InstallNativeIndex(const struct NTFSLogImage *image, uint8_t *parent, uint8_t *index,
                               const struct NTFSNativeAllocation *plan, const uint8_t *old_allocation,
                               const uint8_t *old_bitmap, const uint8_t *pivot)
{
    uint8_t runs[17 * NTFS_NATIVE_DATA_RUNS + 1], *next = index, *root, *allocation;
    const unsigned stride = IndexStride(image);
    const uint64_t blocks = stride ? plan->clusters / stride : 0;
    unsigned run_bytes = EncodeAllocationRuns(runs, sizeof(runs), plan, 0, plan->clusters);
    unsigned allocation_bytes = (72 + run_bytes + 7u) & ~7u;
    unsigned old_bytes = NTFSGet32(index + 4), used = NTFSGet32(parent + 24);
    unsigned pivot_bytes = pivot ? NTFSGet16(pivot + 8) + 8 : 0;
    unsigned slot_bytes = ((blocks + 63) / 64) * 8;
    unsigned bytes = 88 + pivot_bytes + allocation_bytes + 32 + slot_bytes;
    unsigned at = index - parent, pos, size;
    unsigned instance = NTFSGet16(parent + 40), root_instance = NTFSGet16(index + 14);
    unsigned allocation_instance = instance, bitmap_instance = instance + 1;

    if (!run_bytes || !blocks || plan->clusters % stride)
        return 0;
    if (old_allocation) {
        old_bytes = old_bitmap + NTFSGet32(old_bitmap + 4) - index;
        allocation_instance = NTFSGet16(old_allocation + 14);
        bitmap_instance = NTFSGet16(old_bitmap + 14);
    } else {
        if (instance > UINT16_MAX - 2)
            return 0;
        /* Insert the new allocation and bitmap directly after $I30's root. */
        for (pos = NTFSGet16(parent + 20); (size = AttributeSize(parent + pos, used - pos)) != 0; pos += size) {
            unsigned id = NTFSGet16(parent + pos + 14);

            if (id == instance || id == instance + 1 ||
                (pos > at && NTFSGet32(parent + pos) <= ATTRIBUTE_BITMAP))
                return 0;
        }
    }
    if (!slot_bytes || bytes > FILE_RECORD_BYTES - (used - old_bytes))
        return 0;
    memmove(index + bytes, index + old_bytes, used - at - old_bytes);
    memset(index, 0, bytes);
    if (bytes < old_bytes)
        memset(parent + used - old_bytes + bytes, 0, old_bytes - bytes);
    NTFSPut32(parent + 24, used - old_bytes + bytes);
    if (!old_allocation)
        NTFSPut16(parent + 40, instance + 2);

    root = AppendCreateAttribute(&next, ATTRIBUTE_INDEX_ROOT, root_instance, 56 + pivot_bytes, 1);
    NTFSPut32(root, ATTRIBUTE_NAME);
    NTFSPut32(root + 4, 1);
    NTFSPut32(root + 8, NTFS_NATIVE_INDEX_BYTES);
    root[12] = stride;
    NTFSPut32(root + 16, 16);
    NTFSPut32(root + 20, 40 + pivot_bytes);
    NTFSPut32(root + 24, 40 + pivot_bytes);
    root[28] = 1;
    if (pivot_bytes) {
        memcpy(root + 32, pivot, pivot_bytes - 8);
        NTFSPut16(root + 40, pivot_bytes);
        NTFSPut16(root + 44, 1);
        /* The pivot's left child has VCN 0. */
    }
    NTFSPut16(root + 40 + pivot_bytes, 24);
    NTFSPut16(root + 44 + pivot_bytes, 3);
    NTFSPut64(root + 48 + pivot_bytes, (blocks - 1) * stride);

    allocation = next;
    NTFSPut32(allocation, ATTRIBUTE_INDEX_ALLOCATION);
    NTFSPut32(allocation + 4, allocation_bytes);
    allocation[8] = 1;
    allocation[9] = 4;
    NTFSPut16(allocation + 10, 64);
    NTFSPut16(allocation + 14, allocation_instance);
    NTFSPut64(allocation + 24, plan->clusters - 1);
    NTFSPut16(allocation + 32, 72);
    NTFSPut64(allocation + 40, plan->size);
    NTFSPut64(allocation + 48, plan->size);
    NTFSPut64(allocation + 56, plan->size);
    memcpy(allocation + 64, FilenameIndexName, sizeof(FilenameIndexName));
    memcpy(allocation + 72, runs, run_bytes);
    next += allocation_bytes;
    root = AppendCreateAttribute(&next, ATTRIBUTE_BITMAP, bitmap_instance, slot_bytes, 1);
    memset(root, 0xff, blocks / 8);
    if (blocks % 8)
        root[blocks / 8] = (1u << (blocks % 8)) - 1;
    return 1;
}

static int CheckStagedIndexBlocks(const struct NTFSLogImage *image, const struct NTFSNativeIndexReplacement *edit)
{
    uint8_t raw[NTFS_NATIVE_INDEX_BYTES];
    const uint8_t *expected = edit->blocks;
    const unsigned stride = IndexStride(image);
    uint64_t vcn, at;

    if (!stride)
        return 0;
    for (vcn = 0; vcn < edit->allocation.clusters; vcn += stride, expected += sizeof(raw))
        if (!(at = IndexBlockHome(image, &edit->allocation, vcn)) ||
            !NTFSLogImageRead(image, at, raw, sizeof(raw)) || memcmp(raw, expected, sizeof(raw)))
            return 0;
    return 1;
}

static int IndexAllocationDisjoint(const struct NTFSLogImage *image, const struct NTFSNativeAllocation *plan,
                                   const struct NTFSNativeBitmaps *bitmaps)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    unsigned i, j;

    for (i = 0; i < plan->count; ++i) {
        const struct NTFSNativeDataRun *run = &plan->runs[i];
        uint64_t first = run->lcn * cluster, limit = first + run->clusters * cluster;

        for (j = 0; j < bitmaps->count; ++j) {
            uint64_t at = NTFSNativeBitmapAt(bitmaps, j)->at;

            if (first <= at && at < limit)
                return 0;
        }
    }
    return 1;
}

static enum NTFSNativeCreate PromoteResidentIndex(const struct NTFSLogImage *image,
                                                   uint8_t *parent, uint8_t *index, uint64_t reference,
                                                   const uint8_t *insert, const uint8_t *entry,
                                                   struct NTFSNativeBitmaps *bitmaps,
                                                   struct NTFSNativeIndexReplacement **promotion,
                                                   const uint8_t *saved_parent)
{
    unsigned root_bytes, first, used, before, length = NTFSGet16(entry + 8);
    const uint8_t *root = DirectoryRootValue(index, NTFSGet32(index + 4), &root_bytes);
    uint8_t decoded[NTFS_NATIVE_INDEX_BYTES] = {0};
    const unsigned entries = 64;
    struct NTFSNativeIndexReplacement *p;
    enum NTFSNativeCreate result;

    if (!IndexStride(image) || !root || root[12] != IndexStride(image))
        return NTFS_NATIVE_CREATE_NO_SPACE;
    first = NTFSGet32(root + 16) + 16;
    used = NTFSGet32(root + 20) + 16;
    before = insert - (root + first);
    if (first > used || used > root_bytes || before > used - first ||
        entries + used - first + length > NTFS_NATIVE_INDEX_PREFIX)
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    p = calloc(1, sizeof(*p) + sizeof(decoded));
    if (!p)
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    *promotion = p;
    p->pivot_ordinal = UINT32_MAX;
    result = AllocateIndexReplacement(image, saved_parent, reference, &p->allocation, 1, NULL, bitmaps);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        return result;

    memcpy(decoded, "INDX", 4);
    NTFSPut16(decoded + 4, 40);
    NTFSPut16(decoded + 6, 9);
    NTFSPut32(decoded + 24, entries - 24);
    NTFSPut32(decoded + 28, entries - 24 + used - first + length);
    NTFSPut32(decoded + 32, sizeof(decoded) - 24);
    memcpy(decoded + entries, root + first, before);
    memcpy(decoded + entries + before, entry, length);
    memcpy(decoded + entries + before + length, insert, used - first - before);
    if (NTFSEncodeRecord(decoded, p->blocks, sizeof(decoded), "INDX") != NTFS_RECORD_OK ||
        !InstallNativeIndex(image, parent, index, &p->allocation, NULL, NULL, NULL))
        return NTFS_NATIVE_CREATE_NO_SPACE;
    if (saved_parent && !CheckStagedIndexBlocks(image, p))
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    return NTFS_NATIVE_CREATE_COMPLETE;
}

enum NTFSNativeCreate NTFSLogImagePlanCreate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                             uint64_t id, const struct NTFSNativeNewFile *file,
                                             struct NTFSNativeBitmaps *bitmaps, unsigned *ordinal,
                                             struct NTFSNativeIndexReplacement **promotion, const uint8_t *saved_parent)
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
    key = BuildCreatedRecord(image, edit, id, file, sequence, key_bytes, bitmaps, &result);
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
        if (!promotion || !NTFSLogIndexNamesInOrder(parent, FILE_RECORD_BYTES, index - parent, 1,
                                                   NTFSLogCompareIndexKeys, &scan->collation)) {
            result = NTFS_NATIVE_CREATE_NO_SPACE;
            goto done;
        }
        result = PromoteResidentIndex(image, parent, index, file->name.parent, scan->insert, entry,
                                      bitmaps, promotion, saved_parent);
        if (result != NTFS_NATIVE_CREATE_COMPLETE)
            goto done;
    }
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id) ||
        !DescribeCreatedBitmap(image, edit, id, bitmaps)) {
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
        goto done;
    }
    /* The staged block and both bitmap homes must be independent. */
    if (promotion && *promotion && !IndexAllocationDisjoint(image, &(*promotion)->allocation, bitmaps)) {
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
        goto done;
    }
    edit->changes[0].after_record = edit->after[0];
    edit->changes[0].raw_file = 1;
    edit->changes[1].after_record = edit->after[1];
    bitmaps->maps[0].allocate = 1;
    *ordinal = scan->ordinal;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(scan);
    return result;
}

struct SplitIndexWork {
    struct RenameIndexScan scan;
    uint8_t leaf[NTFS_NATIVE_INDEX_BYTES];
    uint8_t entries[NTFS_NATIVE_INDEX_BYTES + 16 + FILE_NAME_BYTES + 2 * 255 + 8];
};

static int StoreSplitLeaf(uint8_t *raw, uint64_t vcn, const uint8_t *keys, unsigned bytes)
{
    uint8_t leaf[NTFS_NATIVE_INDEX_BYTES] = {0};
    const unsigned entries = 64;

    if (entries + bytes + 16 > NTFS_NATIVE_INDEX_PREFIX)
        return 0;
    memcpy(leaf, "INDX", 4);
    NTFSPut16(leaf + 4, 40);
    NTFSPut16(leaf + 6, 9);
    NTFSPut64(leaf + 16, vcn);
    NTFSPut32(leaf + 24, entries - 24);
    NTFSPut32(leaf + 28, entries - 24 + bytes + 16);
    NTFSPut32(leaf + 32, sizeof(leaf) - 24);
    memcpy(leaf + entries, keys, bytes);
    NTFSPut16(leaf + entries + bytes + 8, 16);
    NTFSPut16(leaf + entries + bytes + 12, 2);
    return NTFSEncodeRecord(leaf, raw, sizeof(leaf), "INDX") == NTFS_RECORD_OK;
}

static uint8_t *BalancedIndexPivot(uint8_t *keys, unsigned total, unsigned available, unsigned *ordinal)
{
    uint8_t *pivot = NULL;
    unsigned pos, rank, distance = UINT32_MAX;

    for (pos = 0, rank = 0; pos < total; ) {
        uint8_t *candidate = keys + pos;
        unsigned size = NTFSGet16(candidate + 8), right = total - pos - size;
        unsigned difference = pos > right ? pos - right : right - pos;

        /* At most two one-cluster runs need 21 mapping-pair bytes. */
        if (candidate[16 + 65] != 2 && pos && right && difference < distance &&
            80 + pos <= NTFS_NATIVE_INDEX_PREFIX && 80 + right <= NTFS_NATIVE_INDEX_PREFIX &&
            88 + 96 + 40 + 8 + size <= available) {
            pivot = candidate;
            *ordinal = rank;
            distance = difference;
        }
        rank += candidate[16 + 65] != 2;
        pos += size;
    }
    return pivot;
}

static enum NTFSNativeCreate PlanCompactSplitCreate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                  uint64_t id, const struct NTFSNativeNewFile *file,
                                                  struct NTFSNativeBitmaps *bitmaps, unsigned *ordinal,
                                                  struct NTFSNativeIndexReplacement **promotion, const uint8_t *saved_parent)
{
    struct NTFSNativeAllocation retired = {0};
    struct SplitIndexWork *work = NULL;
    struct NTFSNativeIndexReplacement *p;
    uint8_t *parent = edit->after[1], *index, *root, *flat, *pivot = NULL, *entry;
    const uint8_t *allocation, *bitmap, *slots, *key;
    uint64_t parent_id = file->name.parent & NTFS_REFERENCE_RECORD;
    unsigned root_bytes, allocation_bytes, bitmap_bytes, slot_bytes, first, used, key_bytes, entry_bytes;
    unsigned offset, total, pos, pivot_ordinal = 0, space;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16) + 1;
    const unsigned stride = IndexStride(image);
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!stride || id < 24 || id == parent_id || id >= image->mft.size / FILE_RECORD_BYTES ||
        !UserDirectoryNumber(parent_id) || !ValidRenameName(file->name.text, file->name.units) ||
        !FreeCreateRecord(edit->before[0], id))
        return result;
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    index = DirectoryIndexRoot(parent, file->name.parent, 1);
    if (!index || !(root = DirectoryRootValue(index, NTFSGet32(index + 4), &root_bytes)) ||
        root[12] != stride || root[28] != 1 || !NTFSLogVisitIndexKeys(root, root_bytes, 1, SingleIndexChild, NULL))
        return result;
    used = NTFSGet32(parent + 24);
    allocation = index + NTFSGet32(index + 4);
    allocation_bytes = AttributeSize(allocation, parent + used - allocation);
    if (!allocation_bytes || NTFSGet32(allocation) != ATTRIBUTE_INDEX_ALLOCATION ||
        !DescribeAllocatedStream(image, allocation, allocation_bytes, &retired) ||
        retired.clusters != stride || retired.size != NTFS_NATIVE_INDEX_BYTES || !IndexBlockHome(image, &retired, 0))
        return result;
    bitmap = allocation + allocation_bytes;
    bitmap_bytes = AttributeSize(bitmap, parent + used - bitmap);
    if (!bitmap_bytes || NTFSGet32(bitmap) != ATTRIBUTE_BITMAP || !HasFilenameIndexName(bitmap, bitmap_bytes) ||
        NTFSGet16(bitmap + 12) || !(slots = ResidentIndexBitmap(bitmap, bitmap_bytes, &slot_bytes)) ||
        !slot_bytes || slots[0] != 1)
        return result;
    for (pos = 1; pos < slot_bytes; ++pos)
        if (slots[pos])
            return result;
    work = calloc(1, sizeof(*work));
    if (!work)
        return result;
    if (!sequence)
        sequence = 1;
    work->scan.name = &file->name;
    work->scan.reference = id | (uint64_t)sequence << 48;
    if (!InitLogCollation(&work->scan.collation, image) ||
        !NTFSLogImageRead(image, IndexBlockHome(image, &retired, 0), work->leaf, sizeof(work->leaf)) ||
        NTFSDecodeRecord(work->leaf, sizeof(work->leaf), "INDX") != NTFS_RECORD_OK ||
        NTFSGet64(work->leaf + 16) ||
        !NTFSLogIndexNamesInOrder(work->leaf, sizeof(work->leaf), 0, 0, NTFSLogCompareIndexKeys, &work->scan.collation) ||
        !NTFSLogVisitIndexKeys(work->leaf, sizeof(work->leaf), 0, FindRenamePosition, &work->scan)) {
        if (work->scan.conflict)
            result = NTFS_NATIVE_CREATE_EXISTS;
        goto done;
    }
    first = 24 + NTFSGet32(work->leaf + 24);
    used = 24 + NTFSGet32(work->leaf + 28);
    offset = work->scan.insert - (work->leaf + first);
    if (used < first + 16 || offset > used - first - 16 ||
        NTFSGet16(work->leaf + used - 8) != 16 || NTFSGet16(work->leaf + used - 4) != 2)
        goto done;
    key_bytes = FILE_NAME_BYTES + 2u * file->name.units;
    entry_bytes = (16 + key_bytes + 7u) & ~7u;
    /* A normal leaf edit has priority. Recovery must reconstruct the
     * same reason for the split from the old index and requested key. */
    if (used + entry_bytes <= IndexPrefix(image))
        goto done;
    key = BuildCreatedRecord(image, edit, id, file, sequence, key_bytes, bitmaps, &result);
    if (!key)
        goto done;
    flat = work->entries;
    entry = flat + offset;
    memcpy(flat, work->leaf + first, offset);
    NTFSPut64(entry, work->scan.reference);
    NTFSPut16(entry + 8, entry_bytes);
    NTFSPut16(entry + 10, key_bytes);
    memcpy(entry + 16, key, key_bytes);
    memcpy(entry + entry_bytes, work->scan.insert, used - first - 16 - offset);
    total = used - first - 16 + entry_bytes;
    space = FILE_RECORD_BYTES - (NTFSGet32(parent + 24) - (bitmap + bitmap_bytes - index));

    /* Balance by bytes, since filenames can occupy very different
     * amounts of space. A DOS alias cannot serve as the visible pivot. */
    pivot = BalancedIndexPivot(flat, total, space, &pivot_ordinal);
    if (!pivot) {
        result = NTFS_NATIVE_CREATE_NO_SPACE;
        goto done;
    }
    p = calloc(1, sizeof(*p) + 2 * NTFS_NATIVE_INDEX_BYTES);
    if (!p)
        goto done;
    *promotion = p;
    p->replaced = retired.clusters;
    p->pivot_ordinal = pivot_ordinal;
    p->vcn = entry == pivot ? UINT64_MAX : entry < pivot ? 0 : stride;
    *ordinal = entry == pivot ? 0 : work->scan.ordinal + (entry < pivot);
    result = AllocateIndexReplacement(image, saved_parent, file->name.parent, &p->allocation, 2, &retired, bitmaps);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    pos = pivot - flat + NTFSGet16(pivot + 8);
    if (!StoreSplitLeaf(p->blocks, 0, flat, pivot - flat) ||
        !StoreSplitLeaf(p->blocks + NTFS_NATIVE_INDEX_BYTES, stride, flat + pos, total - pos) ||
        !InstallNativeIndex(image, parent, index, &p->allocation, allocation, bitmap, pivot) ||
        (saved_parent && !CheckStagedIndexBlocks(image, p)) ||
        !DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id) ||
        !DescribeCreatedBitmap(image, edit, id, bitmaps) ||
        !IndexAllocationDisjoint(image, &p->allocation, bitmaps) || !IndexAllocationDisjoint(image, &retired, bitmaps))
        goto done;
    edit->changes[0].after_record = edit->after[0];
    edit->changes[0].raw_file = 1;
    edit->changes[1].after_record = parent;
    bitmaps->maps[0].allocate = 1;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(work);
    return result;
}

/* Read an existing compact two-child root. The removed separator
 * separates the complete streams below it, including any DOS aliases. */
struct NativeTreeKey {
    unsigned offset, old_block, old_ordinal, ordinal, vcn;
};

struct NativeTree {
    const struct NTFSLogImage *image;
    const struct NTFSNativeIndexPreimage *retained;
    uint64_t reference;
    struct NTFSNativeAllocation retired;
    struct NTFSLogNameCollation collation;
    const uint8_t *allocation, *bitmap, *slots;
    uint8_t *index, *root, *keys;
    struct NativeTreeKey *locations;
    unsigned root_bytes, slot_bytes, capacity, used, count, leaf_depth, stride, blocks;
    unsigned old_counts[NTFS_NATIVE_INDEX_MAX_BLOCKS + 1];
    uint8_t visited[(NTFS_NATIVE_INDEX_MAX_BLOCKS + 7) / 8];
};

struct NativeTreeNode {
    struct NativeTree *tree;
    unsigned depth, block;
};

static int ReadTreeIndex(const struct NativeTree *tree, uint64_t vcn, uint8_t *page)
{
    const struct NTFSNativeIndexPreimage *saved = tree->retained;
    uint64_t at = IndexBlockHome(tree->image, &tree->retired, vcn);

    if (!at || !NTFSLogImageRead(tree->image, at, page, NTFS_NATIVE_INDEX_BYTES) ||
        NTFSDecodeRecord(page, NTFS_NATIVE_INDEX_BYTES, "INDX") != NTFS_RECORD_OK)
        return 0;
    if (saved && saved->data && NTFSGet64(saved->data + 16) == vcn)
        memcpy(page, saved->data, saved->bytes);
    else if (saved && saved->second && NTFSGet64(saved->second + 16) == vcn)
        memcpy(page, saved->second, saved->second_bytes);
    return NTFSGet64(page + 16) == vcn;
}

static int CollectNativeTreeNode(struct NativeTree *, uint8_t *, unsigned, unsigned, unsigned);

static int CollectNativeTreeKey(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct NativeTreeNode *node = context;
    struct NativeTree *tree = node->tree;
    uint8_t *entry;
    unsigned length;

    if (child) {
        uint64_t vcn = NTFSGet64(child), block = vcn / tree->stride;
        unsigned mask;
        uint8_t *page;
        int ok;

        if (node->depth >= 16 || vcn % tree->stride || block >= tree->blocks)
            return 0;
        mask = 1u << (block % 8);
        if (block / 8 >= tree->slot_bytes || !(tree->slots[block / 8] & mask) ||
            (tree->visited[block / 8] & mask))
            return 0;
        tree->visited[block / 8] |= mask;
        page = malloc(NTFS_NATIVE_INDEX_BYTES);
        if (!page)
            return 0;
        ok = ReadTreeIndex(tree, vcn, page) &&
            CollectNativeTreeNode(tree, page, NTFS_NATIVE_INDEX_BYTES, node->depth + 1, block + 1);
        free(page);
        if (!ok)
            return 0;
    }
    if (!bytes)
        return 1;
    if (!ValidDirectoryKey(&(struct DirectoryLeaf){ .reference = tree->reference }, key, bytes) ||
        !(NTFSGet64(key - 16) >> 48) ||
        (NTFSGet64(key - 16) & NTFS_REFERENCE_RECORD) >= tree->image->mft.size / FILE_RECORD_BYTES)
        return 0;
    if (tree->count) {
        const uint8_t *previous = tree->keys + tree->locations[tree->count - 1].offset + 16;
        int order;

        if (!NTFSLogCompareIndexNames(&tree->collation, previous + FILE_NAME_BYTES, previous[64],
                                      key + FILE_NAME_BYTES, key[64], &order) || order >= 0)
            return 0;
    }
    length = (16 + bytes + 7u) & ~7u;
    if (length > tree->capacity - tree->used)
        return 0;
    tree->locations[tree->count++] = (struct NativeTreeKey){
        .offset = tree->used, .old_block = node->block,
        .old_ordinal = key[65] == 2 ? UINT32_MAX : tree->old_counts[node->block]++
    };
    entry = tree->keys + tree->used;
    memset(entry, 0, length);
    NTFSPut64(entry, NTFSGet64(key - 16));
    NTFSPut16(entry + 8, length);
    NTFSPut16(entry + 10, bytes);
    memcpy(entry + 16, key, bytes);
    tree->used += length;
    return 1;
}

static int CollectNativeTreeNode(struct NativeTree *tree, uint8_t *node, unsigned bytes,
                                 unsigned depth, unsigned block)
{
    struct NativeTreeNode context = { tree, depth, block };

    if (!node[block ? INDEX_NODE_FLAGS : 28]) {
        if (tree->leaf_depth && tree->leaf_depth != depth)
            return 0;
        tree->leaf_depth = depth;
    }
    return NTFSLogVisitIndexKeys(node, bytes, !block, CollectNativeTreeKey, &context);
}

static int LoadNativeTree(struct NativeTree *tree, uint8_t *parent, unsigned extra, int allow_resident)
{
    unsigned used = NTFSGet32(parent + 24), at, allocation_bytes, bitmap_bytes, i;
    uint8_t *index = DirectoryIndexRoot(parent, tree->reference, 1);

    tree->stride = IndexStride(tree->image);
    if (!index || !tree->stride ||
        !(tree->root = DirectoryRootValue(index, NTFSGet32(index + 4), &tree->root_bytes)) ||
        tree->root[12] != tree->stride || (!allow_resident && !tree->root[28]))
        return 0;
    tree->index = index;
    if (tree->root[28]) {
        at = index - parent + NTFSGet32(index + 4);
        tree->allocation = parent + at;
        allocation_bytes = AttributeSize(tree->allocation, used - at);
        if (!allocation_bytes || NTFSGet32(tree->allocation) != ATTRIBUTE_INDEX_ALLOCATION ||
            !DescribeAllocatedStream(tree->image, tree->allocation, allocation_bytes, &tree->retired) ||
            tree->retired.clusters % tree->stride ||
            (tree->blocks = tree->retired.clusters / tree->stride) > NTFS_NATIVE_INDEX_MAX_BLOCKS ||
            tree->retired.size != (uint64_t)tree->blocks * NTFS_NATIVE_INDEX_BYTES)
            return 0;
        at += allocation_bytes;
        tree->bitmap = parent + at;
        bitmap_bytes = AttributeSize(tree->bitmap, used - at);
        if (!bitmap_bytes || NTFSGet32(tree->bitmap) != ATTRIBUTE_BITMAP ||
            !HasFilenameIndexName(tree->bitmap, bitmap_bytes) || NTFSGet16(tree->bitmap + 12) ||
            !(tree->slots = ResidentIndexBitmap(tree->bitmap, bitmap_bytes, &tree->slot_bytes)) ||
            tree->slot_bytes > sizeof(tree->visited))
            return 0;
    }
    tree->capacity = tree->retired.size + FILE_RECORD_BYTES + extra;
    tree->keys = malloc(tree->capacity);
    /* One UTF-16 unit plus the filename and entry headers takes 88 bytes. */
    tree->locations = malloc((tree->capacity / 88) * sizeof(*tree->locations));
    if (!tree->keys || !tree->locations || !InitLogCollation(&tree->collation, tree->image) ||
        !CollectNativeTreeNode(tree, tree->root, tree->root_bytes, 0, 0) ||
        (tree->slot_bytes && memcmp(tree->visited, tree->slots, tree->slot_bytes)))
        return 0;

    /* Convert the old position within a node to a DOS enumeration ordinal. */
    for (i = 1; i <= tree->blocks; ++i)
        tree->old_counts[i] += tree->old_counts[i - 1];
    for (i = 0; i < tree->count; ++i) {
        struct NativeTreeKey *key = &tree->locations[i];

        if (key->old_block && key->old_ordinal != UINT32_MAX)
            key->old_ordinal += tree->old_counts[key->old_block - 1];
    }
    return 1;
}

struct NativePackedKey {
    unsigned key, child;
};

static int StoreNativeTreeNode(struct NativeTree *tree, const struct NativePackedKey *keys,
                                unsigned count, unsigned last_child, int branch, unsigned block,
                                unsigned *ordinal, uint8_t *raw)
{
    uint8_t node[NTFS_NATIVE_INDEX_BYTES] = {0}, *out = node + 64;
    unsigned i, child_bytes = branch ? 8 : 0, vcn = block * tree->stride;

    memcpy(node, "INDX", 4);
    NTFSPut16(node + 4, 40);
    NTFSPut16(node + 6, 9);
    NTFSPut64(node + 16, vcn);
    NTFSPut32(node + 24, 40);
    NTFSPut32(node + 32, sizeof(node) - 24);
    node[INDEX_NODE_FLAGS] = branch;
    for (i = 0; i < count; ++i) {
        struct NativeTreeKey *key = &tree->locations[keys[i].key];
        const uint8_t *entry = tree->keys + key->offset;
        unsigned bytes = NTFSGet16(entry + 8);

        memcpy(out, entry, bytes);
        if (branch) {
            NTFSPut16(out + 8, bytes + child_bytes);
            NTFSPut16(out + 12, 1);
            NTFSPut64(out + bytes, (uint64_t)keys[i].child * tree->stride);
        }
        key->vcn = vcn;
        if (entry[16 + 65] != 2)
            key->ordinal = (*ordinal)++;
        out += bytes + child_bytes;
    }
    NTFSPut16(out + 8, 16 + child_bytes);
    NTFSPut16(out + 12, 2 | branch);
    if (branch)
        NTFSPut64(out + 16, (uint64_t)last_child * tree->stride);
    NTFSPut32(node + 28, out + 16 + child_bytes - (node + 24));
    return NTFSEncodeRecord(node, raw, sizeof(node), "INDX") == NTFS_RECORD_OK;
}

/* Pack one level at a time. A key promoted out of a node becomes the
 * separator in its parent; its left child is the node we just emitted.
 * The directory's resident root points to the single top block. */
static unsigned PackNativeTree(struct NativeTree *tree, unsigned limit, unsigned preferred,
                                struct NTFSNativeIndexReplacement **replacement, int *block_limit)
{
    struct NativePackedKey *keys = malloc(tree->count * sizeof(*keys));
    unsigned blocks = 0, capacity = 0, ordinal = 0, count = tree->count, last_child = 0, i;
    unsigned max_blocks = limit == NTFS_NATIVE_INDEX_BYTES ? NTFS_NATIVE_INDEX_MAX_BLOCKS :
        NTFS_NATIVE_INDEX_PREFIX_BLOCKS;
    int branch = 0;

    if (!keys)
        return 0;
    for (i = 0; i < count; ++i)
        keys[i] = (struct NativePackedKey){ .key = i };
    for (;;) {
        unsigned first = 0, above = 0, child_bytes = branch ? 8 : 0;

        while (first < count) {
            /* The first key starts at 64 and the end entry takes 16
             * bytes, plus its child VCN for an internal node. */
            unsigned end = first, occupied = 64 + 16 + child_bytes;
            struct NTFSNativeIndexReplacement *staged;

            while (end < count) {
                unsigned bytes = NTFSGet16(tree->keys + tree->locations[keys[end].key].offset + 8) + child_bytes;

                if (bytes > limit - occupied ||
                    (end - first >= 2 && occupied + bytes > preferred))
                    break;
                occupied += bytes;
                ++end;
            }
            /* Keep a key for the last node rather than promoting it. */
            if (end + 1 == count)
                --end;
            if (end == first || blocks == max_blocks) {
                if (block_limit)
                    *block_limit = blocks == max_blocks;
                blocks = 0;
                goto done;
            }
            if (blocks == capacity) {
                size_t bytes;

                capacity = capacity ? 2 * capacity : 4;
                bytes = sizeof(*staged) + capacity * NTFS_NATIVE_INDEX_BYTES;
                /* Callers can clean up a partially packed replacement. */
                staged = *replacement ? realloc(*replacement, bytes) : calloc(1, bytes);
                if (!staged) {
                    blocks = 0;
                    goto done;
                }
                *replacement = staged;
            }
            staged = *replacement;
            if (!StoreNativeTreeNode(tree, keys + first, end - first,
                                      end == count ? last_child : keys[end].child, branch,
                                      blocks, &ordinal, staged->blocks + blocks * NTFS_NATIVE_INDEX_BYTES)) {
                blocks = 0;
                goto done;
            }
            if (end == count) {
                last_child = blocks++;
                break;
            }
            keys[above++] = (struct NativePackedKey){ keys[end].key, blocks++ };
            first = end + 1;
        }
        if (!above)
            break;
        count = above;
        branch = 1;
    }
done:
    free(keys);
    return blocks;
}

static enum NTFSNativeCreate InsertNativeTreeKey(struct NativeTree *tree, const struct NTFSNativeName *name,
                                                  uint64_t reference, const uint8_t *value, unsigned bytes,
                                                  unsigned *inserted)
{
    unsigned pos, length = (16 + bytes + 7u) & ~7u;
    uint8_t *entry;

    for (pos = 0; pos < tree->count; ++pos) {
        const uint8_t *key = tree->keys + tree->locations[pos].offset + 16;
        int order;

        if (!NTFSLogCompareIndexNames(&tree->collation, name->text, name->units,
                                      key + FILE_NAME_BYTES, key[64], &order))
            return NTFS_NATIVE_CREATE_UNSUPPORTED;
        if (!order)
            return NTFS_NATIVE_CREATE_EXISTS;
        if (order < 0)
            break;
    }
    if (length > tree->capacity - tree->used)
        return NTFS_NATIVE_CREATE_NO_SPACE;
    entry = tree->keys + tree->used;
    memset(entry, 0, length);
    NTFSPut64(entry, reference);
    NTFSPut16(entry + 8, length);
    NTFSPut16(entry + 10, bytes);
    memcpy(entry + 16, value, bytes);
    memmove(tree->locations + pos + 1, tree->locations + pos,
            (tree->count - pos) * sizeof(*tree->locations));
    tree->locations[pos] = (struct NativeTreeKey){ .offset = tree->used, .old_ordinal = UINT32_MAX };
    tree->used += length;
    ++tree->count;
    *inserted = pos;
    return NTFS_NATIVE_CREATE_COMPLETE;
}

/* Keep a short index resident and release the entire previous stream. */
static int InstallResidentTree(struct NativeTree *tree, uint8_t *parent)
{
    uint8_t *index = tree->index, *next = index, *root, *out;
    unsigned old_bytes = tree->bitmap + NTFSGet32(tree->bitmap + 4) - index;
    unsigned used = NTFSGet32(parent + 24), at = index - parent;
    unsigned bytes = 80 + tree->used, i, ordinal = 0, instance = NTFSGet16(index + 14);

    if (bytes > FILE_RECORD_BYTES - (used - old_bytes))
        return 0;
    memmove(index + bytes, index + old_bytes, used - at - old_bytes);
    memset(index, 0, bytes);
    if (bytes < old_bytes)
        memset(parent + used - old_bytes + bytes, 0, old_bytes - bytes);
    NTFSPut32(parent + 24, used - old_bytes + bytes);
    root = AppendCreateAttribute(&next, ATTRIBUTE_INDEX_ROOT, instance, 48 + tree->used, 1);
    NTFSPut32(root, ATTRIBUTE_NAME);
    NTFSPut32(root + 4, 1);
    NTFSPut32(root + 8, NTFS_NATIVE_INDEX_BYTES);
    root[12] = tree->stride;
    NTFSPut32(root + 16, 16);
    NTFSPut32(root + 20, 32 + tree->used);
    NTFSPut32(root + 24, 32 + tree->used);
    out = root + 32;
    for (i = 0; i < tree->count; ++i) {
        struct NativeTreeKey *key = &tree->locations[i];
        const uint8_t *entry = tree->keys + key->offset;
        unsigned length = NTFSGet16(entry + 8);

        memcpy(out, entry, length);
        out += length;
        key->vcn = UINT32_MAX;
        if (entry[16 + 65] != 2)
            key->ordinal = ordinal++;
    }
    NTFSPut16(out + 8, 16);
    NTFSPut16(out + 12, 2);
    return 1;
}

static int DescribeTreePositions(const struct NativeTree *tree, struct NTFSNativeIndexReplacement *staged)
{
    unsigned i, count = tree->old_counts[tree->blocks];

    staged->positions = malloc(sizeof(*staged->positions) + count * sizeof(*staged->positions->entries));
    if (!staged->positions)
        return 0;
    staged->positions->count = count;
    for (i = 0; i < count; ++i)
        staged->positions->entries[i] = (struct NTFSNativeIndexPosition){UINT32_MAX, UINT32_MAX};
    for (i = 0; i < tree->count; ++i) {
        const struct NativeTreeKey *entry = &tree->locations[i];

        if (entry->old_ordinal != UINT32_MAX) {
            staged->positions->entries[entry->old_ordinal] =
                (struct NTFSNativeIndexPosition){ entry->ordinal, entry->vcn };
        }
    }
    return 1;
}

/* Keep VCN 0 allocated and release only the tail of the old mapping.
 * Both INDX images use the same fixup tag so sector-wise replay can
 * recover the old prefix even after part of the new block was written. */
static int PrepareRetainedIndex(struct NativeTree *tree, struct NTFSNativeIndexReplacement *staged,
                                 struct NTFSNativeBitmaps *bitmaps)
{
    const struct NTFSLogImage *image = tree->image;
    struct NTFSNativeIndexEdit *change = calloc(1, sizeof(*change));
    struct DataStream *bitmap = malloc(sizeof(*bitmap));
    uint64_t bitmap_ref, at = IndexBlockHome(image, &tree->retired, 0), lcn = at / image->geometry.cluster_bytes;
    unsigned before, after;
    int ok = 0;

    staged->in_place = change;
    if (!change || !bitmap || !at || !LoadVolumeBitmap(image, bitmap, &bitmap_ref) ||
        !CheckAllocationRuns(image, bitmap, &tree->retired) ||
        AllocationBits(image, bitmap, lcn, tree->stride, 1) != 1 ||
        !ChangeAllocationTail(image, bitmap, bitmap_ref, &tree->retired, tree->stride, 0, bitmaps) ||
        !ReadTreeIndex(tree, 0, change->before))
        goto done;
    if (NTFSGet32(change->before + 4) != (40u | 9u << 16) ||
        !NTFSGet16(change->before + 40) || NTFSGet16(change->before + 40) == UINT16_MAX ||
        NTFSGet64(change->before + 16) || !NTFSLogValidateIndex(change->before, sizeof(change->before)))
        goto done;
    before = 24 + NTFSGet32(change->before + 28);
    memcpy(change->after, staged->blocks, sizeof(change->after));
    if (NTFSDecodeRecord(change->after, sizeof(change->after), "INDX") != NTFS_RECORD_OK)
        goto done;
    after = 24 + NTFSGet32(change->after + 28);
    change->bytes = before > after ? before : after;
    if (change->bytes > IndexPrefix(tree->image) ||
        (tree->retained->data && change->bytes != tree->retained->bytes))
        goto done;
    memcpy(change->after + change->bytes, change->before + change->bytes, sizeof(change->before) - change->bytes);
    NTFSPut16(change->after + 40, NTFSGet16(change->before + 40));
    change->physical = at;
    change->reference = tree->reference;
    change->bitmap_first = 1;
    change->compact = 0;
    staged->allocation = (struct NTFSNativeAllocation){ .size = NTFS_NATIVE_INDEX_BYTES };
    ok = AppendAllocationRun(&staged->allocation, lcn, tree->stride, image->geometry.cluster_bytes * 8);
done:
    free(bitmap);
    return ok;
}

enum NativeTreeEdit { NATIVE_TREE_INSERT, NATIVE_TREE_RENAME, NATIVE_TREE_DELETE };

static enum NTFSNativeCreate StageNativeTree(struct NativeTree *tree, uint8_t *parent,
                                               struct NTFSNativeBitmaps *bitmaps,
                                               struct NTFSNativeIndexReplacement **replacement,
                                               const uint8_t *saved_parent, enum NativeTreeEdit edit)
{
    unsigned blocks = 0;
    struct NTFSNativeIndexReplacement *staged;
    enum NTFSNativeCreate result;

    if (edit != NATIVE_TREE_INSERT && !tree->retained && InstallResidentTree(tree, parent)) {
        *replacement = calloc(1, sizeof(**replacement));
        if (!*replacement)
            return NTFS_NATIVE_CREATE_UNSUPPORTED;
    } else {
        unsigned preferred = edit == NATIVE_TREE_INSERT ? NTFS_NATIVE_INDEX_PREFIX * 3 / 4 : NTFS_NATIVE_INDEX_PREFIX;
        int block_limit = 0, try_dense;

        blocks = PackNativeTree(tree, NTFS_NATIVE_INDEX_PREFIX, preferred, replacement, &block_limit);
        /* First use the remaining space within the loggable prefix. */
        if (block_limit && edit == NATIVE_TREE_INSERT) {
            preferred = NTFS_NATIVE_INDEX_PREFIX;
            free(*replacement);
            *replacement = NULL;
            blocks = PackNativeTree(tree, preferred, preferred, replacement, &block_limit);
        }

        /* Replay must use the packing already recorded in the parent.
         * Old transactions use the same prefix and block count as before. */
        try_dense = !blocks && block_limit;
        if (saved_parent && !tree->retained) {
            struct NTFSNativeAllocation saved = {0};

            if (!ReadIndexAllocation(tree->image, saved_parent, tree->reference, &saved))
                return NTFS_NATIVE_CREATE_UNSUPPORTED;
            try_dense = saved.clusters != (uint64_t)blocks * tree->stride;
        } else if (edit == NATIVE_TREE_DELETE && tree->blocks && (!blocks || blocks > tree->blocks)) {
            /* Deleting from a Windows index should not make it larger just
             * to reserve editing space in each replacement block. */
            try_dense = 1;
        }
        if (try_dense && !tree->retained) {
            unsigned dense;

            free(*replacement);
            *replacement = NULL;
            dense = PackNativeTree(tree, NTFS_NATIVE_INDEX_BYTES, NTFS_NATIVE_INDEX_BYTES, replacement, NULL);
            /* The block count must distinguish the two layouts at replay. */
            if (dense && (!blocks || dense < blocks)) {
                blocks = dense;
            } else if (blocks && !saved_parent) {
                free(*replacement);
                *replacement = NULL;
                blocks = PackNativeTree(tree, NTFS_NATIVE_INDEX_PREFIX, preferred, replacement, NULL);
                try_dense = 0;
            } else {
                return NTFS_NATIVE_CREATE_UNSUPPORTED;
            }
        }
        if (!blocks)
            return NTFS_NATIVE_CREATE_UNSUPPORTED;

        if (!saved_parent && !tree->retained && !try_dense) {
            unsigned dense;

            staged = *replacement;
            memset(staged, 0, sizeof(*staged));
            result = AllocateIndexReplacement(tree->image, NULL, tree->reference, &staged->allocation, blocks,
                                              &tree->retired, bitmaps);
            if (result == NTFS_NATIVE_CREATE_COMPLETE)
                goto allocated;
            if (result != NTFS_NATIVE_CREATE_NO_SPACE)
                return result;

            /* The failed allocation has not changed the bitmap plan. Fill
             * the blocks only when needed to keep the staging space down. */
            free(*replacement);
            *replacement = NULL;
            dense = PackNativeTree(tree, NTFS_NATIVE_INDEX_BYTES, NTFS_NATIVE_INDEX_BYTES, replacement, NULL);
            if (!dense || dense >= blocks)
                return NTFS_NATIVE_CREATE_NO_SPACE;
            blocks = dense;
        }
        memset(*replacement, 0, sizeof(**replacement));
    }
    staged = *replacement;
    if (tree->retained) {
        if (blocks != 1 || !PrepareRetainedIndex(tree, staged, bitmaps))
            return NTFS_NATIVE_CREATE_UNSUPPORTED;
    } else {
        result = AllocateIndexReplacement(tree->image, saved_parent, tree->reference, &staged->allocation, blocks,
                                          &tree->retired, bitmaps);
        if (result != NTFS_NATIVE_CREATE_COMPLETE)
            return result;
    }
allocated:
    if ((blocks && !InstallNativeIndex(tree->image, parent, tree->index, &staged->allocation, tree->allocation, tree->bitmap, NULL)) ||
        (saved_parent && !tree->retained && !CheckStagedIndexBlocks(tree->image, staged)) ||
        !IndexAllocationDisjoint(tree->image, &staged->allocation, bitmaps) ||
        !IndexAllocationDisjoint(tree->image, &tree->retired, bitmaps) ||
        (!saved_parent && !DescribeTreePositions(tree, staged)))
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    staged->old_pivot = staged->pivot_ordinal = UINT32_MAX;
    staged->replaced = tree->retired.clusters;
    return NTFS_NATIVE_CREATE_COMPLETE;
}

static void FreeNativeTree(struct NativeTree *tree)
{
    free(tree->keys);
    free(tree->locations);
    free(tree);
}

static enum NTFSNativeRename RepackRenameDestination(const struct NTFSLogImage *image, uint8_t *parent,
                                                       const struct NTFSNativeName *name, uint64_t reference,
                                                       const uint8_t *entry, struct NTFSNativeBitmaps *bitmaps,
                                                       struct NTFSNativeIndexReplacement **replacement,
                                                       const uint8_t *saved, unsigned *ordinal)
{
    struct NativeTree *tree;
    unsigned inserted;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!IndexStride(image) || !(tree = calloc(1, sizeof(*tree))))
        return NTFS_NATIVE_RENAME_UNSUPPORTED;
    tree->image = image;
    tree->reference = name->parent;
    if (LoadNativeTree(tree, parent, NTFSGet16(entry + 8), 1)) {
        result = InsertNativeTreeKey(tree, name, reference, entry + 16, NTFSGet16(entry + 10), &inserted);
        if (result == NTFS_NATIVE_CREATE_COMPLETE)
            result = StageNativeTree(tree, parent, bitmaps, replacement, saved, NATIVE_TREE_INSERT);
        if (result == NTFS_NATIVE_CREATE_COMPLETE) {
            (*replacement)->vcn = tree->locations[inserted].vcn;
            *ordinal = tree->locations[inserted].ordinal;
        }
    }
    FreeNativeTree(tree);
    switch (result) {
        case NTFS_NATIVE_CREATE_COMPLETE:
            return NTFS_NATIVE_RENAME_COMPLETE;
        case NTFS_NATIVE_CREATE_EXISTS:
            return NTFS_NATIVE_RENAME_EXISTS;
        case NTFS_NATIVE_CREATE_NO_SPACE:
            return NTFS_NATIVE_RENAME_NO_SPACE;
        default:
            return NTFS_NATIVE_RENAME_UNSUPPORTED;
    }
}

/* A root's keys may leave no room for a directory's longer name. Move
 * them to new blocks, leaving the root a pointer to the top block. */
static enum NTFSNativeRename RepackRenamedIndex(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                uint64_t reference, unsigned name_at, unsigned name_bytes,
                                                struct NTFSNativeBitmaps *bitmaps,
                                                struct NTFSNativeIndexReplacement **replacement)
{
    uint8_t *file = edit->after[0];
    unsigned grown = (NTFSGet16(file + name_at + 20) + name_bytes + 7u) & ~7u;
    struct NativeTree *tree;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    /* The tree packer needs index blocks of whole clusters. */
    if (!(NTFSGet16(file + 22) & NTFS_RECORD_DIRECTORY) ||
        NTFSGet32(file + 24) - NTFSGet32(file + name_at + 4) + grown <= FILE_RECORD_BYTES ||
        !IndexStride(image))
        return NTFS_NATIVE_RENAME_COMPLETE;
    if (!replacement || !bitmaps || !(tree = calloc(1, sizeof(*tree))))
        return NTFS_NATIVE_RENAME_UNSUPPORTED;
    tree->image = image;
    tree->reference = reference;
    if (LoadNativeTree(tree, file, 0, 1))
        result = StageNativeTree(tree, file, bitmaps, replacement, edit->saved_file, NATIVE_TREE_INSERT);
    FreeNativeTree(tree);
    if (result == NTFS_NATIVE_CREATE_NO_SPACE)
        return NTFS_NATIVE_RENAME_NO_SPACE;
    return result == NTFS_NATIVE_CREATE_COMPLETE ? NTFS_NATIVE_RENAME_COMPLETE : NTFS_NATIVE_RENAME_UNSUPPORTED;
}

static enum NTFSNativeCreate PlanNativeTreeCreate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                    uint64_t id, const struct NTFSNativeNewFile *file,
                                                    struct NTFSNativeBitmaps *bitmaps, unsigned *ordinal,
                                                    struct NTFSNativeIndexReplacement **replacement,
                                                    const uint8_t *saved_parent)
{
    unsigned bytes = FILE_NAME_BYTES + 2u * file->name.units, inserted;
    uint8_t *parent = edit->after[1], *key;
    uint64_t parent_id = file->name.parent & NTFS_REFERENCE_RECORD;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16) + 1;
    struct NativeTree *tree;
    struct NTFSNativeIndexReplacement *staged;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!IndexStride(image) || id < 24 || id == parent_id || id >= image->mft.size / FILE_RECORD_BYTES ||
        !UserDirectoryNumber(parent_id) || !ValidRenameName(file->name.text, file->name.units) ||
        !FreeCreateRecord(edit->before[0], id))
        return result;
    tree = calloc(1, sizeof(*tree));
    if (!tree)
        return result;
    tree->image = image;
    tree->reference = file->name.parent;
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    if (!LoadNativeTree(tree, parent, (16 + bytes + 7u) & ~7u, 0))
        goto done;
    if (!sequence)
        sequence = 1;
    key = BuildCreatedRecord(image, edit, id, file, sequence, bytes, bitmaps, &result);
    if (!key)
        goto done;
    result = InsertNativeTreeKey(tree, &file->name, id | (uint64_t)sequence << 48, key, bytes, &inserted);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id) ||
        !DescribeCreatedBitmap(image, edit, id, bitmaps)) {
        result = NTFS_NATIVE_CREATE_UNSUPPORTED;
        goto done;
    }
    result = StageNativeTree(tree, parent, bitmaps, replacement, saved_parent, NATIVE_TREE_INSERT);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        goto done;
    staged = *replacement;
    edit->changes[0].after_record = edit->after[0];
    edit->changes[0].raw_file = 1;
    edit->changes[1].after_record = parent;
    bitmaps->maps[0].allocate = 1;
    staged->vcn = tree->locations[inserted].vcn;
    *ordinal = tree->locations[inserted].ordinal;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    FreeNativeTree(tree);
    return result;
}

enum NTFSNativeCreate NTFSLogImagePlanSplitCreate(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                                  uint64_t id, const struct NTFSNativeNewFile *file,
                                                  struct NTFSNativeBitmaps *bitmaps, unsigned *ordinal,
                                                  struct NTFSNativeIndexReplacement **replacement, const uint8_t *saved_parent)
{
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (saved_parent) {
        uint8_t record[FILE_RECORD_BYTES], *index, *root;
        unsigned bytes;

        memcpy(record, saved_parent, sizeof(record));
        index = DirectoryIndexRoot(record, file->name.parent, 1);
        root = index ? DirectoryRootValue(index, NTFSGet32(index + 4), &bytes) : NULL;
        /* Existing first-split transactions keep their separator in
         * the root FILE. The larger packer uses a terminal pointer. */
        if (root && root[28] == 1 && NTFSGet32(root + 20) != 40)
            return PlanCompactSplitCreate(image, edit, id, file, bitmaps, ordinal, replacement, saved_parent);
    } else {
        result = PlanCompactSplitCreate(image, edit, id, file, bitmaps, ordinal, replacement, NULL);
        if (result == NTFS_NATIVE_CREATE_COMPLETE || result == NTFS_NATIVE_CREATE_EXISTS || *replacement)
            return result;
    }
    return PlanNativeTreeCreate(image, edit, id, file, bitmaps, ordinal, replacement, saved_parent);
}

static int RemoveNativeTreeKeys(struct NativeTree *tree, const uint8_t *name, const uint8_t *alias,
                                uint64_t reference, unsigned *ordinal, unsigned *removed, int shared)
{
    unsigned i = 0;
    int primary = 0, alternate = 0;

    while (i < tree->count) {
        const uint8_t *entry = tree->keys + tree->locations[i].offset;
        const uint8_t *key = entry + 16;
        unsigned bytes = NTFSGet16(entry + 10);

        if (NTFSGet64(entry) != reference) {
            ++i;
            continue;
        }
        if (!primary && MatchesFileName(key, bytes, name)) {
            if ((NTFSGet32(name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) &&
                !ReparseNameMatches(name, key))
                return 0;
            *ordinal = tree->locations[i].old_ordinal;
            primary = 1;
        } else if (alias && !alternate && MatchesFileName(key, bytes, alias)) {
            alternate = 1;
        } else if (alias && (!shared || MatchesFileName(key, bytes, name) || MatchesFileName(key, bytes, alias))) {
            return 0;
        } else {
            ++i;
            continue;
        }
        /* Offsets of the remaining keys still refer to the original buffer. */
        *removed += NTFSGet16(entry + 8);
        memmove(tree->locations + i, tree->locations + i + 1, (tree->count - i - 1) * sizeof(*tree->locations));
        --tree->count;
        if (!alias)
            break;
    }
    return primary && (!alias || alternate);
}

static enum NTFSNativeRename RewriteNativeTree(const struct NTFSLogImage *image, uint8_t *parent, const uint8_t *name,
                                                  unsigned name_bytes, uint64_t reference, struct NTFSNativeBitmaps *bitmaps,
                                                  struct NTFSNativeIndexReplacement **rewrite, const uint8_t *saved_parent,
                                                  const struct NTFSNativeName *target, const uint8_t *entry, unsigned *ordinal,
                                                  const struct NTFSNativeIndexPreimage *retained, int deleting,
                                                  const uint8_t *alias, int shared)
{
    struct NativeTree *tree;
    unsigned removed_ordinal = UINT32_MAX, inserted = 0, removed = 0;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;
    enum NTFSNativeCreate staged;

    if (!IndexStride(image) || (retained && retained->bytes > IndexPrefix(image)) ||
        !(tree = calloc(1, sizeof(*tree))))
        return result;
    tree->image = image;
    tree->retained = retained;
    tree->reference = NTFSGet64(name);
    if (name_bytes != FILE_NAME_BYTES + 2u * name[64] ||
        !LoadNativeTree(tree, parent, target ? NTFSGet16(entry + 8) : 0, 0) ||
        !RemoveNativeTreeKeys(tree, name, alias, reference, &removed_ordinal, &removed, shared))
        goto done;
    if (target) {
        staged = InsertNativeTreeKey(tree, target, reference, entry + 16, NTFSGet16(entry + 10), &inserted);
        if (staged != NTFS_NATIVE_CREATE_COMPLETE) {
            if (staged == NTFS_NATIVE_CREATE_EXISTS)
                result = NTFS_NATIVE_RENAME_EXISTS;
            goto done;
        }
        tree->locations[inserted].old_ordinal = removed_ordinal;
    }

    tree->used -= removed;
    staged = StageNativeTree(tree, parent, bitmaps, rewrite, saved_parent,
                             deleting ? NATIVE_TREE_DELETE : NATIVE_TREE_RENAME);
    if (staged != NTFS_NATIVE_CREATE_COMPLETE) {
        if (staged == NTFS_NATIVE_CREATE_NO_SPACE)
            result = NTFS_NATIVE_RENAME_NO_SPACE;
        goto done;
    }
    if (target) {
        const struct NativeTreeKey *key = &tree->locations[inserted];

        (*rewrite)->vcn = key->vcn == UINT32_MAX ? UINT64_MAX : key->vcn;
        *ordinal = key->ordinal;
    }
    result = NTFS_NATIVE_RENAME_COMPLETE;
done:
    FreeNativeTree(tree);
    return result;
}

static int OpenDeleteIndex(const struct NativeTree *tree, unsigned block, struct NTFSNativeIndexEdit *change)
{
    unsigned used;

    if (!block || !ReadTreeIndex(tree, (uint64_t)(block - 1) * tree->stride, change->before) ||
        NTFSGet32(change->before + 4) != (40u | 9u << 16) ||
        !NTFSGet16(change->before + 40) || NTFSGet16(change->before + 40) == UINT16_MAX ||
        !NTFSLogValidateIndex(change->before, sizeof(change->before)))
        return 0;
    used = NTFSGet32(change->before + 28);
    if (used > IndexPrefix(tree->image) - 24)
        return 0;
    change->bytes = 24 + used;
    change->reference = tree->reference;
    change->vcn = (uint64_t)(block - 1) * tree->stride;
    change->physical = IndexBlockHome(tree->image, &tree->retired, change->vcn);
    change->bitmap_first = 1;
    change->compact = 0;
    memcpy(change->after, change->before, sizeof(change->after));
    return 1;
}

static int ReplaceSeparatorKey(uint8_t *parent, uint8_t *index, int allocated, unsigned prefix, uint8_t *old,
                               const uint8_t *source)
{
    uint8_t entry[24 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)];
    unsigned old_bytes = NTFSGet16(old + 8), bytes = NTFSGet16(source + 8), used;

    if (!(NTFSGet16(old + 12) & 1) || bytes > sizeof(entry) - 8)
        return 0;
    if (allocated) {
        used = NTFSGet32(index + 28);
        if (24 + used - old_bytes + bytes + 8 > prefix)
            return 0;
    } else if (NTFSGet32(parent + 24) - old_bytes + bytes + 8 > FILE_RECORD_BYTES) {
        return 0;
    }

    memcpy(entry, source, bytes);
    memcpy(entry + bytes, old + old_bytes - 8, 8);
    NTFSPut16(entry + 8, bytes + 8);
    NTFSPut16(entry + 12, 1);
    if (!PatchDirectoryEntry(parent, index, allocated, old, NULL, 0) ||
        !PatchDirectoryEntry(parent, index, allocated, old, entry, bytes + 8))
        return -1;
    return 1;
}

static int DescribeSeparatorDeletion(struct NativeTree *tree, struct NTFSNativeIndexReplacement *staged,
                                      unsigned removed, unsigned promoted)
{
    const struct NativeTreeKey *from = &tree->locations[removed];
    unsigned previous = tree->locations[promoted].old_ordinal, i;

    for (i = 0; i < tree->count; ++i) {
        struct NativeTreeKey *key = &tree->locations[i];
        const struct NativeTreeKey *location = i == promoted ? from : key;

        if (key->old_ordinal == UINT32_MAX)
            continue;
        key->ordinal = i == removed ? UINT32_MAX :
            location->old_ordinal - (location->old_ordinal > previous);
        key->vcn = i == removed || !location->old_block ? UINT32_MAX : (location->old_block - 1) * tree->stride;
    }
    return DescribeTreePositions(tree, staged);
}

/* Removing a separator need only promote its neighbour. Keep both
 * blocks at their current locations when the volume has no spare run. */
static enum NTFSNativeRename DeleteNativeSeparator(const struct NTFSLogImage *image, uint8_t *parent, const uint8_t *name,
                                                      unsigned bytes, uint64_t reference,
                                                      struct NTFSNativeIndexReplacement **replacement,
                                                      const struct NTFSNativeIndexPreimage *retained, int unlink,
                                                      int replay)
{
    struct NativeTree *tree = calloc(1, sizeof(*tree));
    struct NTFSNativeIndexEdit *branch = malloc(sizeof(*branch)), *leaf = malloc(sizeof(*leaf));
    struct NTFSNativeIndexReplacement *staged;
    uint8_t *index, *key;
    unsigned slot, block, side, choice;
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    if (!tree || !branch || !leaf || !IndexStride(image) ||
        (retained && ((retained->data && (retained->bytes < 24 || retained->bytes > IndexPrefix(image))) ||
                      (retained->second && (retained->second_bytes < 24 ||
                                            retained->second_bytes > IndexPrefix(image))))))
        goto done;
    tree->image = image;
    tree->reference = NTFSGet64(name);
    tree->retained = retained;
    if (!LoadNativeTree(tree, parent, 0, 0))
        goto done;
    for (slot = 0; slot < tree->count; ++slot) {
        const uint8_t *entry = tree->keys + tree->locations[slot].offset;
        if (NTFSGet64(entry) == reference && NTFSGet16(entry + 10) == bytes &&
            !memcmp(entry + 16 + 64, name + 64, bytes - 64))
            break;
    }
    if (slot == tree->count || tree->locations[slot].old_ordinal == UINT32_MAX)
        goto done;
    block = tree->locations[slot].old_block;
    if (block) {
        if (!OpenDeleteIndex(tree, block, branch) || !branch->after[INDEX_NODE_FLAGS])
            goto done;
        index = branch->after;
        key = FindIndexKey(branch->after, 1, name, bytes, reference, 1, unlink);
    } else {
        index = tree->index;
        key = FindIndexKey(index, 0, name, bytes, reference, 1, unlink);
    }
    if (!key)
        goto done;
    for (side = 0; side < 2; ++side) {
        const struct NativeTreeKey *location;
        const uint8_t *entry;
        uint8_t *found;
        int patched;

        if (side ? slot + 1 == tree->count : !slot)
            continue;
        choice = side ? slot + 1 : slot - 1;
        location = &tree->locations[choice];
        entry = tree->keys + location->offset;
        if (location->old_ordinal == UINT32_MAX || location->old_block == block ||
            !OpenDeleteIndex(tree, location->old_block, leaf) || leaf->after[INDEX_NODE_FLAGS] ||
            (!replay && !LeafKeepsEntry(leaf->after)))
            continue;
        /* Either edited block may precede the other in the log.
         * At least one must fit in an early-page backup. */
        if (block && leaf->bytes > EarlyIndexPrefix(image) &&
            (branch->bytes > EarlyIndexPrefix(image) ||
             24 + NTFSGet32(branch->after + 28) - NTFSGet16(key - 8) +
                NTFSGet16(entry + 8) + 8 > EarlyIndexPrefix(image)))
            continue;
        found = FindIndexKey(leaf->after, 1, entry + 16, NTFSGet16(entry + 10), NTFSGet64(entry), 0, unlink);
        if (!found || !PatchDirectoryEntry(NULL, leaf->after, 1, found - 16, NULL, 0))
            goto done;
        patched = ReplaceSeparatorKey(parent, index, block != 0, IndexPrefix(image), key - 16, entry);
        if (patched < 0)
            goto done;
        if (patched)
            break;
    }
    if (side == 2)
        goto done;
    if (block) {
        unsigned used = 24 + NTFSGet32(branch->after + 28);

        if (used > branch->bytes)
            branch->bytes = used;
    }
    staged = calloc(1, sizeof(*staged));
    if (!staged)
        goto done;
    *replacement = staged;
    staged->old_pivot = staged->pivot_ordinal = UINT32_MAX;
    if ((!retained || !retained->data) && !DescribeSeparatorDeletion(tree, staged, slot, choice))
        goto done;
    if (block && leaf->bytes > EarlyIndexPrefix(image)) {
        staged->in_place = branch;
        staged->second_in_place = leaf;
        branch = leaf = NULL;
    } else {
        staged->in_place = leaf;
        leaf = NULL;
        if (block) {
            staged->second_in_place = branch;
            branch = NULL;
        }
    }
    result = NTFS_NATIVE_RENAME_COMPLETE;
done:
    free(branch);
    free(leaf);
    if (tree)
        FreeNativeTree(tree);
    return result;
}

static int CopyShallowLeaf(const struct NTFSLogImage *image, struct SplitIndexWork *work,
                            const struct NTFSNativeAllocation *retired, unsigned vcn, uint8_t *destination,
                            unsigned *copied)
{
    uint8_t *block = work->leaf;
    uint64_t at = IndexBlockHome(image, retired, vcn);
    unsigned first, used;

    work->scan.insert = NULL;
    work->scan.ordinal = 0;
    if (!at || !NTFSLogImageRead(image, at, block, sizeof(work->leaf)) ||
        NTFSDecodeRecord(block, sizeof(work->leaf), "INDX") != NTFS_RECORD_OK || NTFSGet64(block + 16) != vcn ||
        !NTFSLogIndexNamesInOrder(block, sizeof(work->leaf), 0, 0, NTFSLogCompareIndexKeys, &work->scan.collation) ||
        !NTFSLogVisitIndexKeys(block, sizeof(work->leaf), 0, FindRenamePosition, &work->scan))
        return 0;
    first = 24 + NTFSGet32(block + 24);
    used = 24 + NTFSGet32(block + 28);
    if (used > NTFS_NATIVE_INDEX_PREFIX || used < first + 16 ||
        NTFSGet16(block + used - 8) != 16 || NTFSGet16(block + used - 4) != 2 ||
        work->scan.insert != block + (vcn ? first : used - 16))
        return 0;
    *copied = used - first - 16;
    memcpy(destination, block + first, *copied);
    return 1;
}

static enum NTFSNativeRename RewriteNativeSeparator(const struct NTFSLogImage *image, uint8_t *parent, const uint8_t *name,
                                 unsigned name_bytes, uint64_t reference, struct NTFSNativeBitmaps *bitmaps,
                                 struct NTFSNativeIndexReplacement **rewrite, const uint8_t *saved_parent,
                                                       const struct NTFSNativeName *target, const uint8_t *entry,
                                                       unsigned *ordinal)
{
    const uint64_t parent_ref = NTFSGet64(name);
    struct NTFSNativeName removed = NativeNameFromValue(name);
    struct NTFSNativeAllocation retired = {0};
    struct NTFSNativeIndexReplacement *p;
    struct SplitIndexWork *work;
    uint8_t *index, *root, *key, *pivot = NULL;
    const uint8_t *allocation, *bitmap, *slots, *tail;
    unsigned root_bytes, used, allocation_bytes, bitmap_bytes, slot_bytes;
    unsigned left, right, total, new_pivot = UINT32_MAX, old_pivot, blocks, at, space, inserted = 0, rank = 0;
    const unsigned stride = IndexStride(image);
    enum NTFSNativeRename result = NTFS_NATIVE_RENAME_UNSUPPORTED;

    if (!stride)
        return result;
    index = DirectoryIndexRoot(parent, parent_ref, 1);
    if (!index || !(root = DirectoryRootValue(index, NTFSGet32(index + 4), &root_bytes)) ||
        root[12] != stride || root[28] != 1 || !(key = FindDirectoryKey(index, name, name_bytes, reference, 1)) ||
        ((NTFSGet32(name + FILE_NAME_FLAGS_OFFSET) & FILE_ATTR_REPARSE_POINT) && !ReparseNameMatches(name, key)))
        return result;
    tail = key - 16 + NTFSGet16(key - 8);
    if (key - 16 != root + 16 + NTFSGet32(root + 16) ||
        tail + 24 != root + 16 + NTFSGet32(root + 20) ||
        NTFSGet64(tail - 8) != 0 || NTFSGet16(tail + 8) != 24 || NTFSGet64(tail + 16) != stride)
        return result;
    used = NTFSGet32(parent + 24);
    allocation = index + NTFSGet32(index + 4);
    allocation_bytes = AttributeSize(allocation, parent + used - allocation);
    if (!allocation_bytes || NTFSGet32(allocation) != ATTRIBUTE_INDEX_ALLOCATION ||
        !DescribeAllocatedStream(image, allocation, allocation_bytes, &retired) ||
        retired.clusters != 2 * stride || retired.size != 2 * NTFS_NATIVE_INDEX_BYTES)
        return result;
    bitmap = allocation + allocation_bytes;
    bitmap_bytes = AttributeSize(bitmap, parent + used - bitmap);
    if (!bitmap_bytes || NTFSGet32(bitmap) != ATTRIBUTE_BITMAP || !HasFilenameIndexName(bitmap, bitmap_bytes) ||
        NTFSGet16(bitmap + 12) || !(slots = ResidentIndexBitmap(bitmap, bitmap_bytes, &slot_bytes)) ||
        !slot_bytes || slots[0] != 3)
        return result;
    for (at = 1; at < slot_bytes; ++at)
        if (slots[at])
            return result;
    work = calloc(1, sizeof(*work));
    if (!work)
        return result;
    work->scan.name = &removed;
    work->scan.reference = reference;
    if (!InitLogCollation(&work->scan.collation, image) ||
        !CopyShallowLeaf(image, work, &retired, 0, work->entries, &left))
        goto done;
    old_pivot = work->scan.ordinal;
    if (!CopyShallowLeaf(image, work, &retired, stride, work->entries + left, &right))
        goto done;
    total = left + right;
    if (target) {
        unsigned length = NTFSGet16(entry + 8);

        while (inserted < total) {
            const uint8_t *item = work->entries + inserted, *key = item + 16;
            int order;

            if (!NTFSLogCompareIndexNames(&work->scan.collation, target->text, target->units,
                                          key + FILE_NAME_BYTES, key[64], &order))
                goto done;
            if (!order) {
                result = NTFS_NATIVE_RENAME_EXISTS;
                goto done;
            }
            if (order < 0)
                break;
            rank += key[65] != 2;
            inserted += NTFSGet16(item + 8);
        }
        memmove(work->entries + inserted + length, work->entries + inserted, total - inserted);
        memcpy(work->entries + inserted, entry, length);
        total += length;
    }
    blocks = total + 80 <= NTFS_NATIVE_INDEX_PREFIX ? 1 : 2;
    if (blocks == 2) {
        space = FILE_RECORD_BYTES - (used - (bitmap + bitmap_bytes - index));
        pivot = BalancedIndexPivot(work->entries, total, space, &new_pivot);
        if (!pivot) {
            result = NTFS_NATIVE_RENAME_NO_SPACE;
            goto done;
        }
    }
    p = calloc(1, sizeof(*p) + blocks * NTFS_NATIVE_INDEX_BYTES);
    if (!p)
        goto done;
    *rewrite = p;
    p->replaced = retired.clusters;
    p->old_pivot = old_pivot;
    p->pivot_ordinal = new_pivot;
    {
        enum NTFSNativeCreate allocated = AllocateIndexReplacement(image, saved_parent, parent_ref, &p->allocation,
                                                                   blocks, &retired, bitmaps);

        if (allocated != NTFS_NATIVE_CREATE_COMPLETE) {
            if (allocated == NTFS_NATIVE_CREATE_NO_SPACE)
                result = NTFS_NATIVE_RENAME_NO_SPACE;
            goto done;
        }
    }
    if (!IndexAllocationDisjoint(image, &retired, bitmaps) || !IndexAllocationDisjoint(image, &p->allocation, bitmaps) ||
        !StoreSplitLeaf(p->blocks, 0, work->entries, pivot ? (unsigned)(pivot - work->entries) : total))
        goto done;
    if (pivot) {
        at = pivot - work->entries + NTFSGet16(pivot + 8);
        if (!StoreSplitLeaf(p->blocks + NTFS_NATIVE_INDEX_BYTES, stride, work->entries + at, total - at))
            goto done;
    }
    if (!InstallNativeIndex(image, parent, index, &p->allocation, allocation, bitmap, pivot) ||
        (saved_parent && !CheckStagedIndexBlocks(image, p)))
        goto done;
    if (target) {
        const uint8_t *renamed = work->entries + inserted;

        p->vcn = !pivot || renamed < pivot ? 0 : renamed == pivot ? UINT64_MAX : stride;
        *ordinal = !pivot ? rank : renamed == pivot ? 0 : rank + (renamed < pivot);
    }
    result = NTFS_NATIVE_RENAME_COMPLETE;
done:
    free(work);
    return result;
}

struct NativeLeafOrdinal {
    const struct DirectoryLeaf *leaf;
    unsigned count;
};

static int CountNativeKeys(void *context, const uint8_t *key, unsigned bytes, const uint8_t *child)
{
    struct NativeLeafOrdinal *count = context;

    (void)child;
    if (!bytes)
        return 1;
    if (!ValidDirectoryKey(count->leaf, key, bytes))
        return 0;
    if (key[65] != 2) { /* DOS aliases do not have visible ordinals. */
        if (count->count == UINT32_MAX)
            return 0;
        ++count->count;
    }
    return 1;
}

static int LocateNativeLeaf(const struct NTFSLogImage *image, const struct DataStream *runs,
                             uint8_t *root, unsigned root_bytes, struct DirectoryIndexBitmap *slots,
                             const struct NTFSNativeName *name, uint64_t *vcn, unsigned *ordinal, int allow_separator)
{
    uint8_t key[FILE_NAME_BYTES + 2 * 255];
    struct DirectoryLeaf leaf = { .first = key, .last = key, .reference = name->parent, .lookup = 1,
        .allow_separator = allow_separator };
    struct NativeLeafOrdinal count = { .leaf = &leaf };
    struct DirectoryIndexWalk *walk;
    const unsigned stride = NTFS_NATIVE_INDEX_BYTES / image->geometry.cluster_bytes;
    uint64_t slot;
    int ok = 0;

    if (!name->units || name->units > 255 || (!slots->resident && !slots->stream) ||
        !(walk = malloc(sizeof(*walk))))
        return 0;
    leaf.collation = NTFSLogImageOpenCollation(image);
    if (!leaf.collation)
        goto done;
    key[64] = name->units;
    memcpy(key + FILE_NAME_BYTES, name->text, 2 * name->units);
    walk->allocation = *runs;
    if (!RouteIndexLeaf(image, root, root_bytes, walk, slots, &leaf, vcn))
        goto done;
    if (ordinal) {
        /* DOS enumerates the resident root first, then allocated index
         * blocks in bitmap order regardless of the tree's key order. */
        if (!NTFSLogVisitIndexKeys(root, root_bytes, 1, CountNativeKeys, &count))
            goto done;
        for (slot = 0; slot < *vcn / stride; ++slot) {
            int allocated = IndexSlotAllocated(image, slots, slot);

            if (allocated < 0)
                goto done;
            if (allocated && (!ReadDirectoryIndexNode(image, walk, NULL, slot * stride) ||
                !NTFSLogVisitIndexKeys(walk->page, sizeof(walk->page), 0, CountNativeKeys, &count)))
                goto done;
        }
        *ordinal = count.count;
    }
    ok = 1;
done:
    free(leaf.collation);
    free(walk);
    return ok;
}

static int ResolveNativeLeaf(const struct NTFSLogImage *image, const uint8_t *parent,
                              const struct NTFSNativeName *name, uint64_t *physical, uint64_t *vcn,
                              unsigned *ordinal, int allow_separator, const uint8_t *preimage)
{
    const uint8_t *allocation = NULL, *list = NULL;
    uint8_t *root = NULL;
    struct DataStream *runs;
    struct ListedDirectoryIndex *listed = NULL;
    struct DirectoryIndexBitmap slots = {0};
    unsigned first, used, pos, size, allocation_bytes = 0, root_bytes = 0, list_bytes = 0, i;
    uint64_t cluster;
    int ok = 0;

    if (image->geometry.index_bytes != NTFS_NATIVE_INDEX_BYTES ||
        image->geometry.cluster_bytes > NTFS_NATIVE_INDEX_BYTES ||
        !DirectoryRecordMatches(parent, name->parent, &first, &used))
        return 0;
    for (pos = first; (size = AttributeSize(parent + pos, used - pos)) != 0; pos += size) {
        const uint8_t *attr = parent + pos;
        uint32_t type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST) {
            if (list || attr[9])
                return 0;
            list = attr;
            list_bytes = size;
        }
        if (list || !HasFilenameIndexName(attr, size))
            continue;
        if (type == ATTRIBUTE_INDEX_ROOT) {
            if (root || !(root = DirectoryRootValue(attr, size, &root_bytes)) || root[28] != 1)
                return 0;
        } else if (type == ATTRIBUTE_INDEX_ALLOCATION) {
            if (allocation || !attr[8])
                return 0;
            allocation = attr;
            allocation_bytes = size;
        } else if (type == ATTRIBUTE_BITMAP && !attr[8]) {
            if (slots.resident || NTFSGet16(attr + 12) ||
                !(slots.resident = ResidentIndexBitmap(attr, size, &slots.resident_bytes)))
                return 0;
        }
    }
    if (used - pos < 4 || NTFSGet32(parent + pos) != UINT32_MAX ||
        (!list && (!root || !allocation)) || !(runs = calloc(1, sizeof(*runs))))
        return 0;
    if (list) {
        const struct IndexListSource source = {
            .reference = name->parent, .base = parent, .list = list, .name = FilenameIndexName,
            .first = first, .used = used, .list_bytes = list_bytes, .name_units = sizeof(FilenameIndexName) / 2
        };

        listed = LoadListedDirectoryIndex(image, &source, runs, 1);
        if (!listed || listed->root[28] != 1 || (!listed->bitmap.resident && !listed->bitmap.stream))
            goto done;
        root = listed->root;
        root_bytes = listed->root_bytes;
        slots = listed->bitmap;
    } else if (!DecodeStream(allocation, allocation_bytes, image, runs)) {
        goto done;
    }
    if (!runs->size || runs->size % NTFS_NATIVE_INDEX_BYTES)
        goto done;
    if (runs->size == NTFS_NATIVE_INDEX_BYTES) {
        if ((listed && IndexSlotAllocated(image, &slots, 0) <= 0) ||
            !NTFSLogVisitIndexKeys(root, root_bytes, 1, SingleIndexChild, NULL))
            goto done;
        *vcn = 0;
        if (ordinal)
            *ordinal = 0;
    } else if (!LocateNativeLeaf(image, runs, root, root_bytes, &slots, name, vcn, ordinal, allow_separator)) {
        goto done;
    }
    cluster = *vcn;
    for (i = 0; i < runs->count; ++i) {
        if (cluster < runs->runs[i].clusters) {
            *physical = (runs->runs[i].lcn + cluster) * image->geometry.cluster_bytes;
            /* Resize leaves the allocation attributes alone. Recovery
             * checks the supplied preimage against the home before writing. */
            ok = OwnsIndexBlock(image, name->parent, *vcn * image->geometry.cluster_bytes,
                                 *physical, NTFS_NATIVE_INDEX_BYTES, 0, preimage);
            break;
        }
        cluster -= runs->runs[i].clusters;
    }
done:
    FreeListedDirectoryIndex(listed);
    free(runs);
    return ok;
}

static int LoadNativeLeaf(const struct NTFSLogImage *image, const uint8_t *parent, const struct NTFSNativeName *name,
                          struct NTFSNativeIndexEdit *index, const uint8_t *saved, unsigned saved_bytes,
                          int allow_separator, const uint8_t *preimage, unsigned max_prefix, int need_ordinal)
{
    index->reference = name->parent;
    index->ordinal_base = 0;
    index->bitmap_first = 0;
    index->compact = 0;
    index->name_count = 0;
    /* Resizes can update separator keys and keep enumeration order. */
    if (!ResolveNativeLeaf(image, parent, name, &index->physical, &index->vcn,
                           need_ordinal && !saved ? &index->ordinal_base : NULL, allow_separator, preimage) ||
        !NTFSLogImageRead(image, index->physical, index->before, sizeof(index->before)) ||
        NTFSDecodeRecord(index->before, sizeof(index->before), "INDX") != NTFS_RECORD_OK)
        return 0;
    if (saved) {
        if (saved_bytes < 58 || saved_bytes > max_prefix)
            return 0;
        memcpy(index->before, saved, saved_bytes);
    }
    if (NTFSGet32(index->before + 4) != (40u | 9u << 16) ||
        !NTFSGet16(index->before + 40) || NTFSGet16(index->before + 40) == UINT16_MAX ||
        NTFSGet64(index->before + 16) != index->vcn || index->before[INDEX_NODE_FLAGS] > allow_separator ||
        !NTFSLogValidateIndex(index->before, sizeof(index->before)))
        return 0;
    index->bytes = 24 + NTFSGet32(index->before + 28);
    if (index->bytes > max_prefix || (saved && index->bytes > saved_bytes))
        return 0;
    memcpy(index->after, index->before, sizeof(index->after));
    return 1;
}

static int PrepareParentLeaf(const struct NTFSLogImage *image, uint8_t *parent, const struct NTFSNativeName *name,
                              struct NTFSNativeIndexEdit **index, const uint8_t *saved, unsigned saved_bytes, int need_ordinal)
{
    if (ResidentDirectoryIndex(parent, name->parent))
        return saved == NULL;
    *index = malloc(sizeof(**index));
    return *index && LoadNativeLeaf(image, parent, name, *index, saved, saved_bytes, 0, NULL, IndexPrefix(image), need_ordinal);
}

/* A resident parent keeps its existing two-FILE transaction. For an
 * allocated parent the FILE record stays put and the leaf is journaled. */
int NTFSLogImageLoadParentLeaf(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                               unsigned instance, struct NTFSNativeIndexEdit **index,
                               const uint8_t *saved, unsigned saved_bytes)
{
    const uint8_t *name, *alias;
    unsigned first, used, bytes;
    struct NTFSNativeName target;

    name = NamespaceFileName(edit->before[0], instance, &bytes, NULL, &alias);
    if (!name)
        return 0;
    target = NativeNameFromValue(name);
    if (saved && !ReadFileRecord(image, target.parent, edit->before[1], &first, &used))
        return 0;
    return PrepareParentLeaf(image, edit->before[1], &target, index, saved, saved_bytes, 0);
}

static int SaveResizeRoot(struct NTFSNativeResizeIndexes *indexes, unsigned group, const uint8_t *record)
{
    struct NTFSNativeResizeRoot *root = malloc(sizeof(*root));

    if (!root)
        return 0;
    indexes->roots[group] = root;
    memcpy(root->before, record, FILE_RECORD_BYTES);
    return 1;
}

unsigned NTFSLogImageLoadResizeIndexes(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                        uint64_t id, uint16_t sequence, struct NTFSNativeResizeIndexes *indexes)
{
    struct NativeSizeNames names = {0};
    uint8_t *keys[NATIVE_SIZE_NAMES] = {0};
    unsigned first, used, group, i, leaves = 0, files = 1;
    uint64_t reference;

    if (!ReadNativeFile(image, edit->before[0], id) || NTFSGet16(edit->before[0] + 16) != sequence ||
        !FileRecordNumberMatches(edit->before[0], id) || !ReadNativeSizeNames(image, edit->before[0], &names, indexes, 1))
        return 0;
    reference = id | (uint64_t)NTFSGet16(edit->before[0] + 16) << 48;
    for (group = 0; group < names.parent_count; ++group) {
        uint8_t *parent = edit->before[1];
        uint64_t owner = names.parents[group];

        if (!ReadFileRecord(image, owner, parent, &first, &used))
            return 0;
        memset(keys, 0, sizeof(keys));
        if (DirectoryIndexRoot(parent, owner, 1) &&
            !CollectResizeKeys(parent, NULL, &names, group, reference, keys))
            return 0;
        for (i = 0; i < names.count; ++i) {
            if (NTFSGet64(names.name[i]) == owner && keys[i]) {
                if (!SaveResizeRoot(indexes, group, parent))
                    return 0;
                ++files;
                break;
            }
        }
        for (i = 0; i < names.count; ++i) {
            struct NTFSNativeIndexEdit *leaf;
            struct NTFSNativeName target;

            if (NTFSGet64(names.name[i]) != owner || keys[i])
                continue;
            if (leaves == NTFS_NATIVE_NAME_EDITS || files + leaves >= NTFS_NATIVE_RESIZE_PAGES)
                return 0;
            target = NativeNameFromValue(names.name[i]);
            leaf = indexes->leaves[leaves++] = malloc(sizeof(*leaf));
            indexes->leaf_count = leaves;
            if (!leaf || !LoadNativeLeaf(image, parent, &target, leaf, NULL, 0, 1, NULL, NTFS_NATIVE_INDEX_BYTES, 0) ||
                !CollectResizeKeys(NULL, leaf, &names, group, reference, keys) || !keys[i])
                return 0;
        }
        if (files + leaves > NTFS_NATIVE_RESIZE_PAGES)
            return 0;
    }
    if (leaves == 2 && indexes->leaves[0]->bytes > EarlyIndexPrefix(image)) {
        struct NTFSNativeIndexEdit *first_leaf = indexes->leaves[0];

        indexes->leaves[0] = indexes->leaves[1];
        indexes->leaves[1] = first_leaf;
    }
    for (i = 0; i < leaves; ++i)
        indexes->leaves[i]->compact = indexes->leaves[i]->bytes >
            (i + 1 < leaves ? EarlyIndexPrefix(image) : IndexPrefix(image));
    return files;
}

int NTFSLogImageHasAttributeList(const uint8_t *record)
{
    unsigned first, used, at, bytes;

    if (!FileBounds(record, &first, &used))
        return 0;
    for (at = first; (bytes = AttributeSize(record + at, used - at)) != 0; at += bytes)
        if (NTFSGet32(record + at) == ATTRIBUTE_LIST)
            return 1;
    return 0;
}

/* Validate every owner before clearing an extension record. This
 * profile uses separate records for the name and data continuations. */
static int LoadListedDeleteExtents(const struct NTFSLogImage *image, const struct DataList *source,
                                    const uint8_t *list, unsigned bytes, struct NTFSNativeResizeIndexes *indexes,
                                    int replay)
{
    uint8_t seen[FILE_RECORD_BYTES / 64] = {0};
    unsigned at, length, count = 0, first, used, size;
    int named = 0;

    for (at = 0; at < bytes; at += length) {
        const uint8_t *entry = list + at, *record, *attr;
        uint64_t owner;
        uint32_t type;
        struct NTFSNativeResizeExtent *extent;

        length = AttributeListEntrySize(entry, bytes - at);
        if (!length)
            return 0;
        owner = NTFSGet64(entry + 16);
        type = NTFSGet32(entry);
        if (owner == source->reference) {
            unsigned slot;

            attr = FindListExtent(source->base, source->first, source->used, entry, &size);
            if (!attr || attr == source->attr)
                return 0;
            slot = (attr - source->base) / 8;
            if (seen[slot / 8] & (1u << (slot % 8)))
                return 0;
            seen[slot / 8] |= 1u << (slot % 8);
            continue;
        }
        if (entry[6])
            return 0;
        if (type == ATTRIBUTE_NAME) {
            extent = indexes->name_extent;
            if (named || !extent || extent->reference != owner)
                return 0;
            named = 1;
        } else if (type == ATTRIBUTE_DATA && NTFSGet64(entry + 8)) {
            extent = ResizeDataExtent(image, indexes, count++, owner, NULL, replay);
            if (!extent)
                return 0;
        } else {
            return 0;
        }
        record = extent->before;
        if (!FileBounds(record, &first, &used) ||
            !FileRecordNumberMatches(record, owner & NTFS_REFERENCE_RECORD) ||
            NTFSGet16(record + 16) != owner >> 48 || NTFSGet16(record + 22) != NTFS_RECORD_IN_USE ||
            NTFSGet64(record + 32) != source->reference ||
            !(attr = FindListExtent(record, first, used, entry, &size)) ||
            attr != record + first || used - first - size < 4 ||
            NTFSGet32(attr + size) != UINT32_MAX ||
            (type == ATTRIBUTE_DATA && (!attr[8] || NTFSGet16(record + 18))))
            return 0;
    }
    if (count != indexes->data_extent_count || named != (indexes->name_extent != NULL))
        return 0;
    for (at = source->first; (size = AttributeSize(source->base + at, source->used - at)) != 0; at += size) {
        const uint8_t *attr = source->base + at;
        uint32_t type = NTFSGet32(attr);
        unsigned value_bytes;

        if (attr == source->attr)
            continue;
        if (!(seen[at / 64] & (1u << ((at / 8) % 8))))
            return 0;
        if (type == ATTRIBUTE_DATA && attr[8] && !attr[9])
            continue;
        if ((type != ATTRIBUTE_STANDARD_INFO && type != ATTRIBUTE_NAME && type != 0x50 &&
             type != 0xd0 && type != 0xe0 && (type != ATTRIBUTE_DATA || !attr[9])) ||
            NTFSGet16(attr + 12) || !ResidentValue(attr, size, &value_bytes))
            return 0;
    }
    return 1;
}

static int RetireListedRecord(const struct NTFSLogImage *image, struct NTFSResidentWrite *change,
                              const uint8_t *before, uint8_t *after, uint64_t id, struct NTFSNativeBitmaps *bitmaps)
{
    struct NTFSNativeBitmap bit;
    unsigned first, used, sequence = NTFSGet16(before + 16);

    if (!FileBounds(before, &first, &used) || used - first < 8 ||
        !DescribeLogFileRecord(image, change, before, id) || !DescribeRecordBitmap(image, id, &bit) ||
        !AppendNativeBitmap(bitmaps, &bit))
        return 0;
    memcpy(after, before, FILE_RECORD_BYTES);
    NTFSPut16(after + 16, sequence == UINT16_MAX ? 1 : sequence + 1);
    NTFSPut16(after + 18, 0);
    NTFSPut16(after + 22, 0);
    NTFSPut64(after + 32, 0);
    memset(after + first, 0, FILE_RECORD_BYTES - first);
    NTFSPut32(after + first, UINT32_MAX);
    NTFSPut32(after + 24, first + 8);
    change->after_record = after;
    return 1;
}

unsigned NTFSLogImagePlanListedDelete(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, uint64_t id,
                                       unsigned instance, struct NTFSNativeResizeIndexes *indexes,
                                       struct NTFSNativeBitmaps *bitmaps, int replay, int64_t *delta)
{
    const uint8_t *record = edit->before[0], *data, *list, *name;
    struct DataList source = { .saved_resize = indexes };
    struct NativeSizeNames names = {0};
    struct DataStream *stream = NULL;
    struct NTFSNativeAllocation plan = {0}, list_plan = {0};
    struct NTFSNativeIndexEdit *leaf = indexes->leaves[0];
    struct NTFSNativeResizeRoot *root = indexes->roots[0];
    uint8_t *storage = NULL, *index, *keys[NATIVE_SIZE_NAMES] = {0};
    uint64_t reference, parent, bitmap_ref;
    unsigned bytes, count = 0, i, pos, used, len;

    data = FindAllocationData(record, &bytes, &source, 0);
    if (!data) {
        source = (struct DataList){ .saved_resize = indexes, .data_flags = ATTRIBUTE_SPARSE_DATA };
        data = FindAllocationData(record, &bytes, &source, source.data_flags);
    }
    if (!data) {
        source = (struct DataList){ .saved_resize = indexes, .data_flags = ATTRIBUTE_COMPRESSED_DATA };
        data = FindAllocationData(record, &bytes, &source, source.data_flags);
    }
    if (!data || !data[8] || !source.attr || !FileRecordNumberMatches(record, id) || NTFSGet16(record + 18) != 1 ||
        indexes->leaf_count > 1 || (!!leaf == !!root) ||
        !ReadNativeSizeNames(image, record, &names, indexes, 0) || names.count != 1)
        return 0;
    reference = source.reference;
    name = names.name[0];
    parent = names.parents[0];
    if (!UserDirectoryNumber(parent & NTFS_REFERENCE_RECORD) || (parent & NTFS_REFERENCE_RECORD) == id)
        return 0;
    if (instance != UINT32_MAX) {
        if (!FileBounds(names.record, &pos, &used))
            return 0;
        for (; (len = AttributeSize(names.record + pos, used - pos)) != 0; pos += len)
            if (NTFSGet32(names.record + pos) == ATTRIBUTE_NAME &&
                ResidentValue(names.record + pos, len, &bytes) == name)
                break;
        if (!len || NTFSGet16(names.record + pos + 14) != instance)
            return 0;
    }
    stream = malloc(sizeof(*stream));
    plan.extended_runs = malloc(NTFS_NATIVE_FILE_RUNS * sizeof(*plan.extended_runs));
    if (!stream || !plan.extended_runs ||
        !(list = ReadAttributeList(image, source.attr, source.attr_bytes, stream, &storage, &bytes)) ||
        !LoadListedDeleteExtents(image, &source, list, bytes, indexes, replay) ||
        1 + (indexes->name_extent != NULL) + indexes->data_extent_count + 1 > NTFS_NATIVE_RESIZE_PAGES ||
        !LoadListedDataWithTail(image, &source, stream, NULL, &plan))
        goto done;
    if (source.attr[8] && !DescribeAllocatedStream(image, source.attr, source.attr_bytes, &list_plan))
        goto done;
    if (source.data_flags) {
        /* Holes occupy logical space without owning any clusters. */
        for (i = 0, pos = 0; i < plan.count; ++i) {
            if (plan.extended_runs[i].lcn)
                plan.extended_runs[pos++] = plan.extended_runs[i];
            else
                plan.clusters -= plan.extended_runs[i].clusters;
        }
        plan.count = pos;
    }
    bitmaps->count = 0;
    if (!LoadVolumeBitmap(image, stream, &bitmap_ref) || !CheckAllocationRuns(image, stream, &plan) ||
        !CheckAllocationRuns(image, stream, &list_plan) || !AllocationsDisjoint(&plan, &list_plan) ||
        !RetireListedRecord(image, &indexes->changes[0], record, edit->after[0], id, bitmaps))
        goto done;
    count = 1;
    for (i = 0; i < indexes->data_extent_count + (indexes->name_extent != NULL); ++i) {
        struct NTFSNativeResizeExtent *extent = indexes->name_extent ?
            (i ? indexes->data_extents[i - 1] : indexes->name_extent) : indexes->data_extents[i];

        if (!RetireListedRecord(image, &indexes->changes[count++], extent->before, extent->after,
                                extent->reference & NTFS_REFERENCE_RECORD, bitmaps))
            goto fail;
    }
    if (!ChangeAllocationTail(image, stream, bitmap_ref, &plan, 0, 0, bitmaps) ||
        !ChangeAllocationTail(image, stream, bitmap_ref, &list_plan, 0, 0, bitmaps))
        goto fail;

    if (root) {
        unsigned files = PrepareResizeDirectories(image, &names, id, indexes, count);

        if (files != count + 1 || !(index = ResidentDirectoryIndex(root->after, parent)) ||
            !CollectResizeKeys(root->after, NULL, &names, 0, reference, keys) || !keys[0] ||
            !PatchDirectoryEntry(root->after, index, 0, keys[0] - 16, NULL, 0))
            goto fail;
        count = files;
    } else {
        /* This path has no tree rewrite. Refuse to leave an empty leaf. */
        if (leaf->reference != parent || leaf->bytes > NTFS_NATIVE_FINAL_INDEX_PREFIX ||
            leaf->after[INDEX_NODE_FLAGS] || (!replay && !LeafKeepsEntry(leaf->after)) ||
            !CollectResizeKeys(NULL, leaf, &names, 0, reference, keys) || !keys[0] ||
            !PatchDirectoryEntry(NULL, leaf->after, 1, keys[0] - 16, NULL, 0))
            goto fail;
        leaf->compact = 0;
    }
    if (delta)
        *delta = -(int64_t)(plan.clusters + list_plan.clusters);
    goto done;
fail:
    count = 0;
done:
    free(plan.extended_runs);
    free(storage);
    free(stream);
    return count;
}

int NTFSLogImageRestoreResizeRoot(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                 struct NTFSNativeResizeIndexes *indexes, uint64_t id, const uint8_t *record)
{
    struct NativeSizeNames names = {0};
    uint64_t reference = id | (uint64_t)NTFSGet16(record + 16) << 48;
    unsigned i, first, used;

    if (!ReadNativeSizeNames(image, edit->before[0], &names, indexes, 0) ||
        !DirectoryRecordMatches(record, reference, &first, &used))
        return 0;
    for (i = 0; i < names.parent_count; ++i) {
        if (names.parents[i] != reference)
            continue;
        return !indexes->roots[i] && SaveResizeRoot(indexes, i, record);
    }
    return 0;
}

int NTFSLogImageRestoreResizeLeaf(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                 struct NTFSNativeResizeIndexes *indexes, uint64_t owner,
                                 const uint8_t *saved, unsigned saved_bytes,
                                 const struct NTFSNativeIndexNameUndo *compact)
{
    struct NativeSizeNames names = {0};
    uint64_t saved_vcn;
    unsigned first, used, group, i;
    const uint8_t *parent;
    const uint8_t *preimage = NULL;

    if ((!compact && (saved_bytes < 24 || saved_bytes > NTFS_NATIVE_FINAL_INDEX_PREFIX)) ||
        indexes->leaf_count == NTFS_NATIVE_NAME_EDITS ||
        !ReadNativeSizeNames(image, edit->before[0], &names, indexes, 0))
        return 0;
    saved_vcn = compact ? compact->vcn : NTFSGet64(saved + 16);
    for (group = 0; group < names.parent_count && names.parents[group] != owner; ++group)
        ;
    if (group == names.parent_count)
        return 0;
    if (indexes->roots[group]) {
        parent = preimage = indexes->roots[group]->before;
    } else {
        parent = edit->before[1];
        if (!ReadFileRecord(image, owner, edit->before[1], &first, &used))
            return 0;
    }
    for (i = 0; i < names.count; ++i) {
        struct NTFSNativeName target;
        struct NTFSNativeIndexEdit *leaf;
        uint64_t physical, vcn;

        if (NTFSGet64(names.name[i]) != owner)
            continue;
        target = NativeNameFromValue(names.name[i]);
        if (!ResolveNativeLeaf(image, parent, &target, &physical, &vcn, NULL, 1, preimage) || vcn != saved_vcn)
            continue;
        for (first = 0; first < indexes->leaf_count; ++first)
            if (indexes->leaves[first]->physical == physical)
                return 0;
        leaf = indexes->leaves[indexes->leaf_count++] = malloc(sizeof(*leaf));
        if (!leaf || !LoadNativeLeaf(image, parent, &target, leaf, saved, saved_bytes, 1, preimage,
                                    compact ? NTFS_NATIVE_INDEX_BYTES : saved_bytes, 0))
            return 0;
        if (compact) {
            unsigned n;

            /* A pending write can leave either version of the key on
             * disk. Rebuild the old key for planning. Before publishing,
             * recovery checks each full sector against the rebuilt images. */
            for (n = 0; n < compact->count; ++n) {
                const struct NTFSLogPatch patch = { .operation = NTFS_LOG_UPDATE_INDEX_NAME,
                    .attribute_offset = compact->names[n].offset, .bytes = NTFS_NATIVE_NAME_DUP_BYTES,
                    .replaced = NTFS_NATIVE_NAME_DUP_BYTES, .data = compact->names[n].undo };
                const unsigned at = patch.attribute_offset + 24;
                unsigned j;

                if (at > leaf->bytes || patch.bytes > leaf->bytes - at ||
                    !NTFSLogIsFixedIndexPatch(leaf->before, sizeof(leaf->before), &patch, owner))
                    return 0;
                for (j = 0; j < patch.bytes; ++j)
                    if (leaf->before[at + j] != patch.data[j] &&
                        leaf->before[at + j] != compact->names[n].redo[j])
                        return 0;
                if (!NTFSLogPatchIndex(leaf->before, sizeof(leaf->before), &patch))
                    return 0;
            }
            NTFSPut64(leaf->before + 8, compact->lsn);
            memcpy(leaf->after, leaf->before, sizeof(leaf->after));
            leaf->compact = 1;
        }
        return 1;
    }
    return 0;
}

int NTFSLogImageLoadRenameLeaves(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                const struct NTFSNativeName *target, struct NTFSNativeIndexEdit **source_leaf,
                                struct NTFSNativeIndexEdit **target_leaf)
{
    const uint8_t *name, *alias;
    unsigned bytes;
    struct NTFSNativeName source;
    uint8_t *parent;

    name = NamespaceFileName(edit->before[0], edit->source_instance, &bytes, NULL, &alias);
    if (!name)
        return 0;
    source = NativeNameFromValue(name);
    parent = edit->before[source.parent == target->parent ? 1 : 2];
    if (!PrepareParentLeaf(image, edit->before[1], &source, source_leaf, NULL, 0, 0) ||
        !PrepareParentLeaf(image, parent, target, target_leaf, NULL, 0, 1))
        return 0;
    if (*source_leaf && *target_leaf && (*source_leaf)->physical == (*target_leaf)->physical) {
        if (source.parent != target->parent || (*source_leaf)->vcn != (*target_leaf)->vcn)
            return 0;
        (*source_leaf)->ordinal_base = (*target_leaf)->ordinal_base;
        free(*target_leaf);
        *target_leaf = *source_leaf;
    }
    /* Moving the last name out of a leaf would leave it empty. Let the
     * caller rewrite the source tree instead. Replay loads its leaves
     * through NTFSLogImageRecoverRenameLeaf. */
    return !*source_leaf || *source_leaf == *target_leaf || LeafKeepsEntry((*source_leaf)->after);
}

/* For a mixed rename the other parent's FILE preimage is in the log.
 * For a two-leaf move both parent FILE records remain untouched. */
int NTFSLogImageLoadRenameTarget(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                 const struct NTFSNativeName *target, struct NTFSNativeIndexEdit **destination)
{
    unsigned bytes;
    const uint8_t *alias, *source = NamespaceFileName(edit->before[0], edit->source_instance, &bytes, NULL, &alias);

    return source && (NTFSGet64(source) == target->parent ||
        PrepareParentLeaf(image, edit->before[2], target, destination, NULL, 0, 1));
}

int NTFSLogImageRecoverRenameLeaf(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                   const struct NTFSNativeName *target, struct NTFSNativeIndexEdit **index,
                                   uint64_t owner, const uint8_t *saved, unsigned saved_bytes, int two_leaves,
                                   int destination)
{
    const uint8_t *name, *alias;
    unsigned first, used, bytes;
    struct NTFSNativeName source;
    const struct NTFSNativeName *lookup;
    uint8_t *parent;

    name = NamespaceFileName(edit->before[0], edit->source_instance, &bytes, NULL, &alias);
    if (!name)
        return 0;
    source = NativeNameFromValue(name);
    if (destination) {
        lookup = target;
        parent = edit->before[source.parent == target->parent ? 1 : 2];
    } else {
        lookup = &source;
        parent = edit->before[1];
        if (!two_leaves && source.parent != target->parent)
            memcpy(edit->before[2], parent, FILE_RECORD_BYTES);
    }
    if (owner != lookup->parent || !ReadFileRecord(image, owner, parent, &first, &used) ||
        !PrepareParentLeaf(image, parent, lookup, index, saved, saved_bytes, 0))
        return 0;
    if (!two_leaves && source.parent == target->parent) {
        uint64_t physical, vcn;

        return ResolveNativeLeaf(image, parent, target, &physical, &vcn, NULL, 0, NULL) &&
            physical == (*index)->physical && vcn == (*index)->vcn;
    }
    return 1;
}

enum NTFSNativeCreate NTFSLogImagePlanIndexCreate(const struct NTFSLogImage *image,
                                                  struct NTFSNativeFileEdit *edit, uint64_t id,
                                                  const struct NTFSNativeNewFile *file,
                                                  struct NTFSNativeBitmaps *bitmaps, unsigned *ordinal,
                                                  struct NTFSNativeIndexEdit *index,
                                                  const uint8_t *saved, unsigned saved_bytes)
{
    uint8_t entry[16 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    struct RenameIndexScan *scan;
    struct NTFSLogPatch patch;
    uint16_t sequence = NTFSGet16(edit->before[0] + 16) + 1;
    unsigned key_bytes;
    uint8_t *key;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (id < 24 || id > UINT32_MAX || id == (file->name.parent & NTFS_REFERENCE_RECORD) ||
        id >= image->mft.size / FILE_RECORD_BYTES || !ValidRenameName(file->name.text, file->name.units) ||
        !FreeCreateRecord(edit->before[0], id) ||
        !LoadNativeLeaf(image, edit->before[1], &file->name, index, saved, saved_bytes, 0, NULL, IndexPrefix(image), 1))
        return result;
    scan = calloc(1, sizeof(*scan));
    if (!scan)
        return result;
    if (!sequence)
        sequence = 1;
    scan->name = &file->name;
    scan->reference = id | (uint64_t)sequence << 48;
    if (!InitLogCollation(&scan->collation, image) ||
        !NTFSLogIndexNamesInOrder(index->before, sizeof(index->before), 0, 0,
                                  NTFSLogCompareIndexKeys, &scan->collation) ||
        !NTFSLogVisitIndexKeys(index->after, sizeof(index->after), 0, FindRenamePosition, scan)) {
        if (scan->conflict)
            result = NTFS_NATIVE_CREATE_EXISTS;
        goto done;
    }
    key_bytes = FILE_NAME_BYTES + 2u * file->name.units;
    key = BuildCreatedRecord(image, edit, id, file, sequence, key_bytes, bitmaps, &result);
    if (!key)
        goto done;
    NTFSPut64(entry, scan->reference);
    NTFSPut16(entry + 8, (16u + key_bytes + 7u) & ~7u);
    NTFSPut16(entry + 10, key_bytes);
    memcpy(entry + 16, key, key_bytes);
    patch = (struct NTFSLogPatch){
        .operation = NTFS_LOG_INSERT_INDEX_ENTRY, .attribute_offset = scan->insert - index->after,
        .data = entry, .bytes = NTFSGet16(entry + 8)
    };
    if (!NTFSLogPatchIndex(index->after, sizeof(index->after), &patch)) {
        result = NTFS_NATIVE_CREATE_NO_SPACE;
        goto done;
    }
    index->bytes = 24 + NTFSGet32(index->after + 28);
    if (edit->security.count &&
        index->bytes > NTFSNativeIndexLimit(NTFS_NATIVE_SECURITY_INDEX_PREFIX, image->geometry.cluster_bytes)) {
        result = NTFS_NATIVE_CREATE_NO_SPACE;
        goto done;
    }
    if (index->bytes > IndexPrefix(image) || (saved && saved_bytes != index->bytes) ||
        !DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        !DescribeCreatedBitmap(image, edit, id, bitmaps))
        goto done;
    edit->changes[0].after_record = edit->after[0];
    edit->changes[0].raw_file = 1;
    bitmaps->maps[0].allocate = 1;
    *ordinal = index->ordinal_base + scan->ordinal;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(scan);
    return result;
}

int NTFSLogImageLoadLink(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit, uint64_t id,
                         uint64_t *parent)
{
    return ReadNativeFile(image, edit->before[0], id) && NTFSLogImageLoadCreateParent(image, edit, parent);
}

int NTFSLogImageLoadLinkLeaf(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                             const struct NTFSNativeName *name, struct NTFSNativeIndexEdit *leaf,
                             const uint8_t *saved, unsigned saved_bytes)
{
    uint64_t parent = name->parent;

    return (!saved || (NTFSLogImageLoadCreateParent(image, edit, &parent) && parent == name->parent)) &&
        LoadNativeLeaf(image, edit->before[1], name, leaf, saved, saved_bytes, 0, NULL, IndexPrefix(image), 1);
}

int NTFSLogImageLinkTarget(const uint8_t *before, const uint8_t *after, struct NTFSNativeNewFile *link)
{
    const uint8_t *name, *alias;
    unsigned bytes, count = NTFSGet16(before + 18);

    if (!count || count >= 1024 || NTFSGet16(after + 18) != count + 1 ||
        !(name = NamespaceFileName(after, NTFSGet16(before + 40), &bytes, NULL, &alias)) ||
        alias || name[65] != NTFS_NAME_POSIX)
        return 0;
    *link = (struct NTFSNativeNewFile){ .name = NativeNameFromValue(name), .time = NTFSGet64(name + 24) };
    return 1;
}

static enum NTFSNativeCreate BuildLinkRecord(struct NTFSNativeFileEdit *edit, const struct NTFSNativeNewFile *link,
                            uint8_t *entry)
{
    const uint8_t *before = edit->before[0], *info = NULL, *name = NULL;
    struct NativeFileNames names = {0};
    uint8_t *file = edit->after[0], attr[24 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    uint8_t *next = attr, *value;
    unsigned first, used, pos, bytes, insert, i, instance = NTFSGet16(before + 40);
    unsigned count = NTFSGet16(before + 18), key_bytes = FILE_NAME_BYTES + 2 * link->name.units;
    uint64_t allocated = 0, size = 0;
    int have_data = 0;
    struct NTFSLogPatch patch;

    if (instance == UINT16_MAX || !ReadNativeFileNames(before, &names) || !FileBounds(before, &first, &used))
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    for (i = 0; i < names.count; ++i) {
        if (names.values[i][65] != 2) {
            name = names.values[i];
            break;
        }
    }
    insert = first;
    for (pos = first; (bytes = AttributeSize(before + pos, used - pos)) != 0; pos += bytes) {
        const uint8_t *a = before + pos;
        unsigned type = NTFSGet32(a), value_bytes;

        if (type == ATTRIBUTE_LIST || NTFSGet16(a + 14) == instance)
            return NTFS_NATIVE_CREATE_UNSUPPORTED;
        if (type == 0x10) {
            if (info || !(info = ResidentValue(a, bytes, &value_bytes)) || value_bytes < 36)
                return NTFS_NATIVE_CREATE_UNSUPPORTED;
        } else if (type == ATTRIBUTE_DATA && !a[9]) {
            if (have_data || NTFSGet16(a + 12))
                return NTFS_NATIVE_CREATE_UNSUPPORTED;
            if (a[8]) {
                if (bytes < 64 || NTFSGet64(a + 16))
                    return NTFS_NATIVE_CREATE_UNSUPPORTED;
                allocated = NTFSGet64(a + 40);
                size = NTFSGet64(a + 48);
                if (size > allocated)
                    return NTFS_NATIVE_CREATE_UNSUPPORTED;
            } else {
                if (!ResidentValue(a, bytes, &value_bytes))
                    return NTFS_NATIVE_CREATE_UNSUPPORTED;
                size = value_bytes;
                allocated = (value_bytes + 7u) & ~7u;
            }
            have_data = 1;
        }
        if (type <= ATTRIBUTE_NAME)
            insert = pos + bytes;
    }
    if (!info || !name || !have_data || used - pos < 4 || NTFSGet32(before + pos) != UINT32_MAX)
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    value = AppendCreateAttribute(&next, ATTRIBUTE_NAME, instance, key_bytes, 0);
    if ((unsigned)(next - attr) > FILE_RECORD_BYTES - used)
        return NTFS_NATIVE_CREATE_NO_SPACE;
    memcpy(value, name, FILE_NAME_BYTES);
    NTFSPut64(value, link->name.parent);
    memcpy(value + 8, info, 32);
    NTFSPut64(value + 24, link->time);
    NTFSPut64(value + 40, allocated);
    NTFSPut64(value + 48, size);
    NTFSPut32(value + 56, NTFSGet32(info + 32));
    value[64] = link->name.units;
    value[65] = link->name.name_space;
    memcpy(value + FILE_NAME_BYTES, link->name.text, 2 * link->name.units);

    memcpy(file, before, FILE_RECORD_BYTES);
    NTFSPut64(file + (info - before) + 16, link->time);
    patch = (struct NTFSLogPatch){ .operation = NTFS_LOG_CREATE_ATTRIBUTE, .record_offset = insert,
        .data = attr, .bytes = next - attr };
    if (!NTFSLogPatchFile(file, FILE_RECORD_BYTES, &patch) ||
        !NTFSOrderFileNames(file, edit->after[2], FILE_RECORD_BYTES))
        return NTFS_NATIVE_CREATE_UNSUPPORTED;
    NTFSPut16(file + 18, count + 1);
    NTFSPut16(entry + 8, (16u + key_bytes + 7u) & ~7u);
    NTFSPut16(entry + 10, key_bytes);
    memcpy(entry + 16, value, key_bytes);
    return NTFS_NATIVE_CREATE_COMPLETE;
}

enum NTFSNativeCreate NTFSLogImagePlanLink(const struct NTFSLogImage *image, struct NTFSNativeFileEdit *edit,
                                           uint64_t id, const struct NTFSNativeNewFile *link, unsigned *ordinal,
                                           struct NTFSNativeIndexEdit *leaf, struct NTFSNativeBitmaps *bitmaps,
                                           struct NTFSNativeIndexReplacement **rewrite, const uint8_t *saved)
{
    uint8_t *parent = edit->after[1], *index, *value;
    uint8_t entry[16 + ((FILE_NAME_BYTES + 2 * 255 + 7) & ~7u)] = {0};
    uint64_t parent_id = link->name.parent & NTFS_REFERENCE_RECORD;
    unsigned bytes, first, used, sequence = NTFSGet16(edit->before[0] + 16);
    struct RenameIndexScan *scan;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!sequence || parent_id == id || !UserDirectoryNumber(parent_id) ||
        NTFSGet16(edit->before[0] + 22) != NTFS_RECORD_IN_USE || link->name.name_space != NTFS_NAME_POSIX ||
        !ValidRenameName(link->name.text, link->name.units) ||
        !NativeFileRecord(image, edit->before[0], id, NULL, NTFSGet16(edit->before[0] + 18)) ||
        !DirectoryRecordMatches(edit->before[1], link->name.parent, &first, &used) ||
        (leaf && leaf->reference != link->name.parent))
        return result;
    result = BuildLinkRecord(edit, link, entry);
    if (result != NTFS_NATIVE_CREATE_COMPLETE)
        return result;
    result = NTFS_NATIVE_CREATE_UNSUPPORTED;
    NTFSPut64(entry, id | (uint64_t)sequence << 48);
    if (!DescribeLogFileRecord(image, &edit->changes[0], edit->before[0], id) ||
        (!leaf && !DescribeLogFileRecord(image, &edit->changes[1], edit->before[1], parent_id)))
        return result;
    edit->changes[0].after_record = edit->after[0];
    edit->changes[1].after_record = parent;
    memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
    index = leaf ? leaf->after : ResidentDirectoryIndex(parent, link->name.parent);
    if (index) {
        scan = calloc(1, sizeof(*scan));
        if (!scan)
            return result;
        scan->name = &link->name;
        scan->shared_reference = 1;
        value = leaf ? index : index + NTFSGet16(index + 20);
        bytes = leaf ? sizeof(leaf->after) : NTFSGet32(index + 16);
        if (!InitLogCollation(&scan->collation, image) ||
            !NTFSLogIndexNamesInOrder(leaf ? index : parent,
                                      leaf ? sizeof(leaf->after) : FILE_RECORD_BYTES,
                                      leaf ? 0 : index - parent, !leaf, NTFSLogCompareIndexKeys, &scan->collation) ||
            !NTFSLogVisitIndexKeys(value, bytes, !leaf, FindRenamePosition, scan)) {
            result = scan->conflict ? NTFS_NATIVE_CREATE_EXISTS : NTFS_NATIVE_CREATE_UNSUPPORTED;
        } else if (PatchDirectoryEntry(parent, index, leaf != NULL, scan->insert, entry, NTFSGet16(entry + 8))) {
            if (leaf)
                leaf->bytes = 24 + NTFSGet32(leaf->after + 28);
            if (!leaf || leaf->bytes <= IndexPrefix(image)) {
                *ordinal = scan->ordinal + (leaf ? leaf->ordinal_base : 0);
                result = NTFS_NATIVE_CREATE_COMPLETE;
            }
        } else {
            result = NTFS_NATIVE_CREATE_NO_SPACE;
        }
        free(scan);
        if (result == NTFS_NATIVE_CREATE_COMPLETE || result == NTFS_NATIVE_CREATE_EXISTS)
            return result;
    }
    if (!leaf && rewrite) {
        enum NTFSNativeRename repacked;

        memcpy(parent, edit->before[1], FILE_RECORD_BYTES);
        repacked = RepackRenameDestination(image, parent, &link->name, NTFSGet64(entry), entry,
                                           bitmaps, rewrite, saved, ordinal);
        if (repacked == NTFS_NATIVE_RENAME_COMPLETE)
            return NTFS_NATIVE_CREATE_COMPLETE;
        if (repacked == NTFS_NATIVE_RENAME_EXISTS)
            return NTFS_NATIVE_CREATE_EXISTS;
        if (repacked == NTFS_NATIVE_RENAME_NO_SPACE)
            return NTFS_NATIVE_CREATE_NO_SPACE;
    }
    return result;
}

struct IndexMountView {
    const struct NTFSLogSource *source;
    struct NTFSNativeIndexEdit *const *indexes;
    unsigned count;
};

static int ReadIndexMount(void *context, uint64_t at, void *data, uint32_t bytes)
{
    const struct IndexMountView *view = context;
    unsigned i;

    if (!ReadAt(view->source, at, data, bytes))
        return 0;
    for (i = 0; i < view->count; ++i) {
        const struct NTFSNativeIndexEdit *index = view->indexes[i];
        uint64_t start = index->physical, end = start + sizeof(index->original);
        uint64_t first = at > start ? at : start;
        uint64_t last = at + bytes < end ? at + bytes : end;

        if (first < last)
            memcpy((uint8_t *)data + first - at, index->original + first - start, last - first);
    }
    return 1;
}

/* Partly installed leaves need not be readable as a tree until redo. */
int NTFSLogImageCheckIndexMount(const struct NTFSLogImage *image, struct NTFSNativeIndexEdit *const *indexes,
                                 unsigned count, const uint8_t *saved_root)
{
    struct NTFSLogImage *copy = malloc(sizeof(*copy));
    struct IndexMountView view = { &image->io.volume, indexes, count };
    int result = 0;

    if (copy) {
        *copy = *image;
        copy->io.volume.context = &view;
        copy->io.volume.read = ReadIndexMount;
        result = NTFSLogImageCheckWritableMount(copy, saved_root);
        free(copy);
    }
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

int NTFSLogImagePublishRestart(const struct NTFSLogImage *image, unsigned copy, const uint8_t *restart, unsigned bytes)
{
    return WriteStream(image, &image->log, copy * NTFS_WRITE_LOG_PAGE, restart, bytes) &&
        NTFSLogImageFlush(image);
}

int NTFSLogImagePublishRestarts(const struct NTFSLogImage *image, const uint8_t *restart, unsigned bytes)
{
    /* Keep either the old or new restart readable at every barrier. */
    return NTFSLogImagePublishRestart(image, 1, restart, bytes) &&
        NTFSLogImagePublishRestart(image, 0, restart, bytes);
}

int NTFSLogImageWriteLog(const struct NTFSLogImage *image, const uint8_t *restart, uint8_t *pages,
                         unsigned count, const uint8_t *previous, unsigned preceding, unsigned restart_bytes, int reuse)
{
    uint32_t bytes = count * NTFS_WRITE_LOG_PAGE;
    unsigned major = NTFSGet16(restart + 28);
    uint64_t home = NTFSNativeLogHome(major), end = home + bytes;
    uint8_t *page;
    uint64_t lsn;
    int tails_written;

    if ((major != 1 && major != 2) || !count || count > NTFS_STAGE_MAX_WRITES + 1 ||
        !preceding || preceding > NTFS_NATIVE_TX_PAGES || image->source.size < end + preceding * NTFS_WRITE_LOG_PAGE ||
        !NTFSLogImageNativePlacement(image) ||
        (reuse && (!ClearLogRange(image, end, image->source.size - NTFS_WRITE_LOG_PAGE) ||
                   (major == 2 && !ClearLogRange(image, 2 * NTFS_WRITE_LOG_PAGE, home)))) ||
        !WriteStream(image, &image->log, image->source.size - preceding * NTFS_WRITE_LOG_PAGE,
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
        return NTFSLogImageFlush(image) && NTFSLogImagePublishRestarts(image, restart, restart_bytes);
    return WriteStream(image, &image->log, 0, restart, restart_bytes) &&
        WriteStream(image, &image->log, NTFS_WRITE_LOG_PAGE, restart, restart_bytes);
}

/* The bootstrap record and its mirror must be independently readable
 * before and after publishing either first sector. */
int NTFSLogImageMFTMirrorHome(const struct NTFSLogImage *image, uint64_t physical)
{
    return physical == image->mirror * image->geometry.cluster_bytes &&
        ImageBounds(image, physical, FILE_RECORD_BYTES) &&
        !OverlapsStream(image, &image->mft, physical, FILE_RECORD_BYTES) &&
        !OverlapsStream(image, &image->log, physical, FILE_RECORD_BYTES);
}

struct NativeMFTStreams {
    struct DataStream record_bitmap, volume_bitmap, mirror;
    uint64_t bitmap_reference;
};

/* Read the bootstrap attributes from the logged preimage during replay.
 * Record zero on disk may already describe the larger stream by then. */
static int NativeMFTAttributes(const struct NTFSLogImage *image, const uint8_t *record,
                               struct DataStream *data, struct DataStream *bitmap,
                               unsigned *data_at, unsigned *bitmap_at)
{
    unsigned pos, used, len;

    *data_at = *bitmap_at = 0;
    if (!FileBounds(record, &pos, &used) || used > BOOT_SECTOR_BYTES - 2 ||
        !FileRecordNumberMatches(record, 0) || !NTFSGet16(record + 16) ||
        NTFSGet16(record + 22) != 1 || NTFSGet64(record + 32))
        return 0;
    for (; (len = AttributeSize(record + pos, used - pos)) != 0; pos += len) {
        const uint8_t *attr = record + pos;
        unsigned type = NTFSGet32(attr);

        if (type == ATTRIBUTE_LIST)
            return 0;
        if (type == ATTRIBUTE_DATA || type == ATTRIBUTE_BITMAP) {
            unsigned *location = type == ATTRIBUTE_DATA ? data_at : bitmap_at;
            struct DataStream *stream = type == ATTRIBUTE_DATA ? data : bitmap;

            if (*location || attr[9] || !attr[8] || NTFSGet16(attr + 12) ||
                !DecodeStream(attr, len, image, stream))
                return 0;
            *location = pos;
        }
    }
    return used - pos >= 4 && NTFSGet32(record + pos) == UINT32_MAX &&
        *data_at && *bitmap_at;
}

/* Bytes outside the initialized bitmap may contain old disk contents.
 * Only those bytes can be initialized before publishing the new size. */
static int NativeMFTBitmapTail(const struct NTFSLogImage *image, struct NativeMFTStreams *streams,
                               uint64_t allocated, uint64_t first, uint64_t end,
                               struct NTFSNativeMFTGrowth *growth)
{
    struct DataStream *bitmap = &streams->record_bitmap;
    uint64_t initialized = bitmap->size, at, checked;
    uint8_t sector[BOOT_SECTOR_BYTES];
    int ok = 0;

    if ((first + 7) / 8 > initialized)
        return 0;
    if (end > allocated)
        end = allocated;
    checked = (end < initialized ? end : initialized) * 8;
    bitmap->size = allocated;
    for (at = (first / 8) & ~(uint64_t)(sizeof(sector) - 1); at < end; at += sizeof(sector)) {
        if (at < initialized) {
            unsigned bit = first > at * 8 ? first - at * 8 : 0;
            uint64_t limit = checked - at * 8;

            if (limit > sizeof(sector) * 8)
                limit = sizeof(sector) * 8;
            if (!ReadStream(image, bitmap, at, sector, sizeof(sector)))
                goto done;
            for (; bit < limit; ++bit)
                if (sector[bit / 8] & (1u << (bit % 8)))
                    goto done;
        }
        if (at + sizeof(sector) > initialized && end > initialized) {
            uint64_t offset = at, physical = 0;
            unsigned i, from = initialized > at ? initialized - at : 0;
            unsigned to = end - at < sizeof(sector) ? end - at : sizeof(sector);
            unsigned cluster = image->geometry.cluster_bytes;
            unsigned slot = growth->bitmap_sectors;

            for (i = 0; i < bitmap->count; ++i) {
                const struct DataRun *run = &bitmap->runs[i];
                uint64_t length = run->clusters * cluster;

                if (offset < length) {
                    physical = run->lcn * cluster + offset;
                    break;
                }
                offset -= length;
            }
            if (!physical || slot == sizeof(growth->bitmap_tail) / sizeof(growth->bitmap_tail[0]) ||
                !NTFSLogImageRange(image, physical, sizeof(sector)) ||
                OverlapsStream(image, &image->mft, physical, sizeof(sector)) ||
                OverlapsStream(image, &streams->volume_bitmap, physical, sizeof(sector)))
                goto done;
            growth->bitmap_tail[slot].sector_at = physical;
            growth->bitmap_tail[slot].offset = from;
            growth->bitmap_tail[slot].bytes = to - from;
            ++growth->bitmap_sectors;
        }
    }
    ok = 1;
done:
    bitmap->size = initialized;
    return ok;
}

static int NativeMFTAdjacent(const struct NTFSLogImage *image, const struct NativeMFTStreams *streams,
                             uint64_t lcn, unsigned wanted, const struct NTFSNativeBitmaps *reserved,
                             uint64_t *clusters)
{
    const unsigned cluster = image->geometry.cluster_bytes, bits = cluster * 8;
    unsigned bit = lcn % bits, count = 0;
    uint8_t page[LOG_INDEX_BYTES];

    *clusters = 0;
    if (lcn >= image->geometry.clusters)
        return 1;
    if (wanted > bits - bit)
        wanted = bits - bit;
    if (wanted > image->geometry.clusters - lcn)
        wanted = image->geometry.clusters - lcn;
    if (!ReadStream(image, &streams->volume_bitmap, lcn / bits * cluster, page, cluster))
        return 0;
    /* Take the free clusters up to the next allocated one, such as
     * the record bitmap, rather than starting another run before it. */
    while (count < wanted && !(page[(bit + count) / 8] & (1u << ((bit + count) % 8))) &&
           !ReservedClusters(reserved, streams->bitmap_reference, bits, lcn + count, 1))
        ++count;
    if (count && (!LiveAllocationRange(image, &streams->volume_bitmap, lcn, count) ||
                  OverlapsStream(image, &streams->record_bitmap, lcn * cluster, count * cluster)))
        count = 0;
    *clusters = count;
    return 1;
}

/* Keep the existing runlist when extending one run or appending another.
 * The record space bounds the encoding independently of the file-data
 * transaction's limit on changed bitmap ranges. */
static int ExtendMFTAttribute(uint8_t *record, unsigned at, const struct DataStream *stream,
                              uint64_t lcn, uint64_t clusters, uint64_t allocated, uint64_t size, unsigned cluster)
{
    uint8_t runs[BOOT_SECTOR_BYTES - 64];
    unsigned pos = 0, i;
    uint64_t previous = 0;

    for (i = 0; i < stream->count; ++i) {
        const struct DataRun *run = &stream->runs[i];
        uint64_t count = run->clusters;
        unsigned bytes;

        if (i + 1 == stream->count && run->lcn + count == lcn) {
            count += clusters;
            clusters = 0;
        }
        bytes = EncodeAllocationRun(runs + pos, sizeof(runs) - 1 - pos, run->lcn, count, previous);
        if (!bytes)
            return 0;
        pos += bytes;
        previous = run->lcn;
    }
    if (clusters) {
        unsigned bytes = EncodeAllocationRun(runs + pos, sizeof(runs) - 1 - pos, lcn, clusters, previous);

        if (!bytes)
            return 0;
        pos += bytes;
    }
    runs[pos++] = 0;
    return ReplacePlainAttribute(record, at, NTFSGet32(record + at + 4), cluster, 0, allocated, size, runs, pos);
}

/* Preallocated records are outside the initialized MFT. Prove that
 * their physical sectors don't alias any existing record or bitmap. */
static int NativeMFTExistingRecords(const struct NTFSLogImage *image, const struct NativeMFTStreams *streams,
                                    uint64_t old_bytes, unsigned count, struct NTFSNativeMFTGrowth *growth)
{
    const uint64_t cluster = image->geometry.cluster_bytes;
    uint64_t start = 0, at = old_bytes;
    unsigned i, j;

    for (i = 0; i < image->mft.count && count; ++i) {
        const struct DataRun *run = &image->mft.runs[i];
        uint64_t end = start + run->clusters * cluster;

        while (at >= start && at < end && count) {
            uint64_t physical = run->lcn * cluster + at - start, checked = 0;
            unsigned slot = growth->existing_records;

            if (end - at < FILE_RECORD_BYTES || !NTFSLogImageRange(image, physical, FILE_RECORD_BYTES) ||
                OverlapsStream(image, &streams->record_bitmap, physical, FILE_RECORD_BYTES) ||
                OverlapsStream(image, &streams->volume_bitmap, physical, FILE_RECORD_BYTES))
                return 0;
            for (j = 0; j < image->mft.count && checked < old_bytes; ++j) {
                const struct DataRun *initialized = &image->mft.runs[j];
                uint64_t home = initialized->lcn * cluster, bytes = initialized->clusters * cluster;

                if (bytes > old_bytes - checked)
                    bytes = old_bytes - checked;
                if (physical < home + bytes && home < physical + FILE_RECORD_BYTES)
                    return 0;
                checked += bytes;
            }
            for (j = 0; j < slot; ++j)
                if (physical == growth->existing_at[j])
                    return 0;
            growth->existing_at[growth->existing_records++] = physical;
            --count;
            at += FILE_RECORD_BYTES;
        }
        start = end;
    }
    return !count;
}

static uint64_t BitmapRecords(uint64_t bytes, uint64_t limit)
{
    return bytes > limit / 8 ? limit : bytes * 8;
}

enum NTFSNativeCreate NTFSLogImagePlanMFTGrowth(const struct NTFSLogImage *image,
                                               struct NTFSNativeFileEdit *edit,
                                               struct NTFSNativeMFTGrowth *growth,
                                               struct NTFSNativeBitmaps *bitmaps,
                                               const uint8_t *logged_after)
{
    struct NTFSLogImage *old = malloc(sizeof(*old));
    struct NativeMFTStreams *streams = malloc(sizeof(*streams));
    struct NTFSNativeAllocation empty = {0};
    uint8_t mirror[FILE_RECORD_BYTES];
    uint8_t *before = edit->before[0], *after = edit->after[0];
    const unsigned cluster = image->geometry.cluster_bytes;
    const unsigned batch = cluster < FILE_RECORD_BYTES ? FILE_RECORD_BYTES : cluster;
    const unsigned clusters_per_batch = batch / cluster, records_per_batch = batch / FILE_RECORD_BYTES;
    uint64_t lcn = 0, clusters = 0, old_records, new_records, records, bitmap_bytes, bitmap_lcn = 0;
    uint64_t bitmap_allocated, bitmap_clusters = 0, allocated, mirror_at = image->mirror * cluster;
    const uint64_t record_limit = (uint64_t)UINT32_MAX + 1;
    unsigned first, used, data, bitmap;
    /* Staging writes through both streams. Record zero is their owner. */
    const unsigned guard = logged_after ? GUARD_STABLE : GUARD_LIVE & ~(1u << GUARD_MFT);
    int preallocated;
    enum NTFSNativeCreate result = NTFS_NATIVE_CREATE_UNSUPPORTED;

    if (!old || !streams || cluster > LOG_INDEX_BYTES ||
        (!logged_after && !ReadSystemRecord(image, 0, before, &first, &used)))
        goto done;
    *old = *image;
    if (!NativeMFTAttributes(image, before, &old->mft, &streams->record_bitmap, &data, &bitmap) ||
        !StreamClear(old, guard, &old->mft) || !StreamClear(old, guard, &streams->record_bitmap) ||
        data >= bitmap || old->mft.size % FILE_RECORD_BYTES ||
        !StreamPlacement(image, &old->mft, 0, old->mft.runs[0].lcn * cluster, 4 * FILE_RECORD_BYTES) ||
        old->mft.runs[0].lcn != image->mft.runs[0].lcn ||
        !ReadStream(old, &old->mft, FILE_RECORD_BYTES, mirror, sizeof(mirror)) ||
        !FindData(mirror, old, &streams->mirror) || !NTFSGet16(mirror + 16) ||
        !FileRecordNumberMatches(mirror, 1) ||
        !StreamPlacement(old, &streams->mirror, 0, mirror_at, 4 * FILE_RECORD_BYTES) ||
        !NTFSLogImageMFTMirrorHome(image, mirror_at))
        goto done;

    old_records = old->mft.size / FILE_RECORD_BYTES;
    bitmap_allocated = NTFSGet64(before + bitmap + 40);
    if (old_records >= record_limit) {
        result = NTFS_NATIVE_CREATE_NO_SPACE;
        goto done;
    }
    if ((old_records + 7) / 8 > streams->record_bitmap.size || !bitmap_allocated || bitmap_allocated % cluster)
        goto done;
    allocated = NTFSGet64(before + data + 40);
    preallocated = old->mft.size < allocated;
    if (preallocated) {
        records = (allocated - old->mft.size) / FILE_RECORD_BYTES;
        if (records > NTFS_NATIVE_MFT_GROW_RECORDS)
            records = NTFS_NATIVE_MFT_GROW_RECORDS;
    } else {
        /* Grow in proportion to $MFT, so the runs that fit in its
         * first sector can describe a volume full of records. */
        records = old_records / 4;
        if (records < NTFS_NATIVE_MFT_GROW_RECORDS)
            records = NTFS_NATIVE_MFT_GROW_RECORDS;
        if (records > NTFS_NATIVE_MFT_GROW_MAX)
            records = NTFS_NATIVE_MFT_GROW_MAX;
    }
    if (records > record_limit - old_records)
        records = record_limit - old_records;
    if (BitmapRecords(bitmap_allocated, record_limit) - old_records < records) {
        /* Extend the bitmap with this growth rather than ending the
         * growth at its last bit. Double it to keep its runs few too. */
        uint64_t needed = ((old_records + records + 63) / 64 * 8 - bitmap_allocated + cluster - 1) / cluster;

        bitmap_clusters = bitmap_allocated / cluster;
        if (bitmap_clusters < needed)
            bitmap_clusters = needed;
        if (bitmap_clusters > cluster * 8)
            bitmap_clusters = cluster * 8;
    }

    if (logged_after) {
        struct DataStream *updated = &streams->mirror, *updated_bitmap = &streams->volume_bitmap;
        unsigned changed_data, changed_bitmap;
        uint64_t tail_clusters, bitmap_after;

        /* Rebuild the exact new record from its logged preimage. */
        if (!NativeMFTAttributes(image, logged_after, updated, updated_bitmap, &changed_data, &changed_bitmap))
            goto done;
        bitmap_after = NTFSGet64(logged_after + changed_bitmap + 40);
        if (bitmap_after < bitmap_allocated || (bitmap_after - bitmap_allocated) % cluster ||
            (bitmap_after - bitmap_allocated) / cluster > bitmap_clusters)
            goto done;
        bitmap_clusters = (bitmap_after - bitmap_allocated) / cluster;
        if (bitmap_clusters) {
            const struct DataRun *last = &updated_bitmap->runs[updated_bitmap->count - 1];

            if (last->clusters < bitmap_clusters)
                goto done;
            bitmap_lcn = last->lcn + last->clusters - bitmap_clusters;
        }
        if (BitmapRecords(bitmap_after, record_limit) - old_records < records)
            records = BitmapRecords(bitmap_after, record_limit) - old_records;
        if (updated->size <= old->mft.size || updated->size % FILE_RECORD_BYTES ||
            updated->size - old->mft.size > records * FILE_RECORD_BYTES)
            goto done;
        records = (updated->size - old->mft.size) / FILE_RECORD_BYTES;
        if (!preallocated) {
            clusters = records / records_per_batch * clusters_per_batch;
            tail_clusters = updated->runs[updated->count - 1].clusters;
            if (records % records_per_batch || tail_clusters < clusters)
                goto done;
            lcn = updated->runs[updated->count - 1].lcn + tail_clusters - clusters;
        }
        if (NTFSGet64(logged_after + changed_data + 40) != allocated + clusters * cluster)
            goto done;
    }
    if (!LoadVolumeBitmap(old, &streams->volume_bitmap, &streams->bitmap_reference))
        goto done;
    bitmaps->count = 0;
    if (!logged_after && bitmap_clusters) {
        const struct DataRun *last = &streams->record_bitmap.runs[streams->record_bitmap.count - 1];
        const struct DataRun space = MFTSpace(old, &old->mft);
        uint64_t count = 0;

        /* Prefer extending the bitmap's last run, then free space
         * outside the zone kept for $MFT itself. */
        bitmap_lcn = last->lcn + last->clusters;
        if (!NativeMFTAdjacent(old, streams, bitmap_lcn, bitmap_clusters, NULL, &count) ||
            (!count && !ChooseAllocation(old, &streams->volume_bitmap, &empty, bitmap_clusters, NULL,
                                         streams->bitmap_reference, &space, &bitmap_lcn, &count)) ||
            (!count && !ChooseAllocation(old, &streams->volume_bitmap, &empty, bitmap_clusters, NULL,
                                         streams->bitmap_reference, NULL, &bitmap_lcn, &count)))
            goto done;
        bitmap_clusters = count;
        if (BitmapRecords(bitmap_allocated + count * cluster, record_limit) - old_records < records)
            records = BitmapRecords(bitmap_allocated + count * cluster, record_limit) - old_records;
    }
    if (!logged_after) {
        clusters = preallocated ? 0 : records / records_per_batch * clusters_per_batch;
        if (!records || (!preallocated && !clusters)) {
            result = NTFS_NATIVE_CREATE_NO_SPACE;
            goto done;
        }
    }
    if (bitmap_clusters) {
        if (OverlapsStream(old, &streams->record_bitmap, bitmap_lcn * cluster, bitmap_clusters * cluster) ||
            !VolumeBitmapRange(old, &streams->volume_bitmap, streams->bitmap_reference,
                               bitmap_lcn, bitmap_clusters, 1, &bitmaps->maps[bitmaps->count]))
            goto done;
        ++bitmaps->count;
    }
    if (!logged_after && !preallocated) {
        const struct DataRun *last = &old->mft.runs[old->mft.count - 1];
        uint64_t count;

        lcn = last->lcn + last->clusters;
        if (!NativeMFTAdjacent(old, streams, lcn, clusters, bitmaps, &count) ||
            (count < clusters_per_batch &&
             !ChooseAllocation(old, &streams->volume_bitmap, &empty, clusters,
                               bitmaps, streams->bitmap_reference, NULL, &lcn, &count)))
            goto done;
        clusters = count - count % clusters_per_batch;
        if (!clusters) {
            result = NTFS_NATIVE_CREATE_NO_SPACE;
            goto done;
        }
    }
    if (preallocated) {
        if ((bitmap_clusters && OverlapsStream(old, &old->mft, bitmap_lcn * cluster, bitmap_clusters * cluster)) ||
            !NativeMFTExistingRecords(old, streams, old->mft.size, records, growth))
            goto done;
    } else {
        if (OverlapsStream(old, &streams->record_bitmap, lcn * cluster, clusters * cluster) ||
            (bitmap_clusters && bitmap_lcn < lcn + clusters && lcn < bitmap_lcn + bitmap_clusters) ||
            !VolumeBitmapRange(old, &streams->volume_bitmap, streams->bitmap_reference,
                               lcn, clusters, 1, &bitmaps->maps[bitmaps->count]))
            goto done;
        ++bitmaps->count;
        records = clusters / clusters_per_batch * records_per_batch;
    }
    new_records = old_records + records;
    bitmap_bytes = ((new_records + 63) / 64) * 8;
    if (bitmap_bytes > bitmap_allocated + bitmap_clusters * cluster ||
        !NativeMFTBitmapTail(old, streams, bitmap_allocated, old_records, bitmap_bytes, growth))
        goto done;
    memcpy(after, before, FILE_RECORD_BYTES);
    if (bitmap_clusters) {
        if (!ExtendMFTAttribute(after, bitmap, &streams->record_bitmap, bitmap_lcn, bitmap_clusters,
                                bitmap_allocated / cluster + bitmap_clusters, bitmap_bytes, cluster))
            goto done;
    } else if (bitmap_bytes > streams->record_bitmap.size) {
        NTFSPut64(after + bitmap + 48, bitmap_bytes);
        NTFSPut64(after + bitmap + 56, bitmap_bytes);
    }
    if (preallocated) {
        NTFSPut64(after + data + 48, new_records * FILE_RECORD_BYTES);
        NTFSPut64(after + data + 56, new_records * FILE_RECORD_BYTES);
    } else if (!ExtendMFTAttribute(after, data, &old->mft, lcn, clusters,
                                   allocated / cluster + clusters, new_records * FILE_RECORD_BYTES, cluster)) {
        goto done;
    }
    if (NTFSGet32(after + 24) > BOOT_SECTOR_BYTES - 2 ||
        memcmp(before + BOOT_SECTOR_BYTES - 2, after + BOOT_SECTOR_BYTES - 2,
               FILE_RECORD_BYTES - BOOT_SECTOR_BYTES + 2) ||
        !DescribeLogFileRecord(old, &edit->changes[0], before, 0))
        goto done;
    edit->changes[0].after_record = after;
    edit->changes[0].raw_file = 1;
    edit->changes[1] = edit->changes[0];
    edit->changes[1].reference = 1 | (uint64_t)NTFSGet16(mirror + 16) << 48;
    edit->changes[1].lcn = image->mirror;
    edit->changes[1].mft_mirror = 1;
    growth->records = (struct NTFSNativeDataRun){lcn, clusters};
    growth->first_record = old_records;
    growth->bitmap_lcn = bitmap_lcn;
    growth->bitmap_clusters = bitmap_clusters;
    result = NTFS_NATIVE_CREATE_COMPLETE;
done:
    free(streams);
    free(old);
    return result;
}

static int StageEmptyMFTRecords(const struct NTFSLogImage *image, uint64_t physical,
                                uint8_t *blocks, unsigned bytes, uint64_t *number, int replay)
{
    uint8_t file[FILE_RECORD_BYTES];
    unsigned offset;

    for (offset = 0; offset < bytes; offset += FILE_RECORD_BYTES) {
        NTFSInitEmptyFileRecord(file, sizeof(file), (*number)++);
        if (NTFSEncodeRecord(file, blocks + offset, sizeof(file), "FILE") != NTFS_RECORD_OK)
            return 0;
    }
    if (replay)
        return NTFSLogImageRead(image, physical, blocks + bytes, bytes) &&
            !memcmp(blocks, blocks + bytes, bytes);
    return NTFSLogImageWrite(image, physical, blocks, bytes);
}

/* These records have no published references until the extension
 * commits. A replay checks the same templates before publishing it. */
int NTFSLogImageInitMFTGrowth(const struct NTFSLogImage *image, const struct NTFSNativeMFTGrowth *growth,
                             int replay)
{
    const unsigned cluster = image->geometry.cluster_bytes;
    const unsigned batch = cluster < FILE_RECORD_BYTES ? FILE_RECORD_BYTES : cluster;
    uint8_t *blocks;
    uint64_t number = growth->first_record;
    unsigned i;
    int ok = 0;

    if (growth->records.clusters % (batch / cluster) || !(blocks = malloc(2 * batch)))
        return 0;
    for (i = 0; i < growth->bitmap_sectors; ++i) {
        uint64_t at = growth->bitmap_tail[i].sector_at;
        uint8_t *tail = blocks + growth->bitmap_tail[i].offset;
        unsigned bytes = growth->bitmap_tail[i].bytes;
        static const uint8_t zero[BOOT_SECTOR_BYTES];

        if (!NTFSLogImageRead(image, at, blocks, sizeof(zero)))
            goto done;
        if (memcmp(tail, zero, bytes)) {
            if (replay)
                goto done;
            memset(tail, 0, bytes);
            if (!NTFSLogImageWrite(image, at, blocks, sizeof(zero)))
                goto done;
        }
    }
    memset(blocks, 0, cluster);
    for (i = 0; i < growth->bitmap_clusters; ++i) {
        uint64_t at = (growth->bitmap_lcn + i) * cluster;

        if (replay) {
            if (!NTFSLogImageRead(image, at, blocks + cluster, cluster) ||
                memcmp(blocks, blocks + cluster, cluster))
                goto done;
        } else if (!NTFSLogImageWrite(image, at, blocks, cluster)) {
            goto done;
        }
    }
    for (i = 0; i < growth->existing_records;) {
        uint64_t physical = growth->existing_at[i];
        unsigned bytes = FILE_RECORD_BYTES;

        ++i;
        while (i < growth->existing_records && bytes < cluster && growth->existing_at[i] == physical + bytes) {
            bytes += FILE_RECORD_BYTES;
            ++i;
        }
        if (!StageEmptyMFTRecords(image, physical, blocks, bytes, &number, replay))
            goto done;
    }
    for (i = 0; i < growth->records.clusters; i += batch / cluster)
        if (!StageEmptyMFTRecords(image, (growth->records.lcn + i) * cluster, blocks, batch, &number, replay))
            goto done;
    ok = replay || NTFSLogImageFlush(image);
done:
    free(blocks);
    return ok;
}
