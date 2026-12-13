/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 *
 * Read-only checker for the bounded NTFS 3.1 image profile.
 */

#define _FILE_OFFSET_BITS 64
#define _XOPEN_SOURCE 700

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "volume_image.h"
#include "ntfs_journal_disk.h"
#include "ntfs_log.h"

#define COMPRESSION_CLUSTERS 16u
#define FILE_NAME_TYPE_FLAGS 0x30000400u
#define FILE_NAMES_PER_RECORD (IMAGE_RECORD / (24u + FILE_NAME_FIXED + 2u))

_Static_assert(FILE_NAMES_PER_RECORD <= 16, "The filename index mask must fit in uint16_t");

struct Attribute {
    const uint8_t *raw;
    const uint8_t *name;
    const uint8_t *value;
    uint32_t type;
    uint32_t length;
    uint64_t size;
    unsigned name_length;
    unsigned flags;
    int nonresident;
};

struct Stream {
    uint32_t lcn;
    uint64_t size;
    uint64_t initialized;
    uint32_t clusters;
};

struct FileState {
    uint32_t parent; /* Visible parent of a directory. */
    uint32_t security;
    uint16_t indexed_names;
    uint16_t sequence;
    uint16_t links;
    uint16_t flags;
    uint8_t reachable;
};

struct Image {
    FILE *file;
    uint32_t clusters;
    uint32_t records;
    uint32_t mft;
    uint32_t *mft_map;
    uint32_t mirror;
    uint32_t journal_home;
    unsigned journal_units;
    uint8_t *used;
    uint8_t *files;
    uint8_t *disk_used;
    uint8_t *upcase;
    uint8_t *sds;
    uint32_t sds_size;
    uint32_t file_bitmap_size;
    uint32_t cluster_bitmap_size;
    struct FileState *state;
};

static int ReadAt(FILE *file, uint64_t offset, void *out, uint32_t size)
{
#ifdef __AROS__
    if (fseeko64(file, offset, SEEK_SET) != 0)
#else
    if (fseeko(file, offset, SEEK_SET) != 0)
#endif
        return 0;
    return fread(out, 1, size, file) == size;
}

static int Filled(const uint8_t *data, uint32_t size, uint8_t value)
{
    uint32_t i;

    for (i = 0; i < size; ++i)
        if (data[i] != value)
            return 0;
    return 1;
}

static int AttributeAt(const uint8_t *p, uint32_t available, struct Attribute *a)
{
    uint32_t min_size, name_offset, value_offset, name_end;

    if (available < 4)
        return 0;
    a->type = NTFSGet32(p);
    if (a->type == AT_END)
        return 1;
    if (available < 24 || p[8] > 1)
        return 0;

    a->raw = p;
    a->length = NTFSGet32(p + 4);
    a->nonresident = p[8];
    a->name_length = p[9];
    a->flags = NTFSGet16(p + 12);
    min_size = a->nonresident ? 64 : 24;
    if (a->length < min_size || a->length > available || (a->length & 7))
        return 0;
    name_offset = NTFSGet16(p + 10);
    name_end = min_size;
    a->name = NULL;
    if (a->name_length) {
        if (name_offset < min_size || name_offset >= a->length ||
            2 * a->name_length > a->length - name_offset)
            return 0;
        a->name = p + name_offset;
        name_end = name_offset + 2 * a->name_length;
    }

    value_offset = NTFSGet16(p + (a->nonresident ? 32 : 20));
    if (value_offset < name_end || value_offset > a->length)
        return 0;
    a->value = p + value_offset;
    if (a->nonresident) {
        if (value_offset == a->length || NTFSGet64(p + 16) != 0 ||
            NTFSGet64(p + 48) > IMAGE_MAX_BYTES || NTFSGet64(p + 56) > NTFSGet64(p + 48))
            return 0;
        a->size = NTFSGet64(p + 48);
    } else {
        a->size = NTFSGet32(p + 16);
        if (a->size > a->length - value_offset)
            return 0;
    }
    return 1;
}

static int AttrName(const struct Attribute *a, const char *name)
{
    unsigned i;

    if (strlen(name) != a->name_length)
        return 0;
    for (i = 0; i < a->name_length; ++i)
        if (NTFSGet16(a->name + 2 * i) != (uint8_t)name[i])
            return 0;
    return 1;
}

static int FindAttr(const uint8_t *record, uint32_t type, const char *name, struct Attribute *a)
{
    uint32_t pos = NTFSGet16(record + 20);
    uint32_t used = NTFSGet32(record + 24);

    while (pos < used && AttributeAt(record + pos, used - pos, a) && a->type != AT_END) {
        if (a->type == type && AttrName(a, name))
            return 1;
        pos += a->length;
    }
    return 0;
}

static int DecodeFile(uint8_t *record, uint32_t id)
{
    uint32_t used, first, usa_end;

    if (NTFSDecodeRecord(record, IMAGE_RECORD, "FILE") != NTFS_RECORD_OK)
        return 0;
    used = NTFSGet32(record + 24);
    first = NTFSGet16(record + 20);
    usa_end = NTFSGet16(record + 4) + 2 * NTFSGet16(record + 6);
    return NTFSGet32(record + 28) == IMAGE_RECORD && NTFSGet16(record + 4) == 48 &&
        (!(NTFSGet16(record + 22) & RECORD_USED) || NTFSGet32(record + 44) == id) && first >= usa_end && !(first & 7) &&
        used <= IMAGE_RECORD && !(used & 7) && first + 8 <= used;
}

static int ReadRecord(const struct Image *image, uint32_t id, uint8_t *record)
{
    const unsigned per_cluster = IMAGE_CLUSTER / IMAGE_RECORD;
    uint32_t lcn = image->mft;

    if (image->mft_map) {
        if (id >= image->records)
            return 0;
        lcn = image->mft_map[id / per_cluster];
    } else if (id) {
        return 0;
    }
    return ReadAt(image->file, (uint64_t)lcn * IMAGE_CLUSTER + (id % per_cluster) * IMAGE_RECORD,
                  record, IMAGE_RECORD);
}

static uint64_t RunValue(const uint8_t *bytes, unsigned count)
{
    uint64_t value = 0;

    while (count)
        value = (value << 8) | bytes[--count];
    return value;
}

/* Walk one base attribute's runs. Sparse runs consume virtual clusters
 * without claiming any space in the volume bitmap.
 */
