/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 *
 * Generate the first AROS-owned NTFS 3.1 image profile. The reserved file
 * names and record encodings follow Microsoft's NTFS format documentation.
 * The boot sector is for a data volume and contains no OS loader.
 */

#include <string.h>

#include "volume_image.h"
#include "ntfs_format.h"
#include "ntfs_journal_disk.h"
#include "ntfs_upcase.h"

#define MFT_LCN 4u
/* Reserve one sixteenth for records up to one page of MFT bitmap bits. */
#define MFT_RECORDS_PER_MIB 64u
#define MFT_MAX_RECORDS (IMAGE_CLUSTER * 8)
#define MFT_HOME_RECORD 64u
#define LOG_BYTES (2u * 1024 * 1024)
#define UPCASE_BYTES (65536u * 2)
#define SDS_MIRROR (256u * 1024)
#define DEFAULT_SECURITY_ID 256u
#define ROOT_SECURITY_ID 257u
#define SECURITY_BYTES 116u
#define SDS_ENTRY_BYTES (20u + SECURITY_BYTES)
#define SDS_ENTRY_SPAN ((SDS_ENTRY_BYTES + 15) & ~15u)
#define SDS_BYTES (SDS_MIRROR + SDS_ENTRY_SPAN + SDS_ENTRY_BYTES)

#define FILE_SYSTEM 6u
#define FILE_DIRECTORY 0x10000000u
#define FILE_VIEW_INDEX 0x20000000u
#define RECORD_SYSTEM_FILE 4u

/* $Extend holds the files Windows otherwise creates on its first mount,
 * leaving the volume dirty. */
#define EXTEND_RECORD 11u
#define QUOTA_RECORD 24u
#define OBJECT_ID_RECORD 25u
#define REPARSE_RECORD 26u
#define QUOTA_OWNER 256u
#define COLLATION_ULONG 0x10u
#define COLLATION_SID 0x11u
#define COLLATION_ULONGS 0x13u
#define QUOTA_BYTES 48u
#define SID_BYTES 16u

struct Layout {
    uint64_t bytes;
    uint32_t clusters;
    uint32_t records;
    uint32_t mirror;
    uint32_t log;
    uint32_t attrdef;
    uint32_t root_index;
    uint32_t bitmap;
    uint32_t bitmap_size;
    uint32_t secure;
    uint32_t upcase;
    uint32_t metadata_end;
    uint64_t serial;
    uint64_t time;
};

struct Record {
    uint8_t data[IMAGE_RECORD];
    uint32_t next;
    uint16_t instance;
};

static const char *const names[] = {
    "$MFT", "$MFTMirr", "$LogFile", "$Volume", "$AttrDef", ".",
    "$Bitmap", "$Boot", "$BadClus", "$Secure", "$UpCase", "$Extend"
};

/* In $Extend index order. */
static const uint8_t extend_files[] = { OBJECT_ID_RECORD, QUOTA_RECORD, REPARSE_RECORD };

static int ExtendFile(unsigned number)
{
    return number >= QUOTA_RECORD && number <= REPARSE_RECORD;
}

static const char *FileName(unsigned number)
{
    if (number == QUOTA_RECORD)
        return "$Quota";
    if (number == OBJECT_ID_RECORD)
        return "$ObjId";
    if (number == REPARSE_RECORD)
        return "$Reparse";
    return names[number];
}

static uint32_t Align8(uint32_t size)
{
    return (size + 7) & ~7u;
}

static uint32_t ClustersFor(uint64_t size)
{
    return (size + IMAGE_CLUSTER - 1) / IMAGE_CLUSTER;
}

static int WriteAt(const struct NTFSFormatOutput *out, uint64_t offset, const void *data, uint32_t size)
{
    return out->write(out->context, offset, data, size);
}

static int ClearRange(const struct NTFSFormatOutput *out, uint64_t offset, uint64_t bytes)
{
    memset(out->buffer, 0, UPCASE_BYTES);
    while (bytes) {
        uint32_t size = bytes < UPCASE_BYTES ? bytes : UPCASE_BYTES;

        if (!WriteAt(out, offset, out->buffer, size))
            return 0;
        offset += size;
        bytes -= size;
    }
    return 1;
}

static void UTF16(uint8_t *out, const char *name)
{
    while (*name) {
        NTFSPut16(out, (uint8_t)*name++);
        out += 2;
    }
}

static uint16_t RecordSequence(unsigned number)
{
    return number ? number : 1;
}

