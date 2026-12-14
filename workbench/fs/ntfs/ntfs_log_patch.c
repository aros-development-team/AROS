/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#include <string.h>

#include "ntfs_log_patch.h"
#include "ntfs_record.h"

#define FILE_HEADER 48u
#define INDEX_HEADER 24u
#define ATTRIBUTE_END UINT32_MAX
#define ATTRIBUTE_LIST 0x20u
#define ATTRIBUTE_STANDARD_INFO 0x10u
#define ATTRIBUTE_FILE_NAME 0x30u
#define ATTRIBUTE_DATA 0x80u
#define ATTRIBUTE_INDEX_ROOT 0x90u
#define ATTRIBUTE_COMPRESSED 1u
#define INDEX_ENTRY_HEADER 16u
#define INDEX_ENTRY_CHILD 1u
#define INDEX_ENTRY_END 2u
#define FILE_NAME_DUPLICATE_OFFSET 8u
#define FILE_NAME_DUPLICATE_BYTES 56u
#define FILE_NAME_FLAGS_OFFSET 56u
/* Read-only, hidden, system, archive, normal, temporary, not content indexed. */
#define FILE_BASIC_FLAGS 0x21a7u

static int Fits(unsigned at, unsigned bytes, unsigned end)
{
    return at <= end && bytes <= end - at;
}

static int Store(uint8_t *block, unsigned end, unsigned at, const void *data, unsigned bytes)
{
    if (!Fits(at, bytes, end))
        return 0;
    if (bytes)
        memcpy(block + at, data, bytes);
    return 1;
}

static void Insert(uint8_t *block, unsigned used, unsigned at, unsigned bytes)
{
    memmove(block + at + bytes, block + at, used - at);
}

static void Remove(uint8_t *block, unsigned used, unsigned at, unsigned bytes)
{
    memmove(block + at, block + at + bytes, used - at - bytes);
}

struct IndexEntries {
    unsigned header;
    unsigned first;
    unsigned end;
    unsigned limit;
};

static int GetIndexEntries(const uint8_t *block, unsigned size, unsigned at, struct IndexEntries *index)
{
    unsigned first, end, limit;

    if (!Fits(at, 16, size))
        return 0;
    first = NTFSGet32(block + at);
    end = NTFSGet32(block + at + 4);
    limit = NTFSGet32(block + at + 8);
    if (first < 16 || (first & 7) || end < first || limit < end || limit > size - at)
        return 0;
    index->header = at;
    index->first = at + first;
    index->end = at + end;
    index->limit = at + limit;
    return 1;
}

static unsigned IndexEntrySize(const uint8_t *entry, unsigned remaining)
{
    unsigned length, key, flags, child;

    if (remaining < INDEX_ENTRY_HEADER)
        return 0;
    length = NTFSGet16(entry + 8);
    key = NTFSGet16(entry + 10);
    flags = NTFSGet16(entry + 12);
    child = flags & INDEX_ENTRY_CHILD ? 8 : 0;
    if (flags & ~(INDEX_ENTRY_CHILD | INDEX_ENTRY_END) || length < INDEX_ENTRY_HEADER + child ||
        (length & 7) || length > remaining || key > length - INDEX_ENTRY_HEADER - child)
        return 0;
    return length;
}

static unsigned FindIndexEntry(const uint8_t *block, const struct IndexEntries *index, unsigned pos)
{
    unsigned at, length;

    for (at = index->first; at <= pos && at < index->end; at += length) {
        length = IndexEntrySize(block + at, index->end - at);
        if (!length)
            return 0;
        if (at == pos)
            return length;
        if (NTFSGet16(block + at + 12) & INDEX_ENTRY_END)
            return 0;
    }
    return 0;
}

static int ChangeEntry(uint8_t *block, unsigned pos, unsigned length, const struct NTFSLogPatch *patch)
{
    unsigned at, bytes;

    if (!length)
        return 0;
    switch (patch->operation) {
    case NTFS_LOG_SET_ROOT_CHILD:
    case NTFS_LOG_SET_INDEX_CHILD:
        if (!(NTFSGet16(block + pos + 12) & INDEX_ENTRY_CHILD) || patch->bytes != 8)
            return 0;
        return Store(block, pos + length, pos + length - 8, patch->data, 8);
    case NTFS_LOG_UPDATE_ROOT_NAME:
        /* Windows captures use the whole duplicated-information field.
         * The position of a short root update is unverified. */
        if (patch->bytes != FILE_NAME_DUPLICATE_BYTES)
            return 0;
        /* Fall through. */
    case NTFS_LOG_UPDATE_INDEX_NAME:
        bytes = NTFSGet16(block + pos + 10);
        if (bytes < FILE_NAME_DUPLICATE_OFFSET || patch->bytes > bytes - FILE_NAME_DUPLICATE_OFFSET)
            return 0;
        return Store(block, pos + length, pos + INDEX_ENTRY_HEADER + FILE_NAME_DUPLICATE_OFFSET,
                     patch->data, patch->bytes);
    case NTFS_LOG_UPDATE_ROOT_DATA:
    case NTFS_LOG_UPDATE_INDEX_DATA:
        at = NTFSGet16(block + pos);
        bytes = NTFSGet16(block + pos + 2);
        if (at < INDEX_ENTRY_HEADER || !Fits(at, bytes, length) || patch->bytes > bytes)
            return 0;
        return Store(block, pos + length, pos + at, patch->data, patch->bytes);
    default:
        return 0;
    }
}

static int IndexBlockEntries(const uint8_t *block, unsigned size, struct IndexEntries *index)
{
    return GetIndexEntries(block, size, INDEX_HEADER, index) &&
        index->first >= NTFSGet16(block + 4) + 2u * NTFSGet16(block + 6);
}