static int WalkStream(const struct Image *image, const struct Attribute *a, int sparse_ok,
                      uint8_t *claimed, struct Stream *single, uint32_t *map, uint32_t blocks)
{
    const uint8_t *p = a->value, *end = a->raw + a->length;
    uint64_t lcn = 0, vcn = 0, mapped = 0;
    int extended = sparse_ok && (!a->name_length || (a->flags & 0x8000));
    uint64_t limit = extended ? NTFS_PROFILE_MAX_BYTES / IMAGE_CLUSTER : image->clusters;
    unsigned runs = 0;
    int compressed = sparse_ok && a->flags == 1, previous_hole = 0;

    /* Windows creates some streams nonresident with no clusters at all. */
    if (p < end && !*p && !single && !blocks && NTFSGet64(a->raw + 24) == UINT64_MAX &&
        !NTFSGet64(a->raw + 40) && !a->size && !NTFSGet64(a->raw + 56))
        return 1;
    while (p < end && *p) {
        unsigned sizes = *p++;
        unsigned count_bytes = sizes & 15, offset_bytes = sizes >> 4;
        uint64_t count, delta, n;

        if (!count_bytes || count_bytes > 8 || offset_bytes > 8 ||
            (size_t)(end - p) < count_bytes + offset_bytes || (p[count_bytes - 1] & 0x80))
            return 0;
        count = RunValue(p, count_bytes);
        p += count_bytes;
        if (!count || count > limit - vcn)
            return 0;
        if (!offset_bytes) {
            if (!sparse_ok || single || map)
                return 0;
            previous_hole = 1;
        } else {
            if (compressed && previous_hole && vcn % COMPRESSION_CLUSTERS)
                return 0;
            previous_hole = 0;
            delta = RunValue(p, offset_bytes);
            if (p[offset_bytes - 1] & 0x80) {
                if (offset_bytes < 8)
                    delta |= UINT64_MAX << (8 * offset_bytes);
                delta = 0 - delta;
                if (delta > lcn)
                    return 0;
                lcn -= delta;
            } else {
                if (delta >= image->clusters - lcn)
                    return 0;
                lcn += delta;
            }
            if (count > image->clusters - lcn)
                return 0;
            if (single) {
                single->lcn = lcn;
                single->clusters = count;
            }
            if (map)
                for (n = 0; n < count && vcn + n < blocks; ++n)
                    map[vcn + n] = lcn + n;
            if (claimed)
                for (n = lcn; n < lcn + count; ++n) {
                    if (BitmapTest(claimed, n))
                        return 0;
                    BitmapSet(claimed, n);
                }
            mapped += count;
        }
        p += offset_bytes;
        vcn += count;
        ++runs;
    }
    if (p == end || !vcn || NTFSGet64(a->raw + 24) != vcn - 1 ||
        a->size > vcn * IMAGE_CLUSTER || blocks > vcn ||
        (!sparse_ok && NTFSGet64(a->raw + 40) != mapped * IMAGE_CLUSTER))
        return 0;
    if (extended &&
        (a->value - a->raw < 72 || NTFSGet64(a->raw + 40) != vcn * IMAGE_CLUSTER ||
         (NTFSGet16(a->raw + 34) != 0 && NTFSGet16(a->raw + 34) != 4) ||
         NTFSGet64(a->raw + 64) != mapped * IMAGE_CLUSTER))
        return 0;
    if (compressed && (NTFSGet16(a->raw + 34) != 4 || vcn % COMPRESSION_CLUSTERS ||
        (vcn - COMPRESSION_CLUSTERS) * IMAGE_CLUSTER >= a->size))
        return 0;
    if (single) {
        single->size = a->size;
        single->initialized = NTFSGet64(a->raw + 56);
    }
    return !single || runs == 1;
}

static int WalkRuns(const struct Image *image, const struct Attribute *a, int sparse_ok,
                    uint8_t *claimed, struct Stream *single)
{
    return WalkStream(image, a, sparse_ok, claimed, single, NULL, 0);
}

/* Windows extends system streams such as the MFT bitmap in new runs. */
static uint8_t *LoadStream(const struct Image *image, const struct Attribute *a,
                           uint32_t limit)
{
    uint8_t *data;
    uint32_t *map = NULL, blocks, i;

    if (!a->size || a->size > limit)
        return NULL;
    data = malloc(a->size);
    if (!data)
        return NULL;
    if (!a->nonresident) {
        memcpy(data, a->value, a->size);
        return data;
    }
    blocks = (a->size + IMAGE_CLUSTER - 1) / IMAGE_CLUSTER;
    map = malloc(blocks * sizeof(*map));
    if (map && NTFSGet64(a->raw + 56) == a->size && WalkStream(image, a, 0, NULL, NULL, map, blocks)) {
        for (i = 0; i < blocks; ++i) {
            uint32_t bytes = a->size - (uint64_t)i * IMAGE_CLUSTER < IMAGE_CLUSTER ?
                a->size - i * IMAGE_CLUSTER : IMAGE_CLUSTER;

            if (!ReadAt(image->file, (uint64_t)map[i] * IMAGE_CLUSTER, data + (size_t)i * IMAGE_CLUSTER, bytes))
                break;
        }
        if (i == blocks) {
            free(map);
            return data;
        }
    }
    free(map);
    free(data);
    return NULL;
}

static int ImageEnvelope(struct Image *image, const uint8_t *boot, uint64_t length,
                         uint64_t volume_bytes)
{
    uint8_t block[IMAGE_CLUSTER];
    uint64_t home;
    unsigned units;
    const char *magic;

    if (length == volume_bytes)
        return 1;
    if (length == volume_bytes + NTFS_JOURNAL_TAIL_UNITS * IMAGE_CLUSTER) {
        units = NTFS_JOURNAL_UNITS;
        magic = NTFS_JOURNAL_OWNER;
    } else if (length == volume_bytes + NTFS_JOURNAL_V4_UNITS * IMAGE_CLUSTER) {
        units = NTFS_JOURNAL_V4_UNITS;
        magic = NTFS_JOURNAL_V4_OWNER;
    } else if (length == volume_bytes + NTFS_JOURNAL_V3_UNITS * IMAGE_CLUSTER) {
        units = NTFS_JOURNAL_V3_UNITS;
        magic = NTFS_JOURNAL_V3_OWNER;
    } else {
        return 0;
    }
    if (!ReadAt(image->file, volume_bytes, block, sizeof(block)) ||
        memcmp(block, magic, 8) ||
        NTFSGet64(block + NTFS_JOURNAL_SERIAL_OFFSET) != NTFSGet64(boot + 72) ||
        !JournalPartitionStartFits(NTFSGet64(block + NTFS_JOURNAL_PARTITION_OFFSET), length) ||
        NTFSGet64(block + NTFS_JOURNAL_SECTORS_OFFSET) != NTFSGet64(boot + 40) ||
        !Filled(block + NTFS_JOURNAL_BEFORE_CRC_OFFSET, 8, 0) ||
        NTFSGet32(block + NTFS_JOURNAL_HEADER_CRC_OFFSET) !=
            NTFSJournalCRC(block, NTFS_JOURNAL_HEADER_CRC_OFFSET))
        return 0;
    home = NTFSGet64(block + NTFS_JOURNAL_HOME_OFFSET);
    if (!home || home >= NTFSGet64(boot + 40) || home % NTFS_JOURNAL_SECTORS)
        return 0;
    image->journal_home = home / NTFS_JOURNAL_SECTORS;
    image->journal_units = units;

    if (!ReadAt(image->file, volume_bytes + (units - 1) * IMAGE_CLUSTER, block, sizeof(block)) ||
        !Filled(block, sizeof(block), 0))
        return 0;
    /* The current layout ends with a boot sector copy in the last sector. */
    return units != NTFS_JOURNAL_UNITS ||
        (ReadAt(image->file, volume_bytes + units * IMAGE_CLUSTER, block, sizeof(block)) &&
         Filled(block, IMAGE_CLUSTER - IMAGE_SECTOR, 0) &&
         !memcmp(block + IMAGE_CLUSTER - IMAGE_SECTOR, boot, IMAGE_SECTOR));
}