static uint64_t FileReference(unsigned number)
{
    return ((uint64_t)RecordSequence(number) << 48) | number;
}

static uint32_t FileFlags(unsigned number)
{
    if (number == 5 || number == 11)
        return FILE_SYSTEM | FILE_DIRECTORY;
    if (number == 9 || ExtendFile(number))
        return FILE_SYSTEM | FILE_VIEW_INDEX;
    return FILE_SYSTEM;
}

static void SetTimes(uint8_t *data, uint64_t stamp)
{
    unsigned n;

    for (n = 0; n < 4; ++n)
        NTFSPut64(data + 8 * n, stamp);
}

static void StartFile(struct Record *file, unsigned number)
{
    unsigned flags = number < RESERVED_RECORDS ? RECORD_USED : 0;

    if (number == 5 || number == 11)
        flags |= RECORD_DIRECTORY;
    if (number == 9)
        flags |= RECORD_VIEW_INDEX;
    if (ExtendFile(number))
        flags = RECORD_USED | RECORD_SYSTEM_FILE | RECORD_VIEW_INDEX;
    memset(file, 0, sizeof(*file));
    memcpy(file->data, "FILE", 4);
    NTFSPut16(file->data + 4, 48);
    NTFSPut16(file->data + 6, 3);
    NTFSPut16(file->data + 16, flags ? RecordSequence(number) : 0);
    NTFSPut16(file->data + 18, number < 12 || ExtendFile(number) ? 1 : 0);
    NTFSPut16(file->data + 20, 56);
    NTFSPut16(file->data + 22, flags);
    NTFSPut32(file->data + 28, IMAGE_RECORD);
    NTFSPut32(file->data + 44, number);
    file->next = 56;
}

static uint8_t *BeginAttribute(struct Record *file, unsigned type, unsigned header,
                               const char *name, uint32_t content, int nonresident)
{
    unsigned chars = strlen(name);
    uint32_t bytes = Align8(header + 2 * chars + content);
    uint8_t *a;

    if (bytes > IMAGE_RECORD - file->next - 8)
        return NULL;
    a = file->data + file->next;
    NTFSPut32(a, type);
    NTFSPut32(a + 4, bytes);
    a[8] = nonresident;
    a[9] = chars;
    if (chars) {
        NTFSPut16(a + 10, header);
        UTF16(a + header, name);
    }
    NTFSPut16(a + 14, file->instance++);
    file->next += bytes;
    return a;
}

static int Resident(struct Record *file, unsigned type, const char *name,
                    const void *value, uint32_t size)
{
    unsigned named = 24 + 2 * strlen(name);
    unsigned offset = Align8(named);
    uint8_t *a = BeginAttribute(file, type, 24, name, offset - named + size, 0);

    if (!a)
        return 0;
    NTFSPut32(a + 16, size);
    NTFSPut16(a + 20, offset);
    a[22] = type == AT_FILE_NAME;
    if (size)
        memcpy(a + offset, value, size);
    return 1;
}

static unsigned RunWidth(uint32_t value)
{
    unsigned width = 1;

    while (value >= 256) {
        ++width;
        value >>= 8;
    }
    return width;
}

/* A hole maps no clusters. $BadClus:$Bad is one hole over the volume and,
 * as Windows writes it, no sparse attribute: Windows mounts a volume whose
 * $Bad carries the sparse flag as RAW. */
static int Nonresident(struct Record *file, unsigned type, const char *name,
                       uint32_t lcn, uint32_t clusters, uint64_t size, int hole)
{
    unsigned count_width = RunWidth(clusters << 1);
    unsigned lcn_width = hole ? 0 : RunWidth(lcn << 1);
    unsigned offset = 64 + 2 * strlen(name);
    uint8_t *a = BeginAttribute(file, type, 64, name, 2 + count_width + lcn_width, 1);
    unsigned i;

    if (!a)
        return 0;
    NTFSPut64(a + 24, clusters - 1);
    NTFSPut16(a + 32, offset);
    NTFSPut64(a + 40, (uint64_t)clusters * IMAGE_CLUSTER);
    NTFSPut64(a + 48, size);
    NTFSPut64(a + 56, hole ? 0 : size);
    a[offset++] = count_width | (lcn_width << 4);
    for (i = 0; i < count_width; ++i)
        a[offset++] = clusters >> (8 * i);
    for (i = 0; i < lcn_width; ++i)
        a[offset++] = lcn >> (8 * i);
    return 1;
}