int NTFSLogValidateIndex(uint8_t *block, unsigned size)
{
    struct IndexEntries index;
    unsigned pos, bytes;

    if (!IndexBlockEntries(block, size, &index))
        return 0;
    for (pos = index.first; pos < index.end; pos += bytes) {
        bytes = IndexEntrySize(block + pos, index.end - pos);
        if (!bytes)
            return 0;
        if (NTFSGet16(block + pos + 12) & INDEX_ENTRY_END)
            return pos + bytes == index.end;
    }
    return 0;
}

int NTFSLogVisitIndexKeys(uint8_t *block, unsigned size, int resident,
                          NTFSVisitIndexKey visit, void *context)
{
    struct IndexEntries index;
    unsigned pos, bytes;
    int children;

    if (!(resident ? GetIndexEntries(block, size, 16, &index) : IndexBlockEntries(block, size, &index)) ||
        block[index.header + 12] > 1)
        return 0;
    children = block[index.header + 12] != 0;
    for (pos = index.first; pos < index.end; pos += bytes) {
        const uint8_t *entry = block + pos;
        unsigned flags, key_bytes;

        bytes = IndexEntrySize(entry, index.end - pos);
        if (!bytes)
            return 0;
        flags = NTFSGet16(entry + 12);
        key_bytes = NTFSGet16(entry + 10);
        if (!!(flags & INDEX_ENTRY_CHILD) != children ||
            ((flags & INDEX_ENTRY_END) ? (key_bytes || pos + bytes != index.end) : !key_bytes))
            return 0;
        if (!visit(context, entry + INDEX_ENTRY_HEADER, key_bytes, children ? entry + bytes - 8 : NULL))
            return 0;
        if (flags & INDEX_ENTRY_END)
            return 1;
    }
    return 0;
}

int NTFSLogPatchIndex(uint8_t *block, unsigned size, const struct NTFSLogPatch *patch)
{
    unsigned pos = patch->record_offset + patch->attribute_offset, length;
    struct IndexEntries index;

    if (patch->operation == NTFS_LOG_UPDATE_NONRESIDENT)
        return Store(block, size, pos, patch->data, patch->bytes);
    if (!IndexBlockEntries(block, size, &index))
        return 0;
    length = FindIndexEntry(block, &index, pos);
    if (!length)
        return 0;
    switch (patch->operation) {
    case NTFS_LOG_INSERT_INDEX_ENTRY:
        if (!patch->bytes || IndexEntrySize(patch->data, patch->bytes) != patch->bytes ||
            (NTFSGet16(patch->data + 12) & INDEX_ENTRY_END) ||
            !Fits(index.end, patch->bytes, index.limit))
            return 0;
        Insert(block, index.end, pos, patch->bytes);
        memcpy(block + pos, patch->data, patch->bytes);
        index.end += patch->bytes;
        break;
    case NTFS_LOG_DELETE_INDEX_ENTRY:
        if (NTFSGet16(block + pos + 12) & INDEX_ENTRY_END)
            return 0;
        Remove(block, index.end, pos, length);
        index.end -= length;
        memset(block + index.end, 0, length);
        break;
    case NTFS_LOG_WRITE_INDEX_TAIL:
        if (!Store(block, index.limit, pos, patch->data, patch->bytes))
            return 0;
        index.end = pos + patch->bytes;
        break;
    default:
        return ChangeEntry(block, pos, length, patch);
    }
    NTFSPut32(block + index.header + 4, index.end - INDEX_HEADER);
    return 1;
}

static int AttributeSize(const uint8_t *attr, unsigned bytes, unsigned *length)
{
    if (bytes < 8)
        return 0;
    if (NTFSGet32(attr) == ATTRIBUTE_END) {
        *length = 0;
        return 1;
    }
    *length = NTFSGet32(attr + 4);
    return *length >= 24 && !(*length & 7) && *length <= bytes && attr[8] <= 1 &&
        (!attr[8] || *length >= 64);
}

static int FindAttribute(const uint8_t *file, unsigned first, unsigned used,
                         unsigned at, unsigned *length)
{
    unsigned pos;

    for (pos = first; pos <= at && pos < used; pos += *length) {
        if (!AttributeSize(file + pos, used - pos, length))
            return 0;
        if (pos == at)
            return 1;
        if (!*length)
            return 0;
    }
    return 0;
}

static int GetRootEntries(const uint8_t *file, unsigned at, unsigned length, struct IndexEntries *index)
{
    const uint8_t *attr = file + at;
    unsigned offset = NTFSGet16(attr + 20), bytes = NTFSGet32(attr + 16);

    return !attr[8] && NTFSGet32(attr) == ATTRIBUTE_INDEX_ROOT &&
        offset >= 24 && bytes >= 32 && Fits(offset, bytes, length) &&
        GetIndexEntries(file, at + offset + bytes, at + offset + 16, index);
}

/* Preserve flags that describe storage or require other attributes. */
static int ChangesBasicFlags(const uint8_t *value, unsigned offset, const struct NTFSLogPatch *patch,
                             unsigned at)
{
    unsigned i;

    for (i = 0; i < 4; ++i)
        if (at + i >= offset && at + i - offset < patch->bytes &&
            ((value[at + i] ^ patch->data[at + i - offset]) & ~(FILE_BASIC_FLAGS >> (8 * i))))
            return 0;
    return 1;
}