static int Geometry(struct Image *image)
{
    uint8_t boot[IMAGE_SECTOR], backup[IMAGE_SECTOR];
    uint64_t sectors;
    int64_t length;

#ifdef __AROS__
    if (fseeko64(image->file, 0, SEEK_END) != 0)
        return 0;
    length = ftello64(image->file);
#else
    if (fseeko(image->file, 0, SEEK_END) != 0)
        return 0;
    length = ftello(image->file);
#endif
    if (length < 0 || (uint64_t)length > IMAGE_MAX_BYTES || !ReadAt(image->file, 0, boot, sizeof(boot)))
        return 0;

    if (memcmp(boot + 3, "NTFS    ", 8) || NTFSGet16(boot + 510) != 0xaa55 ||
        NTFSGet16(boot + 11) != IMAGE_SECTOR || boot[13] != IMAGE_CLUSTER / IMAGE_SECTOR ||
        !Filled(boot + 14, 7, 0) || boot[21] != 0xf8 || NTFSGet16(boot + 22) ||
        NTFSGet32(boot + 32) ||
        boot[64] != (uint8_t)-10 || (boot[68] != 1 && boot[68] != (uint8_t)-12))
        return 0;
    sectors = NTFSGet64(boot + 40);
    if (sectors < 4096 || sectors >= (uint64_t)length / IMAGE_SECTOR ||
        !ReadAt(image->file, sectors * IMAGE_SECTOR, backup, sizeof(backup)) ||
        memcmp(boot, backup, sizeof(boot)))
        return 0;
    image->clusters = sectors / (IMAGE_CLUSTER / IMAGE_SECTOR);
    if (!NTFSGet64(boot + 48) || !NTFSGet64(boot + 56) ||
        NTFSGet64(boot + 48) >= image->clusters || NTFSGet64(boot + 56) >= image->clusters ||
        NTFSGet64(boot + 48) == NTFSGet64(boot + 56))
        return 0;
    image->mft = NTFSGet64(boot + 48);
    image->mirror = NTFSGet64(boot + 56);
    return ImageEnvelope(image, boot, length, (sectors + 1) * IMAGE_SECTOR);
}

static int LoadMetadata(struct Image *image)
{
    uint8_t record[IMAGE_RECORD], mirror[IMAGE_RECORD];
    struct Attribute a;
    struct Stream stream;
    uint32_t i, clusters;

    if (!ReadRecord(image, 0, record) || !DecodeFile(record, 0) ||
        !FindAttr(record, AT_DATA, "", &a) || !a.nonresident ||
        a.size % IMAGE_RECORD || a.size != NTFSGet64(a.raw + 56) ||
        a.size / IMAGE_RECORD < RESERVED_RECORDS || a.size / IMAGE_RECORD > IMAGE_MAX_RECORDS)
        return 0;
    image->records = a.size / IMAGE_RECORD;
    clusters = (a.size + IMAGE_CLUSTER - 1) / IMAGE_CLUSTER;
    image->mft_map = malloc((size_t)clusters * sizeof(*image->mft_map));
    if (!image->mft_map || !WalkStream(image, &a, 0, NULL, NULL, image->mft_map, clusters) ||
        image->mft_map[0] != image->mft)
        return 0;
    if (image->journal_home &&
        (image->journal_home < image->mft + RESERVED_RECORDS * IMAGE_RECORD / IMAGE_CLUSTER ||
         image->journal_home - image->mft >= clusters ||
         image->mft_map[image->journal_home - image->mft] != image->journal_home))
        return 0;
    if (!FindAttr(record, AT_BITMAP, "", &a) || a.size < BitmapBytes(image->records))
        return 0;
    if (image->journal_units >= NTFS_JOURNAL_V4_UNITS &&
        (!a.nonresident || !WalkRuns(image, &a, 0, NULL, &stream) ||
         (image->journal_units == NTFS_JOURNAL_V4_UNITS && stream.clusters != 1)))
        return 0;
    image->files = LoadStream(image, &a, BitmapBytes(IMAGE_MAX_RECORDS));
    if (!image->files)
        return 0;
    image->file_bitmap_size = a.size;
    for (i = image->records; i < image->file_bitmap_size * 8; ++i)
        if (BitmapTest(image->files, i))
            return 0;

    for (i = 0; i < IMAGE_CLUSTER / IMAGE_RECORD; ++i) {
        if (!ReadRecord(image, i, record) ||
            !ReadAt(image->file, (uint64_t)image->mirror * IMAGE_CLUSTER + i * IMAGE_RECORD,
                    mirror, IMAGE_RECORD) ||
            !DecodeFile(mirror, i) || !DecodeFile(record, i))
            return 0;
        /* The on-disk transfer sequence can differ between valid copies. */
        memset(record + NTFSGet16(record + 4), 0, 2 * NTFSGet16(record + 6));
        memset(mirror + NTFSGet16(mirror + 4), 0, 2 * NTFSGet16(mirror + 6));
        if (memcmp(record, mirror, IMAGE_RECORD))
            return 0;
    }
    if (!ReadRecord(image, 1, record) || !DecodeFile(record, 1) ||
        !FindAttr(record, AT_DATA, "", &a) || !a.nonresident ||
        !WalkRuns(image, &a, 0, NULL, &stream) ||
        stream.lcn != image->mirror || stream.size != IMAGE_CLUSTER)
        return 0;
    if (!ReadRecord(image, 3, record) || !DecodeFile(record, 3) ||
        !FindAttr(record, AT_VOLUME_INFORMATION, "", &a) || a.nonresident ||
        a.size < 12 || a.value[8] != 3 || a.value[9] != 1 || NTFSGet16(a.value + 10))
        return 0;
    if (!ReadRecord(image, 6, record) || !DecodeFile(record, 6) ||
        !FindAttr(record, AT_DATA, "", &a) || a.size < BitmapBytes(image->clusters))
        return 0;
    if (image->journal_units >= NTFS_JOURNAL_V4_UNITS && !a.nonresident)
        return 0;
    image->disk_used = LoadStream(image, &a, BitmapBytes(image->clusters) + 8);
    if (!image->disk_used)
        return 0;
    image->cluster_bitmap_size = a.size;
    if (!ReadRecord(image, 10, record) || !DecodeFile(record, 10) ||
        !FindAttr(record, AT_DATA, "", &a) || a.size != 65536 * 2)
        return 0;
    image->upcase = LoadStream(image, &a, 65536 * 2);
    if (!ReadRecord(image, 9, record) || !DecodeFile(record, 9) ||
        !FindAttr(record, AT_DATA, "$SDS", &a))
        return 0;
    image->sds = LoadStream(image, &a, 512 * 1024);
    if (!image->sds)
        return 0;
    image->sds_size = a.size;
    return image->upcase != NULL;
}