static uint64_t FileDataSize(const struct Layout *layout, unsigned number)
{
    switch (number) {
    case 0: return layout->records * IMAGE_RECORD;
    case 1: return IMAGE_CLUSTER;
    case 2: return LOG_BYTES;
    case 4: return 2560;
    case 6: return layout->bitmap_size;
    case 7: return 2 * IMAGE_CLUSTER;
    case 8: return (uint64_t)layout->clusters * IMAGE_CLUSTER;
    case 9: return SDS_BYTES;
    case 10: return UPCASE_BYTES;
    default: return 0;
    }
}

static uint32_t FillName(uint8_t *data, const struct Layout *layout, unsigned number)
{
    uint64_t size = number == 8 || number == 9 ? 0 : FileDataSize(layout, number);
    const char *name = FileName(number);
    uint32_t length = strlen(name);

    memset(data, 0, FILE_NAME_FIXED + 2 * length);
    NTFSPut64(data, FileReference(ExtendFile(number) ? EXTEND_RECORD : ROOT_RECORD));
    SetTimes(data + 8, layout->time);
    NTFSPut64(data + 40, number == 0 ? layout->records * IMAGE_RECORD :
              (uint64_t)ClustersFor(size) * IMAGE_CLUSTER);
    NTFSPut64(data + 48, size);
    NTFSPut32(data + 56, FileFlags(number));
    data[64] = length;
    data[65] = 3;
    UTF16(data + FILE_NAME_FIXED, name);
    return FILE_NAME_FIXED + 2 * length;
}

static void IndexHeader(uint8_t *header, uint32_t start, uint32_t end, uint32_t capacity,
                        int branch)
{
    NTFSPut32(header, start);
    NTFSPut32(header + 4, end);
    NTFSPut32(header + 8, capacity);
    header[12] = branch;
}

static void IndexTerminal(uint8_t *entry, int branch)
{
    NTFSPut16(entry + 8, branch ? 24 : 16);
    NTFSPut16(entry + 12, branch ? 3 : 2);
}

static void IndexRoot(uint8_t *value, uint32_t type, uint32_t collation)
{
    NTFSPut32(value, type);
    NTFSPut32(value + 4, collation);
    NTFSPut32(value + 8, IMAGE_CLUSTER);
    value[12] = 1;
}

/* Self-relative descriptors. The system files allow public reads. The
 * root gives authenticated users inheritable modification rights. */
static void SID(uint8_t *p, uint8_t authority, unsigned count, uint32_t first, uint32_t second)
{
    p[0] = 1;
    p[1] = count;
    p[7] = authority;
    NTFSPut32(p + 8, first);
    if (count == 2)
        NTFSPut32(p + 12, second);
}

static void MakeDescriptor(uint8_t *sd, int root)
{
    uint8_t *acl = sd + 44;
    uint8_t *ace = acl + 8;

    memset(sd, 0, SECURITY_BYTES);
    sd[0] = 1;
    NTFSPut16(sd + 2, 0x8004);
    NTFSPut32(sd + 4, 20);
    NTFSPut32(sd + 8, 32);
    NTFSPut32(sd + 16, 44);
    SID(sd + 20, 5, 1, 18, 0);
    SID(sd + 32, 5, 1, 18, 0);
    acl[0] = 2;
    NTFSPut16(acl + 2, SECURITY_BYTES - 44);
    NTFSPut16(acl + 4, 3);
    ace[1] = root ? 3 : 0;
    NTFSPut16(ace + 2, 20);
    NTFSPut32(ace + 4, 0x1f01ff);
    SID(ace + 8, 5, 1, 18, 0);
    ace += 20;
    ace[1] = root ? 3 : 0;
    NTFSPut16(ace + 2, 24);
    NTFSPut32(ace + 4, 0x1f01ff);
    SID(ace + 8, 5, 2, 32, 544);
    ace += 24;
    ace[1] = root ? 3 : 0;
    NTFSPut16(ace + 2, 20);
    NTFSPut32(ace + 4, root ? 0x1301bf : 0x120089);
    SID(ace + 8, root ? 5 : 1, 1, root ? 11 : 0, 0);
}

static void MakeSecurityEntry(uint8_t *entry, int root)
{
    memset(entry, 0, SDS_ENTRY_BYTES);
    MakeDescriptor(entry + 20, root);
    NTFSPut32(entry, NTFSSecurityHash(entry + 20, SECURITY_BYTES));
    NTFSPut32(entry + 4, root ? ROOT_SECURITY_ID : DEFAULT_SECURITY_ID);
    NTFSPut64(entry + 8, root ? SDS_ENTRY_SPAN : 0);
    NTFSPut32(entry + 16, SDS_ENTRY_BYTES);
}