static int FixedIndexName(const uint8_t *block, const struct IndexEntries *index, unsigned pos,
                          const struct NTFSLogPatch *patch, uint64_t owner)
{
    const uint8_t *entry, *key;
    unsigned bytes;

    if (patch->bytes != FILE_NAME_DUPLICATE_BYTES || patch->replaced != patch->bytes ||
        !FindIndexEntry(block, index, pos))
        return 0;
    entry = block + pos;
    key = entry + INDEX_ENTRY_HEADER;
    bytes = NTFSGet16(entry + 10);
    /* ChangeEntry stores the duplicate fields at key byte 8.
     * Preserve storage flags and the trailing EA or reparse field. */
    return !(NTFSGet16(entry + 12) & INDEX_ENTRY_END) &&
        bytes >= 66 && bytes == 66u + 2u * key[64] && (!owner || NTFSGet64(key) == owner) &&
        ChangesBasicFlags(key, FILE_NAME_DUPLICATE_OFFSET, patch, FILE_NAME_FLAGS_OFFSET) &&
        !memcmp(key + 60, patch->data + FILE_NAME_DUPLICATE_BYTES - 4, 4);
}

static int FilenameRootEntries(const uint8_t *file, unsigned at, unsigned length,
                                struct IndexEntries *index)
{
    static const uint8_t i30[] = { '$', 0, 'I', 0, '3', 0, '0', 0 };
    const uint8_t *attr = file + at;
    unsigned name = NTFSGet16(attr + 10), value = NTFSGet16(attr + 20);

    return GetRootEntries(file, at, length, index) && attr[9] == 4 && name >= 24 &&
        Fits(name, sizeof(i30), value) && !memcmp(attr + name, i30, sizeof(i30)) &&
        NTFSGet32(attr + value) == ATTRIBUTE_FILE_NAME && NTFSGet32(attr + value + 4) == 1;
}

static int FixedRootName(const uint8_t *file, unsigned at, unsigned length, const struct NTFSLogPatch *patch)
{
    struct IndexEntries index;

    return FilenameRootEntries(file, at, length, &index) &&
        FixedIndexName(file, &index, at + patch->attribute_offset, patch, 0);
}

static int FilenameLeafKey(const uint8_t *entry, unsigned bytes, uint64_t owner)
{
    const uint8_t *key = entry + INDEX_ENTRY_HEADER;
    unsigned key_bytes = NTFSGet16(entry + 10);

    return !NTFSGet16(entry + 12) && key_bytes >= 66 && key_bytes <= bytes - INDEX_ENTRY_HEADER &&
        key[64] && key_bytes == 66u + 2u * key[64] && key[65] <= 3 &&
        NTFSGet64(key) == owner && NTFSGet64(entry) >> 48;
}

static int FilenameLeaf(const uint8_t *block, unsigned size, int root, unsigned at,
                         struct IndexEntries *index)
{
    unsigned first, used, length;

    if (!root)
        return IndexBlockEntries(block, size, index) && !block[index->header + 12];
    if (size < FILE_HEADER || NTFSGet16(block + 22) != 3 || NTFSGet64(block + 32))
        return 0;
    first = NTFSGet16(block + 20);
    used = NTFSGet32(block + 24);
    return first >= FILE_HEADER && first >= NTFSGet16(block + 4) + 2u * NTFSGet16(block + 6) &&
        first <= used && used <= size && FindAttribute(block, first, used, at, &length) && length &&
        FilenameRootEntries(block, at, length, index) && !block[index->header + 12];
}

/* A removal needs the exact entry recorded by its inverse. An insertion
 * needs an entry boundary and an absent name. Later edits on a page can
 * move a skipped redo's entry, so verify its position when undo runs. */
int NTFSLogMatchesIndexEdit(const uint8_t *block, unsigned size, const struct NTFSLogPatch *patch,
                            const uint8_t *inverse, uint64_t owner, int skipped)
{
    unsigned pos = patch->record_offset + patch->attribute_offset, off, length, name, entry_bytes;
    int root = patch->operation == NTFS_LOG_INSERT_ROOT_ENTRY || patch->operation == NTFS_LOG_DELETE_ROOT_ENTRY;
    int insert = patch->operation == NTFS_LOG_INSERT_ROOT_ENTRY || patch->operation == NTFS_LOG_INSERT_INDEX_ENTRY;
    int present = !insert, found = 0;
    const uint8_t *entry = insert ? patch->data : inverse;
    struct IndexEntries index;

    entry_bytes = insert ? patch->bytes : patch->replaced;
    if (!owner || !(owner >> 48) || !entry_bytes || (insert ? patch->replaced : patch->bytes) ||
        IndexEntrySize(entry, entry_bytes) != entry_bytes || !FilenameLeafKey(entry, entry_bytes, owner))
        return 0;
    if (!FilenameLeaf(block, size, root, patch->record_offset, &index))
        return 0;
    if (skipped)
        return 1;
    name = entry[INDEX_ENTRY_HEADER + 64];
    for (off = index.first; off < index.end; off += length) {
        const uint8_t *current = block + off;
        int same_name;
        unsigned current_name;

        length = IndexEntrySize(current, index.end - off);
        if (!length)
            return 0;
        if (NTFSGet16(current + 12) == INDEX_ENTRY_END)
            return !NTFSGet16(current + 10) && off + length == index.end &&
                (found || (!present && pos == off));
        if (!FilenameLeafKey(current, length, owner))
            return 0;
        current_name = current[INDEX_ENTRY_HEADER + 64];
        same_name = name == current_name &&
            !memcmp(current + INDEX_ENTRY_HEADER + 66, entry + INDEX_ENTRY_HEADER + 66, 2u * name);
        if (same_name != (present && off == pos) ||
            (same_name && (length != entry_bytes || memcmp(current, entry, INDEX_ENTRY_HEADER + 66 + 2u * name))))
            return 0;
        if (off == pos)
            found = 1;
    }
    return 0;
}