struct ImageLog {
    FILE *file;
    uint64_t start;
};

static int ReadImageLog(void *context, uint64_t offset, void *buffer, uint32_t bytes)
{
    struct ImageLog *log = context;

    return ReadAt(log->file, log->start + offset, buffer, bytes);
}

static int CheckLog(const struct Image *image, const struct Stream *run)
{
    struct ImageLog log = { .file = image->file, .start = (uint64_t)run->lcn * IMAGE_CLUSTER };
    struct NTFSLogSource source = { .context = &log, .size = NTFSLogBytes(run->size), .read = ReadImageLog };
    uint8_t header[NTFS_LOG_SECTOR_BYTES];
    void *scratch;
    uint32_t bytes;
    enum NTFSLogState state;

    if (!ReadImageLog(&log, 0, header, sizeof(header)))
        return 0;
    bytes = NTFSLogScratchBytes(header);
    if (!bytes || !(scratch = malloc(bytes)))
        return 0;
    state = NTFSInspectLog(&source, header, scratch, bytes);
    free(scratch);
    if (state == NTFS_LOG_PENDING)
        fputs("The native NTFS log requires recovery\n", stderr);
    return state == NTFS_LOG_CLEAN;
}

static int CheckSystemStreams(const struct Image *image)
{
    uint8_t record[IMAGE_RECORD];
    uint8_t *data;
    struct Attribute a;
    struct Stream run;
    uint32_t pos;
    int ok;

    if (!ReadRecord(image, 7, record) || !DecodeFile(record, 7) ||
        !FindAttr(record, AT_DATA, "", &a) || !a.nonresident ||
        !WalkRuns(image, &a, 0, NULL, &run) || run.lcn ||
        run.size != 2 * IMAGE_CLUSTER || run.initialized != run.size || run.clusters != 2)
        return 0;
    if (!ReadRecord(image, 8, record) || !DecodeFile(record, 8) ||
        !FindAttr(record, AT_DATA, "", &a) || a.nonresident || a.size ||
        !FindAttr(record, AT_DATA, "$Bad", &a) || !a.nonresident ||
        a.size != (uint64_t)image->clusters * IMAGE_CLUSTER || NTFSGet64(a.raw + 56) ||
        (a.value[0] >> 4) || !WalkRuns(image, &a, 1, NULL, NULL) ||
        a.value[1 + (a.value[0] & 15)] != 0)
        return 0;
    if (!ReadRecord(image, 2, record) || !DecodeFile(record, 2) ||
        !FindAttr(record, AT_DATA, "", &a) || !a.nonresident ||
        !WalkRuns(image, &a, 0, NULL, &run) || run.size < 2 * NTFS_LOG_SYSTEM_PAGE ||
        run.initialized != run.size)
        return 0;
    if (!CheckLog(image, &run))
        return 0;
    if (!ReadRecord(image, 4, record) || !DecodeFile(record, 4) ||
        !FindAttr(record, AT_DATA, "", &a) || a.size != 16 * 160)
        return 0;
    data = LoadStream(image, &a, 16 * 160);
    if (!data)
        return 0;
    ok = Filled(data + 15 * 160, 160, 0);
    for (pos = 0; ok && pos < 15; ++pos) {
        const uint8_t *entry = data + 160 * pos;
        unsigned word;
        for (word = 0; word < 64 && NTFSGet16(entry + word * 2); ++word)
            ;
        ok = NTFSGet16(entry) == '$' && word < 64 && NTFSGet32(entry + 128) == (pos == 14 ? 0x100 : (pos + 1) * 16);
    }
    free(data);
    if (!ok)
        return 0;
    for (pos = 0; pos < 65536u; ++pos) {
        unsigned upper = NTFSGet16(image->upcase + 2 * pos);
        if ((pos < 128 && upper != (pos >= 'a' && pos <= 'z' ? pos - 32 : pos)) ||
            NTFSGet16(image->upcase + 2 * upper) != upper)
            return 0;
    }
    return 1;
}

static int CheckSid(const uint8_t *sd, uint32_t bytes, uint32_t offset)
{
    return offset >= 20 && offset <= bytes && bytes - offset >= 8 &&
        sd[offset] == 1 && sd[offset + 1] <= 15 && 4u * sd[offset + 1] <= bytes - offset - 8;
}

static int CheckAcl(const uint8_t *sd, uint32_t bytes, uint32_t offset)
{
    unsigned size, count, pos = 8, i;
    const uint8_t *acl;

    if (offset < 20 || offset > bytes || bytes - offset < 8)
        return 0;
    acl = sd + offset;
    size = NTFSGet16(acl + 2);
    count = NTFSGet16(acl + 4);
    if ((acl[0] != 2 && acl[0] != 4) || size < 8 || size > bytes - offset)
        return 0;
    for (i = 0; i < count; ++i) {
        unsigned len;
        if (size - pos < 4)
            return 0;
        len = NTFSGet16(acl + pos + 2);
        if (len < 4 || (len & 3) || len > size - pos)
            return 0;
        pos += len;
    }
    return 1;
}

static int CheckDescriptor(const uint8_t *sd, uint32_t bytes)
{
    uint32_t owner, group, sacl, dacl;

    if (bytes < 20 || sd[0] != 1 || !(NTFSGet16(sd + 2) & 0x8000))
        return 0;
    owner = NTFSGet32(sd + 4);
    group = NTFSGet32(sd + 8);
    sacl = NTFSGet32(sd + 12);
    dacl = NTFSGet32(sd + 16);
    return (!owner || CheckSid(sd, bytes, owner)) && (!group || CheckSid(sd, bytes, group)) &&
        (!sacl || ((NTFSGet16(sd + 2) & 0x10) && CheckAcl(sd, bytes, sacl))) &&
        (!dacl || ((NTFSGet16(sd + 2) & 4) && CheckAcl(sd, bytes, dacl)));
}