static int SecurityIndex(struct Record *file, int by_hash)
{
    uint8_t value[144] = {0}, descriptor[2][SDS_ENTRY_BYTES];
    uint8_t *entry = value + 32;
    unsigned key_size = by_hash ? 8 : 4;
    unsigned entry_size = Align8(16 + key_size + 20);
    unsigned first, i;

    MakeSecurityEntry(descriptor[0], 0);
    MakeSecurityEntry(descriptor[1], 1);
    first = by_hash && NTFSGet32(descriptor[0]) > NTFSGet32(descriptor[1]);
    IndexRoot(value, 0, by_hash ? 0x12 : 0x10);
    IndexHeader(value + 16, 16, 32 + 2 * entry_size, 32 + 2 * entry_size, 0);
    for (i = 0; i < 2; ++i) {
        const uint8_t *sd = descriptor[first ^ i];

        NTFSPut16(entry, 16 + key_size);
        NTFSPut16(entry + 2, 20);
        NTFSPut16(entry + 8, entry_size);
        NTFSPut16(entry + 10, key_size);
        memcpy(entry + 16, sd + (by_hash ? 0 : 4), key_size);
        memcpy(entry + 16 + key_size, sd, 20);
        entry += entry_size;
    }
    IndexTerminal(entry, 0);
    return Resident(file, AT_INDEX_ROOT, by_hash ? "$SDH" : "$SII", value, 48 + 2 * entry_size);
}

/* One view index entry: header, key and data, padded to eight bytes. */
static uint8_t *ViewEntry(uint8_t *entry, const void *key, unsigned key_size, const void *data,
                          unsigned data_size)
{
    unsigned length = Align8(16 + key_size + data_size);

    memset(entry, 0, length);
    NTFSPut16(entry, 16 + key_size);
    NTFSPut16(entry + 2, data_size);
    NTFSPut16(entry + 8, length);
    NTFSPut16(entry + 10, key_size);
    memcpy(entry + 16, key, key_size);
    memcpy(entry + 16 + key_size, data, data_size);
    return entry + length;
}

/* Close a resident index root whose entries start at value + 32 and end at
 * entry. View indexes have no indexed attribute type. */
static int SmallIndex(struct Record *file, const char *name, uint32_t type, uint32_t collation,
                      uint8_t *value, uint8_t *entry)
{
    uint32_t end = entry + 16 - (value + 16);

    memset(entry, 0, 16);
    IndexTerminal(entry, 0);
    IndexRoot(value, type, collation);
    IndexHeader(value + 16, 16, end, end, 0);
    return Resident(file, AT_INDEX_ROOT, name, value, 16 + end);
}

/* $Quota as Windows formats it: Administrators own the volume's files and
 * neither they nor the defaults have a limit. */
static int QuotaIndexes(struct Record *file, const struct Layout *layout)
{
    uint8_t value[256] = {0}, quota[QUOTA_BYTES + SID_BYTES] = {0}, sid[SID_BYTES] = {0};
    uint8_t defaults[4], owner[4], *entry;

    SID(sid, 5, 2, 32, 544);
    NTFSPut32(defaults, 1);
    NTFSPut32(owner, QUOTA_OWNER);
    if (!SmallIndex(file, "$O", 0, COLLATION_SID, value, ViewEntry(value + 32, sid, SID_BYTES, owner, 4)))
        return 0;
    /* Version 2 with default limits: nothing used, no threshold or limit. */
    NTFSPut32(quota, 2);
    NTFSPut32(quota + 4, 1);
    NTFSPut64(quota + 16, layout->time);
    NTFSPut64(quota + 24, UINT64_MAX);
    NTFSPut64(quota + 32, UINT64_MAX);
    memcpy(quota + QUOTA_BYTES, sid, SID_BYTES);
    memset(value, 0, sizeof(value));
    entry = ViewEntry(value + 32, defaults, 4, quota, QUOTA_BYTES);
    entry = ViewEntry(entry, owner, 4, quota, QUOTA_BYTES + SID_BYTES);
    return SmallIndex(file, "$Q", 0, COLLATION_ULONG, value, entry);
}