static int FileNameAttribute(const uint8_t *attr, unsigned length)
{
    unsigned value, bytes;

    if (NTFSGet32(attr) != ATTRIBUTE_FILE_NAME || attr[8] || attr[9] || NTFSGet16(attr + 12))
        return 0;
    value = NTFSGet16(attr + 20);
    bytes = NTFSGet32(attr + 16);
    return value >= 24 && Fits(value, bytes, length) && bytes >= 66 && attr[value + 64] &&
        bytes == 66u + 2u * attr[value + 64] && attr[value + 65] <= 3;
}

int NTFSLogMatchesFileNameEdit(const uint8_t *file, unsigned size, const struct NTFSLogPatch *patch,
                               const uint8_t *inverse, int skipped)
{
    int insert = patch->operation == NTFS_LOG_CREATE_ATTRIBUTE, found = 0;
    const uint8_t *entry = insert ? patch->data : inverse;
    unsigned entry_bytes = insert ? patch->bytes : patch->replaced;
    unsigned pos, at = patch->record_offset, first, used, length, instance;
    uint32_t previous_type = 0;

    if (size < FILE_HEADER || NTFSGet64(file + 32) ||
        (NTFSGet16(file + 22) != 1 && NTFSGet16(file + 22) != 3) ||
        patch->attribute_offset || !entry_bytes || (insert ? patch->replaced : patch->bytes) ||
        !AttributeSize(entry, entry_bytes, &length) || !length || length != entry_bytes ||
        !FileNameAttribute(entry, length))
        return 0;
    instance = NTFSGet16(entry + 14);
    if (instance == UINT16_MAX)
        return 0;
    first = NTFSGet16(file + 20);
    used = NTFSGet32(file + 24);
    if (first < FILE_HEADER || first < NTFSGet16(file + 4) + 2u * NTFSGet16(file + 6) ||
        first > used || used > size)
        return 0;
    for (pos = first; pos < used; pos += length) {
        const uint8_t *current = file + pos;
        uint32_t type;

        if (!AttributeSize(current, used - pos, &length))
            return 0;
        type = NTFSGet32(current);
        if (!length)
            return skipped || found || (insert && pos == at && previous_type <= ATTRIBUTE_FILE_NAME);
        if (type < previous_type || type == ATTRIBUTE_LIST ||
            (type == ATTRIBUTE_FILE_NAME && !FileNameAttribute(current, length)))
            return 0;
        if (!skipped) {
            int same_instance = NTFSGet16(current + 14) == instance;

            if (same_instance != (!insert && pos == at) ||
                (same_instance && (length != entry_bytes || memcmp(current, entry, length))))
                return 0;
            if (pos == at) {
                if (insert && (previous_type > ATTRIBUTE_FILE_NAME || type < ATTRIBUTE_FILE_NAME))
                    return 0;
                found = 1;
            }
        }
        previous_type = type;
    }
    return 0;
}

/* Check the whole leaf before publication. The normal read-only
 * replay does not need to read $UpCase or make a collation decision. */
int NTFSLogIndexNamesInOrder(const uint8_t *block, unsigned size, unsigned at, int root,
                             NTFSLogIndexNameOrder compare, void *context)
{
    struct IndexEntries index;
    const uint8_t *previous = NULL;
    unsigned off, length;

    if (!FilenameLeaf(block, size, root, at, &index))
        return 0;
    for (off = index.first; off < index.end; off += length) {
        const uint8_t *entry = block + off, *key = entry + INDEX_ENTRY_HEADER;
        unsigned bytes;
        int order;

        length = IndexEntrySize(entry, index.end - off);
        if (!length)
            return 0;
        bytes = NTFSGet16(entry + 10);
        if (NTFSGet16(entry + 12) == INDEX_ENTRY_END)
            return !bytes && off + length == index.end;
        if (bytes < 66 || bytes != 66u + 2u * key[64] ||
            (previous && (!compare(context, previous + 66, previous[64], key + 66, key[64], &order) || order >= 0)))
            return 0;
        previous = key;
    }
    return 0;
}

/* $R uses unsigned 32-bit words in order: tag, then the two
 * words of the file reference. View entries have no data value. */
static int ReparseKeyPrecedes(const uint8_t *previous, const uint8_t *key)
{
    unsigned at;

    for (at = 0; at < 12; at += 4) {
        uint32_t a = NTFSGet32(previous + at), b = NTFSGet32(key + at);

        if (a != b)
            return a < b;
    }
    return 0;
}

static int CompleteIndexLeaf(const uint8_t *image, unsigned bytes, unsigned size, uint64_t owner, int reparse)
{
    struct IndexEntries index;
    const uint8_t *previous = NULL;
    unsigned at, length;

    /* Validate the header against the allocated block size. Only walk
     * entries once the logged prefix is known to contain all of them. */
    if (bytes < INDEX_HEADER + 16 || bytes > size || !IndexBlockEntries(image, size, &index) ||
        image[index.header + 12] || index.end > bytes)
        return 0;
    for (at = index.first; at < index.end; at += length) {
        const uint8_t *entry = image + at;

        length = IndexEntrySize(entry, index.end - at);
        if (!length)
            return 0;
        if (NTFSGet16(entry + 12) == INDEX_ENTRY_END)
            return !NTFSGet16(entry + 10) && at + length == index.end;
        if (reparse) {
            const uint8_t *key = entry + INDEX_ENTRY_HEADER;

            if (NTFSGet16(entry + 12) || NTFSGet16(entry + 10) != 12 ||
                NTFSGet16(entry) != INDEX_ENTRY_HEADER + 12 || NTFSGet16(entry + 2) ||
                !NTFSGet32(key) || !NTFSGet16(key + 10) || (previous && !ReparseKeyPrecedes(previous, key)))
                return 0;
            previous = key;
        } else if (!FilenameLeafKey(entry, length, owner)) {
            return 0;
        }
    }
    return 0;
}