struct RecordName {
    uint64_t parent;
    uint8_t space;
};

/* A Win32 name may exist without an alias. Every DOS name needs a partner. */
static int CheckAliasParents(const struct RecordName *names, unsigned count)
{
    unsigned i, paired = 0;

    for (i = 0; i < count; ++i) {
        unsigned j;

        if (names[i].space != 2)
            continue;
        for (j = 0; j < count; ++j)
            if (!(paired & (1u << j)) && names[j].space == 1 && names[i].parent == names[j].parent)
                break;
        if (j == count)
            return 0;
        paired |= 1u << j;
    }
    return 1;
}

static int CheckFile(struct Image *image, uint32_t id)
{
    uint8_t record[IMAGE_RECORD];
    struct Attribute a;
    struct FileState *state = &image->state[id];
    uint32_t pos, used, previous = 0;
    const uint8_t *previous_name = NULL;
    uint32_t previous_name_bytes = 0;
    unsigned names = 0, visible = 0, instance_count = 0;
    struct RecordName expected[FILE_NAMES_PER_RECORD];
    uint16_t seen[IMAGE_RECORD / 24];
    int allocated = BitmapTest(image->files, id);
    int have_info = 0, have_sd = 0;

    if (!ReadRecord(image, id, record))
        return 0;
    if (!allocated && Filled(record, sizeof(record), 0))
        return id >= RESERVED_RECORDS;
    if (!DecodeFile(record, id))
        return 0;

    state->flags = NTFSGet16(record + 22);
    state->sequence = NTFSGet16(record + 16);
    state->links = NTFSGet16(record + 18);
    if (!!(state->flags & RECORD_USED) != allocated || (id < RESERVED_RECORDS && !allocated))
        return 0;
    if (!allocated)
        return 1;
    if (!state->sequence || NTFSGet64(record + 32))
        return 0;

    used = NTFSGet32(record + 24);
    pos = NTFSGet16(record + 20);
    while (pos < used && AttributeAt(record + pos, used - pos, &a)) {
        uint32_t instance;
        unsigned k;

        if (a.type == AT_END) {
            unsigned minimum = id < 12 || id >= RESERVED_RECORDS ? 1 : 0;
            int multiple = id >= RESERVED_RECORDS && !(state->flags & RECORD_DIRECTORY);
            return have_info && (id == 0 || state->security || have_sd) && names == state->links &&
                visible >= minimum && (multiple || visible == minimum) &&
                CheckAliasParents(expected, names) && pos + 8 == used;
        }
        if (a.type < previous || a.type == AT_ATTRIBUTE_LIST || a.type == 0xc0)
            break;
        previous = a.type;
        instance = NTFSGet16(a.raw + 14);
        if (instance >= NTFSGet16(record + 40) || instance_count >= IMAGE_RECORD / 24)
            break;
        for (k = 0; k < instance_count; ++k) {
            const uint8_t *earlier = record + seen[k];

            if (NTFSGet16(earlier + 14) == instance)
                return 0;
            if (a.type != AT_FILE_NAME && NTFSGet32(earlier) == a.type && earlier[9] == a.name_length &&
                (!a.name_length || !memcmp(earlier + NTFSGet16(earlier + 10),
                                            a.name, 2 * a.name_length)))
                return 0;
        }
        seen[instance_count++] = pos;
        if (a.type == AT_FILE_NAME) {
            if (a.nonresident || a.name_length || a.flags || a.size < FILE_NAME_FIXED ||
                !a.value[64] || a.value[65] > 3 || a.size != FILE_NAME_FIXED + 2u * a.value[64] ||
                names == FILE_NAMES_PER_RECORD)
                break;
            if (previous_name && NTFSCompareFileNameValues(previous_name, previous_name_bytes,
                                                            a.value, a.size) > 0) {
                fprintf(stderr, "$FILE_NAME attributes out of order at record %" PRIu32 "\n", id);
                return 0;
            }
            previous_name = a.value;
            previous_name_bytes = a.size;
            expected[names++] = (struct RecordName){ NTFSGet64(a.value), a.value[65] };
            if (a.value[65] != 2)
                ++visible;
        }
        if (a.type == AT_SECURITY_DESCRIPTOR) {
            uint8_t *descriptor = LoadStream(image, &a, 65536);
            int valid = descriptor && CheckDescriptor(descriptor, a.size);
            free(descriptor);
            if (!valid)
                return 0;
            have_sd = 1;
        }
        if (a.type == AT_STANDARD_INFORMATION) {
            if (have_info || a.nonresident || (a.size != 48 && a.size != 72))
                break;
            have_info = 1;
            if (a.size == 72)
                state->security = NTFSGet32(a.value + 52);
        }
        if (a.nonresident) {
            int bad = id == 8 && a.type == AT_DATA && AttrName(&a, "$Bad");
            /* Named streams can be sparse too, like the change journal's $J. */
            int optional_allocation = a.type == AT_DATA && id >= RESERVED_RECORDS &&
                !(state->flags & RECORD_DIRECTORY) &&
                (a.name_length ? a.flags == 0x8000 : (a.flags == 0x8000 || a.flags == 1));

            if ((!bad && !optional_allocation && a.flags) ||
                !WalkRuns(image, &a, bad || optional_allocation, image->used, NULL))
                break;
        }
        pos += a.length;
    }
    return 0;
}

static int CompareNames(const struct Image *image, const uint8_t *a, unsigned na,
                        const uint8_t *b, unsigned nb)
{
    unsigned i;

    for (i = 0; i < na && i < nb; ++i) {
        uint16_t ca = NTFSGet16(image->upcase + 2u * NTFSGet16(a + 2 * i));
        uint16_t cb = NTFSGet16(image->upcase + 2u * NTFSGet16(b + 2 * i));

        if (ca != cb)
            return ca < cb ? -1 : 1;
    }
    return (int)na - (int)nb;
}