static int ExtendIndex(struct Record *file, const struct Layout *layout)
{
    uint8_t value[512] = {0};
    uint8_t *entry = value + 32;
    unsigned i;

    for (i = 0; i < sizeof(extend_files); ++i) {
        uint32_t key_size = FillName(entry + 16, layout, extend_files[i]);
        uint32_t length = Align8(16 + key_size);

        NTFSPut64(entry, FileReference(extend_files[i]));
        NTFSPut16(entry + 8, length);
        NTFSPut16(entry + 10, key_size);
        entry += length;
    }
    return SmallIndex(file, "$I30", AT_FILE_NAME, 1, value, entry);
}

static int FileAttributes(struct Record *file, const struct Layout *layout, unsigned number,
                          const char *label)
{
    uint8_t value[128] = {0};
    unsigned size;
    uint64_t bytes = FileDataSize(layout, number);

    if (number >= RESERVED_RECORDS && !ExtendFile(number))
        return 1;
    SetTimes(value, layout->time);
    NTFSPut32(value + 32, FileFlags(number));
    NTFSPut32(value + 52, number == ROOT_RECORD ? ROOT_SECURITY_ID : DEFAULT_SECURITY_ID);
    if (!Resident(file, AT_STANDARD_INFORMATION, "", value, 72))
        return 0;
    if (number < 12 || ExtendFile(number)) {
        size = FillName(value, layout, number);
        if (!Resident(file, AT_FILE_NAME, "", value, size))
            return 0;
    }

    switch (number) {
    case 0:
        return Nonresident(file, AT_DATA, "", MFT_LCN, layout->records * IMAGE_RECORD / IMAGE_CLUSTER,
                           bytes, 0) && Nonresident(file, AT_BITMAP, "", NTFS_FORMAT_MFT_BITMAP_LCN,
                                                    1, layout->records / 8, 0);
    case 1:
        return Nonresident(file, AT_DATA, "", layout->mirror, 1, bytes, 0);
    case 2:
        return Nonresident(file, AT_DATA, "", layout->log, ClustersFor(bytes), bytes, 0);
    case 3:
        memset(value, 0, sizeof(value));
        UTF16(value, label);
        if (!Resident(file, AT_VOLUME_NAME, "", value, 2 * strlen(label)))
            return 0;
        memset(value, 0, 12);
        value[8] = 3;
        value[9] = 1;
        return Resident(file, AT_VOLUME_INFORMATION, "", value, 12) &&
            Resident(file, AT_DATA, "", NULL, 0);
    case 4:
        return Nonresident(file, AT_DATA, "", layout->attrdef, 1, bytes, 0);
    case 5:
        memset(value, 0, sizeof(value));
        IndexRoot(value, AT_FILE_NAME, 1);
        IndexHeader(value + 16, 16, 40, 40, 1);
        IndexTerminal(value + 32, 1);
        if (!Resident(file, AT_INDEX_ROOT, "$I30", value, 56))
            return 0;
        memset(value, 0, 8);
        value[0] = 1;
        return Nonresident(file, AT_INDEX_ALLOCATION, "$I30", layout->root_index, 1, IMAGE_CLUSTER, 0) &&
            Resident(file, AT_BITMAP, "$I30", value, 8);
    case 6:
        return Nonresident(file, AT_DATA, "", layout->bitmap, ClustersFor(bytes), bytes, 0);
    case 7:
        return Nonresident(file, AT_DATA, "", 0, 2, bytes, 0);
    case 8:
        return Resident(file, AT_DATA, "", NULL, 0) &&
            Nonresident(file, AT_DATA, "$Bad", 0, layout->clusters, bytes, 1);
    case 9:
        return Nonresident(file, AT_DATA, "$SDS", layout->secure, ClustersFor(bytes), bytes, 0) &&
            SecurityIndex(file, 1) && SecurityIndex(file, 0);
    case 10:
        return Nonresident(file, AT_DATA, "", layout->upcase, ClustersFor(bytes), bytes, 0);
    case EXTEND_RECORD:
        return ExtendIndex(file, layout);
    case QUOTA_RECORD:
        return QuotaIndexes(file, layout);
    case OBJECT_ID_RECORD:
        memset(value, 0, sizeof(value));
        return SmallIndex(file, "$O", 0, COLLATION_ULONGS, value, value + 32);
    case REPARSE_RECORD:
        memset(value, 0, sizeof(value));
        return SmallIndex(file, "$R", 0, COLLATION_ULONGS, value, value + 32);
    default:
        return Resident(file, AT_DATA, "", NULL, 0);
    }
}