int NTFSLogReparseLeafInOrder(const uint8_t *block, unsigned size)
{
    return CompleteIndexLeaf(block, size, size, 0, 1);
}

static int IndexImageSectorMatches(const uint8_t *block, const uint8_t *image,
                                   unsigned at, unsigned end, unsigned fixup_end)
{
    /* Ignore the LSN and the update sequence array in sector zero.
     * Sector trailers may still carry a tag from either version. */
    if (!at) {
        if (memcmp(block + 16, image + 16, INDEX_HEADER))
            return 0;
        at = fixup_end;
    }
    return !memcmp(block + at, image + at, end - at);
}

/* An absolute replacement of the used leaf can be repeated from a
 * mixture of the logged versions, even if the current home is torn. */
int NTFSLogMatchesIndexImages(const uint8_t *block, unsigned size, const struct NTFSLogUpdate *update,
                              uint64_t owner, int reparse)
{
    const uint8_t *image = update->redo_data, *reverse = update->undo_data;
    const unsigned fixup_offset = INDEX_HEADER + 16;
    unsigned at, common, fixup_end = fixup_offset + 2u * (size / NTFS_LOG_SECTOR_BYTES + 1);
    uint32_t fixup = fixup_offset | (size / NTFS_LOG_SECTOR_BYTES + 1) << 16;

    if (size < NTFS_LOG_SECTOR_BYTES || size % NTFS_LOG_SECTOR_BYTES || fixup_end > NTFS_LOG_SECTOR_BYTES - 2 ||
        !(owner >> 48) || update->redo_bytes < fixup_end || update->undo_bytes < fixup_end ||
        !CompleteIndexLeaf(image, update->redo_bytes, size, owner, reparse) ||
        !CompleteIndexLeaf(reverse, update->undo_bytes, size, owner, reparse) ||
        memcmp(block, "INDX", 4) || memcmp(image, block, 8) || memcmp(reverse, block, 8) ||
        NTFSGet32(block + 4) != fixup ||
        NTFSGet64(image + 16) != NTFSGet64(block + 16) || NTFSGet64(reverse + 16) != NTFSGet64(block + 16))
        return 0;

    /* Only the common prefix has two known versions. The longer
     * update supplies any extra live bytes when it is applied. */
    common = update->redo_bytes < update->undo_bytes ? update->redo_bytes : update->undo_bytes;
    for (at = 0; at < common; at += NTFS_LOG_SECTOR_BYTES) {
        unsigned trailer = at + NTFS_LOG_SECTOR_BYTES - 2;
        unsigned end = trailer < common ? trailer : common;

        if (!IndexImageSectorMatches(block, image, at, end, fixup_end) &&
            !IndexImageSectorMatches(block, reverse, at, end, fixup_end))
            return 0;
        if (trailer + 2 <= common) {
            /* The saved value is from the version of sector zero on
             * disk, which can differ from that of this sector. */
            unsigned saved = fixup_offset + 2u * (at / NTFS_LOG_SECTOR_BYTES + 1);
            uint16_t word = NTFSGet16(block + saved);

            if (word != NTFSGet16(image + trailer) && word != NTFSGet16(reverse + trailer))
                return 0;
        }
    }
    return 1;
}

int NTFSLogIsFixedIndexPatch(const uint8_t *block, unsigned size, const struct NTFSLogPatch *patch,
                             uint64_t owner)
{
    struct IndexEntries index;

    return patch->operation == NTFS_LOG_UPDATE_INDEX_NAME && owner >> 48 &&
        IndexBlockEntries(block, size, &index) &&
        FixedIndexName(block, &index, patch->record_offset + patch->attribute_offset, patch, owner);
}

/* A log record can include more of the value than it changes. Compare
 * any prefix or suffix outside the mutable field with the current copy. */
static int ChangesOnly(const uint8_t *value, unsigned offset, const struct NTFSLogPatch *patch,
                       unsigned first, unsigned end)
{
    unsigned limit = offset + patch->bytes;

    if (offset < first && memcmp(value + offset, patch->data, (limit < first ? limit : first) - offset))
        return 0;
    if (limit > end) {
        unsigned start = offset > end ? offset : end;

        if (memcmp(value + start, patch->data + start - offset, limit - start))
            return 0;
    }
    return 1;
}

static enum NTFSLogPatchShape DataSizeShape(const uint8_t *attr, unsigned at, unsigned length,
                                            const struct NTFSLogPatch *patch)
{
    unsigned mapping = NTFSGet16(attr + 32);
    unsigned within = (at + 40) % NTFS_LOG_SECTOR_BYTES;
    uint64_t allocated = NTFSGet64(attr + 40);
    uint64_t initialized, size;

    if (patch->attribute_offset || patch->bytes != 24)
        return NTFS_LOG_PATCH_UNSAFE;
    initialized = NTFSGet64(patch->data + 8);
    size = NTFSGet64(patch->data + 16);
    /* An EOF change within the existing allocation needs no run-list
     * proof. Allocation changes must publish both fields in sector zero. */
    if (mapping < 64 || mapping >= length || NTFSGet64(attr + 16) ||
        initialized > size || size > NTFSGet64(patch->data) ||
        within + 24 > NTFS_LOG_SECTOR_BYTES - 2)
        return NTFS_LOG_PATCH_UNSAFE;
    if (NTFSGet64(patch->data) == allocated)
        return NTFS_LOG_PATCH_FIXED;
    return at + 64 <= NTFS_LOG_SECTOR_BYTES - 2 ?
        NTFS_LOG_PATCH_ALLOCATION : NTFS_LOG_PATCH_UNSAFE;
}