static int CheckNameRecord(struct Image *image, uint64_t reference, uint32_t parent,
                           const uint8_t *key, unsigned key_size)
{
    uint64_t id = reference & FILE_REFERENCE_NUMBER;
    uint64_t p = NTFSGet64(key);
    uint8_t record[IMAGE_RECORD];
    struct Attribute a;
    uint32_t offset, used;
    unsigned name_index = 0;

    if (id >= image->records || !(image->state[id].flags & RECORD_USED) ||
        (reference >> 48) != image->state[id].sequence ||
        (p & FILE_REFERENCE_NUMBER) != parent || (p >> 48) != image->state[parent].sequence ||
        !ReadRecord(image, id, record) || !DecodeFile(record, id))
        return 0;

    offset = NTFSGet16(record + 20);
    used = NTFSGet32(record + 24);
    while (offset < used && AttributeAt(record + offset, used - offset, &a) && a.type != AT_END) {
        /* Writers can update attributes in the index before refreshing the name copy. */
        if (a.type == AT_FILE_NAME && !a.nonresident && a.size == key_size &&
            NTFSGet64(a.value) == p &&
            !((NTFSGet32(a.value + 56) ^ NTFSGet32(key + 56)) & FILE_NAME_TYPE_FLAGS) &&
            !memcmp(a.value + FILE_NAME_FIXED - 2, key + FILE_NAME_FIXED - 2,
                    key_size - (FILE_NAME_FIXED - 2))) {
            struct FileState *state = &image->state[id];
            unsigned bit;

            if (name_index >= state->links)
                return 0;
            bit = 1u << name_index;
            if (state->indexed_names & bit)
                return 0;
            state->indexed_names |= bit;
            if ((state->flags & RECORD_DIRECTORY) && key[65] != 2)
                state->parent = parent;
            return 1;
        }
        if (a.type == AT_FILE_NAME)
            ++name_index;
        offset += a.length;
    }
    return 0;
}

struct DirectoryTree {
    struct Image *image;
    uint32_t id;
    uint32_t blocks;
    uint32_t *map;
    uint8_t *unvisited;
    uint8_t previous[2 * 255];
    unsigned previous_length;
    unsigned leaf_level;
};

static int CheckIndexEntries(struct DirectoryTree *, const uint8_t *, uint32_t, unsigned);

static int CheckIndexChild(struct DirectoryTree *tree, uint64_t vcn, unsigned level)
{
    uint8_t *index;
    int ok;

    if (level > 16 || vcn >= tree->blocks || !BitmapTest(tree->unvisited, vcn))
        return 0;
    tree->unvisited[vcn / 8] &= ~(1u << (vcn % 8));
    index = malloc(IMAGE_CLUSTER);
    if (!index)
        return 0;
    ok = ReadAt(tree->image->file, (uint64_t)tree->map[vcn] * IMAGE_CLUSTER, index, IMAGE_CLUSTER) &&
        NTFSDecodeRecord(index, IMAGE_CLUSTER, "INDX") == NTFS_RECORD_OK &&
        NTFSGet64(index + 16) == vcn &&
        (uint64_t)NTFSGet32(index + 24) + 24 >= NTFSGet16(index + 4) + 2u * NTFSGet16(index + 6) &&
        CheckIndexEntries(tree, index + 24, IMAGE_CLUSTER - 24, level);
    free(index);
    return ok;
}

/* Each branch entry names the subtree before its key. The final entry
 * names the rightmost subtree. Compare names over the entire in-order walk.
 */
static int CheckIndexEntries(struct DirectoryTree *tree, const uint8_t *header,
                             uint32_t available, unsigned level)
{
    uint32_t pos, used, allocated;
    unsigned child_bytes, branch;

    if (available < 16 || header[12] > 1)
        return 0;
    branch = header[12];
    child_bytes = branch ? 8 : 0;
    pos = NTFSGet32(header);
    used = NTFSGet32(header + 4);
    allocated = NTFSGet32(header + 8);
    if (pos < 16 || (pos & 7) || pos >= used || used > allocated || allocated > available)
        return 0;
    if (!branch) {
        if (tree->leaf_level && tree->leaf_level != level + 1)
            return 0;
        tree->leaf_level = level + 1;
    }

    while (used - pos >= 16 + child_bytes) {
        const uint8_t *entry = header + pos;
        const uint8_t *key = entry + 16;
        unsigned length = NTFSGet16(entry + 8);
        unsigned key_size = NTFSGet16(entry + 10);
        unsigned flags = NTFSGet16(entry + 12);
        unsigned name_length;

        if (length < 16 + child_bytes || (length & 7) || length > used - pos ||
            (flags & ~3u) || (flags & 1u) != branch)
            return 0;
        if (flags & 2u) {
            return length == 16 + child_bytes && !key_size && length == used - pos &&
                (!branch || CheckIndexChild(tree, NTFSGet64(entry + length - 8), level + 1));
        }
        if (key_size < FILE_NAME_FIXED || key_size > length - 16 - child_bytes ||
            length != ((16 + key_size + 7) & ~7u) + child_bytes)
            return 0;
        name_length = key[64];
        if (!name_length || key[65] > 3 || key_size != FILE_NAME_FIXED + 2 * name_length)
            return 0;
        if (branch && !CheckIndexChild(tree, NTFSGet64(entry + length - 8), level + 1))
            return 0;
        if (tree->previous_length) {
            int order = CompareNames(tree->image, tree->previous, tree->previous_length,
                                     key + FILE_NAME_FIXED, name_length);

            if (!order)
                fprintf(stderr, "Names collide under case folding in directory record %" PRIu32 "\n", tree->id);
            if (order >= 0)
                return 0;
        }
        if (!CheckNameRecord(tree->image, NTFSGet64(entry), tree->id, key, key_size))
            return 0;
        memcpy(tree->previous, key + FILE_NAME_FIXED, 2 * name_length);
        tree->previous_length = name_length;
        pos += length;
    }
    return 0;
}

static int CheckDirectory(struct Image *image, uint32_t id)
{
    uint8_t record[IMAGE_RECORD];
    struct Attribute root, allocation, bitmap;
    struct DirectoryTree tree = { .image = image, .id = id };
    uint32_t bitmap_bytes;
    int ok = 0;

    if (!ReadRecord(image, id, record) || !DecodeFile(record, id) ||
        !FindAttr(record, AT_INDEX_ROOT, "$I30", &root) ||
        root.nonresident || root.size < 32 || NTFSGet32(root.value) != AT_FILE_NAME ||
        NTFSGet32(root.value + 4) != 1 || NTFSGet32(root.value + 8) != IMAGE_CLUSTER || root.value[12] != 1)
        return 0;
    if (!root.value[28]) {
        int has_allocation = FindAttr(record, AT_INDEX_ALLOCATION, "$I30", &allocation);

        if ((id == ROOT_RECORD && image->journal_units >= NTFS_JOURNAL_V4_UNITS) ||
            has_allocation != FindAttr(record, AT_BITMAP, "$I30", &bitmap))
            return 0;
        /* Windows can keep index blocks behind an index that fits in its root.
         * None of them may be in use. */
        if (has_allocation) {
            uint8_t *bits;

            if (!allocation.nonresident || allocation.size % IMAGE_CLUSTER ||
                NTFSGet64(allocation.raw + 56) != allocation.size ||
                bitmap.size < BitmapBytes(allocation.size / IMAGE_CLUSTER))
                return 0;
            bits = LoadStream(image, &bitmap, (BitmapBytes(image->clusters) + 7) & ~7u);
            ok = bits && Filled(bits, bitmap.size, 0);
            free(bits);
            if (!ok)
                return 0;
        }
        return CheckIndexEntries(&tree, root.value + 16, root.size - 16, 0);
    }

    if (root.value[28] != 1 || !FindAttr(record, AT_INDEX_ALLOCATION, "$I30", &allocation) ||
        !allocation.nonresident || allocation.size % IMAGE_CLUSTER || !allocation.size ||
        allocation.size > (uint64_t)image->clusters * IMAGE_CLUSTER ||
        NTFSGet64(allocation.raw + 56) != allocation.size ||
        !FindAttr(record, AT_BITMAP, "$I30", &bitmap))
        return 0;
    tree.blocks = allocation.size / IMAGE_CLUSTER;
    bitmap_bytes = BitmapBytes(tree.blocks);
    if (bitmap.size < bitmap_bytes)
        return 0;
    tree.unvisited = LoadStream(image, &bitmap, (BitmapBytes(image->clusters) + 7) & ~7u);
    tree.map = malloc(tree.blocks * sizeof(*tree.map));
    if (tree.unvisited && tree.map &&
        WalkStream(image, &allocation, 0, NULL, NULL, tree.map, tree.blocks) &&
        CheckIndexEntries(&tree, root.value + 16, root.size - 16, 0))
        ok = Filled(tree.unvisited, bitmap.size, 0);
    free(tree.map);
    free(tree.unvisited);
    return ok;
}