static int WriteRecords(const struct NTFSFormatOutput *out, const struct Layout *layout, const char *label)
{
    struct Record file;
    uint8_t encoded[IMAGE_RECORD];
    unsigned i;

    for (i = 0; i < layout->records; ++i) {
        StartFile(&file, i);
        if (!FileAttributes(&file, layout, i, label))
            return 0;
        NTFSPut32(file.data + file.next, AT_END);
        NTFSPut32(file.data + 24, file.next + 8);
        NTFSPut16(file.data + 40, file.instance);
        if (NTFSEncodeRecord(file.data, encoded, IMAGE_RECORD, "FILE") != NTFS_RECORD_OK ||
            !WriteAt(out, MFT_LCN * IMAGE_CLUSTER + i * IMAGE_RECORD, encoded, IMAGE_RECORD))
            return 0;
        if (i < 4 && !WriteAt(out, (uint64_t)layout->mirror * IMAGE_CLUSTER + i * IMAGE_RECORD, encoded, IMAGE_RECORD))
            return 0;
    }
    return 1;
}

static int WriteRoot(const struct NTFSFormatOutput *out, const struct Layout *layout, uint8_t *buffer)
{
    static const uint8_t order[] = {4, 8, 6, 7, 11, 2, 0, 1, 9, 10, 3, 5};
    uint8_t *index = buffer, *encoded = buffer + IMAGE_CLUSTER;
    uint32_t position = 64;
    unsigned i;

    memset(index, 0, IMAGE_CLUSTER);
    memcpy(index, "INDX", 4);
    NTFSPut16(index + 4, 40);
    NTFSPut16(index + 6, 9);
    for (i = 0; i < sizeof(order); ++i) {
        uint8_t *entry = index + position;
        uint32_t key_size = FillName(entry + 16, layout, order[i]);
        uint32_t length = Align8(16 + key_size);

        NTFSPut64(entry, FileReference(order[i]));
        NTFSPut16(entry + 8, length);
        NTFSPut16(entry + 10, key_size);
        position += length;
    }
    IndexTerminal(index + position, 0);
    IndexHeader(index + 24, 40, position + 16 - 24, IMAGE_CLUSTER - 24, 0);
    return NTFSEncodeRecord(index, encoded, IMAGE_CLUSTER, "INDX") == NTFS_RECORD_OK &&
        WriteAt(out, layout->root_index * IMAGE_CLUSTER, encoded, IMAGE_CLUSTER);
}

static int WriteAttributeDefinitions(const struct NTFSFormatOutput *out, const struct Layout *layout, uint8_t *buffer)
{
    static const struct {
        const char *name;
        uint32_t flags;
        int32_t min, max;
    } definitions[] = {
        {"$STANDARD_INFORMATION", 64, 48, 72},
        {"$ATTRIBUTE_LIST", 128, 0, -1},
        {"$FILE_NAME", 66, 68, 578},
        {"$OBJECT_ID", 64, 0, 256},
        {"$SECURITY_DESCRIPTOR", 128, 0, -1},
        {"$VOLUME_NAME", 64, 2, 256},
        {"$VOLUME_INFORMATION", 64, 12, 12},
        {"$DATA", 0, 0, -1},
        {"$INDEX_ROOT", 64, 0, -1},
        {"$INDEX_ALLOCATION", 128, 0, -1},
        {"$BITMAP", 128, 0, -1},
        {"$REPARSE_POINT", 128, 0, 16384},
        {"$EA_INFORMATION", 64, 8, 8},
        {"$EA", 0, 0, 65536},
        {"$LOGGED_UTILITY_STREAM", 128, 0, 65536}
    };
    unsigned i;

    memset(buffer, 0, IMAGE_CLUSTER);
    for (i = 0; i < sizeof(definitions) / sizeof(definitions[0]); ++i) {
        uint8_t *entry = buffer + i * 160;

        UTF16(entry, definitions[i].name);
        NTFSPut32(entry + 128, i == 14 ? 0x100 : (i + 1) * 16);
        NTFSPut32(entry + 140, definitions[i].flags);
        NTFSPut64(entry + 144, (uint64_t)(int64_t)definitions[i].min);
        NTFSPut64(entry + 152, (uint64_t)(int64_t)definitions[i].max);
    }
    return WriteAt(out, layout->attrdef * IMAGE_CLUSTER, buffer, IMAGE_CLUSTER);
}