static int MappingClusters(const uint8_t *data, unsigned bytes, int sparse, uint64_t *clusters)
{
    unsigned pos = 0;

    *clusters = 0;
    while (pos < bytes) {
        unsigned lengths = data[pos++];
        unsigned count = lengths & 15u, delta = lengths >> 4, n;
        uint64_t run = 0;

        if (!lengths)
            return 1;
        if (!count || count > 8 || delta > 8 || (!sparse && !delta) ||
            !Fits(pos, count + delta, bytes) || (data[pos + count - 1] & 0x80))
            return 0;
        for (n = count; n; --n)
            run = (run << 8) | data[pos + n - 1];
        pos += count;
        if (!run || run > UINT64_MAX - *clusters)
            return 0;
        *clusters += run;
        pos += delta;
    }
    return 0;
}

/* Windows logs the mapping array from its first changed byte. Within
 * an unchanged attribute length both directions end the array. If
 * resizing it moves attributes, both directions must replace the whole
 * array, and the FILE header and moved bytes must fit together. */
static enum NTFSLogPatchShape MappingShape(const uint8_t *attr, unsigned at, unsigned length,
                                            unsigned used, const struct NTFSLogPatch *patch,
                                            const uint8_t *reverse)
{
    const unsigned limit = NTFS_LOG_SECTOR_BYTES - 2;
    unsigned mapping = NTFSGet16(attr + 32), offset = patch->attribute_offset, before, after;
    uint64_t clusters;

    if (NTFSGet64(attr + 16) || mapping < 64 || mapping >= length ||
        offset < mapping || offset >= length || !patch->bytes || !patch->replaced)
        return NTFS_LOG_PATCH_UNSAFE;
    before = (offset + patch->replaced + 7u) & ~7u;
    after = (offset + patch->bytes + 7u) & ~7u;
    if (before == length && after == length && at + length <= limit)
        return NTFS_LOG_PATCH_ALLOCATION;

    /* A move can change the padding after the logged array. Both
     * payloads must supply their own terminators in that case. */
    if (offset != mapping ||
        used > limit || !Fits(used - length, before, limit) || !Fits(used - length, after, limit) ||
        !MappingClusters(patch->data, patch->bytes, 0, &clusters) || !clusters ||
        !MappingClusters(reverse, patch->replaced, 0, &clusters) || !clusters)
        return NTFS_LOG_PATCH_UNSAFE;
    return NTFS_LOG_PATCH_MOVING_ALLOCATION;
}

/* If the complete resize fits before the first sector trailer, the
 * attribute, its successors and the FILE header change together. */
static int RepeatableResidentTail(const uint8_t *file, unsigned used, unsigned at, unsigned length,
                                  const struct NTFSLogPatch *patch)
{
    const uint8_t *attr = file + at;
    const unsigned limit = NTFS_LOG_SECTOR_BYTES - 2;
    unsigned value = NTFSGet16(attr + 20), bytes = NTFSGet32(attr + 16);
    unsigned offset = patch->attribute_offset, before, after, end, largest;

    if (NTFSGet16(file + 22) != 1 || NTFSGet64(file + 32) ||
        NTFSGet32(attr) != ATTRIBUTE_DATA || attr[8] || attr[9] || NTFSGet16(attr + 12) ||
        value < 24 || !Fits(value, bytes, length) || offset < value || patch->bytes == patch->replaced ||
        !Fits(offset, patch->bytes, limit) || !Fits(offset, patch->replaced, limit))
        return 0;
    before = offset + patch->replaced;
    after = offset + patch->bytes;
    end = value + bytes;
    if ((end != before && end != after) || length != ((end + 7u) & ~7u))
        return 0;
    largest = before > after ? before : after;
    return Fits(used - length, (largest + 7u) & ~7u, limit);
}

/* Fixed writes keep attribute boundaries, file references and directory
 * order stable. A resident tail resize needs one atomic sector. */