static const uint8_t *FindSecurity(const struct Image *image, uint32_t end, uint32_t id)
{
    uint32_t offset;

    for (offset = 0; offset < end; ) {
        const uint8_t *entry = image->sds + offset;
        if (NTFSGet32(entry + 4) == id)
            return entry;
        offset += (NTFSGet32(entry + 16) + 15) & ~15u;
    }
    return NULL;
}

struct SecurityTree {
    const struct Image *image;
    uint32_t end;
    uint32_t blocks;
    uint32_t *map;
    uint8_t *unvisited;
    uint32_t previous_hash;
    uint32_t previous_id;
    unsigned seen;
    unsigned leaf_level;
    int hash_key;
};

static int CheckSecurityEntries(struct SecurityTree *, const uint8_t *, uint32_t, unsigned);

static int CheckSecurityChild(struct SecurityTree *tree, uint64_t vcn, unsigned level)
{
    uint8_t *index;
    int ok;

    if (level > 16 || vcn >= tree->blocks || !BitmapTest(tree->unvisited, vcn))
        return 0;
    tree->unvisited[vcn / 8] &= ~(1u << (vcn % 8));
    index = malloc(IMAGE_CLUSTER);
    if (!index)
        return 0;
    ok = ReadAt(tree->image->file, (uint64_t)tree->map[vcn] * IMAGE_CLUSTER, index, IMAGE_CLUSTER) &&
        NTFSDecodeRecord(index, IMAGE_CLUSTER, "INDX") == NTFS_RECORD_OK &&
        NTFSGet64(index + 16) == vcn &&
        (uint64_t)NTFSGet32(index + 24) + 24 >= NTFSGet16(index + 4) + 2u * NTFSGet16(index + 6) &&
        CheckSecurityEntries(tree, index + 24, IMAGE_CLUSTER - 24, level);
    free(index);
    return ok;
}

/* Windows moves $SDH and $SII into index blocks as descriptors accumulate.
 * Walk the keys in order and match each one with its $SDS entry.
 */
static int CheckSecurityEntries(struct SecurityTree *tree, const uint8_t *header,
                                uint32_t available, unsigned level)
{
    uint32_t pos, used, allocated;
    unsigned branch, child_bytes;

    if (available < 16 || header[12] > 1)
        return 0;
    branch = header[12];
    child_bytes = branch ? 8 : 0;
    pos = NTFSGet32(header);
    used = NTFSGet32(header + 4);
    allocated = NTFSGet32(header + 8);
    if (pos < 16 || (pos & 7) || pos >= used || used > allocated || allocated > available)
        return 0;
    if (!branch) {
        if (tree->leaf_level && tree->leaf_level != level + 1)
            return 0;
        tree->leaf_level = level + 1;
    }

    while (used - pos >= 16 + child_bytes) {
        const uint8_t *entry = header + pos;
        const uint8_t *sds;
        unsigned length = NTFSGet16(entry + 8);
        unsigned key_size = NTFSGet16(entry + 10);
        unsigned flags = NTFSGet16(entry + 12);
        unsigned descriptor_offset = NTFSGet16(entry);
        uint32_t hash, id;

        if (length < 16 + child_bytes || (length & 7) || length > used - pos ||
            (flags & ~3u) || (flags & 1u) != branch)
            return 0;
        if (flags & 2u)
            return !key_size && length == 16 + child_bytes && length == used - pos &&
                (!branch || CheckSecurityChild(tree, NTFSGet64(entry + length - 8), level + 1));
        if (key_size != (tree->hash_key ? 8u : 4u) || descriptor_offset < 16 + key_size ||
            descriptor_offset > length - child_bytes || NTFSGet16(entry + 2) != 20 ||
            20 > length - child_bytes - descriptor_offset)
            return 0;
        if (branch && !CheckSecurityChild(tree, NTFSGet64(entry + length - 8), level + 1))
            return 0;
        hash = tree->hash_key ? NTFSGet32(entry + 16) : 0;
        id = NTFSGet32(entry + (tree->hash_key ? 20 : 16));
        if (tree->seen && (hash < tree->previous_hash ||
                           (hash == tree->previous_hash && id <= tree->previous_id)))
            return 0;
        sds = FindSecurity(tree->image, tree->end, id);
        if (!sds || (tree->hash_key && hash != NTFSGet32(sds)) ||
            memcmp(sds, entry + descriptor_offset, 20))
            return 0;
        tree->previous_hash = hash;
        tree->previous_id = id;
        ++tree->seen;
        pos += length;
    }
    return 0;
}