static int WriteSystemStreams(const struct NTFSFormatOutput *out, const struct Layout *layout, uint8_t *buffer)
{
    uint8_t descriptor[SDS_ENTRY_BYTES];
    uint32_t i;

    memset(buffer, 0xff, UPCASE_BYTES);
    for (i = 0; i < LOG_BYTES; i += UPCASE_BYTES)
        if (!WriteAt(out, layout->log * IMAGE_CLUSTER + i, buffer, UPCASE_BYTES))
            return 0;

    for (i = 0; i < 2; ++i) {
        uint32_t offset = layout->secure * IMAGE_CLUSTER + i * SDS_ENTRY_SPAN;

        MakeSecurityEntry(descriptor, i);
        if (!WriteAt(out, offset, descriptor, sizeof(descriptor)) ||
            !WriteAt(out, offset + SDS_MIRROR, descriptor, sizeof(descriptor)))
            return 0;
    }
    memset(buffer, 0, IMAGE_CLUSTER);
    for (i = 0; i < RESERVED_RECORDS; ++i)
        BitmapSet(buffer, i);
    for (i = 0; i < sizeof(extend_files); ++i)
        BitmapSet(buffer, extend_files[i]);
    if (!WriteAt(out, NTFS_FORMAT_MFT_BITMAP_LCN * IMAGE_CLUSTER, buffer, IMAGE_CLUSTER) ||
        !WriteAttributeDefinitions(out, layout, buffer) || !WriteRoot(out, layout, buffer))
        return 0;

    for (i = 0; i < layout->bitmap_size; i += UPCASE_BYTES) {
        uint32_t size = layout->bitmap_size - i;
        uint32_t first = i * 8, end, cluster;

        if (size > UPCASE_BYTES)
            size = UPCASE_BYTES;
        end = first + size * 8;
        memset(buffer, 0, size);
        for (cluster = first; cluster < end && cluster < layout->metadata_end; ++cluster)
            if (cluster != 3)
                BitmapSet(buffer, cluster - first);
        if (layout->mirror >= first && layout->mirror < end)
            BitmapSet(buffer, layout->mirror - first);
        for (cluster = layout->clusters > first ? layout->clusters : first; cluster < end; ++cluster)
            BitmapSet(buffer, cluster - first);
        if (!WriteAt(out, (uint64_t)layout->bitmap * IMAGE_CLUSTER + i, buffer, size))
            return 0;
    }

    for (i = 0; i < 65536u; ++i)
        NTFSPut16(buffer + 2 * i, i);
    for (i = 0; i < sizeof(upcase_ranges) / sizeof(upcase_ranges[0]); ++i) {
        const struct UpcaseRange *range = &upcase_ranges[i];
        uint32_t code;

        if (!range->step || range->first > range->last ||
            (int64_t)range->first + range->delta < 0 ||
            (int64_t)range->last + range->delta > UINT16_MAX)
            return 0;
        for (code = range->first; code <= range->last; code += range->step)
            NTFSPut16(buffer + 2 * code, code + range->delta);
    }
    return WriteAt(out, layout->upcase * IMAGE_CLUSTER, buffer, UPCASE_BYTES);
}

static int WriteBoot(const struct NTFSFormatOutput *out, const struct Layout *layout, uint8_t *buffer,
                     uint64_t partition_start)
{
    uint64_t sectors = layout->bytes / IMAGE_SECTOR - 1;
    uint64_t partition_copy = layout->bytes + NTFS_JOURNAL_TAIL_UNITS * IMAGE_CLUSTER - IMAGE_SECTOR;

    memset(buffer, 0, IMAGE_CLUSTER);
    memcpy(buffer, NTFS_JOURNAL_OWNER, 8);
    NTFSPut64(buffer + NTFS_JOURNAL_SERIAL_OFFSET, layout->serial);
    NTFSPut64(buffer + NTFS_JOURNAL_PARTITION_OFFSET, partition_start);
    NTFSPut64(buffer + NTFS_JOURNAL_SECTORS_OFFSET, sectors);
    NTFSPut64(buffer + NTFS_JOURNAL_HOME_OFFSET, (MFT_LCN * IMAGE_CLUSTER + MFT_HOME_RECORD * IMAGE_RECORD) / IMAGE_SECTOR);
    NTFSPut32(buffer + NTFS_JOURNAL_HEADER_CRC_OFFSET,
              NTFSJournalCRC(buffer, NTFS_JOURNAL_HEADER_CRC_OFFSET));
    if (!WriteAt(out, layout->bytes, buffer, IMAGE_CLUSTER))
        return 0;

    memset(buffer, 0, IMAGE_SECTOR);
    buffer[0] = 0xeb;
    buffer[1] = 0x52;
    buffer[2] = 0x90;
    memcpy(buffer + 3, "NTFS    ", 8);
    NTFSPut16(buffer + 11, IMAGE_SECTOR);
    buffer[13] = IMAGE_CLUSTER / IMAGE_SECTOR;
    buffer[21] = 0xf8;
    NTFSPut16(buffer + 24, 63);
    NTFSPut16(buffer + 26, 255);
    buffer[36] = 0x80;
    buffer[38] = 0x80;
    NTFSPut64(buffer + 40, sectors);
    NTFSPut64(buffer + 48, MFT_LCN);
    NTFSPut64(buffer + 56, layout->mirror);
    buffer[64] = (uint8_t)-10;
    buffer[68] = 1;
    NTFSPut64(buffer + 72, layout->serial);
    /* BIOS INT 18h hands control back to the firmware boot process. */
    buffer[84] = 0xcd;
    buffer[85] = 0x18;
    NTFSPut16(buffer + 510, 0xaa55);

    return WriteAt(out, layout->bytes - IMAGE_SECTOR, buffer, IMAGE_SECTOR) &&
        WriteAt(out, partition_copy, buffer, IMAGE_SECTOR) && out->flush(out->context) &&
        WriteAt(out, 0, buffer, IMAGE_SECTOR) && out->flush(out->context);
}