enum NTFSLogPatchShape NTFSLogFilePatchShape(const uint8_t *file, unsigned size,
                                            const struct NTFSLogPatch *patch, const uint8_t *reverse)
{
    const uint8_t *attr;
    unsigned first, used, length, value, bytes, offset, flags;
    int fixed;

    if (size < FILE_HEADER || NTFSGet64(file + 32))
        return NTFS_LOG_PATCH_UNSAFE;
    flags = NTFSGet16(file + 22);
    if (flags != 1 && flags != 3)
        return NTFS_LOG_PATCH_UNSAFE;
    first = NTFSGet16(file + 20);
    used = NTFSGet32(file + 24);
    if (first < FILE_HEADER || first < NTFSGet16(file + 4) + 2u * NTFSGet16(file + 6) ||
        first > used || used > size ||
        !FindAttribute(file, first, used, patch->record_offset, &length) || !length)
        return NTFS_LOG_PATCH_UNSAFE;
    attr = file + patch->record_offset;
    if (patch->operation == NTFS_LOG_UPDATE_MAPPING || patch->operation == NTFS_LOG_UPDATE_SIZES) {
        if (flags != 1 || !attr[8] || attr[9] || NTFSGet16(attr + 12) || NTFSGet32(attr) != ATTRIBUTE_DATA)
            return NTFS_LOG_PATCH_UNSAFE;
        if (patch->operation == NTFS_LOG_UPDATE_MAPPING)
            return MappingShape(attr, patch->record_offset, length, used, patch, reverse);
        return patch->bytes == patch->replaced ? DataSizeShape(attr, patch->record_offset, length, patch) :
            NTFS_LOG_PATCH_UNSAFE;
    }
    if (patch->bytes != patch->replaced)
        return patch->operation == NTFS_LOG_UPDATE_RESIDENT &&
            RepeatableResidentTail(file, used, patch->record_offset, length, patch) ?
            NTFS_LOG_PATCH_RESIDENT_TAIL : NTFS_LOG_PATCH_UNSAFE;
    if (!patch->bytes)
        return NTFS_LOG_PATCH_UNSAFE;
    if (patch->operation == NTFS_LOG_UPDATE_ROOT_NAME)
        return flags == 3 && FixedRootName(file, patch->record_offset, length, patch) ?
            NTFS_LOG_PATCH_FIXED : NTFS_LOG_PATCH_UNSAFE;
    if (attr[9] || NTFSGet16(attr + 12))
        return NTFS_LOG_PATCH_UNSAFE;
    if (patch->operation != NTFS_LOG_UPDATE_RESIDENT || attr[8])
        return NTFS_LOG_PATCH_UNSAFE;
    value = NTFSGet16(attr + 20);
    bytes = NTFSGet32(attr + 16);
    if (value < 24 || !Fits(value, bytes, length) || patch->attribute_offset < value)
        return NTFS_LOG_PATCH_UNSAFE;
    offset = patch->attribute_offset - value;
    if (!Fits(offset, patch->bytes, bytes))
        return NTFS_LOG_PATCH_UNSAFE;
    switch (NTFSGet32(attr)) {
    case ATTRIBUTE_DATA:
        fixed = flags == 1;
        break;
    case ATTRIBUTE_STANDARD_INFO:
        fixed = (bytes == 48 || bytes == 72) && ChangesOnly(attr + value, offset, patch, 0, 36) &&
            ChangesBasicFlags(attr + value, offset, patch, 32);
        break;
    case ATTRIBUTE_FILE_NAME:
        fixed = bytes >= 66 && bytes == 66u + 2u * attr[value + 64] &&
            ChangesOnly(attr + value, offset, patch, FILE_NAME_DUPLICATE_OFFSET, 60) &&
            ChangesBasicFlags(attr + value, offset, patch, FILE_NAME_FLAGS_OFFSET);
        break;
    default:
        return NTFS_LOG_PATCH_UNSAFE;
    }
    return fixed ? NTFS_LOG_PATCH_FIXED : NTFS_LOG_PATCH_UNSAFE;
}

/* Keep the bytes after the last attribute stable except for the bytes
 * removed by a shrink, which the file-record log operation clears. */
static int ResizeAttribute(uint8_t *file, unsigned size, unsigned used, unsigned at,
                           unsigned length, unsigned new_length)
{
    if (new_length < length) {
        unsigned removed = length - new_length;

        Remove(file, used, at + new_length, removed);
        memset(file + used - removed, 0, removed);
    } else if (new_length > length) {
        unsigned added = new_length - length;

        if (!Fits(used, added, size))
            return 0;
        Insert(file, used, at + length, added);
        memset(file + at + length, 0, added);
    }
    NTFSPut32(file + at + 4, new_length);
    NTFSPut32(file + 24, used - length + new_length);
    return 1;
}

static int WriteResident(uint8_t *file, unsigned size, unsigned used, unsigned at,
                         unsigned length, const struct NTFSLogPatch *patch)
{
    uint8_t *attr = file + at;
    unsigned offset = patch->attribute_offset, value, end, value_bytes, new_length;

    if (attr[8])
        return Store(attr, length, offset, patch->data, patch->bytes);
    value = NTFSGet16(attr + 20);
    value_bytes = NTFSGet32(attr + 16);
    if (value < 24 || !Fits(value, value_bytes, length))
        return 0;

    /* Windows logs the resident index header when changing a directory's
     * inherited compression setting. Only the compression bit may change. */
    if (!offset && NTFSGet32(attr) == ATTRIBUTE_INDEX_ROOT &&
        patch->bytes == 24 && patch->replaced == 24 &&
        !memcmp(attr, patch->data, 12) && !memcmp(attr + 14, patch->data + 14, 10) &&
        !((NTFSGet16(attr + 12) ^ NTFSGet16(patch->data + 12)) & ~ATTRIBUTE_COMPRESSED)) {
        NTFSPut16(attr + 12, NTFSGet16(patch->data + 12));
        return 1;
    }
    if (offset < value || offset > value + value_bytes)
        return 0;

    end = offset + patch->bytes;
    if (end > value + value_bytes || patch->bytes < patch->replaced) {
        if (patch->bytes < patch->replaced && offset + patch->replaced != value + value_bytes) {
            /* The same shrink can be replayed after a home sector reached
             * disk but before the recovered log was closed. */
            return end == value + value_bytes && RepeatableResidentTail(file, used, at, length, patch) &&
                (!patch->bytes || !memcmp(attr + offset, patch->data, patch->bytes));
        }
        new_length = (end + 7u) & ~7u;
        if (!ResizeAttribute(file, size, used, at, length, new_length))
            return 0;
        NTFSPut32(attr + 16, end - value);
        length = new_length;
    }
    return Store(attr, length, offset, patch->data, patch->bytes);
}