static int CheckSecurityIndex(const struct Image *image, uint32_t end, unsigned count, int hash_key)
{
    uint8_t record[IMAGE_RECORD];
    struct Attribute a, allocation, bitmap;
    struct SecurityTree tree = { .image = image, .end = end, .hash_key = hash_key };
    const char *name = hash_key ? "$SDH" : "$SII";
    int ok = 0;

    if (!ReadRecord(image, 9, record) || !DecodeFile(record, 9) ||
        !FindAttr(record, AT_INDEX_ROOT, name, &a) ||
        a.nonresident || a.size < 48 || NTFSGet32(a.value) ||
        NTFSGet32(a.value + 4) != (hash_key ? 0x12u : 0x10u) ||
        NTFSGet32(a.value + 8) != IMAGE_CLUSTER || a.value[12] != 1)
        return 0;
    if (!a.value[28])
        return !FindAttr(record, AT_INDEX_ALLOCATION, name, &allocation) &&
            CheckSecurityEntries(&tree, a.value + 16, a.size - 16, 0) && tree.seen == count;

    if (a.value[28] != 1 || !FindAttr(record, AT_INDEX_ALLOCATION, name, &allocation) ||
        !allocation.nonresident || allocation.size % IMAGE_CLUSTER || !allocation.size ||
        allocation.size > (uint64_t)image->clusters * IMAGE_CLUSTER ||
        NTFSGet64(allocation.raw + 56) != allocation.size ||
        !FindAttr(record, AT_BITMAP, name, &bitmap))
        return 0;
    tree.blocks = allocation.size / IMAGE_CLUSTER;
    if (bitmap.size < BitmapBytes(tree.blocks))
        return 0;
    tree.unvisited = LoadStream(image, &bitmap, (BitmapBytes(image->clusters) + 7) & ~7u);
    tree.map = malloc(tree.blocks * sizeof(*tree.map));
    if (tree.unvisited && tree.map &&
        WalkStream(image, &allocation, 0, NULL, NULL, tree.map, tree.blocks) &&
        CheckSecurityEntries(&tree, a.value + 16, a.size - 16, 0))
        ok = tree.seen == count && Filled(tree.unvisited, bitmap.size, 0);
    free(tree.map);
    free(tree.unvisited);
    return ok;
}

/* Validate descriptor locations in the first mirrored SDS segment. */
static int CheckSecurity(const struct Image *image)
{
    uint32_t pos = 0, last_id = 0, i;
    unsigned count = 0;
    const uint32_t mirror = 256 * 1024;
    uint32_t end = image->sds_size < mirror ? image->sds_size : mirror;

    if (image->sds_size <= mirror)
        return 0;
    for (pos = 0; pos + 20 <= end; ) {
        const uint8_t *entry = image->sds + pos;
        uint32_t id = NTFSGet32(entry + 4), size = NTFSGet32(entry + 16);

        if (!size)
            break;
        if (size < 40 || (size & 3) || size > end - pos || mirror + pos + size > image->sds_size ||
            id < 256 || id <= last_id || NTFSGet64(entry + 8) != pos ||
            !CheckDescriptor(entry + 20, size - 20) ||
            NTFSSecurityHash(entry + 20, size - 20) != NTFSGet32(entry) ||
            memcmp(entry, entry + mirror, size))
            return 0;
        last_id = id;
        ++count;
        pos += (size + 15) & ~15u;
    }
    if (!last_id || !CheckSecurityIndex(image, pos, count, 0) ||
        !CheckSecurityIndex(image, pos, count, 1))
        return 0;

    for (i = 0; i < image->records; ++i)
        if (image->state[i].security && !FindSecurity(image, pos, image->state[i].security))
            return 0;
    return 1;
}

static int CheckReachability(struct Image *image)
{
    uint32_t i;

    if (!(image->state[ROOT_RECORD].flags & RECORD_DIRECTORY) ||
        image->state[ROOT_RECORD].parent != ROOT_RECORD)
        return 0;
    image->state[ROOT_RECORD].reachable = 1;
    for (i = 0; i < image->records; ++i) {
        uint32_t id, parent;

        if (!(image->state[i].flags & RECORD_USED) || (i >= 12 && i < RESERVED_RECORDS))
            continue;
        if (image->state[i].indexed_names != ((1u << image->state[i].links) - 1u))
            return 0;
        /* Every file name was reached through a directory index. Each directory
         * still needs a path to the root, through its one visible parent. */
        if (!(image->state[i].flags & RECORD_DIRECTORY))
            continue;
        id = i;
        while (!image->state[id].reachable) {
            if (!(image->state[image->state[id].parent].flags & RECORD_DIRECTORY))
                return 0;
            image->state[id].reachable = 2;
            id = image->state[id].parent;
        }
        if (image->state[id].reachable == 2)
            return 0;
        for (id = i; image->state[id].reachable == 2; id = parent) {
            parent = image->state[id].parent;
            image->state[id].reachable = 1;
        }
    }
    return 1;
}

int CheckVolumeImage(FILE *file)
{
    struct Image image = { .file = file };
    uint32_t i;
    int ok = 0;

    if (!Geometry(&image)) {
        fputs("Unsupported NTFS image geometry or inconsistent boot sectors\n", stderr);
        goto done;
    }
    if (!LoadMetadata(&image)) {
        fputs("Unsupported or inconsistent NTFS system metadata\n", stderr);
        goto done;
    }
    if (!CheckSystemStreams(&image)) {
        fputs("Unsupported or inconsistent NTFS system stream\n", stderr);
        goto done;
    }
    image.used = calloc(BitmapBytes(image.clusters), 1);
    image.state = calloc(image.records, sizeof(*image.state));
    if (!image.used || !image.state) {
        fputs("Not enough memory to check the image\n", stderr);
        goto done;
    }

    for (i = 0; i < image.records; ++i)
        if (!CheckFile(&image, i)) {
            fprintf(stderr, "Inconsistent MFT record or cluster allocation at record %" PRIu32 "\n", i);
            goto done;
        }
    for (i = 0; i < image.clusters; ++i)
        if (BitmapTest(image.used, i) != BitmapTest(image.disk_used, i)) {
            fprintf(stderr, "Allocation bitmap differs at cluster %" PRIu32 "\n", i);
            goto done;
        }
    for (i = image.clusters; i < image.cluster_bitmap_size * 8; ++i)
        if (!BitmapTest(image.disk_used, i)) {
            fputs("Allocation bitmap padding is unreserved\n", stderr);
            goto done;
        }
    if (!CheckSecurity(&image)) {
        fputs("Inconsistent security descriptor stream or reference\n", stderr);
        goto done;
    }
    for (i = 0; i < image.records; ++i)
        if ((image.state[i].flags & (RECORD_USED | RECORD_DIRECTORY)) ==
                (RECORD_USED | RECORD_DIRECTORY) && !CheckDirectory(&image, i)) {
            fprintf(stderr, "Unsupported or inconsistent directory at record %" PRIu32 "\n", i);
            goto done;
        }
    if (!CheckReachability(&image)) {
        fputs("Unreachable MFT record or invalid directory links\n", stderr);
        goto done;
    }

    printf("NTFS 3.1 image passed the supported-profile checks (%" PRIu32
           " clusters, %" PRIu32 " MFT records)\n", image.clusters, image.records);
    ok = 1;

done:
    free(image.state);
    free(image.mft_map);
    free(image.used);
    free(image.files);
    free(image.disk_used);
    free(image.upcase);
    free(image.sds);
    return ok;
}