int NTFSFormatLabel(const char *label)
{
    size_t length = strlen(label);

    return length && length <= NTFS_FORMAT_MAX_LABEL &&
        strspn(label, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_ ") == length;
}

int FormatNTFS(const struct NTFSFormatOutput *out, uint64_t bytes, const char *label,
               uint64_t partition_start)
{
    struct Layout layout;
    uint64_t end = bytes + NTFS_JOURNAL_TAIL_UNITS * IMAGE_CLUSTER;
    uint8_t *buffer = out->buffer;

    if (bytes < NTFS_FORMAT_MIN_BYTES || bytes > NTFS_FORMAT_MAX_BYTES ||
        bytes % IMAGE_CLUSTER || !JournalPartitionStartFits(partition_start, end) ||
        !NTFSFormatLabel(label) || !buffer)
        return 0;

    layout.bytes = bytes;
    layout.clusters = (layout.bytes - IMAGE_SECTOR) / IMAGE_CLUSTER;
    layout.mirror = layout.clusters / 2;
    layout.records = (bytes / (1024u * 1024u)) * MFT_RECORDS_PER_MIB;
    if (layout.records > MFT_MAX_RECORDS)
        layout.records = MFT_MAX_RECORDS;
    layout.log = MFT_LCN + layout.records * IMAGE_RECORD / IMAGE_CLUSTER;
    layout.attrdef = layout.log + ClustersFor(LOG_BYTES);
    layout.root_index = layout.attrdef + 1;
    layout.bitmap = layout.root_index + 1;
    layout.bitmap_size = Align8(BitmapBytes(layout.clusters));
    layout.secure = layout.bitmap + ClustersFor(layout.bitmap_size);
    layout.upcase = layout.secure + ClustersFor(SDS_BYTES);
    layout.metadata_end = layout.upcase + ClustersFor(UPCASE_BYTES);
    layout.time = out->time;
    layout.serial = out->serial;

    if (layout.metadata_end >= layout.mirror)
        return 0;
    memset(buffer, 0, NTFS_FORMAT_BUFFER_BYTES);
    /* Invalidate the previous primary boot sector before replacing metadata.
     * WriteBoot publishes the new one only after a successful flush.
     */
    if (!WriteAt(out, 0, buffer, IMAGE_CLUSTER) || !out->flush(out->context))
        return 0;
    if (out->extend) {
        uint32_t bitmap_padding = ClustersFor(layout.bitmap_size) * IMAGE_CLUSTER - layout.bitmap_size;

        if (!out->extend(out->context, end) ||
            !ClearRange(out, IMAGE_CLUSTER, IMAGE_CLUSTER) ||
            !ClearRange(out, (uint64_t)layout.bitmap * IMAGE_CLUSTER + layout.bitmap_size, bitmap_padding) ||
            !ClearRange(out, (uint64_t)layout.secure * IMAGE_CLUSTER, ClustersFor(SDS_BYTES) * IMAGE_CLUSTER) ||
            !ClearRange(out, bytes - IMAGE_CLUSTER, end - bytes + IMAGE_CLUSTER))
            return 0;
    } else if (!ClearRange(out, IMAGE_CLUSTER, end - IMAGE_CLUSTER)) {
        return 0;
    }
    return WriteRecords(out, &layout, label) && WriteSystemStreams(out, &layout, buffer) &&
        WriteBoot(out, &layout, buffer, partition_start);
}