static int UpdateMapping(uint8_t *file, unsigned size, unsigned used, unsigned at, unsigned length,
                         const struct NTFSLogPatch *patch)
{
    uint8_t *attr = file + at;
    unsigned first, offset = patch->attribute_offset, new_length = (offset + patch->bytes + 7u) & ~7u;
    uint64_t clusters, vcn;

    if (!attr[8])
        return 0;
    first = NTFSGet16(attr + 32);
    if (first < 64 || first > offset || offset > length || new_length <= first ||
        !ResizeAttribute(file, size, used, at, length, new_length) ||
        !Store(attr, new_length, offset, patch->data, patch->bytes))
        return 0;
    vcn = NTFSGet64(attr + 16);
    if (!MappingClusters(attr + first, new_length - first, 1, &clusters) || clusters > UINT64_MAX - vcn)
        return 0;
    NTFSPut64(attr + 24, vcn + clusters - 1);
    return 1;
}

static int UpdateSizes(uint8_t *attr, unsigned length, const struct NTFSLogPatch *patch)
{
    unsigned run_offset;

    if (!attr[8] || (patch->bytes != 24 && patch->bytes != 32))
        return 0;
    run_offset = NTFSGet16(attr + 32);
    if (patch->bytes == 32 && (length < 72 || run_offset < 72))
        return 0;
    NTFSPut64(attr + 40, NTFSGet64(patch->data));
    NTFSPut64(attr + 56, NTFSGet64(patch->data + 8));
    NTFSPut64(attr + 48, NTFSGet64(patch->data + 16));
    if (patch->bytes == 32)
        NTFSPut64(attr + 64, NTFSGet64(patch->data + 24));
    return 1;
}

static int PatchIndexRoot(uint8_t *file, unsigned size, unsigned used, unsigned at, unsigned length,
                          const struct NTFSLogPatch *patch)
{
    uint8_t *attr = file + at, *header;
    unsigned value_bytes, pos = at + patch->attribute_offset, entry, capacity;
    struct IndexEntries index;
    int delta;

    if (!GetRootEntries(file, at, length, &index))
        return 0;
    value_bytes = NTFSGet32(attr + 16);
    entry = FindIndexEntry(file, &index, pos);
    if (!entry)
        return 0;
    header = file + index.header;
    capacity = NTFSGet32(header + 8);
    if (patch->operation == NTFS_LOG_INSERT_ROOT_ENTRY) {
        if (!patch->bytes || IndexEntrySize(patch->data, patch->bytes) != patch->bytes ||
            (NTFSGet16(patch->data + 12) & INDEX_ENTRY_END) || !Fits(used, patch->bytes, size))
            return 0;
        delta = patch->bytes;
        Insert(file, used, pos, patch->bytes);
        memcpy(file + pos, patch->data, patch->bytes);
    } else if (patch->operation == NTFS_LOG_DELETE_ROOT_ENTRY) {
        if (NTFSGet16(file + pos + 12) & INDEX_ENTRY_END)
            return 0;
        delta = -(int)entry;
        Remove(file, used, pos, entry);
        memset(file + used - entry, 0, entry);
    } else {
        return ChangeEntry(file, pos, entry, patch);
    }
    NTFSPut32(attr + 4, length + delta);
    NTFSPut32(attr + 16, value_bytes + delta);
    NTFSPut32(header + 4, NTFSGet32(header + 4) + delta);
    NTFSPut32(header + 8, capacity + delta);
    NTFSPut32(file + 24, used + delta);
    return 1;
}

int NTFSLogPatchFile(uint8_t *file, unsigned size, const struct NTFSLogPatch *patch)
{
    unsigned used, at = patch->record_offset, first, length, instance;

    if (size < FILE_HEADER)
        return 0;
    if (patch->operation == NTFS_LOG_INITIALIZE_FILE)
        return patch->bytes >= 24 && !memcmp(patch->data, "FILE", 4) &&
            Store(file, size, 0, patch->data, patch->bytes);
    if (patch->operation == NTFS_LOG_DEALLOCATE_FILE) {
        uint16_t sequence = NTFSGet16(file + 16) + 1;

        NTFSPut16(file + 16, sequence ? sequence : 1);
        NTFSPut16(file + 22, NTFSGet16(file + 22) & ~1u);
        return 1;
    }
    first = NTFSGet16(file + 20);
    used = NTFSGet32(file + 24);
    if (first < FILE_HEADER || first > used || used > size)
        return 0;
    if (patch->operation == NTFS_LOG_ZERO_RECORD_TAIL) {
        unsigned start = at + patch->attribute_offset;

        return start >= first && start <= size && patch->bytes == size - start &&
            Store(file, size, start, patch->data, patch->bytes);
    }
    if (!FindAttribute(file, first, used, at, &length))
        return 0;
    if (patch->operation == NTFS_LOG_CREATE_ATTRIBUTE) {
        if (!AttributeSize(patch->data, patch->bytes, &length) || !length ||
            patch->bytes != length || !Fits(used, length, size))
            return 0;
        instance = NTFSGet16(patch->data + 14);
        if (instance == UINT16_MAX)
            return 0;
        Insert(file, used, at, length);
        memcpy(file + at, patch->data, length);
        NTFSPut32(file + 24, used + length);
        if (instance >= NTFSGet16(file + 40))
            NTFSPut16(file + 40, instance + 1);
        return 1;
    }
    if (!length)
        return 0;
    switch (patch->operation) {
    case NTFS_LOG_DELETE_ATTRIBUTE:
        Remove(file, used, at, length);
        memset(file + used - length, 0, length);
        NTFSPut32(file + 24, used - length);
        return 1;
    case NTFS_LOG_UPDATE_RESIDENT:
        return WriteResident(file, size, used, at, length, patch);
    case NTFS_LOG_UPDATE_MAPPING:
        return UpdateMapping(file, size, used, at, length, patch);
    case NTFS_LOG_UPDATE_SIZES:
        return UpdateSizes(file + at, length, patch);
    default:
        return PatchIndexRoot(file, size, used, at, length, patch);
    }
}
