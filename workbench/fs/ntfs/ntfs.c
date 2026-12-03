/*
 * ntfs.handler - New Technology FileSystem handler
 *
 * Copyright (C) 2012-2026 The AROS Development Team
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id $
 */

#include <aros/macros.h>
#include <exec/errors.h>
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/codesets.h>

#include <clib/macros.h>

#include <stddef.h>
#include <string.h>
#include <ctype.h>

#include "ntfs_fs.h"
#include "ntfs_constants.h"
#include "ntfs_protos.h"
#include "journal.h"
#include "ntfs_record.h"

#if defined(__has_builtin)
#  if __has_builtin(__builtin_popcountl)
#    define HAVE_BUILTIN_POPCOUNTL 1
#  endif
#endif

#ifndef HAVE_BUILTIN_POPCOUNTL
#define NTFSFS_USEBCHACK
#endif

//#define DEBUG_MFT
#include "debug.h"


/* Validation helper */
static BOOL ValidateMFTRecord(struct MFTRecordEntry *record, ULONG expected_size)
{
    if (record == NULL || expected_size < sizeof(*record))
        return FALSE;

    if (memcmp(record->header.magic, "FILE", 4) != 0)
        return FALSE;

    if (AROS_LE2LONG(record->bytes_in_use) > expected_size ||
            AROS_LE2LONG(record->bytes_allocated) > expected_size)
        return FALSE;

    if (AROS_LE2LONG(record->bytes_in_use) < sizeof(*record) ||
        AROS_LE2WORD(record->attrs_offset) < offsetof(struct MFTRecordEntry, reserved) ||
        AROS_LE2WORD(record->attrs_offset) >= AROS_LE2LONG(record->bytes_in_use))
        return FALSE;

    return TRUE;
}

static BOOL NTFSAttributeFits(struct NTFSMFTAttr *at, struct MFTAttr *attr)
{
    UBYTE *base;
    ULONG record_size, used, offset, length, header_size, value_offset;
    UQUAD address;
    if (at == NULL || at->mft == NULL || at->mft->data == NULL || attr == NULL)
        return FALSE;
    record_size = at->mft->data->mft_size << SECTORSIZE_SHIFT;
    address = (UQUAD)(IPTR)attr;
    base = at->mft->buf;
    if (base == NULL || address < (UQUAD)(IPTR)base ||
        address - (UQUAD)(IPTR)base >= record_size)
        base = (UBYTE *)at->emft_buf;
    if (base == NULL || address < (UQUAD)(IPTR)base ||
        address - (UQUAD)(IPTR)base >= record_size ||
        !ValidateMFTRecord((struct MFTRecordEntry *)base, record_size))
        return FALSE;
    used = AROS_LE2LONG(((struct MFTRecordEntry *)base)->bytes_in_use);
    offset = address - (UQUAD)(IPTR)base;
    if (offset > used || used - offset < 0x10)
        return FALSE;
    length = AROS_LE2LONG(attr->length);
    header_size = attr->residentflag == ATTR_RESIDENT_FORM ? 0x18 : 0x40;
    if (attr->residentflag > ATTR_NONRESIDENT_FORM ||
        length < header_size || length > used - offset)
        return FALSE;
    if (attr->attrname_length != 0 &&
        (AROS_LE2WORD(attr->attrname_offset) < header_size ||
         AROS_LE2WORD(attr->attrname_offset) > length ||
         2 * (ULONG)attr->attrname_length > length - AROS_LE2WORD(attr->attrname_offset)))
        return FALSE;
    if (attr->residentflag == ATTR_RESIDENT_FORM)
    {
        value_offset = AROS_LE2WORD(attr->data.resident.value_offset);
        if (value_offset < header_size || value_offset > length ||
            AROS_LE2LONG(attr->data.resident.value_length) > length - value_offset)
            return FALSE;
    }
    else
    {
        value_offset = AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset);
        if (value_offset < header_size || value_offset >= length)
            return FALSE;
    }
    return TRUE;
}

static ULONG NTFSListEntryLength(struct MFTAttr *entry, struct MFTAttr *end)
{
    UBYTE *p = (UBYTE *)entry;
    ULONG length;
    if (p >= (UBYTE *)end || (UBYTE *)end - p < 0x1a)
        return 0;
    length = AROS_LE2WORD(*(UWORD *)(p + 4));
    if (length < 0x1a || length > (UBYTE *)end - p ||
        (p[6] != 0 && (p[7] < 0x1a || p[7] > length || 2 * (ULONG)p[6] > length - p[7])))
        return 0;
    return length;
}

ULONG NTFSRestoreRecord(void *record, ULONG bytes, const char *magic)
{
    enum NTFSRecordResult result = NTFSDecodeRecord(record, bytes, magic);

    if (result == NTFS_RECORD_OK)
        return 0;
    return result == NTFS_RECORD_TORN ? ERROR_NOT_IMPLEMENTED : ERROR_OBJECT_WRONG_TYPE;
}

ULONG NTFSProtectRecord(void *record, void *disk_record, ULONG bytes, const char *magic)
{
    return NTFSEncodeRecord(record, disk_record, bytes, magic) == NTFS_RECORD_OK ?
        0 : ERROR_OBJECT_WRONG_TYPE;
}

struct MFTAttr *GetMappingPairPos(UBYTE *mappos, int nn, UQUAD *val, int sig)
{
    UQUAD pos = 0;

    D(bug("[NTFS]: %s()\n", __func__));

    if (mappos == NULL || val == NULL || nn < 0 || nn > (int)sizeof(UQUAD)) {
        D(bug("[NTFS] %s: invalid parameters\n", __func__));
        return NULL;
    }

    {
        int i;
        for (i = 0; i < nn; i++)
            pos |= (UQUAD)mappos[i] << (8 * i);
        if (sig && nn != 0 && nn < (int)sizeof(UQUAD) && (mappos[nn - 1] & 0x80))
            pos |= (~(UQUAD)0) << (8 * nn);
        mappos += nn;
    }

    *val = pos;
    return (struct MFTAttr *)mappos;
}

IPTR ReadNTFSRunList(struct NTFSRunLstEntry * rle)
{
    int len, offs;
    UQUAD val;
    struct MFTAttr *mappos;

    if (rle == NULL || rle->mappingpair == NULL) {
        D(bug("[NTFS] %s: NULL runlist entry or mapping pair\n", __func__));
        return ~0;
    }

    mappos = (struct MFTAttr *)rle->mappingpair;
    D(bug("[NTFS]: %s(mappos @ 0x%p)\n", __func__, mappos));

retry:
    if (rle->mappingend == NULL || (UBYTE *)mappos >= rle->mappingend)
        return ~0;
    len = (*(UBYTE *)mappos & 0xF);
    offs = (*(UBYTE *)mappos >> 4);

    D(bug("[NTFS] %s: len = %u\n", __func__, len));
    D(bug("[NTFS] %s: offs = %u\n", __func__, offs));

    if (!len) {
        D(bug("[NTFS] %s: !len\n", __func__));
        if ((rle->attr) && (rle->attr->flags & AF_ALST)) {
            D(bug("[NTFS] %s: AF_ALST\n", __func__));

            mappos = FindMFTAttrib(rle->attr, *(UBYTE *)rle->attr->attr_cur);

            if (mappos) {
                D(bug("[NTFS] %s: 'RUN'\n", __func__));
                if (mappos->residentflag == ATTR_RESIDENT_FORM) {
                    D(bug("[NTFS] %s: $DATA should be non-resident\n", __func__));
                    return ~0;
                }

                if (!NTFSAttributeFits(rle->attr, mappos))
                    return ~0;
                rle->mappingend = (UBYTE *)mappos + AROS_LE2LONG(mappos->length);
                mappos = (struct MFTAttr *)((UBYTE *)mappos + AROS_LE2WORD(mappos->data.non_resident.mapping_pairs_offset));
                rle->curr_lcn = 0;
                goto retry;
            }
        }
        D(bug("[NTFS] %s: run list overflow\n", __func__));
        return ~0;
    }
    if (len > (int)sizeof(UQUAD) || offs > (int)sizeof(UQUAD) ||
        (ULONG)(1 + len + offs) > (ULONG)(rle->mappingend - (UBYTE *)mappos))
        return ~0;

    // current VCN  length
    mappos = GetMappingPairPos((UBYTE *)mappos + 1, len, &val, 0);
    if (mappos == NULL) {
        D(bug("[NTFS] %s: GetMappingPairPos failed for VCN\n", __func__));
        return ~0;
    }
    if (val == 0 || val > ~(UQUAD)0 - rle->next_vcn)
        return ~0;
    rle->curr_vcn = rle->next_vcn;
    rle->next_vcn = rle->next_vcn + val;

    D(bug("[NTFS] %s: curr_vcn = %u, next_vcn = %u, val = %u\n", __func__, (unsigned int)rle->curr_vcn, (unsigned int)rle->next_vcn, (unsigned int)val));

    // previous LCN offset
    mappos = GetMappingPairPos((UBYTE *)mappos, offs, &val, 1);
    if (mappos == NULL) {
        D(bug("[NTFS] %s: GetMappingPairPos failed for LCN\n", __func__));
        return ~0;
    }
    if (val & ((UQUAD)1 << 63)) {
        UQUAD distance = (UQUAD)0 - val;
        if (distance > rle->curr_lcn)
            return ~0;
        rle->curr_lcn -= distance;
    } else {
        if (val > ~(UQUAD)0 - rle->curr_lcn)
            return ~0;
        rle->curr_lcn += val;
    }

    D(bug("[NTFS] %s: curr_lcn = %u\n", __func__, (unsigned int)rle->curr_lcn));

    if (offs == 0)
        rle->flags |= RLEFLAG_SPARSE;
    else
        rle->flags &= ~RLEFLAG_SPARSE;

    rle->mappingpair = (UBYTE *)mappos;

    return 0;
}

/* The prototype handles a base record with one initialized, ordinary data run. */
LONG OverwriteMFTData(struct NTFSMFTEntry *mft, UQUAD pos, UBYTE *src, ULONG bytes,
                      ULONG *written)
{
    struct FSData *volume = mft->data;
    struct MFTRecordEntry *record = (struct MFTRecordEntry *)mft->buf;
    struct MFTAttr *entry, *data = NULL;
    struct NTFSMFTAttr at;
    struct NTFSRunLstEntry run = {0};
    UBYTE *end;
    ULONG file_attributes = 0;
    BOOL have_info = FALSE;
    UQUAD size, initialized, allocated, clusters, sector;

    if (mft->mftrec_no < MFT_FIRST_USER_RECORD ||
        !ValidateMFTRecord(record, volume->mft_size << SECTORSIZE_SHIFT) ||
        AROS_LE2WORD(record->link_count) != 1 ||
        (AROS_LE2WORD(record->flags) & FILERECORD_NAME_INDEX_PRESENT))
        return ERROR_NOT_IMPLEMENTED;

    INIT_MFTATTRIB(&at, mft);
    end = mft->buf + AROS_LE2LONG(record->bytes_in_use);
    entry = at.attr_nxt;
    while ((UBYTE *)entry < end && end - (UBYTE *)entry >= sizeof(ULONG)) {
        ULONG type = AROS_LE2LONG(entry->type);
        if (type == 0xffffffffUL)
            break;
        if (!NTFSAttributeFits(&at, entry) ||
            type == AT_ATTRIBUTE_LIST || type == AT_REPARSE_POINT)
            return ERROR_NOT_IMPLEMENTED;
        if (type == AT_STANDARD_INFORMATION) {
            if (entry->residentflag != ATTR_RESIDENT_FORM ||
                AROS_LE2LONG(entry->data.resident.value_length) < STDINFO_FILE_ATTRIBUTES + sizeof(ULONG))
                return ERROR_NOT_IMPLEMENTED;
            memcpy(&file_attributes, (UBYTE *)entry +
                AROS_LE2WORD(entry->data.resident.value_offset) + STDINFO_FILE_ATTRIBUTES, sizeof(ULONG));
            file_attributes = AROS_LE2LONG(file_attributes);
            have_info = TRUE;
        }
        if (type == AT_DATA && entry->attrname_length == 0) {
            if (data)
                return ERROR_NOT_IMPLEMENTED;
            data = entry;
        }
        entry = (struct MFTAttr *)((UBYTE *)entry + AROS_LE2LONG(entry->length));
    }

    if ((UBYTE *)entry >= end || end - (UBYTE *)entry < sizeof(ULONG) ||
        !have_info || !data || data->residentflag != ATTR_NONRESIDENT_FORM ||
        AROS_LE2WORD(data->attrflags) != 0 ||
        AROS_LE2QUAD(data->data.non_resident.lowest_vcn) != 0 ||
        (file_attributes & (ATTR_SYSTEM | ATTR_DOSDIRECTORY | ATTR_DEVICE |
            ATTR_SPARSE | ATTR_REPARSE | ATTR_COMPRESSED | ATTR_OFFLINE | ATTR_ENCRYPTED)))
        return ERROR_NOT_IMPLEMENTED;
    if (file_attributes & ATTR_READ_ONLY)
        return ERROR_WRITE_PROTECTED;

    size = AROS_LE2QUAD(data->data.non_resident.data_size);
    initialized = AROS_LE2QUAD(data->data.non_resident.valid_size);
    allocated = AROS_LE2QUAD(data->data.non_resident.allocated_size);
    if (initialized > size || size > allocated || pos > initialized || bytes > initialized - pos)
        return ERROR_SEEK_ERROR;

    run.mappingpair = (UBYTE *)data + AROS_LE2WORD(data->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)data + AROS_LE2LONG(data->length);
    clusters = volume->total_sectors / volume->cluster_sectors;
    if (ReadNTFSRunList(&run) != 0 || (run.flags & RLEFLAG_SPARSE) ||
        run.mappingpair >= run.mappingend || *run.mappingpair != 0 ||
        run.curr_lcn == 0 || run.curr_lcn >= clusters ||
        run.next_vcn > clusters - run.curr_lcn ||
        run.next_vcn - 1 != AROS_LE2QUAD(data->data.non_resident.highest_vcn) ||
        allocated != run.next_vcn * volume->clustersize)
        return ERROR_NOT_IMPLEMENTED;

    sector = run.curr_lcn * volume->cluster_sectors + (pos >> SECTORSIZE_SHIFT);
    return Cache_Overwrite(volume->cache, sector, pos & (volume->sectorsize - 1),
                           src, bytes, written);
}

/* Match the entire home page against the initialized first $MFT run.
 * The reserved records used for pre-replay mount checks lie before it.
 */
static BOOL TimestampMFTPage(struct FSData *volume, UQUAD sector)
{
    struct NTFSMFTAttr *at = &volume->mft.attr;
    struct MFTAttr *data = at->attr_cur;
    struct NTFSRunLstEntry run = {0};
    UQUAD position, initialized, length;

    if ((sector & (NTFS_JOURNAL_SECTORS - 1)) ||
        sector < volume->mft_start || sector >= volume->total_sectors ||
        sector - volume->mft_start < (UQUAD)MFT_FIRST_USER_RECORD * volume->mft_size ||
        NTFS_JOURNAL_SECTORS > volume->total_sectors - sector ||
        (at->flags & AF_ALST) || !NTFSAttributeFits(at, data) ||
        AROS_LE2LONG(data->type) != AT_DATA || data->residentflag != ATTR_NONRESIDENT_FORM ||
        data->attrname_length || data->attrflags || data->data.non_resident.lowest_vcn)
        return FALSE;

    position = (sector - volume->mft_start) << SECTORSIZE_SHIFT;
    initialized = AROS_LE2QUAD(data->data.non_resident.valid_size);
    if (position >= initialized || NTFS_JOURNAL_BYTES > initialized - position)
        return FALSE;

    run.mappingpair = (UBYTE *)data + AROS_LE2WORD(data->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)data + AROS_LE2LONG(data->length);
    if (ReadNTFSRunList(&run) || (run.flags & RLEFLAG_SPARSE) ||
        run.curr_lcn != volume->mft_start / volume->cluster_sectors ||
        run.next_vcn > volume->total_sectors / volume->cluster_sectors - run.curr_lcn)
        return FALSE;
    length = run.next_vcn * volume->clustersize;
    return position < length && NTFS_JOURNAL_BYTES <= length - position;
}

struct JournalRun {
    UQUAD sector;
    UQUAD sectors;
    UQUAD size;
};

/* Journal targets must resolve entirely within a stable base record. */
static struct MFTAttr *JournalAttribute(struct NTFSMFTEntry *mft, ULONG type, const char *name)
{
    const struct MFTRecordEntry *record = (const struct MFTRecordEntry *)mft->buf;
    struct NTFSMFTAttr at;
    struct MFTAttr *selected = NULL;
    UBYTE *pos, *end;
    ULONG chars = strlen(name);

    INIT_MFTATTRIB(&at, mft);
    pos = (UBYTE *)at.attr_nxt;
    end = mft->buf + AROS_LE2LONG(record->bytes_in_use);
    while (pos < end && end - pos >= sizeof(ULONG)) {
        struct MFTAttr *attr = (struct MFTAttr *)pos;
        ULONG attr_type = AROS_LE2LONG(attr->type), i;

        if (attr_type == 0xffffffffUL)
            break;
        if (!NTFSAttributeFits(&at, attr) || attr_type == AT_ATTRIBUTE_LIST)
            return NULL;

        if (attr_type == type && attr->attrname_length == chars) {
            for (i = 0; i < chars; ++i)
                if (NTFSGet16(pos + AROS_LE2WORD(attr->attrname_offset) + 2 * i) != (UBYTE)name[i])
                    break;
            if (i == chars) {
                if (selected)
                    return NULL;
                selected = attr;
            }
        }
        pos += AROS_LE2LONG(attr->length);
    }
    return pos < end && end - pos >= sizeof(ULONG) && selected && !selected->attrflags
        ? selected : NULL;
}

/* NTFS allows a named data stream on both files and directories. Keep
 * the exact DOS mask there because NTFS read-only combines write and delete.
 */
#define DOS_PROTECTION_STREAM "AROS.Protection"
#define DOS_PROTECTION_NAME_LENGTH (sizeof(DOS_PROTECTION_STREAM) - 1)
#define DOS_PROTECTION_VALUE_OFFSET ((24 + 2 * DOS_PROTECTION_NAME_LENGTH + 7u) & ~7u)
#define DOS_PROTECTION_ATTRIBUTE_BYTES ((DOS_PROTECTION_VALUE_OFFSET + sizeof(ULONG) + 7u) & ~7u)

/* DOS ownership is independent of the NTFS security descriptor. The
 * resident value contains the packed UID/GID, followed by the comment.
 */
#define DOS_METADATA_STREAM "AROS.Metadata"
#define DOS_COMMENT_LIMIT (MAXCOMMENTLENGTH - 1u)

static const struct MFTAttr *MetadataAttribute(struct NTFSMFTEntry *entry)
{
    const struct MFTAttr *attr = JournalAttribute(entry, AT_DATA, DOS_METADATA_STREAM);
    ULONG length;

    if (!attr || attr->residentflag != ATTR_RESIDENT_FORM)
        return NULL;
    length = AROS_LE2LONG(attr->data.resident.value_length);
    if (length < sizeof(ULONG) || length > sizeof(ULONG) + DOS_COMMENT_LIMIT ||
        memchr((const UBYTE *)attr + AROS_LE2WORD(attr->data.resident.value_offset) + sizeof(ULONG),
               0, length - sizeof(ULONG)))
        return NULL;
    return attr;
}

void ReadDOSMetadata(struct NTFSMFTEntry *entry, struct FileInfoBlock *fib)
{
    const struct MFTAttr *attr;
    const UBYTE *value;
    ULONG owner, length;

    if (!entry || !entry->buf ||
        !ValidateMFTRecord((struct MFTRecordEntry *)entry->buf, entry->data->mft_size << SECTORSIZE_SHIFT))
        return;
    attr = MetadataAttribute(entry);
    if (!attr)
        return;
    value = (const UBYTE *)attr + AROS_LE2WORD(attr->data.resident.value_offset);
    owner = NTFSGet32(value);
    length = AROS_LE2LONG(attr->data.resident.value_length) - sizeof(ULONG);
    fib->fib_OwnerUID = owner >> 16;
    fib->fib_OwnerGID = owner & 0xffff;
    fib->fib_Comment[0] = length;
    memcpy(fib->fib_Comment + 1, value + sizeof(ULONG), length);
}

static struct MFTAttr *ProtectionAttribute(struct NTFSMFTEntry *entry)
{
    struct MFTAttr *attr = JournalAttribute(entry, AT_DATA, DOS_PROTECTION_STREAM);

    return attr && attr->residentflag == ATTR_RESIDENT_FORM &&
        AROS_LE2LONG(attr->data.resident.value_length) == sizeof(ULONG) ? attr : NULL;
}

ULONG NTFSProtection(struct NTFSMFTEntry *entry, ULONG attributes)
{
    const struct MFTAttr *attr;

    if (entry && entry->buf && ValidateMFTRecord((struct MFTRecordEntry *)entry->buf,
                                               entry->data->mft_size << SECTORSIZE_SHIFT)) {
        attr = ProtectionAttribute(entry);
        if (attr)
            return NTFSGet32((const UBYTE *)attr + AROS_LE2WORD(attr->data.resident.value_offset));
    }
    return ((attributes & ATTR_READ_ONLY) ? FIBF_DELETE | FIBF_WRITE : 0) |
        ((attributes & ATTR_ARCHIVE) ? FIBF_ARCHIVE : 0);
}

/* Resolve an initialized, contiguous base stream from a stable MFT record. */
static BOOL JournalRun(struct NTFSMFTEntry *mft, ULONG type, const char *name,
                       struct JournalRun *result)
{
    struct FSData *volume = mft->data;
    struct MFTAttr *selected = JournalAttribute(mft, type, name);
    struct NTFSRunLstEntry run = {0};

    if (!selected || selected->residentflag != ATTR_NONRESIDENT_FORM ||
        selected->data.non_resident.lowest_vcn)
        return FALSE;
    run.mappingpair = (UBYTE *)selected + AROS_LE2WORD(selected->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)selected + AROS_LE2LONG(selected->length);
    if (ReadNTFSRunList(&run) || (run.flags & RLEFLAG_SPARSE) ||
        run.mappingpair >= run.mappingend || *run.mappingpair ||
        run.curr_lcn >= volume->total_sectors / volume->cluster_sectors ||
        run.next_vcn > volume->total_sectors / volume->cluster_sectors - run.curr_lcn ||
        run.next_vcn - 1 != AROS_LE2QUAD(selected->data.non_resident.highest_vcn) ||
        run.next_vcn * volume->clustersize != AROS_LE2QUAD(selected->data.non_resident.allocated_size))
        return FALSE;
    result->size = AROS_LE2QUAD(selected->data.non_resident.valid_size);
    result->sector = run.curr_lcn * volume->cluster_sectors;
    result->sectors = run.next_vcn * volume->cluster_sectors;
    return result->size && result->size == AROS_LE2QUAD(selected->data.non_resident.data_size) &&
        result->size <= result->sectors << SECTORSIZE_SHIFT;
}

/* The formatter publishes exactly one live leaf at VCN zero. */
static BOOL JournalRootIndex(struct NTFSMFTEntry *mft)
{
    struct MFTAttr *root = JournalAttribute(mft, AT_INDEX_ROOT, "$I30");
    struct MFTAttr *bitmap = JournalAttribute(mft, AT_BITMAP, "$I30");
    const UBYTE *value, *header, *entry;
    ULONG size, first, used, allocated, i;

    if (!root || root->residentflag != ATTR_RESIDENT_FORM ||
        !bitmap || bitmap->residentflag != ATTR_RESIDENT_FORM)
        return FALSE;

    value = (const UBYTE *)root + AROS_LE2WORD(root->data.resident.value_offset);
    size = AROS_LE2LONG(root->data.resident.value_length);
    if (size < 56 || NTFSGet32(value) != AT_FILENAME || NTFSGet32(value + 4) != 1 ||
        NTFSGet32(value + 8) != NTFS_JOURNAL_BYTES || value[12] != 1)
        return FALSE;
    header = value + 16;
    first = NTFSGet32(header);
    used = NTFSGet32(header + 4);
    allocated = NTFSGet32(header + 8);
    if (header[12] != 1 || first < 16 || (first & 7) || first > used ||
        used - first != 24 || used > allocated || allocated > size - 16)
        return FALSE;
    entry = header + first;
    if (NTFSGet16(entry + 8) != 24 || NTFSGet16(entry + 10) ||
        NTFSGet16(entry + 12) != (INDEX_ENTRY_NODE | INDEX_ENTRY_END) ||
        NTFSGet64(entry + 16))
        return FALSE;

    value = (const UBYTE *)bitmap + AROS_LE2WORD(bitmap->data.resident.value_offset);
    size = AROS_LE2LONG(bitmap->data.resident.value_length);
    if (!size || value[0] != 1)
        return FALSE;
    for (i = 1; i < size; ++i)
        if (value[i])
            return FALSE;
    return TRUE;
}

static BOOL JournalRecordRun(struct FSData *volume, ULONG number, ULONG type,
                             const char *name, struct JournalRun *result)
{
    struct NTFSMFTEntry entry = { .data = volume, .mftrec_no = number };
    BOOL ok = FALSE;

    if (!InitMFTEntry(&entry, number))
        ok = (number != MFT_REC_ROOT || JournalRootIndex(&entry)) &&
            JournalRun(&entry, type, name, result);
    FreeMFTAttrib(&entry.attr);
    if (entry.buf)
        FreeMem(entry.buf, volume->mft_size << SECTORSIZE_SHIFT);
    return ok;
}

BOOL JournalHomePages(struct FSData *volume, UQUAD mft_home)
{
    struct JournalRun mft, mirror, index = {0}, mft_bitmap, volume_bitmap;
    UQUAD homes[JOURNAL_PAGES];
    ULONG i, j;

    if (!TimestampMFTPage(volume, mft_home))
        return FALSE;
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS) {
        volume->journal_home[JOURNAL_MFT] = mft_home;
        return TRUE;
    }
    if (volume->idx_size != NTFS_JOURNAL_SECTORS ||
        !JournalRun(&volume->mft, AT_DATA, "", &mft) || mft.sector != volume->mft_start ||
        !JournalRun(&volume->mft, AT_BITMAP, "", &mft_bitmap) ||
        mft_bitmap.size < ((mft.size >> 10) + 7) / 8 || mft_bitmap.sectors != NTFS_JOURNAL_SECTORS ||
        !JournalRecordRun(volume, MFT_REC_MFTMIRR, AT_DATA, "", &mirror) ||
        mirror.size != NTFS_JOURNAL_BYTES ||
        !JournalRecordRun(volume, MFT_REC_BITMAP, AT_DATA, "", &volume_bitmap) ||
        volume_bitmap.size < (volume->total_sectors / volume->cluster_sectors + 7) / 8)
        return FALSE;

    if (!JournalRecordRun(volume, MFT_REC_ROOT, AT_INDEX_ALLOCATION, "$I30", &index) ||
        index.size != NTFS_JOURNAL_BYTES || index.sectors != NTFS_JOURNAL_SECTORS) {
        if (volume->journal_units != NTFS_JOURNAL_UNITS)
            return FALSE;
        memset(&index, 0, sizeof(index));
    }

    /* The fixed streams must be distinct, and beyond the boot file. */
    {
        const struct JournalRun runs[] = {mft, mirror, index, mft_bitmap, volume_bitmap};

        for (i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
            if (!runs[i].sectors)
                continue;
            if (runs[i].sector < 2 * NTFS_JOURNAL_SECTORS)
                return FALSE;
            for (j = 0; j < i; ++j)
                if (runs[i].sector < runs[j].sector + runs[j].sectors &&
                    runs[j].sector < runs[i].sector + runs[i].sectors)
                    return FALSE;
        }
    }
    homes[JOURNAL_MFT] = mft_home;
    homes[JOURNAL_ROOT_INDEX] = index.sector;
    homes[JOURNAL_MFT_BITMAP] = mft_bitmap.sector;
    homes[JOURNAL_VOLUME_BITMAP] = volume_bitmap.sector;
    if (volume->journal_units == NTFS_JOURNAL_UNITS) {
        static const struct {
            ULONG number;
            const char *name;
        } system[] = {
            { MFT_REC_LOGFILE, "" }, { MFT_REC_ATTRDEF, "" },
            { MFT_REC_SECURE, "$SDS" }, { MFT_REC_UPCASE, "" }
        };
        struct JournalRun streams[sizeof(system) / sizeof(system[0])];
        UQUAD end = volume_bitmap.sector + volume_bitmap.sectors;
        UQUAD reserved = 0;

        for (i = 0; i < sizeof(system) / sizeof(system[0]); ++i) {
            struct JournalRun *stream = &streams[i];

            if (!JournalRecordRun(volume, system[i].number, AT_DATA, system[i].name, stream))
                return FALSE;
            if (stream->sector + stream->sectors > end)
                end = stream->sector + stream->sectors;
            if (system[i].number == MFT_REC_ATTRDEF)
                reserved = stream->sector + stream->sectors;
        }
        if (reserved && reserved < volume->total_sectors / NTFS_JOURNAL_SECTORS * NTFS_JOURNAL_SECTORS) {
            const struct JournalRun fixed[] = {mft, mirror, mft_bitmap, volume_bitmap};

            for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); ++i)
                if (reserved >= fixed[i].sector && reserved < fixed[i].sector + fixed[i].sectors)
                    break;
            if (i == sizeof(fixed) / sizeof(fixed[0])) {
                for (i = 0; i < sizeof(streams) / sizeof(streams[0]); ++i)
                    if (reserved >= streams[i].sector && reserved < streams[i].sector + streams[i].sectors)
                        break;
                if (i == sizeof(streams) / sizeof(streams[0]))
                    volume->journal_root_reserved = reserved;
            }
        }
        if (mft.sector + mft.sectors > end)
            end = mft.sector + mft.sectors;
        if (mft_bitmap.sector + mft_bitmap.sectors > end)
            end = mft_bitmap.sector + mft_bitmap.sectors;
        volume->journal_data_first = end / NTFS_JOURNAL_SECTORS;
        volume->journal_mirror = mirror.sector / NTFS_JOURNAL_SECTORS;

        /* Mount-time metadata lies outside the writable part of the MFT. */
        volume->journal_limit[JOURNAL_MFT] = mft.sector +
            mft.size / NTFS_JOURNAL_BYTES * NTFS_JOURNAL_SECTORS;
        volume->journal_limit[JOURNAL_ROOT_INDEX] = index.sector + index.sectors;
        volume->journal_limit[JOURNAL_MFT_BITMAP] = mft_bitmap.sector + mft_bitmap.sectors;
        volume->journal_limit[JOURNAL_VOLUME_BITMAP] = volume_bitmap.sector + volume_bitmap.sectors;
    }
    memcpy(volume->journal_home, homes, sizeof(homes));
    return TRUE;
}

/* Resolve the VCN against the directory that owns the index block. The
 * stream and its bitmap must already be live in that directory record.
 */
BOOL JournalIndexSector(struct FSData *volume, ULONG directory, UQUAD vcn,
                         UQUAD *sector, UQUAD *reference)
{
    struct NTFSMFTEntry record = { .data = volume, .mftrec_no = directory };
    struct MFTAttr *allocation, *bitmap;
    struct NTFSRunLstEntry run = {0};
    struct NTFSMFTAttr at = {0};
    const UBYTE *value;
    UQUAD limit, blocks, bitmap_size;
    UBYTE bit = 0;
    BOOL ok = FALSE;

    if (directory != MFT_REC_ROOT && directory < MFT_FIRST_USER_RECORD)
        return FALSE;
    if (directory >= (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size ||
        InitMFTEntry(&record, directory))
        goto done;
    if (!NTFSGet16(record.buf + 16) ||
        NTFSGet16(record.buf + 22) != (FILERECORD_SEGMENT_IN_USE | FILERECORD_NAME_INDEX_PRESENT))
        goto done;
    allocation = JournalAttribute(&record, AT_INDEX_ALLOCATION, "$I30");
    bitmap = JournalAttribute(&record, AT_BITMAP, "$I30");
    if (!allocation || allocation->residentflag != ATTR_NONRESIDENT_FORM ||
        allocation->data.non_resident.lowest_vcn || !bitmap)
        goto done;
    blocks = AROS_LE2QUAD(allocation->data.non_resident.valid_size);
    limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;
    if ((blocks & (NTFS_JOURNAL_BYTES - 1)) || blocks != AROS_LE2QUAD(allocation->data.non_resident.data_size))
        goto done;
    blocks /= NTFS_JOURNAL_BYTES;
    if (blocks > limit || vcn >= blocks)
        goto done;
    if (bitmap->residentflag == ATTR_RESIDENT_FORM) {
        bitmap_size = AROS_LE2LONG(bitmap->data.resident.value_length);
        if (vcn / 8 >= bitmap_size)
            goto done;
        value = (const UBYTE *)bitmap + AROS_LE2WORD(bitmap->data.resident.value_offset);
        bit = value[vcn / 8];
    } else {
        bitmap_size = AROS_LE2QUAD(bitmap->data.non_resident.valid_size);
        if (vcn / 8 >= bitmap_size)
            goto done;
        INIT_MFTATTRIB(&at, &record);
        if (ReadMFTAttribData(&at, bitmap, &bit, vcn / 8, 1, 0))
            goto done;
    }
    if (!(bit & (1u << (vcn % 8))))
        goto done;

    run.mappingpair = (UBYTE *)allocation + AROS_LE2WORD(allocation->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)allocation + AROS_LE2LONG(allocation->length);
    while (run.mappingpair < run.mappingend && *run.mappingpair) {
        UQUAD lcn;

        if (ReadNTFSRunList(&run) || (run.flags & RLEFLAG_SPARSE) ||
            run.curr_lcn >= limit || run.next_vcn - run.curr_vcn > limit - run.curr_lcn)
            goto done;
        if (vcn >= run.next_vcn)
            continue;
        lcn = run.curr_lcn + vcn - run.curr_vcn;
        *sector = lcn * NTFS_JOURNAL_SECTORS;
        if (*sector == volume->journal_root_reserved && directory != MFT_REC_ROOT)
            goto done;
        if (reference)
            *reference = ((UQUAD)NTFSGet16(record.buf + 16) << 48) | directory;
        ok = JournalPageFits(volume, JOURNAL_INDEX_BLOCK, *sector);
        break;
    }

done:
    FreeMFTAttrib(&at);
    FreeMFTAttrib(&record.attr);
    if (record.buf)
        FreeMem(record.buf, volume->mft_size << SECTORSIZE_SHIFT);
    return ok;
}

#define NTFS_FILE_NAME_FIXED 66u
#define NTFS_FILE_NAME_MODIFIED 16u

struct TimestampFields {
    ULONG standard;
    ULONG name;
    ULONG name_size;
};

static LONG FindTimestamp(struct NTFSMFTEntry *mft, BOOL multi, struct TimestampFields *fields)
{
    struct MFTRecordEntry *record = (struct MFTRecordEntry *)mft->buf;
    struct NTFSMFTAttr at;
    UBYTE *end, *pos;
    UBYTE *info = NULL;
    ULONG attributes;

    if (!ValidateMFTRecord(record, mft->data->mft_size << SECTORSIZE_SHIFT) ||
        AROS_LE2WORD(record->flags) != FILERECORD_SEGMENT_IN_USE ||
        mft->indexed_sequence == 0 ||
        mft->indexed_sequence != AROS_LE2WORD(record->sequence_number) ||
        AROS_LE2WORD(record->link_count) != 1 ||
        record->base_mft_record.seg_low || record->base_mft_record.seg_high ||
        record->base_mft_record.seg_sn)
        return ERROR_NOT_IMPLEMENTED;

    INIT_MFTATTRIB(&at, mft);
    pos = (UBYTE *)at.attr_nxt;
    end = mft->buf + AROS_LE2LONG(record->bytes_in_use);
    while (pos < end && end - pos >= sizeof(ULONG)) {
        struct MFTAttr *entry = (struct MFTAttr *)pos;
        ULONG type = AROS_LE2LONG(entry->type);
        if (type == 0xffffffffUL) {
            if (!info)
                break;
            memcpy(&attributes, info + STDINFO_FILE_ATTRIBUTES, sizeof(attributes));
            attributes = AROS_LE2LONG(attributes);
            if (attributes & (ATTR_SYSTEM | ATTR_DOSDIRECTORY | ATTR_DEVICE |
                ATTR_SPARSE | ATTR_REPARSE | ATTR_COMPRESSED | ATTR_OFFLINE | ATTR_ENCRYPTED))
                return ERROR_NOT_IMPLEMENTED;
            fields->standard = info - mft->buf + STDINFO_MODIFIED_TIME;
            if ((!multi || fields->name_size) &&
                fields->standard + sizeof(UQUAD) <= AROS_LE2LONG(record->bytes_in_use))
                return 0;
            break;
        }
        if (!NTFSAttributeFits(&at, entry) || type == AT_ATTRIBUTE_LIST ||
            type == AT_REPARSE_POINT)
            break;
        if (type == AT_STANDARD_INFORMATION) {
            if (info || entry->residentflag != ATTR_RESIDENT_FORM ||
                entry->attrname_length || entry->attrflags ||
                AROS_LE2LONG(entry->data.resident.value_length) < STDINFO_FILE_ATTRIBUTES + sizeof(ULONG))
                break;
            info = pos + AROS_LE2WORD(entry->data.resident.value_offset);
        } else if (multi && type == AT_FILENAME) {
            ULONG size = AROS_LE2LONG(entry->data.resident.value_length);
            const UBYTE *value;

            if (fields->name_size || entry->residentflag != ATTR_RESIDENT_FORM ||
                entry->attrname_length || entry->attrflags || size < NTFS_FILE_NAME_FIXED)
                break;
            value = pos + AROS_LE2WORD(entry->data.resident.value_offset);
            if (!value[64] || size != NTFS_FILE_NAME_FIXED + 2u * value[64] ||
                value[65] == 2 || value[65] > 3)
                break;
            fields->name = value - mft->buf;
            fields->name_size = size;
        }
        pos += AROS_LE2LONG(entry->length);
    }
    return ERROR_NOT_IMPLEMENTED;
}

static BOOL ValidIndexNode(const UBYTE *header, ULONG available, ULONG minimum)
{
    ULONG first = NTFSGet32(header), used = NTFSGet32(header + 4);
    ULONG allocated = NTFSGet32(header + 8);

    return header[12] <= 1 && first >= minimum && !(first & 7) &&
        first < used && used <= allocated && allocated <= available;
}

/* Match a live entry by full file reference and the FILE_NAME key. */
static UBYTE *IndexFileName(UBYTE *header, const UBYTE *name, ULONG name_size, UQUAD reference)
{
    UBYTE *found = NULL;
    ULONG pos = NTFSGet32(header), used = NTFSGet32(header + 4);
    ULONG child_bytes = header[12] ? 8 : 0, minimum = 16 + child_bytes;

    while (used - pos >= minimum) {
        UBYTE *entry = header + pos, *key = entry + 16;
        ULONG length = NTFSGet16(entry + 8), key_size = NTFSGet16(entry + 10);
        ULONG flags = NTFSGet16(entry + 12);

        if (length < minimum || (length & 7) || length > used - pos ||
            (flags & ~3u) || (flags & INDEX_ENTRY_NODE) != header[12])
            return NULL;
        if (flags & INDEX_ENTRY_END)
            return length == minimum && !key_size && length == used - pos ? found : NULL;
        if (key_size < NTFS_FILE_NAME_FIXED || key_size > length - minimum ||
            key_size != NTFS_FILE_NAME_FIXED + 2u * key[64])
            return NULL;
        if (NTFSGet64(entry) == reference) {
            if (found || key_size != name_size || memcmp(key, name, sizeof(UQUAD)) ||
                memcmp(key + 64, name + 64, name_size - 64))
                return NULL;
            found = key;
        }
        pos += length;
    }
    return NULL;
}

static BOOL ValidIndexBlock(const UBYTE *index, UQUAD vcn)
{
    ULONG fixup_end = NTFSGet16(index + 4) + 2 * NTFSGet16(index + 6);
    ULONG minimum = fixup_end > 40 ? fixup_end - 24 : 16;

    return NTFSGet64(index + 16) == vcn && ValidIndexNode(index + 24, NTFS_JOURNAL_BYTES - 24, minimum);
}

static void RefreshTimestampLocks(struct NTFSMFTEntry *mft, const UBYTE *record, ULONG bytes)
{
    struct GlobalLock *global_lock;

    ForeachNode(&mft->data->info->locks, global_lock) {
        struct MinNode *node;
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);
            struct NTFSMFTEntry *entry = peer->entry ? peer->entry->entry : NULL;
            if (entry && entry->buf && entry->mftrec_no == mft->mftrec_no &&
                entry->indexed_sequence == mft->indexed_sequence)
                memcpy(entry->buf, record, bytes);
            if (peer->dir->ioh.mft.mftrec_no == mft->mftrec_no)
                peer->dir->index_stale = TRUE;
        }
    }
}

struct WriteIndex {
    struct JournalImages *image;
    UBYTE *record;
    UBYTE *header;
    UQUAD reference;
    ULONG offset;
    ULONG bytes;
    BOOL resize;
};

static LONG ReadResidentWriteIndex(struct FSData *volume, UQUAD directory, UBYTE *scratch,
                                   struct WriteIndex *index, struct JournalImages *image, BOOL resize)
{
    struct NTFSMFTEntry entry = { .data = volume, .mftrec_no = directory, .buf = scratch };
    const struct MFTAttr *attribute;
    UBYTE *value;
    ULONG used, length, value_offset;
    UQUAD sector;

    index->record = scratch;
    index->image = image;
    index->bytes = volume->mft_size << SECTORSIZE_SHIFT;
    index->resize = resize;
    if (volume->journal_units != NTFS_JOURNAL_UNITS ||
        directory >= (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    sector = volume->mft_start + directory * volume->mft_size;
    image->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    image->kind = directory == MFT_REC_ROOT ? JOURNAL_ROOT_RECORD : JOURNAL_MFT;
    image->directory = 0;
    if (!JournalPageFits(volume, image->kind, image->sector) ||
        sector - image->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    index->offset = (sector - image->sector) << SECTORSIZE_SHIFT;
    if (AccessJournalBlock(volume, FALSE, image->sector, image->before))
        return ERROR_UNKNOWN;
    memcpy(scratch, image->before + index->offset, index->bytes);
    if (NTFSRestoreRecord(scratch, index->bytes, "FILE") ||
        !ValidateMFTRecord((struct MFTRecordEntry *)scratch, index->bytes) ||
        NTFSGet16(scratch + 22) != (FILERECORD_SEGMENT_IN_USE | FILERECORD_NAME_INDEX_PRESENT) ||
        !NTFSGet16(scratch + 16) || NTFSGet16(scratch + 18) != 1 || NTFSGet64(scratch + 32) ||
        NTFSGet32(scratch + 44) != directory)
        return ERROR_OBJECT_WRONG_TYPE;

    attribute = JournalAttribute(&entry, AT_INDEX_ROOT, "$I30");
    if (!attribute || attribute->residentflag != ATTR_RESIDENT_FORM)
        return ERROR_NOT_IMPLEMENTED;
    used = NTFSGet32(scratch + 24);
    length = AROS_LE2LONG(attribute->data.resident.value_length);
    value_offset = AROS_LE2WORD(attribute->data.resident.value_offset);
    value = (UBYTE *)attribute + value_offset;
    if (value_offset != 32 || length < 48 || (length & 7) ||
        NTFSGet32(value) != AT_FILENAME || NTFSGet32(value + 4) != 1 ||
        NTFSGet32(value + 8) != NTFS_JOURNAL_BYTES || value[12] != 1 ||
        !ValidIndexNode(value + 16, length - 16, 16))
        return ERROR_NOT_IMPLEMENTED;
    if (resize && (value[28] || (UBYTE *)attribute + AROS_LE2LONG(attribute->length) + 8 != scratch + used ||
                   NTFSGet32(scratch + used - 8) != 0xffffffffUL))
        return ERROR_NOT_IMPLEMENTED;
    index->reference = ((UQUAD)NTFSGet16(scratch + 16) << 48) | directory;
    index->header = value + 16;
    return 0;
}

static LONG ReadWriteIndex(struct FSData *volume, UQUAD directory, UBYTE *scratch,
                           struct WriteIndex *index, struct JournalImages *image)
{
    struct NTFSMFTEntry root = { .data = volume, .mftrec_no = MFT_REC_ROOT };
    LONG err;

    if (directory != MFT_REC_ROOT)
        return ReadResidentWriteIndex(volume, directory, scratch, index, image, TRUE);
    image->kind = JOURNAL_ROOT_INDEX;
    image->directory = 0;
    image->sector = volume->journal_home[JOURNAL_ROOT_INDEX];
    if (!image->sector)
        return ERROR_NOT_IMPLEMENTED;

    err = InitMFTEntry(&root, MFT_REC_ROOT);
    if (!err)
        index->reference = ((UQUAD)NTFSGet16(root.buf + 16) << 48) | MFT_REC_ROOT;
    FreeMFTAttrib(&root.attr);
    if (root.buf)
        FreeMem(root.buf, volume->mft_size << SECTORSIZE_SHIFT);
    if (err)
        return err;

    index->record = scratch;
    index->image = image;
    if (AccessJournalBlock(volume, FALSE, image->sector, image->before))
        return ERROR_UNKNOWN;
    memcpy(scratch, image->before, NTFS_JOURNAL_BYTES);
    if (NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX") ||
        !ValidIndexBlock(scratch, 0) || scratch[24 + 12])
        return ERROR_OBJECT_WRONG_TYPE;
    index->header = scratch + 24;
    return 0;
}

static LONG ReadWriteIndexKey(struct ExtFileLock *lock, struct NTFSMFTEntry *entry,
                              UBYTE *scratch, struct WriteIndex *index, struct JournalImages *image)
{
    struct FSData *volume = lock->data;
    ULONG directory = lock->gl->dir_cluster / volume->mft_size;
    UQUAD vcn = entry->index_vcn;

    if (volume->journal_units != NTFS_JOURNAL_UNITS ||
        (directory == MFT_REC_ROOT && vcn == 0 && volume->journal_home[JOURNAL_ROOT_INDEX]))
        return ReadWriteIndex(volume, directory, scratch, index, image);
    if (vcn == ~(UQUAD)0)
        return ReadResidentWriteIndex(volume, directory, scratch, index, image, FALSE);
    if (!JournalIndexSector(volume, directory, vcn, &image->sector, &index->reference))
        return ERROR_NOT_IMPLEMENTED;
    image->kind = JOURNAL_INDEX_BLOCK;
    image->directory = directory;
    index->record = scratch;
    index->image = image;
    if (AccessDisk(volume, FALSE, image->sector, NTFS_JOURNAL_SECTORS, image->before))
        return ERROR_UNKNOWN;
    memcpy(scratch, image->before, NTFS_JOURNAL_BYTES);
    if (NTFSRestoreRecord(scratch, NTFS_JOURNAL_BYTES, "INDX") || !ValidIndexBlock(scratch, vcn))
        return ERROR_OBJECT_WRONG_TYPE;
    index->header = scratch + 24;
    return 0;
}

static ULONG WriteIndexCapacity(const struct WriteIndex *index)
{
    if (index->image->kind == JOURNAL_ROOT_INDEX)
        return NTFSGet32(index->header + 8);
    return ((index->record + index->bytes - 8) - index->header) & ~7u;
}

/* Merge two records on the same home page into one journal image. */
static LONG StoreWriteIndex(struct WriteIndex *index, struct JournalImages *images,
                            ULONG used, ULONG *mask)
{
    struct JournalImages *image = index->image;
    ULONG slot = image - images;
    UBYTE *target;
    LONG err;

    if (image->kind == JOURNAL_ROOT_INDEX || image->kind == JOURNAL_INDEX_BLOCK)
        err = NTFSProtectRecord(index->record, image->after, NTFS_JOURNAL_BYTES, "INDX");
    else {
        ULONG earlier;

        if (index->resize) {
            UBYTE *attribute = index->header - 48, *end = index->header + used;
            ULONG previous_end = NTFSGet32(index->record + 24);
            ULONG next_end = end + 8 - index->record;

            NTFSPut32(index->header + 8, used);
            NTFSPut32(attribute + 4, end - attribute);
            NTFSPut32(attribute + 16, 16 + used);
            NTFSPut32(index->record + 24, next_end);
            memset(end, 0, previous_end > next_end ? previous_end - (end - index->record) : 8);
            NTFSPut32(end, 0xffffffffUL);
        }
        for (earlier = 0; earlier < slot; ++earlier)
            if ((earlier == JOURNAL_MFT || (*mask & (1u << earlier))) &&
                images[earlier].sector == image->sector)
                break;
        if (earlier == slot)
            memcpy(image->after, image->before, NTFS_JOURNAL_BYTES);
        slot = earlier;
        target = images[slot].after + index->offset;
        err = NTFSProtectRecord(index->record, target, index->bytes, "FILE");
    }
    if (!err)
        *mask |= 1u << slot;
    return err;
}

LONG SetMFTDate(struct ExtFileLock *lock, const struct DateStamp *date, BOOL *changed)
{
    struct NTFSMFTEntry *mft = lock->entry->entry;
    struct FSData *volume = mft->data;
    struct JournalImages images[JOURNAL_PAGES] = {0};
    struct TimestampFields fields = {0};
    struct WriteIndex directory;
    BOOL multi = volume->journal_units >= NTFS_JOURNAL_V4_UNITS;
    UQUAD sector = volume->mft_start + (UQUAD)mft->mftrec_no * volume->mft_size;
    UQUAD home = volume->journal_home[JOURNAL_MFT], time;
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT, mask = 0;
    UBYTE *storage, *decoded, *record;
    LONG err;

    if (!DateStampToNTFS(date, &time))
        return ERROR_BAD_NUMBER;
    if (volume->journal_units == NTFS_JOURNAL_UNITS) {
        home = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
        if (!JournalPageFits(volume, JOURNAL_MFT, home))
            return ERROR_NOT_IMPLEMENTED;
    }
    if (mft->mftrec_no < MFT_FIRST_USER_RECORD || sector < home ||
        sector - home > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    err = FindTimestamp(mft, multi, &fields);
    if (err)
        return err;

    storage = AllocVec((multi ? 5 : 2) * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    images[JOURNAL_MFT].sector = home;
    images[JOURNAL_MFT].kind = JOURNAL_MFT;
    images[JOURNAL_MFT].before = storage;
    images[JOURNAL_MFT].after = storage + NTFS_JOURNAL_BYTES;
    decoded = storage + 2 * NTFS_JOURNAL_BYTES;
    record = images[JOURNAL_MFT].after + ((sector - home) << SECTORSIZE_SHIFT);
    err = ERROR_UNKNOWN;

    if (AccessJournalBlock(volume, FALSE, home, images[JOURNAL_MFT].before))
        goto done;
    memcpy(images[JOURNAL_MFT].after, storage, NTFS_JOURNAL_BYTES);
    memcpy(decoded, record, bytes);
    if (NTFSRestoreRecord(decoded, bytes, "FILE") || memcmp(decoded, mft->buf, bytes))
        goto done;

    if (multi) {
        UBYTE *index = decoded + bytes + 2 * NTFS_JOURNAL_BYTES;
        UBYTE *field;
        UQUAD reference = (UQUAD)mft->indexed_sequence << 48 | mft->mftrec_no;

        images[JOURNAL_ROOT_INDEX].before = decoded + bytes;
        images[JOURNAL_ROOT_INDEX].after = decoded + bytes + NTFS_JOURNAL_BYTES;
        err = ReadWriteIndexKey(lock, mft, index, &directory, &images[JOURNAL_ROOT_INDEX]);
        if (err)
            goto done;
        err = ERROR_UNKNOWN;
        if (directory.reference != NTFSGet64(decoded + fields.name))
            goto done;
        field = IndexFileName(directory.header, decoded + fields.name, fields.name_size, reference);
        if (!field)
            goto done;
        field += NTFS_FILE_NAME_MODIFIED;
        if (memcmp(field, &time, sizeof(time))) {
            memcpy(field, &time, sizeof(time));
            ULONG used = NTFSGet32(directory.header + 4);

            if (StoreWriteIndex(&directory, images, used, &mask))
                goto done;
        }
    }

    if (memcmp(decoded + fields.standard, &time, sizeof(time)) ||
        (multi && memcmp(decoded + fields.name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time)))) {
        memcpy(decoded + fields.standard, &time, sizeof(time));
        if (multi)
            memcpy(decoded + fields.name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time));
        if (NTFSProtectRecord(decoded, record, bytes, "FILE"))
            goto done;
        memcpy(decoded, record, bytes);
        if (NTFSRestoreRecord(decoded, bytes, "FILE"))
            goto done;
        mask |= 1u << JOURNAL_MFT;
    }

    err = CommitJournal(volume, images, mask);
    if (!err && mask) {
        *changed = TRUE;
        if (mask & (1u << JOURNAL_MFT))
            RefreshTimestampLocks(mft, decoded, bytes);
    }

done:
    FreeVec(storage);
    return err;
}

#define DATA_RUN_LIMIT 64u
#define FIRST_DATA_BITMAP_SLOT JOURNAL_PAGES

struct DataRun {
    UQUAD lcn;
    UQUAD clusters;
};

struct DataPlan {
    struct DataRun old[DATA_RUN_LIMIT];
    struct DataRun next[DATA_RUN_LIMIT];
    ULONG old_count, next_count;
    UQUAD old_clusters;
};

static UQUAD ClustersForData(UQUAD bytes)
{
    return (bytes + NTFS_JOURNAL_BYTES - 1) / NTFS_JOURNAL_BYTES;
}

static BOOL LoadDataRuns(struct FSData *volume, const struct MFTAttr *attr, struct DataPlan *plan,
                         BOOL root_index)
{
    struct NTFSRunLstEntry run = {0};
    UQUAD size = AROS_LE2QUAD(attr->data.non_resident.data_size);
    UQUAD clusters = ClustersForData(size);
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;

    if (!clusters || attr->data.non_resident.lowest_vcn ||
        AROS_LE2QUAD(attr->data.non_resident.highest_vcn) != clusters - 1 ||
        AROS_LE2QUAD(attr->data.non_resident.valid_size) != size ||
        AROS_LE2QUAD(attr->data.non_resident.allocated_size) != clusters * NTFS_JOURNAL_BYTES)
        return FALSE;
    run.mappingpair = (UBYTE *)attr + AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)attr + AROS_LE2LONG(attr->length);
    while (run.next_vcn < clusters) {
        struct DataRun *range;
        UQUAD last;
        ULONG i;

        if (plan->old_count == DATA_RUN_LIMIT || ReadNTFSRunList(&run) ||
            (run.flags & RLEFLAG_SPARSE) || run.next_vcn > clusters)
            return FALSE;
        range = &plan->old[plan->old_count];
        range->lcn = run.curr_lcn;
        range->clusters = run.next_vcn - run.curr_vcn;
        if (range->lcn >= limit || range->clusters > limit - range->lcn)
            return FALSE;
        last = range->lcn + range->clusters - 1;
        if (!JournalDataCluster(volume, range->lcn) || !JournalDataCluster(volume, last)) {
            if (!root_index || range->clusters != 1 ||
                !JournalPageFits(volume, JOURNAL_INDEX_BLOCK, range->lcn * NTFS_JOURNAL_SECTORS))
                return FALSE;
        }
        if ((range->lcn <= volume->journal_mirror && volume->journal_mirror <= last) ||
            (!root_index && volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS >= range->lcn &&
             volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS <= last))
            return FALSE;
        for (i = 0; i < plan->old_count; ++i)
            if (range->lcn < plan->old[i].lcn + plan->old[i].clusters && last >= plan->old[i].lcn)
                return FALSE;
        ++plan->old_count;
    }
    plan->old_clusters = clusters;
    return run.mappingpair < run.mappingend && !*run.mappingpair;
}

static UQUAD DataCluster(const struct DataRun *runs, ULONG count, UQUAD vcn)
{
    ULONG i;

    for (i = 0; i < count; ++i) {
        if (vcn < runs[i].clusters)
            return runs[i].lcn + vcn;
        vcn -= runs[i].clusters;
    }
    return 0;
}

static BOOL AppendDataCluster(struct DataPlan *plan, UQUAD lcn)
{
    if (plan->next_count) {
        struct DataRun *last = &plan->next[plan->next_count - 1];

        if (last->lcn + last->clusters == lcn) {
            ++last->clusters;
            return TRUE;
        }
    }
    if (plan->next_count == DATA_RUN_LIMIT)
        return FALSE;
    plan->next[plan->next_count++] = (struct DataRun){lcn, 1};
    return TRUE;
}

static ULONG StoreDataRuns(UBYTE *pairs, ULONG available, const struct DataPlan *plan)
{
    ULONG i, used = 0;
    UQUAD previous = 0;

    for (i = 0; i < plan->next_count; ++i) {
        const struct DataRun *run = &plan->next[i];
        UQUAD len = run->clusters, delta = run->lcn - previous, rest = len;
        QUAD signed_delta = (QUAD)delta;
        ULONG len_bytes = 1, delta_bytes = 1, j;
        QUAD sign_limit = 128;

        /* NTFS mapping pairs encode positive lengths with a clear sign bit. */
        while (rest >= 0x80) {
            rest >>= 8;
            ++len_bytes;
        }
        while (delta_bytes < sizeof(delta) &&
               (signed_delta < -sign_limit || signed_delta >= sign_limit)) {
            ++delta_bytes;
            if (delta_bytes < sizeof(delta))
                sign_limit *= 256;
        }
        if (1 + len_bytes + delta_bytes >= available - used)
            return 0;
        pairs[used++] = len_bytes | (delta_bytes << 4);
        for (j = 0; j < len_bytes; ++j)
            pairs[used++] = len >> (8 * j);
        for (j = 0; j < delta_bytes; ++j)
            pairs[used++] = delta >> (8 * j);
        previous = run->lcn;
    }
    pairs[used++] = 0;
    return used;
}

static BOOL ClusterAllocated(const UBYTE *bitmap, UQUAD lcn)
{
    return (bitmap[lcn / 8] >> (lcn % 8)) & 1u;
}

static void SetClusterUsed(UBYTE *bitmap, UQUAD lcn, BOOL used)
{
    if (used)
        bitmap[lcn / 8] |= 1u << (lcn % 8);
    else
        bitmap[lcn / 8] &= ~(1u << (lcn % 8));
}

/* Replacement clusters are chosen from space free in both bitmap images.
 * The old file remains authoritative until the metadata transaction commits.
 */
static LONG PlanFileClusters(struct FSData *volume, struct DataPlan *plan,
                             const UBYTE *before, UBYTE *after, UQUAD clusters,
                             UQUAD first, UQUAD last)
{
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;
    UQUAD cursor = volume->journal_data_first, vcn;

    for (vcn = 0; vcn < clusters || vcn < plan->old_clusters; ++vcn) {
        UQUAD original = DataCluster(plan->old, plan->old_count, vcn);

        if (original && !ClusterAllocated(before, original))
            return ERROR_OBJECT_WRONG_TYPE;
        if (vcn >= clusters) {
            SetClusterUsed(after, original, FALSE);
            continue;
        }
        if (!original || (first < last && vcn >= first && vcn < last)) {
            UQUAD replacement = 0;

            if (!original && plan->next_count) {
                const struct DataRun *tail = &plan->next[plan->next_count - 1];
                UQUAD next = tail->lcn + tail->clusters;

                if (JournalDataCluster(volume, next) &&
                    !ClusterAllocated(before, next) && !ClusterAllocated(after, next))
                    replacement = next;
            }
            if (!replacement) {
                while (cursor < limit && (!JournalDataCluster(volume, cursor) ||
                       ClusterAllocated(before, cursor) || ClusterAllocated(after, cursor)))
                    ++cursor;
                if (cursor == limit)
                    return ERROR_DISK_FULL;
                replacement = cursor++;
            }
            if (original)
                SetClusterUsed(after, original, FALSE);
            original = replacement;
            SetClusterUsed(after, original, TRUE);
        }
        if (!AppendDataCluster(plan, original))
            return ERROR_NOT_IMPLEMENTED;
    }
    return 0;
}

static LONG WriteFileClusters(struct FSData *volume, const struct DataPlan *plan,
                                 const UBYTE *resident, UBYTE *page, UQUAD old_size,
                                 const UBYTE *source, UQUAD offset, ULONG count,
                                 BOOL extend_tail)
{
    UQUAD vcn = 0;
    ULONG i;
    BOOL written = FALSE;

    for (i = 0; i < plan->next_count; ++i) {
        const struct DataRun *run = &plan->next[i];
        UQUAD block;

        for (block = 0; block < run->clusters; ++block, ++vcn) {
            UQUAD lcn = run->lcn + block, start = vcn * NTFS_JOURNAL_BYTES;
            UQUAD original = DataCluster(plan->old, plan->old_count, vcn);
            ULONG keep = 0;

            if (lcn == original &&
                (!extend_tail || vcn != old_size / NTFS_JOURNAL_BYTES))
                continue;
            if (start < old_size) {
                UQUAD bytes = old_size - start;

                keep = bytes < NTFS_JOURNAL_BYTES ? bytes : NTFS_JOURNAL_BYTES;
                if (original) {
                    if (AccessDisk(volume, FALSE, original * NTFS_JOURNAL_SECTORS, NTFS_JOURNAL_SECTORS, page))
                        return ERROR_UNKNOWN;
                } else {
                    memcpy(page, resident + start, keep);
                }
            }
            memset(page + keep, 0, NTFS_JOURNAL_BYTES - keep);
            if (source && offset < start + NTFS_JOURNAL_BYTES && start < offset + count) {
                UQUAD lo = offset > start ? offset : start;
                UQUAD hi = offset + count < start + NTFS_JOURNAL_BYTES ? offset + count : start + NTFS_JOURNAL_BYTES;

                memcpy(page + lo - start, source + lo - offset, hi - lo);
            }
            if (WriteJournalDataCluster(volume, lcn, page))
                return ERROR_UNKNOWN;
            written = TRUE;
        }
    }
    return !written || FlushJournalDevice(volume) ? 0 : ERROR_UNKNOWN;
}

/* Prepare the allocation bitmap images, and flush newly allocated data
 * before the caller can publish its new runlist and directory entry.
 */
static LONG UpdateDataAllocation(struct FSData *volume, const struct MFTAttr *data,
                                 UBYTE *attr, ULONG available, UQUAD old_size, UQUAD size,
                                 BOOL resident, const UBYTE *source, UQUAD offset, ULONG count,
                                 struct JournalImages *images, ULONG *mask, UBYTE **storage,
                                 ULONG *new_length, UQUAD *allocated)
{
    struct DataPlan *plan;
    UBYTE *before, *after, *page;
    UQUAD sector = volume->journal_home[JOURNAL_VOLUME_BITMAP];
    UQUAD pages = (volume->journal_limit[JOURNAL_VOLUME_BITMAP] - sector) / NTFS_JOURNAL_SECTORS;
    UQUAD clusters = resident ? 0 : ClustersForData(size);
    UQUAD first = source && offset < old_size ? offset : old_size;
    UQUAD last = source ? offset + count : old_size;
    BOOL was_resident = data->residentflag == ATTR_RESIDENT_FORM;
    BOOL extend_tail = !was_resident && !resident && size > old_size &&
        first == old_size && old_size % NTFS_JOURNAL_BYTES;
    ULONG bitmap_bytes, i;
    LONG err = ERROR_UNKNOWN;

    if (size > (volume->total_sectors << SECTORSIZE_SHIFT) ||
        old_size > (volume->total_sectors << SECTORSIZE_SHIFT) ||
        pages == 0 || pages > NTFS_JOURNAL_SLOTS - FIRST_DATA_BITMAP_SLOT)
        return ERROR_NOT_IMPLEMENTED;
    if (!source && size <= old_size)
        first = last = 0;
    else if (last < size && size > old_size)
        last = size;
    bitmap_bytes = pages * NTFS_JOURNAL_BYTES;
    *storage = AllocVec(2 * bitmap_bytes + NTFS_JOURNAL_BYTES + sizeof(*plan), MEMF_CLEAR);
    if (!*storage)
        return ERROR_NO_FREE_STORE;
    before = *storage;
    after = before + bitmap_bytes;
    page = after + bitmap_bytes;
    plan = (struct DataPlan *)(page + NTFS_JOURNAL_BYTES);

    if (!was_resident && !LoadDataRuns(volume, data, plan, FALSE))
        return ERROR_NOT_IMPLEMENTED;
    for (i = 0; i < pages; ++i)
        if (AccessJournalBlock(volume, FALSE, sector + i * NTFS_JOURNAL_SECTORS, before + i * NTFS_JOURNAL_BYTES))
            return ERROR_UNKNOWN;
    memcpy(after, before, bitmap_bytes);
    /* The tail can stay at its current location when its committed prefix
     * stays byte-for-byte identical. Flush the new bytes before publishing EOF.
     */
    err = PlanFileClusters(volume, plan, before, after, clusters,
                           extend_tail ? ClustersForData(first) : first / NTFS_JOURNAL_BYTES,
                           ClustersForData(last));
    if (err)
        return err;

    if (resident) {
        ULONG keep = old_size < size ? old_size : size;
        UBYTE *value = attr + 24;

        if (keep && AccessDisk(volume, FALSE, plan->old[0].lcn * NTFS_JOURNAL_SECTORS,
                               NTFS_JOURNAL_SECTORS, page))
            return ERROR_UNKNOWN;
        memset(attr, 0, available);
        if (keep)
            memcpy(value, page, keep);
        if (source)
            memcpy(value + offset, source, count);
        *new_length = (24 + (ULONG)size + 7u) & ~7u;
        *allocated = *new_length - 24;
    } else {
        ULONG pair_bytes;

        if (available < 72)
            return ERROR_NOT_IMPLEMENTED;
        memset(attr, 0, available);
        pair_bytes = StoreDataRuns(attr + 64, available - 64, plan);
        if (!pair_bytes)
            return ERROR_NOT_IMPLEMENTED;
        *new_length = (64 + pair_bytes + 7u) & ~7u;
        *allocated = clusters * NTFS_JOURNAL_BYTES;
        err = WriteFileClusters(volume, plan,
            was_resident ? (const UBYTE *)data + AROS_LE2WORD(data->data.resident.value_offset) : NULL,
            page, old_size, source, offset, count, extend_tail);
        if (err)
            return err;
    }

    for (i = 0; i < pages; ++i) {
        struct JournalImages *image = &images[FIRST_DATA_BITMAP_SLOT + i];

        image->before = before + i * NTFS_JOURNAL_BYTES;
        image->after = after + i * NTFS_JOURNAL_BYTES;
        if (memcmp(image->before, image->after, NTFS_JOURNAL_BYTES)) {
            image->kind = JOURNAL_VOLUME_BITMAP;
            image->sector = sector + i * NTFS_JOURNAL_SECTORS;
            *mask |= 1u << (FIRST_DATA_BITMAP_SLOT + i);
        }
    }
    return 0;
}

/* Change the final, unnamed data attribute without moving earlier attributes. */
LONG UpdateJournalFile(struct ExtFileLock *lock, const UBYTE *source, ULONG count, UQUAD size,
                       BOOL replace)
{
    struct NTFSMFTEntry *mft;
    struct FSData *volume = lock->data;
    struct TimestampFields fields = {0};
    const struct MFTAttr *data, *protection, *metadata;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct DateStamp date;
    struct WriteIndex directory;
    UQUAD when, sector, home, reference, old_size, allocated, old_sectors, new_sectors;
    ULONG bytes, used, attr_at, available, new_length, tail, protection_offset = 0;
    ULONG metadata_bytes = 0;
    ULONG mask = 1u << JOURNAL_MFT;
    UBYTE *storage, *bitmap_storage = NULL, *record, *target, *index, *key, *attr;
    BOOL resident, was_resident;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!lock->entry || !(mft = lock->entry->entry) || lock->gl->attr & ATTR_DIRECTORY)
        return ERROR_OBJECT_WRONG_TYPE;
    if (lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    if (!replace && lock->gl->protection & FIBF_WRITE)
        return ERROR_WRITE_PROTECTED;

    err = FindTimestamp(mft, TRUE, &fields);
    if (err)
        return err;
    data = JournalAttribute(mft, AT_DATA, "");
    if (!data)
        return ERROR_NOT_IMPLEMENTED;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    used = NTFSGet32(mft->buf + 24);
    attr_at = (const UBYTE *)data - mft->buf;
    was_resident = data->residentflag == ATTR_RESIDENT_FORM;
    old_size = was_resident ? AROS_LE2LONG(data->data.resident.value_length) :
        AROS_LE2QUAD(data->data.non_resident.data_size);
    tail = attr_at + AROS_LE2LONG(data->length);
    if ((was_resident && AROS_LE2WORD(data->data.resident.value_offset) != 24) ||
        tail + 8 > used ||
        NTFSGet32(mft->buf + used - 8) != 0xffffffffUL || old_size != lock->gl->size ||
        attr_at >= bytes || bytes - attr_at < 32)
        return ERROR_NOT_IMPLEMENTED;
    if (source && (lock->pos > size || count > size - lock->pos))
        return ERROR_SEEK_ERROR;
    if (tail + 8 != used) {
        ULONG position = tail;

        metadata = MetadataAttribute(mft);
        if ((const UBYTE *)metadata == mft->buf + position) {
            metadata_bytes = AROS_LE2LONG(metadata->length);
            position += metadata_bytes;
        }
        protection = ProtectionAttribute(mft);
        if ((const UBYTE *)protection == mft->buf + position) {
            protection_offset = position - tail + AROS_LE2WORD(protection->data.resident.value_offset);
            position += AROS_LE2LONG(protection->length);
        }
        if (position + 8 != used)
            return ERROR_NOT_IMPLEMENTED;
    }
    tail = used - tail - 8;
    available = bytes - attr_at - tail - 8;
    resident = size <= available - 24;
    if (!replace && !source && size == old_size)
        return 0;
    old_sectors = was_resident ? 0 :
        AROS_LE2QUAD(data->data.non_resident.allocated_size) >> SECTORSIZE_SHIFT;

    DateStamp(&date);
    if (!DateStampToNTFS(&date, &when))
        return ERROR_BAD_NUMBER;
    sector = volume->mft_start + mft->mftrec_no * volume->mft_size;
    home = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    if (!JournalPageFits(volume, JOURNAL_MFT, home) ||
        sector - home > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;

    storage = AllocVec(5 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;

    images[JOURNAL_MFT].before = storage;
    images[JOURNAL_MFT].after = storage + NTFS_JOURNAL_BYTES;
    images[JOURNAL_MFT].kind = JOURNAL_MFT;
    images[JOURNAL_MFT].sector = home;
    images[JOURNAL_ROOT_INDEX].before = storage + 2 * NTFS_JOURNAL_BYTES;
    images[JOURNAL_ROOT_INDEX].after = storage + 3 * NTFS_JOURNAL_BYTES;
    index = storage + 4 * NTFS_JOURNAL_BYTES;
    record = index + NTFS_JOURNAL_BYTES;
    target = images[JOURNAL_MFT].after + ((sector - home) << SECTORSIZE_SHIFT);
    err = ERROR_UNKNOWN;

    if (AccessJournalBlock(volume, FALSE, home, storage))
        goto done;
    memcpy(images[JOURNAL_MFT].after, storage, NTFS_JOURNAL_BYTES);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, mft->buf, bytes))
        goto done;
    if (lock->gl->dir_cluster == lock->gl->first_cluster) {
        err = ERROR_OBJECT_WRONG_TYPE;
        goto done;
    }
    err = ReadWriteIndexKey(lock, mft, index, &directory, &images[JOURNAL_ROOT_INDEX]);
    if (err)
        goto done;
    err = ERROR_UNKNOWN;
    if (directory.reference != NTFSGet64(record + fields.name))
        goto done;
    reference = (UQUAD)mft->indexed_sequence << 48 | mft->mftrec_no;
    key = IndexFileName(directory.header, record + fields.name, fields.name_size, reference);
    if (!key)
        goto done;

    attr = record + attr_at;
    if (was_resident && resident) {
        UBYTE *value = attr + 24;

        if (size > old_size)
            memset(value + old_size, 0, (ULONG)(size - old_size));
        if (source)
            memcpy(value + lock->pos, source, count);
        memset(value + size, 0, available - 24 - (ULONG)size);
        new_length = (24 + (ULONG)size + 7u) & ~7u;
        allocated = new_length - 24;
    } else {
        err = UpdateDataAllocation(volume, data, attr, available, old_size, size,
                                   resident, source, lock->pos, count, images, &mask,
                                   &bitmap_storage, &new_length, &allocated);
        if (err)
            goto done;
        err = ERROR_UNKNOWN;
    }
    NTFSPut32(attr, AT_DATA);
    NTFSPut32(attr + 4, new_length);
    NTFSPut16(attr + 14, AROS_LE2WORD(data->instance));
    if (resident) {
        NTFSPut32(attr + 16, (ULONG)size);
        NTFSPut16(attr + 20, 24);
    } else {
        attr[8] = ATTR_NONRESIDENT_FORM;
        NTFSPut64(attr + 24, ClustersForData(size) - 1);
        NTFSPut16(attr + 32, 64);
        NTFSPut64(attr + 40, allocated);
        NTFSPut64(attr + 48, size);
        NTFSPut64(attr + 56, size);
    }
    if (tail) {
        UBYTE *next = attr + new_length;

        ULONG omit = replace ? metadata_bytes : 0;

        memcpy(next, mft->buf + used - 8 - tail + omit, tail - omit);
        if (protection_offset)
            NTFSPut32(next + protection_offset - omit, replace ? 0 : lock->gl->protection & ~FIBF_ARCHIVE);
        tail -= omit;
    }
    memset(attr + new_length + tail, 0, bytes - attr_at - new_length - tail);
    NTFSPut32(attr + new_length + tail, 0xffffffffUL);
    NTFSPut32(record + 24, attr_at + new_length + tail + 8);

    memcpy(record + fields.standard, &when, sizeof(when));
    memcpy(record + fields.name + NTFS_FILE_NAME_MODIFIED, &when, sizeof(when));
    NTFSPut64(record + fields.name + 40, allocated);
    NTFSPut64(record + fields.name + 48, size);
    if (replace) {
        ULONG standard = fields.standard - STDINFO_MODIFIED_TIME + STDINFO_FILE_ATTRIBUTES;
        UBYTE *name = record + fields.name;

        NTFSPut32(record + standard, NTFSGet32(record + standard) & ~ATTR_READ_ONLY);
        NTFSPut32(name + 56, NTFSGet32(name + 56) & ~ATTR_READ_ONLY);
    }
    if (memcmp(key + NTFS_FILE_NAME_MODIFIED, &when, sizeof(when)) ||
        NTFSGet64(key + 40) != allocated || NTFSGet64(key + 48) != size ||
        (replace && (NTFSGet32(key + 56) & ATTR_READ_ONLY))) {
        memcpy(key + NTFS_FILE_NAME_MODIFIED, &when, sizeof(when));
        NTFSPut64(key + 40, allocated);
        NTFSPut64(key + 48, size);
        if (replace)
            NTFSPut32(key + 56, NTFSGet32(key + 56) & ~ATTR_READ_ONLY);
        if (StoreWriteIndex(&directory, images, NTFSGet32(directory.header + 4), &mask))
            goto done;
    }
    if (NTFSProtectRecord(record, target, bytes, "FILE"))
        goto done;
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE"))
        goto done;

    err = CommitJournal(volume, images, mask);
    if (!err) {
        RefreshTimestampLocks(mft, record, bytes);
        mft->size = size;
        lock->gl->size = size;
        if (replace) {
            lock->gl->attr &= ~ATTR_READ_ONLY;
            lock->gl->protection = protection_offset ? 0 : NTFSProtection(mft, lock->gl->attr);
        } else if (protection_offset) {
            lock->gl->protection &= ~FIBF_ARCHIVE;
        }
        new_sectors = resident ? 0 : allocated >> SECTORSIZE_SHIFT;
        if (old_sectors <= volume->used_sectors)
            volume->used_sectors = volume->used_sectors - old_sectors + new_sectors;
        if (lock->pos > size)
            lock->pos = size;
        lock->do_notify = TRUE;
    }

done:
    FreeVec(bitmap_storage);
    FreeVec(storage);
    return err;
}

static UWORD FoldASCII(UWORD ch)
{
    return ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch;
}

/* Reject unknown collation and DOS aliases before editing a leaf. */
static LONG FindLeafInsertion(UBYTE *header, const UBYTE *name, ULONG length,
                              ULONG *position, ULONG *ordinal, ULONG *used)
{
    ULONG first = NTFSGet32(header);
    ULONG pos, number = 0;
    BOOL found = FALSE;

    *used = NTFSGet32(header + 4);

    for (pos = first; *used - pos >= 16;) {
        UBYTE *entry = header + pos, *key = entry + 16;
        ULONG bytes = NTFSGet16(entry + 8), key_size = NTFSGet16(entry + 10);
        ULONG flags = NTFSGet16(entry + 12), j;
        LONG order;

        if (bytes < 16 || (bytes & 7) || bytes > *used - pos)
            return ERROR_OBJECT_WRONG_TYPE;
        if (flags == INDEX_ENTRY_END) {
            if (key_size || bytes != 16 || bytes != *used - pos)
                return ERROR_OBJECT_WRONG_TYPE;
            if (!found) {
                *position = pos;
                *ordinal = number;
            }
            return 0;
        }
        if (flags || NTFSGet16(entry + 4) || key_size < NTFS_FILE_NAME_FIXED ||
            key_size > bytes - 16 || !key[64] || key[65] == 2 || key[65] > 3 ||
            key_size != NTFS_FILE_NAME_FIXED + 2u * key[64])
            return ERROR_NOT_IMPLEMENTED;
        order = (LONG)length - key[64];
        for (j = 0; j < key[64]; ++j) {
            UWORD ch = NTFSGet16(key + NTFS_FILE_NAME_FIXED + 2 * j);

            if (ch > 127)
                return ERROR_NOT_IMPLEMENTED;
        }
        for (j = 0; j < length && j < key[64]; ++j) {
            LONG difference = (LONG)FoldASCII(name[j]) -
                FoldASCII(NTFSGet16(key + NTFS_FILE_NAME_FIXED + 2 * j));
            if (difference) {
                order = difference;
                break;
            }
        }
        if (!order)
            return ERROR_OBJECT_EXISTS;
        if (!found && order < 0) {
            *position = pos;
            *ordinal = number;
            found = TRUE;
        }
        ++number;
        pos += bytes;
    }
    return ERROR_OBJECT_WRONG_TYPE;
}

static BOOL ValidJournalName(const UBYTE *name, ULONG length)
{
    ULONG i;

    if (!length || length > 255 || name[length - 1] == ' ' || name[length - 1] == '.')
        return FALSE;
    for (i = 0; i < length; ++i)
        if (name[i] < 32 || name[i] >= 127 || strchr("<>:\"/\\|?*", name[i]))
            return FALSE;
    return TRUE;
}

static void InsertLeafKey(UBYTE *header, ULONG position, ULONG used, const UBYTE *key,
                          ULONG key_size, UQUAD reference, ULONG bytes)
{
    UBYTE *at = header + position;

    memmove(at + bytes, at, used - position);
    memset(at, 0, bytes);
    NTFSPut64(at, reference);
    NTFSPut16(at + 8, bytes);
    NTFSPut16(at + 10, key_size);
    memcpy(at + 16, key, key_size);
    NTFSPut32(header + 4, used + bytes);
}

static void RemoveLeafKey(UBYTE *header, UBYTE *key)
{
    UBYTE *at = key - 16;
    ULONG bytes = NTFSGet16(at + 8), used = NTFSGet32(header + 4);

    memmove(at, at + bytes, header + used - at - bytes);
    memset(header + used - bytes, 0, bytes);
    NTFSPut32(header + 4, used - bytes);
}

static UBYTE *CreateResidentAttribute(UBYTE **next, ULONG type, ULONG length, UWORD instance)
{
    UBYTE *attr = *next;
    ULONG bytes = (24 + length + 7u) & ~7u;

    NTFSPut32(attr, type);
    NTFSPut32(attr + 4, bytes);
    NTFSPut16(attr + 14, instance);
    NTFSPut32(attr + 16, length);
    NTFSPut16(attr + 20, 24);
    attr[22] = type == AT_FILENAME;
    *next += bytes;
    return attr + 24;
}

static ULONG NamedDataValueOffset(ULONG characters)
{
    return (24 + 2 * characters + 7u) & ~7u;
}

static UBYTE *WriteResidentNamedAttribute(UBYTE *attr, ULONG type, const char *name,
                                          ULONG characters, ULONG length, UWORD instance)
{
    ULONG i, value_offset = NamedDataValueOffset(characters);
    ULONG bytes = (value_offset + length + 7u) & ~7u;

    memset(attr, 0, bytes);
    NTFSPut32(attr, type);
    NTFSPut32(attr + 4, bytes);
    attr[9] = characters;
    NTFSPut16(attr + 10, 24);
    NTFSPut16(attr + 14, instance);
    NTFSPut32(attr + 16, length);
    NTFSPut16(attr + 20, value_offset);
    for (i = 0; i < characters; ++i)
        NTFSPut16(attr + 24 + 2 * i, (UBYTE)name[i]);
    return attr + value_offset;
}

static void CreateProtectionAttribute(UBYTE **next, ULONG protection, UWORD instance)
{
    UBYTE *value = WriteResidentNamedAttribute(*next, AT_DATA, DOS_PROTECTION_STREAM,
        DOS_PROTECTION_NAME_LENGTH, sizeof(ULONG), instance);

    NTFSPut32(value, protection);
    *next += DOS_PROTECTION_ATTRIBUTE_BYTES;
}

static void UpdateIndexCursor(struct DirHandle *dir, UQUAD parent, ULONG ordinal, BOOL inserted)
{
    if (dir->ioh.first_cluster != parent)
        return;
    dir->index_stale = TRUE;
    if (dir->cur_no != ~(ULONG)0 && dir->cur_no >= ordinal)
        dir->cur_no += inserted ? 1 : -1;
}

/* A leaf edit changes disk ordinals. Update cached lock positions and
 * enumeration cursors before replying to the DOS packet.
 */
static void PublishIndexEdit(struct ExtFileLock *edited, ULONG ordinal, BOOL inserted)
{
    struct GlobalLock *global_lock;
    struct MinNode *node;
    struct FSData *volume = edited->data;
    UQUAD parent = edited->gl->dir_cluster;

    ForeachNode(&volume->info->root_lock.locks, node)
        UpdateIndexCursor(LOCKFROMNODE(node)->dir, parent, ordinal, inserted);
    ForeachNode(&volume->info->locks, global_lock) {
        BOOL sibling = global_lock->dir_cluster == parent && global_lock->dir_entry != ~(ULONG)0;

        if (global_lock == edited->gl)
            global_lock->dir_entry = inserted ? ordinal : ~(ULONG)0;
        else if (sibling && global_lock->dir_entry >= ordinal)
            global_lock->dir_entry += inserted ? 1 : -1;

        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if (sibling && peer->entry)
                peer->entry->no = global_lock->dir_entry;
            UpdateIndexCursor(peer->dir, parent, ordinal, inserted);
        }
    }
}

struct IndexLocation {
    ULONG ordinal;
    ULONG vcn;
};

struct PackedIndexKey {
    ULONG offset;
    ULONG child;
};

struct DirectoryGrowth {
    struct FSData *volume;
    struct DataPlan runs;
    struct WriteIndex root;
    struct PackedIndexKey *keys;
    struct IndexLocation *locations;
    UBYTE *entries;
    UBYTE *page;
    UBYTE *encoded;
    UBYTE *bitmap;
    UBYTE *visited;
    UQUAD cursor;
    ULONG records;
    ULONG capacity;
    ULONG key_count;
    ULONG block_count;
    ULONG ordinal;
    ULONG bitmap_pages;
    UWORD root_instance;
    UWORD allocation_instance;
    UWORD bitmap_instance;
    BOOL new_allocation;
};

static void ReleaseDirectoryGrowth(struct DirectoryGrowth *growth)
{
    if (!growth)
        return;
    FreeVec(growth->visited);
    FreeVec(growth->page);
    FreeVec(growth->entries);
    FreeVec(growth->keys);
    FreeVec(growth->locations);
    FreeVec(growth);
}

static LONG CollectIndexKeys(struct DirectoryGrowth *, const UBYTE *, ULONG, ULONG, ULONG);

static LONG CollectIndexChild(struct DirectoryGrowth *growth, UQUAD vcn, ULONG depth)
{
    UBYTE *block;
    UQUAD lcn;
    LONG err = ERROR_OBJECT_WRONG_TYPE;

    if (depth >= 16 || vcn >= growth->runs.old_clusters || ClusterAllocated(growth->visited, vcn))
        return err;
    SetClusterUsed(growth->visited, vcn, TRUE);
    lcn = DataCluster(growth->runs.old, growth->runs.old_count, vcn);
    block = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!block)
        return ERROR_NO_FREE_STORE;
    if (!AccessDisk(growth->volume, FALSE, lcn * NTFS_JOURNAL_SECTORS, NTFS_JOURNAL_SECTORS, block) &&
        !NTFSRestoreRecord(block, NTFS_JOURNAL_BYTES, "INDX") && ValidIndexBlock(block, vcn))
        err = CollectIndexKeys(growth, block + 24, NTFS_JOURNAL_BYTES - 24, depth + 1, 40);
    FreeVec(block);
    return err;
}

/* Flatten the keys in the order by which NTFS searches the tree. */
static LONG CollectIndexKeys(struct DirectoryGrowth *growth, const UBYTE *header, ULONG available,
                             ULONG depth, ULONG minimum)
{
    UBYTE *flat = growth->entries;
    ULONG branch, child_bytes, pos, used;

    if (!ValidIndexNode(header, available, minimum))
        return ERROR_OBJECT_WRONG_TYPE;
    pos = NTFSGet32(header);
    used = NTFSGet32(header + 4);
    branch = header[12];
    child_bytes = branch ? 8 : 0;
    while (used - pos >= 16 + child_bytes) {
        const UBYTE *entry = header + pos;
        const UBYTE *key = entry + 16;
        ULONG bytes = NTFSGet16(entry + 8), value = NTFSGet16(entry + 10);
        ULONG flags = NTFSGet16(entry + 12), next = NTFSGet32(flat + 4);
        UQUAD id = NTFSGet64(entry) & 0xffffffffffffULL;
        LONG err;

        if (bytes < 16 + child_bytes || (bytes & 7) || bytes > used - pos ||
            (flags & ~3u) || (flags & INDEX_ENTRY_NODE) != branch)
            return ERROR_OBJECT_WRONG_TYPE;
        if (flags & INDEX_ENTRY_END) {
            if (bytes != 16 + child_bytes || value || bytes != used - pos)
                return ERROR_OBJECT_WRONG_TYPE;
            return branch ? CollectIndexChild(growth, NTFSGet64(entry + bytes - 8), depth) : 0;
        }
        if (id >= growth->records ||
            value < NTFS_FILE_NAME_FIXED || value > bytes - 16 - child_bytes ||
            bytes - child_bytes != ((16 + value + 7u) & ~7u) || !key[64] ||
            key[65] == 2 || key[65] > 3 || value != NTFS_FILE_NAME_FIXED + 2u * key[64] ||
            NTFSGet64(key) != growth->root.reference)
            return ERROR_OBJECT_WRONG_TYPE;
        if (branch) {
            err = CollectIndexChild(growth, NTFSGet64(entry + bytes - 8), depth);
            if (err)
                return err;
            next = NTFSGet32(flat + 4);
        }
        bytes -= child_bytes;
        if (growth->locations[id].ordinal)
            return ERROR_OBJECT_WRONG_TYPE;
        if (bytes > growth->capacity - next)
            return ERROR_DISK_FULL;
        growth->locations[id].ordinal = 1;
        memcpy(flat + next, entry, bytes);
        NTFSPut16(flat + next + 8, bytes);
        NTFSPut16(flat + next + 12, 0);
        NTFSPut32(flat + 4, next + bytes);
        pos += bytes + child_bytes;
    }
    return ERROR_OBJECT_WRONG_TYPE;
}

static LONG PrepareDirectoryGrowth(struct FSData *volume, ULONG directory, ULONG extra,
                                   UBYTE *scratch, struct JournalImages *image,
                                   struct DirectoryGrowth **result)
{
    struct DirectoryGrowth *growth;
    struct NTFSMFTEntry record = { .data = volume };
    const struct MFTAttr *allocation, *bitmap = NULL;
    UBYTE *root, *entries;
    ULONG used, root_bytes, i, bitmap_bytes = 0;
    LONG err;

    growth = AllocVec(sizeof(*growth), MEMF_CLEAR);
    if (!growth)
        return ERROR_NO_FREE_STORE;
    *result = growth;
    growth->volume = volume;
    err = ReadResidentWriteIndex(volume, directory, scratch, &growth->root, image, FALSE);
    if (err)
        return err;

    record.buf = scratch;
    root = growth->root.header - 48;
    root_bytes = NTFSGet32(root + 4);
    used = NTFSGet32(scratch + 24);
    growth->root_instance = NTFSGet16(root + 14);
    growth->new_allocation = !growth->root.header[12];
    if (growth->new_allocation) {
        if (root + root_bytes + 8 != scratch + used || NTFSGet16(scratch + 40) > 0xfffd)
            return ERROR_NOT_IMPLEMENTED;
        growth->allocation_instance = NTFSGet16(scratch + 40);
        growth->bitmap_instance = growth->allocation_instance + 1;
    } else {
        allocation = JournalAttribute(&record, AT_INDEX_ALLOCATION, "$I30");
        bitmap = JournalAttribute(&record, AT_BITMAP, "$I30");
        if (!allocation || !bitmap || allocation->residentflag != ATTR_NONRESIDENT_FORM ||
            bitmap->residentflag != ATTR_RESIDENT_FORM ||
            (const UBYTE *)allocation != root + root_bytes ||
            (const UBYTE *)bitmap != (const UBYTE *)allocation + AROS_LE2LONG(allocation->length) ||
            (const UBYTE *)bitmap + AROS_LE2LONG(bitmap->length) + 8 != scratch + used ||
            !LoadDataRuns(volume, allocation, &growth->runs, directory == MFT_REC_ROOT))
            return ERROR_NOT_IMPLEMENTED;
        bitmap_bytes = AROS_LE2LONG(bitmap->data.resident.value_length);
        if (bitmap_bytes < (growth->runs.old_clusters + 7) / 8)
            return ERROR_OBJECT_WRONG_TYPE;
        growth->visited = AllocVec(bitmap_bytes, MEMF_CLEAR);
        if (!growth->visited)
            return ERROR_NO_FREE_STORE;
        growth->allocation_instance = AROS_LE2WORD(allocation->instance);
        growth->bitmap_instance = AROS_LE2WORD(bitmap->instance);
    }
    if (NTFSGet32(scratch + used - 8) != 0xffffffffUL)
        return ERROR_OBJECT_WRONG_TYPE;
    growth->records = (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size;
    /* A single-name directory can contain at most one key for each record. */
    growth->capacity = growth->records * ((16 + NTFS_FILE_NAME_FIXED + 2 * 255 + 7u) & ~7u) + 32;
    if ((growth->runs.old_clusters + 1) * NTFS_JOURNAL_BYTES + extra + 32 < growth->capacity)
        growth->capacity = (growth->runs.old_clusters + 1) * NTFS_JOURNAL_BYTES + extra + 32;
    growth->entries = AllocVec(growth->capacity, MEMF_ANY);
    growth->locations = AllocVec(growth->records * sizeof(*growth->locations), MEMF_CLEAR);
    if (!growth->entries || !growth->locations)
        return ERROR_NO_FREE_STORE;
    entries = growth->entries;
    NTFSPut32(entries, 16);
    NTFSPut32(entries + 4, 16);
    NTFSPut32(entries + 8, growth->capacity);
    entries[12] = 0;
    err = CollectIndexKeys(growth, growth->root.header, root_bytes - 48, 0, 16);
    if (err)
        return err;
    if (!growth->new_allocation) {
        const UBYTE *on_disk = (const UBYTE *)bitmap + AROS_LE2WORD(bitmap->data.resident.value_offset);

        if (memcmp(on_disk, growth->visited, bitmap_bytes))
            return ERROR_OBJECT_WRONG_TYPE;
    }
    used = NTFSGet32(entries + 4);
    if (used > growth->capacity - 16)
        return ERROR_DISK_FULL;
    memset(entries + used, 0, 16);
    NTFSPut16(entries + used + 8, 16);
    NTFSPut16(entries + used + 12, INDEX_ENTRY_END);
    NTFSPut32(entries + 4, used + 16);
    for (i = 0; i < growth->records; ++i)
        if (growth->locations[i].ordinal)
            ++growth->key_count;
    return 0;
}

static LONG PrepareIndexBitmap(struct DirectoryGrowth *growth, UBYTE **storage)
{
    struct FSData *volume = growth->volume;
    UQUAD sector = volume->journal_home[JOURNAL_VOLUME_BITMAP];
    UQUAD pages = (volume->journal_limit[JOURNAL_VOLUME_BITMAP] - sector) / NTFS_JOURNAL_SECTORS;
    UBYTE *after;
    ULONG i;

    if (!pages || pages > NTFS_JOURNAL_SLOTS - FIRST_DATA_BITMAP_SLOT)
        return ERROR_NOT_IMPLEMENTED;
    /* Share the allocation map with file deletion and the other parent in a move. */
    if (!*storage) {
        *storage = AllocVec(2 * pages * NTFS_JOURNAL_BYTES, MEMF_ANY);
        if (!*storage)
            return ERROR_NO_FREE_STORE;
        for (i = 0; i < pages; ++i)
            if (AccessJournalBlock(volume, FALSE, sector + i * NTFS_JOURNAL_SECTORS,
                                   *storage + i * NTFS_JOURNAL_BYTES))
                return ERROR_UNKNOWN;
        memcpy(*storage + pages * NTFS_JOURNAL_BYTES, *storage, pages * NTFS_JOURNAL_BYTES);
    }
    growth->bitmap_pages = pages;
    growth->bitmap = *storage;
    after = growth->bitmap + pages * NTFS_JOURNAL_BYTES;
    for (i = 0; i < growth->runs.old_count; ++i) {
        const struct DataRun *run = &growth->runs.old[i];
        UQUAD lcn;

        for (lcn = run->lcn; lcn < run->lcn + run->clusters; ++lcn) {
            if (!ClusterAllocated(growth->bitmap, lcn) || !ClusterAllocated(after, lcn))
                return ERROR_OBJECT_WRONG_TYPE;
            SetClusterUsed(after, lcn, FALSE);
        }
    }
    growth->cursor = volume->journal_data_first;
    return 0;
}

static LONG WriteIndexNode(struct DirectoryGrowth *growth, ULONG first, ULONG end, BOOL branch,
                           ULONG last_child)
{
    struct FSData *volume = growth->volume;
    UBYTE *page = growth->page;
    UBYTE *header = page + 24, *out = header + 40;
    UBYTE *bitmap = growth->bitmap + growth->bitmap_pages * NTFS_JOURNAL_BYTES;
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;
    ULONG child_bytes = branch ? 8 : 0, i;
    UQUAD lcn;

    while (growth->cursor < limit && (!JournalDataCluster(volume, growth->cursor) ||
           ClusterAllocated(growth->bitmap, growth->cursor) || ClusterAllocated(bitmap, growth->cursor)))
        ++growth->cursor;
    if (growth->cursor == limit)
        return ERROR_DISK_FULL;
    lcn = growth->cursor++;
    if (!AppendDataCluster(&growth->runs, lcn))
        return ERROR_NOT_IMPLEMENTED;
    SetClusterUsed(bitmap, lcn, TRUE);
    memset(page, 0, NTFS_JOURNAL_BYTES);
    memcpy(page, "INDX", 4);
    NTFSPut16(page + 4, 40);
    NTFSPut16(page + 6, 9);
    NTFSPut64(page + 16, growth->block_count);
    NTFSPut32(header, 40);
    NTFSPut32(header + 8, NTFS_JOURNAL_BYTES - 24);
    header[12] = branch;
    for (i = first; i < end; ++i) {
        const UBYTE *entry = growth->entries + growth->keys[i].offset;
        ULONG bytes = NTFSGet16(entry + 8);
        ULONG id = NTFSGet32(entry);

        memcpy(out, entry, bytes);
        if (branch) {
            NTFSPut16(out + 8, bytes + 8);
            NTFSPut16(out + 12, INDEX_ENTRY_NODE);
            NTFSPut64(out + bytes, growth->keys[i].child);
        }
        growth->locations[id].ordinal = ++growth->ordinal;
        growth->locations[id].vcn = growth->block_count;
        out += bytes + child_bytes;
    }
    NTFSPut16(out + 8, 16 + child_bytes);
    NTFSPut16(out + 12, INDEX_ENTRY_END | (branch ? INDEX_ENTRY_NODE : 0));
    if (branch)
        NTFSPut64(out + 16, last_child);
    NTFSPut32(header + 4, out - header + 16 + child_bytes);
    if (NTFSProtectRecord(page, growth->encoded, NTFS_JOURNAL_BYTES, "INDX") ||
        WriteJournalDataCluster(volume, lcn, growth->encoded))
        return ERROR_UNKNOWN;
    ++growth->block_count;
    return 0;
}

/* Each pair of nodes promotes the separator between them to the next level.
 * The root record keeps one terminal pointer to the final external node.
 */
static LONG PackIndexTree(struct DirectoryGrowth *growth)
{
    ULONG i, count = growth->key_count, root_child = 0, pos = NTFSGet32(growth->entries);
    BOOL branch = FALSE;

    if (!count)
        return 0;
    growth->keys = AllocVec(count * sizeof(*growth->keys), MEMF_ANY);
    growth->page = AllocVec(2 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!growth->keys || !growth->page)
        return ERROR_NO_FREE_STORE;
    growth->encoded = growth->page + NTFS_JOURNAL_BYTES;
    for (i = 0; i < count; ++i) {
        growth->keys[i].offset = pos;
        growth->keys[i].child = 0;
        pos += NTFSGet16(growth->entries + pos + 8);
    }

    for (;;) {
        ULONG first = 0, above = 0, child_bytes = branch ? 8 : 0;

        while (first < count) {
            ULONG end = first, occupied = 24 + 40 + 16 + child_bytes;
            ULONG node = growth->block_count;
            ULONG stop_child;
            LONG err;

            while (end < count) {
                ULONG bytes = NTFSGet16(growth->entries + growth->keys[end].offset + 8) + child_bytes;

                if (bytes > NTFS_JOURNAL_BYTES - occupied)
                    break;
                occupied += bytes;
                ++end;
            }
            /* Leave at least one key for the following node. */
            if (end + 1 == count)
                --end;
            if (end == first)
                return ERROR_DISK_FULL;
            stop_child = end < count ? growth->keys[end].child : root_child;
            err = WriteIndexNode(growth, first, end, branch, stop_child);
            if (err)
                return err;
            if (end == count) {
                root_child = node;
                break;
            }
            growth->keys[above++] = (struct PackedIndexKey){ growth->keys[end].offset, node };
            first = end + 1;
        }
        if (!above)
            return 0;
        count = above;
        branch = TRUE;
    }
}

static LONG StoreGrownDirectory(struct DirectoryGrowth *growth, struct JournalImages *images, ULONG *mask)
{
    struct FSData *volume = growth->volume;
    UBYTE *record = growth->root.record, *attr = growth->root.header - 48;
    ULONG bitmap_bytes = ((growth->block_count + 7) / 8 + 7u) & ~7u;
    ULONG available = record + growth->root.bytes - attr;
    ULONG pairs_bytes, allocation_bytes, i;
    UBYTE *value, *bitmap;
    UQUAD stream_bytes = (UQUAD)growth->block_count * NTFS_JOURNAL_BYTES;
    UQUAD sector = volume->journal_home[JOURNAL_VOLUME_BITMAP];

    if (growth->block_count) {
        if (available < 88 + 80 + 32 + bitmap_bytes + 8)
            return ERROR_DISK_FULL;
        memset(attr, 0, available);
        value = WriteResidentNamedAttribute(attr, AT_INDEX_ROOT, "$I30", 4, 56, growth->root_instance);
        NTFSPut32(value, AT_FILENAME);
        NTFSPut32(value + 4, 1);
        NTFSPut32(value + 8, NTFS_JOURNAL_BYTES);
        value[12] = 1;
        NTFSPut32(value + 16, 16);
        NTFSPut32(value + 20, 40);
        NTFSPut32(value + 24, 40);
        value[28] = 1;
        NTFSPut16(value + 40, 24);
        NTFSPut16(value + 44, INDEX_ENTRY_NODE | INDEX_ENTRY_END);
        NTFSPut64(value + 48, growth->block_count - 1);
        attr += 88;

        pairs_bytes = StoreDataRuns(attr + 72, (available - 88 - 32 - bitmap_bytes - 8 - 72) & ~7u,
                                   &growth->runs);
        if (!pairs_bytes)
            return ERROR_DISK_FULL;
        allocation_bytes = (72 + pairs_bytes + 7u) & ~7u;
        NTFSPut32(attr, AT_INDEX_ALLOCATION);
        NTFSPut32(attr + 4, allocation_bytes);
        attr[8] = ATTR_NONRESIDENT_FORM;
        attr[9] = 4;
        NTFSPut16(attr + 10, 64);
        NTFSPut16(attr + 14, growth->allocation_instance);
        NTFSPut64(attr + 24, growth->block_count - 1);
        NTFSPut16(attr + 32, 72);
        NTFSPut64(attr + 40, stream_bytes);
        NTFSPut64(attr + 48, stream_bytes);
        NTFSPut64(attr + 56, stream_bytes);
        NTFSPut64(attr + 64, 0x0030003300490024ULL); /* $I30 */
        attr += allocation_bytes;

        bitmap = WriteResidentNamedAttribute(attr, AT_BITMAP, "$I30", 4, bitmap_bytes, growth->bitmap_instance);
        for (i = 0; i < growth->block_count; ++i)
            SetClusterUsed(bitmap, i, TRUE);
        attr += 32 + bitmap_bytes;
        NTFSPut32(attr, 0xffffffffUL);
        NTFSPut32(record + 24, attr + 8 - record);
        if (growth->new_allocation)
            NTFSPut16(record + 40, growth->bitmap_instance + 1);

    } else {
        /* An emptied directory can release every index block. */
        memset(attr, 0, available);
        value = WriteResidentNamedAttribute(attr, AT_INDEX_ROOT, "$I30", 4, 48, growth->root_instance);
        NTFSPut32(value, AT_FILENAME);
        NTFSPut32(value + 4, 1);
        NTFSPut32(value + 8, NTFS_JOURNAL_BYTES);
        value[12] = 1;
        memcpy(value + 16, growth->entries, 32);
        NTFSPut32(value + 24, 32);
        NTFSPut32(attr + 80, 0xffffffffUL);
        NTFSPut32(record + 24, attr + 88 - record);
    }

    for (i = 0; i < growth->bitmap_pages; ++i) {
        struct JournalImages *page = &images[FIRST_DATA_BITMAP_SLOT + i];

        page->before = growth->bitmap + i * NTFS_JOURNAL_BYTES;
        page->after = page->before + growth->bitmap_pages * NTFS_JOURNAL_BYTES;
        if (memcmp(page->before, page->after, NTFS_JOURNAL_BYTES)) {
            page->kind = JOURNAL_VOLUME_BITMAP;
            page->sector = sector + i * NTFS_JOURNAL_SECTORS;
            *mask |= 1u << (FIRST_DATA_BITMAP_SLOT + i);
        }
    }
    return StoreWriteIndex(&growth->root, images, 0, mask);
}

struct NamespaceIndex {
    struct WriteIndex index;
    struct DirectoryGrowth *tree;
};

static LONG ReadNamespaceIndex(struct FSData *volume, UQUAD directory, ULONG extra,
                               UBYTE *scratch, struct JournalImages *image,
                               struct NamespaceIndex *namespace, BOOL rebuild)
{
    LONG err = ERROR_NOT_IMPLEMENTED;

    if (!rebuild)
        err = ReadWriteIndex(volume, directory, scratch, &namespace->index, image);
    if (err == ERROR_NOT_IMPLEMENTED) {
        err = PrepareDirectoryGrowth(volume, directory, extra, scratch, image, &namespace->tree);
        if (!err) {
            namespace->index = namespace->tree->root;
            namespace->index.header = namespace->tree->entries;
        }
    }
    return err;
}

static BOOL RemoveNamespaceKey(struct NamespaceIndex *namespace, const UBYTE *name,
                               ULONG length, UQUAD reference)
{
    UBYTE *key = IndexFileName(namespace->index.header, name, length, reference);

    if (!key)
        return FALSE;
    RemoveLeafKey(namespace->index.header, key);
    if (namespace->tree) {
        --namespace->tree->key_count;
        namespace->tree->locations[reference & MFTREF_MASK].ordinal = 0;
    }
    return TRUE;
}

static LONG StoreNamespaceIndex(struct NamespaceIndex *namespace, struct JournalImages *images,
                                ULONG *mask, UBYTE **bitmap)
{
    struct DirectoryGrowth *tree = namespace->tree;
    LONG err;

    if (!tree)
        return StoreWriteIndex(&namespace->index, images, NTFSGet32(namespace->index.header + 4), mask);
    err = PrepareIndexBitmap(tree, bitmap);
    if (!err)
        err = PackIndexTree(tree);
    if (!err)
        err = StoreGrownDirectory(tree, images, mask);
    return err;
}

static void RebindIndexCursor(struct DirHandle *dir, UQUAD parent, const struct DirectoryGrowth *growth)
{
    if (dir->ioh.first_cluster != parent)
        return;
    dir->index_stale = TRUE;
    if (dir->cur_no != ~(ULONG)0 && dir->cursor_record < growth->records)
        dir->cur_no = growth->locations[dir->cursor_record].ordinal - 1;
}

static void PublishDirectoryGrowth(UQUAD parent, const struct DirectoryGrowth *growth)
{
    struct FSData *volume = growth->volume;
    struct GlobalLock *global_lock;
    struct MinNode *node;
    UQUAD released = growth->runs.old_clusters * NTFS_JOURNAL_SECTORS;
    UQUAD allocated = (UQUAD)growth->block_count * NTFS_JOURNAL_SECTORS;

    if (parent / volume->mft_size == MFT_REC_ROOT) {
        /* The original fixed leaf has been replaced by the new allocation. */
        volume->journal_home[JOURNAL_ROOT_INDEX] = 0;
        volume->journal_limit[JOURNAL_ROOT_INDEX] = 0;
    }
    ForeachNode(&volume->info->root_lock.locks, node)
        RebindIndexCursor(LOCKFROMNODE(node)->dir, parent, growth);
    ForeachNode(&volume->info->locks, global_lock) {
        ULONG id = global_lock->first_cluster / volume->mft_size;
        const struct IndexLocation *key = global_lock->dir_cluster == parent && id < growth->records ?
            &growth->locations[id] : NULL;

        if (key)
            global_lock->dir_entry = key->ordinal - 1;
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if (key && key->ordinal && peer->entry) {
                peer->entry->no = global_lock->dir_entry;
                if (peer->entry->entry)
                    peer->entry->entry->index_vcn = key->vcn;
            }
            RebindIndexCursor(peer->dir, parent, growth);
        }
    }
    if (released <= volume->used_sectors)
        volume->used_sectors = volume->used_sectors - released + allocated;
}

LONG CreateJournalEntry(struct ExtFileLock *relative, UBYTE *name, ULONG length,
                        BOOL is_directory, struct ExtFileLock **result)
{
    struct FSData *volume = glob->data;
    struct DirEntry entry = { .data = volume, .no = 0xfffffffeUL };
    struct WriteIndex index;
    struct DirectoryGrowth *growth = NULL;
    UBYTE *bitmap_storage = NULL;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct ExtFileLock *created = NULL;
    struct DateStamp date;
    UQUAD now, home, directory;
    UBYTE filename[256], *storage, *record, *scratch, *index_header, *next, *key, *info;
    ULONG bytes, key_size, position, ordinal, used, index_length, id, end, j;
    ULONG mask = (1u << JOURNAL_MFT) | (1u << JOURNAL_MFT_BITMAP);
    ULONG attributes = is_directory ? ATTR_DIRECTORY : ATTR_ARCHIVE;
    UWORD sequence, update;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (relative && !(relative->gl->attr & ATTR_DIRECTORY))
        return ERROR_OBJECT_WRONG_TYPE;
    directory = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    if (!ValidJournalName(name, length))
        return ERROR_INVALID_COMPONENT_NAME;
    memcpy(filename, name, length);
    filename[length] = 0;
    entry.entryname = (char *)filename;
    entry.cluster = directory * volume->mft_size;
    entry.entrytype = attributes;

    DateStamp(&date);
    if (!DateStampToNTFS(&date, &now))
        return ERROR_BAD_NUMBER;
    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    storage = AllocVec((2 * JOURNAL_PAGES + 1) * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    for (j = 0; j < JOURNAL_PAGES; ++j) {
        images[j].before = storage + 2 * j * NTFS_JOURNAL_BYTES;
        images[j].after = images[j].before + NTFS_JOURNAL_BYTES;
        images[j].kind = j;
        images[j].sector = volume->journal_home[j];
    }
    scratch = storage + 2 * JOURNAL_PAGES * NTFS_JOURNAL_BYTES;
    record = scratch + NTFS_JOURNAL_BYTES;

    key_size = NTFS_FILE_NAME_FIXED + 2 * length;
    index_length = (16 + key_size + 7u) & ~7u;
    err = ReadWriteIndex(volume, directory, scratch, &index, &images[JOURNAL_ROOT_INDEX]);
    if (!err) {
        index_header = index.header;
        err = FindLeafInsertion(index_header, name, length, &position, &ordinal, &used);
        if (!err && index_length > WriteIndexCapacity(&index) - used)
            err = ERROR_NOT_IMPLEMENTED;
    }
    if (err == ERROR_NOT_IMPLEMENTED) {
        err = PrepareDirectoryGrowth(volume, directory, index_length, scratch,
                                     &images[JOURNAL_ROOT_INDEX], &growth);
        if (!err) {
            index.reference = growth->root.reference;
            index_header = growth->entries;
            err = FindLeafInsertion(index_header, name, length, &position, &ordinal, &used);
            if (!err && index_length > growth->capacity - used)
                err = ERROR_DISK_FULL;
        }
    }
    if (err)
        goto done;

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, images[JOURNAL_MFT_BITMAP].sector, images[JOURNAL_MFT_BITMAP].before))
        goto done;
    end = (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size;
    if (end > NTFS_JOURNAL_BYTES * 8)
        end = NTFS_JOURNAL_BYTES * 8;
    id = (images[JOURNAL_MFT].sector - volume->mft_start) / volume->mft_size;
    for (; id < end; ++id)
        if (!(images[JOURNAL_MFT_BITMAP].before[id / 8] & (1u << (id % 8))))
            break;
    if (id >= end) {
        err = ERROR_DISK_FULL;
        goto done;
    }

    home = volume->mft_start + (UQUAD)id * volume->mft_size;
    images[JOURNAL_MFT].sector = home & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, images[JOURNAL_MFT].sector, images[JOURNAL_MFT].before))
        goto done;
    memcpy(images[JOURNAL_MFT].after, images[JOURNAL_MFT].before, NTFS_JOURNAL_BYTES);
    next = images[JOURNAL_MFT].after + ((home - images[JOURNAL_MFT].sector) << SECTORSIZE_SHIFT);
    memcpy(record, next, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || NTFSGet16(record + 22) || NTFSGet32(record + 44) != id)
        goto done;

    sequence = NTFSGet16(record + 16) + 1;
    update = NTFSGet16(record + NTFSGet16(record + 4));
    if (!sequence)
        sequence = 1;
    memset(record, 0, bytes);
    memcpy(record, "FILE", 4);
    NTFSPut16(record + 4, 48);
    NTFSPut16(record + 6, 3);
    NTFSPut16(record + 16, sequence);
    NTFSPut16(record + 18, 1);
    NTFSPut16(record + 20, 56);
    NTFSPut16(record + 22, FILERECORD_SEGMENT_IN_USE |
        (is_directory ? FILERECORD_NAME_INDEX_PRESENT : 0));
    NTFSPut32(record + 28, bytes);
    NTFSPut16(record + 40, 4);
    NTFSPut32(record + 44, id);
    NTFSPut16(record + 48, update);
    {
        UBYTE *attr = record + 56;

        info = CreateResidentAttribute(&attr, AT_STANDARD_INFORMATION, 72, 0);
        NTFSPut32(info + 32, is_directory ? 0 : ATTR_ARCHIVE);
        /* The volume formatter assigns this descriptor to ordinary files. */
        NTFSPut32(info + 52, 256);
        key = CreateResidentAttribute(&attr, AT_FILENAME, key_size, 1);
        NTFSPut64(key, index.reference);
        for (j = 0; j < 4; ++j) {
            memcpy(info + 8 * j, &now, sizeof(now));
            memcpy(key + 8 + 8 * j, &now, sizeof(now));
        }
        NTFSPut32(key + 56, is_directory ? ATTR_DIRECTORY : ATTR_ARCHIVE);
        key[64] = length;
        key[65] = 1; /* One Win32 name, with no separate DOS alias. */
        for (j = 0; j < length; ++j)
            NTFSPut16(key + NTFS_FILE_NAME_FIXED + 2 * j, name[j]);
        if (is_directory) {
            UBYTE *header, *value;

            CreateProtectionAttribute(&attr, 0, 2);
            header = attr;
            value = CreateResidentAttribute(&attr, AT_INDEX_ROOT, 56, 3) + 8;

            header[9] = 4;
            NTFSPut16(header + 10, 24);
            NTFSPut32(header + 16, 48);
            NTFSPut16(header + 20, 32);
            NTFSPut64(header + 24, 0x0030003300490024ULL); /* $I30 */
            NTFSPut32(value, AT_FILENAME);
            NTFSPut32(value + 4, 1); /* File-name collation. */
            NTFSPut32(value + 8, NTFS_JOURNAL_BYTES);
            value[12] = 1;
            NTFSPut32(value + 16, 16);
            NTFSPut32(value + 20, 32);
            NTFSPut32(value + 24, 32);
            NTFSPut16(value + 40, 16);
            NTFSPut16(value + 44, INDEX_ENTRY_END);
        } else {
            CreateResidentAttribute(&attr, AT_DATA, 0, 2);
            CreateProtectionAttribute(&attr, 0, 3);
        }
        NTFSPut32(attr, 0xffffffffUL);
        NTFSPut32(record + 24, attr + 8 - record);
    }

    InsertLeafKey(index_header, position, used, key, key_size,
                  ((UQUAD)sequence << 48) | id, index_length);
    err = NTFSProtectRecord(record, next, bytes, "FILE");
    if (err)
        goto done;
    if (growth) {
        ++growth->key_count;
        err = PrepareIndexBitmap(growth, &bitmap_storage);
        if (!err)
            err = PackIndexTree(growth);
        if (!err)
            err = StoreGrownDirectory(growth, images, &mask);
        if (!err && !FlushJournalDevice(volume))
            err = ERROR_UNKNOWN;
    } else {
        err = StoreWriteIndex(&index, images, used + index_length, &mask);
    }
    if (err)
        goto done;
    memcpy(images[JOURNAL_MFT_BITMAP].after, images[JOURNAL_MFT_BITMAP].before, NTFS_JOURNAL_BYTES);
    images[JOURNAL_MFT_BITMAP].after[id / 8] |= 1u << (id % 8);

    /* Reserve the open handle before publishing the directory entry. */
    err = ERROR_NO_FREE_STORE;
    entry.entry = AllocMem(sizeof(*entry.entry), MEMF_ANY | MEMF_CLEAR);
    if (!entry.entry)
        goto done;
    entry.entry->data = volume;
    entry.entry->mftrec_no = id;
    entry.entry->indexed_sequence = sequence;
    entry.entry->index_vcn = directory == MFT_REC_ROOT ? 0 : ~(UQUAD)0;
    entry.entry->buf = AllocMem(bytes, MEMF_ANY);
    if (!entry.entry->buf)
        goto done;
    memcpy(entry.entry->buf, next, bytes);
    err = NTFSRestoreRecord(entry.entry->buf, bytes, "FILE");
    if (err)
        goto done;
    err = LockFile(&entry, is_directory ? SHARED_LOCK : EXCLUSIVE_LOCK, &created);
    if (err)
        goto done;

    err = CommitJournal(volume, images, mask);
    if (err) {
        FreeLock(created);
        goto done;
    }
    if (growth)
        PublishDirectoryGrowth(created->gl->dir_cluster, growth);
    else
        PublishIndexEdit(created, ordinal, TRUE);
    created->can_overwrite = !is_directory;
    NotifyEntryAdded(created);
    *result = created;

done:
    if (entry.entry) {
        if (entry.entry->buf)
            FreeMem(entry.entry->buf, bytes);
        FreeMem(entry.entry, sizeof(*entry.entry));
    }
    ReleaseDirectoryGrowth(growth);
    FreeVec(bitmap_storage);
    FreeVec(storage);
    return err;
}

/* Only free streams whose allocations this write profile knows how to release. */
static const UBYTE *GetSimpleEntryName(struct NTFSMFTEntry *entry, BOOL directory,
                                 const struct MFTAttr **data, ULONG *name_size)
{
    const struct MFTRecordEntry *record = (const struct MFTRecordEntry *)entry->buf;
    struct NTFSMFTAttr at;
    const struct MFTAttr *protection, *metadata, *index = NULL, *bitmap = NULL;
    const UBYTE *name = NULL;
    UBYTE *pos, *end;
    ULONG streams = 0;

    if (!ValidateMFTRecord((struct MFTRecordEntry *)entry->buf, entry->data->mft_size << SECTORSIZE_SHIFT) ||
        AROS_LE2WORD(record->flags) != (FILERECORD_SEGMENT_IN_USE |
                                      (directory ? FILERECORD_NAME_INDEX_PRESENT : 0)) ||
        !entry->indexed_sequence || entry->indexed_sequence != AROS_LE2WORD(record->sequence_number) ||
        AROS_LE2WORD(record->link_count) != 1 || NTFSGet64(entry->buf + 32))
        return NULL;

    protection = ProtectionAttribute(entry);
    metadata = MetadataAttribute(entry);
    if (directory) {
        index = JournalAttribute(entry, AT_INDEX_ALLOCATION, "$I30");
        bitmap = JournalAttribute(entry, AT_BITMAP, "$I30");
        if (!!index != !!bitmap)
            return NULL;
    }
    INIT_MFTATTRIB(&at, entry);
    pos = (UBYTE *)at.attr_nxt;
    end = entry->buf + AROS_LE2LONG(record->bytes_in_use);
    while (pos < end && end - pos >= sizeof(ULONG)) {
        struct MFTAttr *attr = (struct MFTAttr *)pos;
        ULONG type = AROS_LE2LONG(attr->type), value_length;

        if (type == 0xffffffffUL)
            return streams == 3 ? name : NULL;
        if (!NTFSAttributeFits(&at, attr) || attr->attrflags)
            return NULL;
        if (attr == protection || attr == metadata || attr == index || attr == bitmap ||
            (type == AT_SECURITY_DESCRIPTOR &&
            !attr->attrname_length && attr->residentflag == ATTR_RESIDENT_FORM)) {
            pos += AROS_LE2LONG(attr->length);
            continue;
        }
        switch (type) {
            case AT_STANDARD_INFORMATION:
                if (attr->attrname_length || attr->residentflag != ATTR_RESIDENT_FORM)
                    return NULL;
                break;
            case AT_FILENAME:
                value_length = AROS_LE2LONG(attr->data.resident.value_length);
                if (name || attr->attrname_length || attr->residentflag != ATTR_RESIDENT_FORM ||
                    value_length < NTFS_FILE_NAME_FIXED)
                    return NULL;
                name = pos + AROS_LE2WORD(attr->data.resident.value_offset);
                if (!name[64] || name[65] == 2 || name[65] > 3 ||
                    value_length != NTFS_FILE_NAME_FIXED + 2u * name[64])
                    return NULL;
                *name_size = value_length;
                break;
            case AT_DATA:
                if (directory || *data || attr->attrname_length)
                    return NULL;
                *data = attr;
                break;
            case AT_INDEX_ROOT:
                if (!directory || attr->residentflag != ATTR_RESIDENT_FORM)
                    return NULL;
                break;
            default:
                return NULL;
        }
        ++streams;
        pos += AROS_LE2LONG(attr->length);
    }
    return NULL;
}

LONG DeleteJournalEntry(struct ExtFileLock *lock)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct JournalImages *mft_bitmap = &images[JOURNAL_MFT_BITMAP];
    struct NamespaceIndex parent = {0};
    const struct MFTAttr *data = NULL;
    const UBYTE *name;
    UBYTE *storage, *bitmap_storage = NULL, *scratch, *record, *target, *at;
    UQUAD sector, id, parent_id, old_sectors = 0;
    ULONG bytes, name_size, ordinal, mask;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD)
        return ERROR_DELETE_PROTECTED;
    if (lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    if ((lock->gl->attr & ATTR_SYSTEM) || (lock->gl->protection & FIBF_DELETE))
        return ERROR_DELETE_PROTECTED;
    parent_id = lock->gl->dir_cluster / volume->mft_size;
    id = entry->mftrec_no;
    if (id == parent_id || id >= NTFS_JOURNAL_BYTES * 8)
        return ERROR_NOT_IMPLEMENTED;
    sector = volume->mft_start + id * volume->mft_size;
    file_page->kind = JOURNAL_MFT;
    file_page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    if (!JournalPageFits(volume, JOURNAL_MFT, file_page->sector) ||
        sector - file_page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    name = GetSimpleEntryName(entry, directory, &data, &name_size);
    if (!name || (!directory && !data))
        return ERROR_NOT_IMPLEMENTED;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    storage = AllocVec((2 * JOURNAL_PAGES + 1) * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    file_page->before = storage;
    file_page->after = storage + NTFS_JOURNAL_BYTES;
    mft_bitmap->kind = JOURNAL_MFT_BITMAP;
    mft_bitmap->sector = volume->journal_home[JOURNAL_MFT_BITMAP];
    mft_bitmap->before = storage + 2 * JOURNAL_MFT_BITMAP * NTFS_JOURNAL_BYTES;
    mft_bitmap->after = mft_bitmap->before + NTFS_JOURNAL_BYTES;
    images[JOURNAL_ROOT_INDEX].before = storage + 2 * JOURNAL_ROOT_INDEX * NTFS_JOURNAL_BYTES;
    images[JOURNAL_ROOT_INDEX].after = images[JOURNAL_ROOT_INDEX].before + NTFS_JOURNAL_BYTES;
    scratch = storage + 2 * JOURNAL_PAGES * NTFS_JOURNAL_BYTES;
    record = scratch + NTFS_JOURNAL_BYTES;

    if (directory) {
        struct WriteIndex child;

        err = ReadResidentWriteIndex(volume, id, scratch, &child, &images[JOURNAL_ROOT_INDEX], FALSE);
        if (err)
            goto done;
        at = child.header + NTFSGet32(child.header);
        if (child.header[12] ||
            NTFSGet32(child.header + 4) - NTFSGet32(child.header) != 16 ||
            NTFSGet16(at + 8) != 16 || NTFSGet16(at + 10) || NTFSGet16(at + 12) != INDEX_ENTRY_END) {
            err = ERROR_DIRECTORY_NOT_EMPTY;
            goto done;
        }
    }
    err = ReadWriteIndex(volume, parent_id, scratch, &parent.index, &images[JOURNAL_ROOT_INDEX]);
    if (err == ERROR_NOT_IMPLEMENTED) {
        err = ReadWriteIndexKey(lock, entry, scratch, &parent.index, &images[JOURNAL_ROOT_INDEX]);
        if (!err) {
            UBYTE *header = parent.index.header;
            UBYTE *first = header + NTFSGet32(header);

            /* Removing a key from a nonempty leaf leaves all separators in place.
             * Keep this path available even when the disk has no spare blocks.
             */
            if (header[12] || NTFSGet32(header + 4) - NTFSGet32(header) <= NTFSGet16(first + 8) + 16u)
                err = ERROR_NOT_IMPLEMENTED;
        }
        if (err == ERROR_NOT_IMPLEMENTED)
            err = ReadNamespaceIndex(volume, parent_id, 0, scratch, &images[JOURNAL_ROOT_INDEX], &parent, TRUE);
    }
    if (err)
        goto done;
    err = ERROR_OBJECT_WRONG_TYPE;
    if (NTFSGet64(name) != parent.index.reference)
        goto done;
    if (!RemoveNamespaceKey(&parent, name, name_size, ((UQUAD)entry->indexed_sequence << 48) | id))
        goto done;
    ordinal = lock->gl->dir_entry;

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, file_page->sector, file_page->before) ||
        AccessJournalBlock(volume, FALSE, mft_bitmap->sector, mft_bitmap->before) ||
        !ClusterAllocated(mft_bitmap->before, id))
        goto done;
    memcpy(file_page->after, file_page->before, NTFS_JOURNAL_BYTES);
    target = file_page->after + ((sector - file_page->sector) << SECTORSIZE_SHIFT);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, entry->buf, bytes))
        goto done;

    mask = (1u << JOURNAL_MFT) | (1u << JOURNAL_MFT_BITMAP);
    if (data && data->residentflag == ATTR_NONRESIDENT_FORM) {
        UBYTE *attribute = record + ((const UBYTE *)data - entry->buf);
        ULONG ignored_length;
        UQUAD ignored_size;

        old_sectors = AROS_LE2QUAD(data->data.non_resident.allocated_size) >> SECTORSIZE_SHIFT;
        /* Use the same allocation checks as a normal truncate. */
        err = UpdateDataAllocation(volume, data, attribute, AROS_LE2LONG(data->length), entry->size,
            0, TRUE, NULL, 0, 0, images, &mask, &bitmap_storage, &ignored_length, &ignored_size);
        if (err)
            goto done;
        memcpy(record, entry->buf, bytes);
    }

    NTFSPut16(record + 18, 0);
    NTFSPut16(record + 22, 0);
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    err = StoreNamespaceIndex(&parent, images, &mask, &bitmap_storage);
    if (err)
        goto done;
    if (parent.tree && parent.tree->block_count && !FlushJournalDevice(volume)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    memcpy(mft_bitmap->after, mft_bitmap->before, NTFS_JOURNAL_BYTES);
    SetClusterUsed(mft_bitmap->after, id, FALSE);
    err = CommitJournal(volume, images, mask);
    if (!err) {
        if (parent.tree)
            PublishDirectoryGrowth(lock->gl->dir_cluster, parent.tree);
        else
            PublishIndexEdit(lock, ordinal, FALSE);
        if (old_sectors <= volume->used_sectors)
            volume->used_sectors -= old_sectors;
        NotifyEntryRemoved(lock);
    }

done:
    ReleaseDirectoryGrowth(parent.tree);
    FreeVec(bitmap_storage);
    FreeVec(storage);
    return err;
}

static LONG CheckMoveAncestry(struct FSData *volume, UQUAD source, UQUAD parent_reference)
{
    UQUAD records = (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size;
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;

    while (records--) {
        UQUAD parent = parent_reference & 0xffffffffffffULL;
        struct NTFSMFTEntry entry = { .data = volume, .mftrec_no = parent,
            .indexed_sequence = parent_reference >> 48 };
        const struct MFTAttr *data = NULL;
        const UBYTE *name = NULL;
        ULONG name_size;
        LONG err;

        if (parent == MFT_REC_ROOT)
            return 0;
        if (parent == source)
            return ERROR_OBJECT_IN_USE;
        if (!parent || parent >= (volume->journal_limit[JOURNAL_MFT] - volume->mft_start) / volume->mft_size)
            return ERROR_OBJECT_WRONG_TYPE;
        err = InitMFTEntry(&entry, parent);
        if (!err)
            name = GetSimpleEntryName(&entry, TRUE, &data, &name_size);
        if (name)
            parent_reference = NTFSGet64(name);
        FreeMFTAttrib(&entry.attr);
        if (entry.buf)
            FreeMem(entry.buf, bytes);
        if (err || !name)
            return ERROR_OBJECT_WRONG_TYPE;
    }
    return ERROR_OBJECT_WRONG_TYPE;
}

LONG RenameJournalEntry(struct ExtFileLock *lock, struct ExtFileLock *relative,
                        const UBYTE *name, ULONG length)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct NamespaceIndex source = {0}, destination = {0};
    struct NamespaceIndex *output = &source;
    const struct MFTAttr *data = NULL, *name_attr;
    const UBYTE *old_name;
    UBYTE *storage, *record, *target, *attr, *key, *scratch, *bitmap_storage = NULL;
    UQUAD id, reference, sector, parent, new_parent;
    ULONG bytes, old_used, old_key_size, new_key_size, name_at, old_length, new_length;
    ULONG new_ordinal, position, used, index_bytes, i;
    ULONG mask = 1u << JOURNAL_MFT;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD ||
        (lock->gl->attr & ATTR_SYSTEM) || (lock->gl->protection & FIBF_DELETE))
        return ERROR_DELETE_PROTECTED;
    if (lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    if (relative && (relative->data != volume || !(relative->gl->attr & ATTR_DIRECTORY)))
        return ERROR_OBJECT_WRONG_TYPE;
    if (!ValidJournalName(name, length))
        return ERROR_INVALID_COMPONENT_NAME;
    id = entry->mftrec_no;
    parent = lock->gl->dir_cluster / volume->mft_size;
    new_parent = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    if (id == parent || id == new_parent)
        return ERROR_OBJECT_IN_USE;
    old_name = GetSimpleEntryName(entry, directory, &data, &old_key_size);
    name_attr = JournalAttribute(entry, AT_FILENAME, "");
    if (!old_name || !name_attr || AROS_LE2WORD(name_attr->data.resident.value_offset) != 24)
        return ERROR_NOT_IMPLEMENTED;
    reference = ((UQUAD)entry->indexed_sequence << 48) | id;
    sector = volume->mft_start + id * volume->mft_size;
    file_page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    file_page->kind = JOURNAL_MFT;
    if (!JournalPageFits(volume, JOURNAL_MFT, file_page->sector) ||
        sector - file_page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    old_used = NTFSGet32(entry->buf + 24);
    name_at = (const UBYTE *)name_attr - entry->buf;
    old_length = AROS_LE2LONG(name_attr->length);
    new_key_size = NTFS_FILE_NAME_FIXED + 2 * length;
    new_length = (24 + new_key_size + 7u) & ~7u;
    if (new_length > bytes - old_used + old_length)
        return ERROR_DISK_FULL;
    storage = AllocVec(8 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    for (i = 0; i < 3; ++i) {
        images[i].before = storage + 2 * i * NTFS_JOURNAL_BYTES;
        images[i].after = images[i].before + NTFS_JOURNAL_BYTES;
    }
    scratch = storage + 6 * NTFS_JOURNAL_BYTES;
    record = scratch + 2 * NTFS_JOURNAL_BYTES;
    index_bytes = (16 + new_key_size + 7u) & ~7u;
    err = ReadNamespaceIndex(volume, parent, index_bytes, scratch, &images[1], &source, FALSE);
    if (err)
        goto done;
    err = ERROR_OBJECT_WRONG_TYPE;
    if (source.index.reference != NTFSGet64(old_name) ||
        !RemoveNamespaceKey(&source, old_name, old_key_size, reference))
        goto done;
    if (parent != new_parent) {
        err = ReadNamespaceIndex(volume, new_parent, index_bytes, scratch + NTFS_JOURNAL_BYTES,
                                 &images[2], &destination, FALSE);
        if (err)
            goto done;
        output = &destination;
        if (directory) {
            err = CheckMoveAncestry(volume, id, output->index.reference);
            if (err)
                goto done;
        }
    }
    err = FindLeafInsertion(output->index.header, name, length, &position, &new_ordinal, &used);
    if (err)
        goto done;
    if (!output->tree && index_bytes > WriteIndexCapacity(&output->index) - used) {
        ULONG slot = output == &source ? 1 : 2;

        err = ReadNamespaceIndex(volume, new_parent, index_bytes,
                                 scratch + (slot - 1) * NTFS_JOURNAL_BYTES, &images[slot], output, TRUE);
        if (err)
            goto done;
        if (output == &source && !RemoveNamespaceKey(output, old_name, old_key_size, reference)) {
            err = ERROR_OBJECT_WRONG_TYPE;
            goto done;
        }
        err = FindLeafInsertion(output->index.header, name, length, &position, &new_ordinal, &used);
        if (err)
            goto done;
    }
    if (output->tree && index_bytes > output->tree->capacity - used) {
        err = ERROR_DISK_FULL;
        goto done;
    }

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, file_page->sector, file_page->before))
        goto done;
    memcpy(file_page->after, file_page->before, NTFS_JOURNAL_BYTES);
    target = file_page->after + ((sector - file_page->sector) << SECTORSIZE_SHIFT);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, entry->buf, bytes))
        goto done;
    attr = record + name_at;
    memmove(attr + new_length, attr + old_length, old_used - name_at - old_length);
    if (new_length < old_length)
        memset(record + old_used - (old_length - new_length), 0, old_length - new_length);
    NTFSPut32(attr + 4, new_length);
    NTFSPut32(attr + 16, new_key_size);
    NTFSPut32(record + 24, old_used - old_length + new_length);
    key = attr + 24;
    NTFSPut64(key, output->index.reference);
    key[64] = length;
    key[65] = 1; /* The new name is in the Win32 namespace. */
    memset(key + NTFS_FILE_NAME_FIXED, 0, new_length - 24 - NTFS_FILE_NAME_FIXED);
    for (i = 0; i < length; ++i)
        NTFSPut16(key + NTFS_FILE_NAME_FIXED + 2 * i, name[i]);

    InsertLeafKey(output->index.header, position, used, key, new_key_size, reference, index_bytes);
    if (output->tree)
        ++output->tree->key_count;
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    if (output != &source) {
        err = StoreNamespaceIndex(&source, images, &mask, &bitmap_storage);
        if (err)
            goto done;
    }
    err = StoreNamespaceIndex(output, images, &mask, &bitmap_storage);
    if (err)
        goto done;
    if ((source.tree || destination.tree) && !FlushJournalDevice(volume)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    err = CommitJournal(volume, images, mask);
    if (!err) {
        if (!source.tree)
            PublishIndexEdit(lock, lock->gl->dir_entry, FALSE);
        else if (output != &source)
            PublishDirectoryGrowth(lock->gl->dir_cluster, source.tree);
        lock->gl->dir_cluster = new_parent * volume->mft_size;
        if (output->tree)
            PublishDirectoryGrowth(lock->gl->dir_cluster, output->tree);
        else {
            PublishIndexEdit(lock, new_ordinal, TRUE);
            entry->index_vcn = new_parent == MFT_REC_ROOT ? 0 : ~(UQUAD)0;
        }
        lock->entry->cluster = lock->gl->dir_cluster;
        lock->entry->no = lock->gl->dir_entry;
        RefreshTimestampLocks(entry, record, bytes);
        NotifyEntryMoved(lock, parent, directory);
    }

done:
    ReleaseDirectoryGrowth(source.tree);
    ReleaseDirectoryGrowth(destination.tree);
    FreeVec(bitmap_storage);
    FreeVec(storage);
    return err;
}

LONG SetJournalProtection(struct ExtFileLock *lock, ULONG protection)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct JournalImages images[2] = {0};
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct WriteIndex parent;
    const struct MFTAttr *unnamed = NULL, *saved, *standard, *position;
    const UBYTE *name;
    UBYTE *storage, *record, *target, *key, *info, *attr;
    UQUAD sector, id;
    ULONG bytes, name_size, attributes, mask = 1u << JOURNAL_MFT;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0, key_changed;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD || lock->gl->attr & ATTR_SYSTEM)
        return ERROR_OBJECT_WRONG_TYPE;
    if (lock->gl->protection == protection)
        return 0;
    name = GetSimpleEntryName(entry, directory, &unnamed, &name_size);
    if (!name)
        return ERROR_NOT_IMPLEMENTED;
    standard = JournalAttribute(entry, AT_STANDARD_INFORMATION, "");
    if (!standard || AROS_LE2LONG(standard->data.resident.value_length) <
                     STDINFO_FILE_ATTRIBUTES + sizeof(ULONG))
        return ERROR_NOT_IMPLEMENTED;
    saved = ProtectionAttribute(entry);
    position = directory ? JournalAttribute(entry, AT_INDEX_ROOT, "$I30") : unnamed;
    if (!position)
        return ERROR_NOT_IMPLEMENTED;
    id = entry->mftrec_no;
    sector = volume->mft_start + id * volume->mft_size;
    file_page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    file_page->kind = JOURNAL_MFT;
    if (!JournalPageFits(volume, JOURNAL_MFT, file_page->sector) ||
        sector - file_page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    storage = AllocVec(5 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    file_page->before = storage;
    file_page->after = storage + NTFS_JOURNAL_BYTES;
    images[JOURNAL_ROOT_INDEX].before = storage + 2 * NTFS_JOURNAL_BYTES;
    images[JOURNAL_ROOT_INDEX].after = storage + 3 * NTFS_JOURNAL_BYTES;
    record = storage + 5 * NTFS_JOURNAL_BYTES;

    err = ReadWriteIndexKey(lock, entry, storage + 4 * NTFS_JOURNAL_BYTES,
                            &parent, &images[JOURNAL_ROOT_INDEX]);
    if (err)
        goto done;
    err = ERROR_OBJECT_WRONG_TYPE;
    if (parent.reference != NTFSGet64(name))
        goto done;
    key = IndexFileName(parent.header, name, name_size, ((UQUAD)entry->indexed_sequence << 48) | id);
    if (!key)
        goto done;
    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, file_page->sector, file_page->before))
        goto done;
    memcpy(file_page->after, file_page->before, NTFS_JOURNAL_BYTES);
    target = file_page->after + ((sector - file_page->sector) << SECTORSIZE_SHIFT);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, entry->buf, bytes))
        goto done;

    /* Reflect a DOS mask that denies both changes in the native NTFS bit. */
    info = record + ((const UBYTE *)standard - entry->buf) + AROS_LE2WORD(standard->data.resident.value_offset);
    attributes = (protection & (FIBF_DELETE | FIBF_WRITE)) == (FIBF_DELETE | FIBF_WRITE) ? ATTR_READ_ONLY : 0;
    NTFSPut32(info + STDINFO_FILE_ATTRIBUTES,
        (NTFSGet32(info + STDINFO_FILE_ATTRIBUTES) & ~ATTR_READ_ONLY) | attributes);
    NTFSPut32(record + (name - entry->buf) + 56, (NTFSGet32(name + 56) & ~ATTR_READ_ONLY) | attributes);
    key_changed = (NTFSGet32(key + 56) & ATTR_READ_ONLY) != attributes;
    if (key_changed)
        NTFSPut32(key + 56, (NTFSGet32(key + 56) & ~ATTR_READ_ONLY) | attributes);
    if (saved) {
        attr = record + ((const UBYTE *)saved - entry->buf);
        NTFSPut32(attr + AROS_LE2WORD(saved->data.resident.value_offset), protection);
    } else {
        ULONG used = NTFSGet32(record + 24);
        UWORD instance = NTFSGet16(record + 40);
        ULONG offset = (const UBYTE *)position - entry->buf;

        if (!directory) {
            const struct MFTAttr *metadata = MetadataAttribute(entry);

            if (metadata)
                position = metadata;
            offset = (const UBYTE *)position - entry->buf + AROS_LE2LONG(position->length);
        }
        if (bytes - used < DOS_PROTECTION_ATTRIBUTE_BYTES || instance == 0xffff) {
            err = ERROR_DISK_FULL;
            goto done;
        }
        attr = record + offset;
        memmove(attr + DOS_PROTECTION_ATTRIBUTE_BYTES, attr, used - offset);
        CreateProtectionAttribute(&attr, protection, instance);
        NTFSPut32(record + 24, used + DOS_PROTECTION_ATTRIBUTE_BYTES);
        NTFSPut16(record + 40, instance + 1);
    }
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    memcpy(record, target, bytes);
    err = NTFSRestoreRecord(record, bytes, "FILE");
    if (err)
        goto done;
    if (key_changed) {
        err = StoreWriteIndex(&parent, images, NTFSGet32(parent.header + 4), &mask);
        if (err)
            goto done;
    }
    err = CommitJournal(volume, images, mask);
    if (!err) {
        lock->gl->attr = (lock->gl->attr & ~ATTR_READ_ONLY) | attributes;
        lock->gl->protection = protection;
        RefreshTimestampLocks(entry, record, bytes);
        SendNotifyForDate(lock);
    }

done:
    FreeVec(storage);
    return err;
}

LONG SetJournalMetadata(struct ExtFileLock *lock, const UBYTE *comment, ULONG length, ULONG owner)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct JournalImages images[1] = {{ .kind = JOURNAL_MFT }};
    const struct MFTAttr *unnamed = NULL, *metadata, *at;
    const UBYTE *previous = NULL;
    UBYTE *storage, *record, *target, *attr;
    ULONG components = sizeof(DOS_METADATA_STREAM) - 1;
    ULONG bytes, offset, used, name_size, retained_owner = 0, retained_length = 0;
    ULONG old_bytes = 0, new_bytes = 0;
    UWORD instance;
    UQUAD sector, home;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD || lock->gl->attr & ATTR_SYSTEM)
        return ERROR_OBJECT_WRONG_TYPE;
    if (length > DOS_COMMENT_LIMIT)
        return ERROR_COMMENT_TOO_BIG;
    if (comment && memchr(comment, 0, length))
        return ERROR_INVALID_COMPONENT_NAME;
    if (!GetSimpleEntryName(entry, directory, &unnamed, &name_size))
        return ERROR_NOT_IMPLEMENTED;

    metadata = MetadataAttribute(entry);
    if (metadata) {
        const UBYTE *value = (const UBYTE *)metadata + AROS_LE2WORD(metadata->data.resident.value_offset);

        retained_owner = NTFSGet32(value);
        retained_length = AROS_LE2LONG(metadata->data.resident.value_length) - sizeof(ULONG);
        previous = value + sizeof(ULONG);
    }
    if (comment) {
        owner = retained_owner;
        if (length == retained_length && (!length || !memcmp(previous, comment, length)))
            return 0;
    } else {
        if (owner == retained_owner)
            return 0;
        comment = previous;
        length = retained_length;
    }

    used = NTFSGet32(entry->buf + 24);
    instance = NTFSGet16(entry->buf + 40);
    if (metadata) {
        offset = (const UBYTE *)metadata - entry->buf;
        old_bytes = AROS_LE2LONG(metadata->length);
        instance = AROS_LE2WORD(metadata->instance);
    } else {
        if (instance == 0xffff)
            return ERROR_DISK_FULL;
        at = ProtectionAttribute(entry);
        if (!at && directory)
            at = JournalAttribute(entry, AT_INDEX_ROOT, "$I30");
        if (at)
            offset = (const UBYTE *)at - entry->buf;
        else if (unnamed)
            offset = (const UBYTE *)unnamed - entry->buf + AROS_LE2LONG(unnamed->length);
        else
            return ERROR_NOT_IMPLEMENTED;
    }
    if (owner || length)
        new_bytes = (NamedDataValueOffset(components) + sizeof(ULONG) + length + 7u) & ~7u;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    if (new_bytes > bytes - used + old_bytes)
        return ERROR_DISK_FULL;
    sector = volume->mft_start + entry->mftrec_no * volume->mft_size;
    home = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    if (!JournalPageFits(volume, JOURNAL_MFT, home) ||
        sector - home > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    storage = AllocVec(2 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    images[0].sector = home;
    images[0].before = storage;
    images[0].after = storage + NTFS_JOURNAL_BYTES;
    record = storage + 2 * NTFS_JOURNAL_BYTES;

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, home, storage))
        goto done;
    memcpy(images[0].after, images[0].before, NTFS_JOURNAL_BYTES);
    target = images[0].after + ((sector - home) << SECTORSIZE_SHIFT);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, entry->buf, bytes))
        goto done;

    attr = record + offset;
    memmove(attr + new_bytes, attr + old_bytes, used - offset - old_bytes);
    if (new_bytes < old_bytes)
        memset(record + used - (old_bytes - new_bytes), 0, old_bytes - new_bytes);
    if (new_bytes) {
        UBYTE *value = WriteResidentNamedAttribute(attr, AT_DATA, DOS_METADATA_STREAM, components,
                                             sizeof(ULONG) + length, instance);

        NTFSPut32(value, owner);
        if (length)
            memcpy(value + sizeof(ULONG), comment, length);
        if (!metadata)
            NTFSPut16(record + 40, instance + 1);
    }
    NTFSPut32(record + 24, used - old_bytes + new_bytes);
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    memcpy(record, target, bytes);
    err = NTFSRestoreRecord(record, bytes, "FILE");
    if (err)
        goto done;
    err = CommitJournal(volume, images, 1u << JOURNAL_MFT);
    if (!err) {
        RefreshTimestampLocks(entry, record, bytes);
        SendNotifyForDate(lock);
    }

done:
    FreeVec(storage);
    return err;
}

void FreeMFTAttrib(struct NTFSMFTAttr *at)
{
    D(bug("[NTFS]: %s(NTFSMFTAttr @ 0x%p)\n", __func__, at));

    if (at == NULL)
        return;

    FreeVec(at->edat_buf);
    at->edat_buf = NULL;
    if (at->emft_buf) {
        FreeMem(at->emft_buf, at->mft->data->mft_size << SECTORSIZE_SHIFT);
        at->emft_buf = NULL;
    }
    if (at->sbuf) {
        FreeMem(at->sbuf, COM_LEN);
        at->sbuf = NULL;
    }
}

IPTR ReadMFTAttribData(struct NTFSMFTAttr *at, struct MFTAttr *attrentry, UBYTE *dest, UQUAD ofs, ULONG len, int cached)
{
    D(UQUAD vcn);
    struct NTFSRunLstEntry runlist_entry, *rle;

    D(
        bug("[NTFS]: %s(ofs = %u; len = %u)\n", __func__, (IPTR)ofs, len);

        bug("[NTFS] %s: NTFSMFTAttr @ 0x%p\n", __func__, at);
        bug("[NTFS] %s: MFTAttr @ 0x%p, dest @ 0x%p\n", __func__, attrentry, dest);
    )

    if (at == NULL || attrentry == NULL || dest == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ~0;
    }

    if (len == 0)
        return 0;
    if (ofs > ~(UQUAD)0 - len)
        return ERROR_OBJECT_WRONG_TYPE;

    memset (&runlist_entry, 0, sizeof(struct NTFSRunLstEntry));
    rle = &runlist_entry;
    rle->attr = at;

    if (!NTFSAttributeFits(at, attrentry)) {
        D(bug("[NTFS] %s: error - invalid attribute length\n", __func__));
        return ~0;
    }

    if (attrentry->residentflag == ATTR_RESIDENT_FORM) {
        ULONG value_offset = AROS_LE2WORD(attrentry->data.resident.value_offset);
        ULONG value_length = AROS_LE2LONG(attrentry->data.resident.value_length);

        D(bug("[NTFS] %s: ATTR_RESIDENT_FORM\n", __func__));

        if (value_offset > AROS_LE2LONG(attrentry->length)) {
            D(bug("[NTFS] %s: error - value offset beyond attribute length\n", __func__));
            return ~0;
        }

        if (ofs > value_length || len > value_length - ofs) {
            D(bug("[NTFS] %s: error - read out of range\n", __func__));
            return ~0;
        }
        CopyMem((UBYTE *)attrentry + value_offset + ofs, dest, len);
        return 0;
    }

    if (AROS_LE2WORD(attrentry->attrflags) & FLAG_COMPRESSED) {
        rle->flags |= RLEFLAG_COMPR;
    } else {
        rle->flags &= ~RLEFLAG_COMPR;
    }
    rle->mappingpair = (UBYTE *)attrentry + AROS_LE2WORD(attrentry->data.non_resident.mapping_pairs_offset);
    rle->mappingend = (UBYTE *)attrentry + AROS_LE2LONG(attrentry->length);

    D(bug("[NTFS] %s: mappingpair @ 0x%p\n", __func__, rle->mappingpair));

    if (rle->flags & RLEFLAG_COMPR) {
        D(bug("[NTFS] %s: ## Compressed\n", __func__));
        if (!cached) {
            D(bug("[NTFS] %s: error - attribute cannot be compressed\n", __func__));
            return ~0;
        }

        if (at->sbuf) {
            if ((ofs & (~(COM_LEN - 1))) == at->save_pos) {
                UQUAD n;

                n = COM_LEN - (ofs - at->save_pos);
                if (n > len)
                    n = len;

                CopyMem(at->sbuf + ofs - at->save_pos, dest, n);
                if (n == len)
                    return 0;

                dest += n;
                len -= n;
                ofs += n;
            }
        } else {
            at->sbuf = AllocMem(COM_LEN, MEMF_ANY);
            if (at->sbuf == NULL) {
                D(bug("[NTFS] %s: error - failed to allocate sbuf\n", __func__));
                return ERROR_NO_FREE_STORE;
            }
            at->save_pos = 1;
        }

        D(vcn =) rle->target_vcn = (ofs >> COM_LOG_LEN) * (COM_SEC / at->mft->data->cluster_sectors);
        rle->target_vcn &= ~0xF;
    } else {
        rle->target_vcn = (ofs >> SECTORSIZE_SHIFT) / at->mft->data->cluster_sectors;
        D(vcn = rle->target_vcn);
    }

    rle->next_vcn = AROS_LE2QUAD(attrentry->data.non_resident.lowest_vcn);
    if (rle->target_vcn < rle->next_vcn)
        return ERROR_OBJECT_WRONG_TYPE;
    rle->curr_lcn = 0;

    D(bug("[NTFS] %s: vcn = %u\n", __func__, vcn));

    while (rle->next_vcn <= rle->target_vcn) {
        D(bug("[NTFS] %s: next_vcn = %u, target_vcn = %u\n", __func__, (IPTR)rle->next_vcn, (IPTR)rle->target_vcn));
        if (ReadNTFSRunList(rle)) {
            D(bug("[NTFS] %s: read_run_list failed\n", __func__));
            return ~0;
        }
    }

    D(bug("[NTFS] %s: next_vcn = %u\n", __func__, (IPTR)rle->next_vcn));

    if (at->flags & AF_GPOS) {
        UQUAD st0, st1, m;

        D(bug("[NTFS] %s: AF_GPOS\n", __func__));

        m = (ofs >> SECTORSIZE_SHIFT) % at->mft->data->cluster_sectors;

        st0 =
            (rle->target_vcn - rle->curr_vcn + rle->curr_lcn) * at->mft->data->cluster_sectors + m;
        st1 = st0 + 1;

        if (st1 ==
                (rle->next_vcn - rle->curr_vcn + rle->curr_lcn) * at->mft->data->cluster_sectors) {
            if (ReadNTFSRunList(rle)) {
                D(bug("[NTFS] %s: read_run_list failed\n", __func__));
                return ~0;
            }
            st1 = rle->curr_lcn * at->mft->data->cluster_sectors;
        }
        *((ULONG *)dest) = AROS_LONG2LE(st0);
        *((ULONG *)(dest + 4)) = AROS_LONG2LE(st1);
        return 0;
    }

    if (!(rle->flags & RLEFLAG_COMPR)) {
        ULONG remaining = len;
        while (remaining != 0) {
            UQUAD sector = ofs >> SECTORSIZE_SHIFT;
            UQUAD vcn = sector / at->mft->data->cluster_sectors;
            ULONG offset = ofs & (at->mft->data->sectorsize - 1);
            ULONG copy = at->mft->data->sectorsize - offset;
            if (copy > remaining)
                copy = remaining;
            while (vcn >= rle->next_vcn)
                if (ReadNTFSRunList(rle))
                    return ERROR_OBJECT_WRONG_TYPE;
            if (rle->flags & RLEFLAG_SPARSE) {
                memset(dest, 0, copy);
            } else {
                UQUAD cluster = vcn - rle->curr_vcn + rle->curr_lcn;
                UQUAD block = cluster * at->mft->data->cluster_sectors +
                    sector % at->mft->data->cluster_sectors;
                if (cluster >= at->mft->data->total_sectors / at->mft->data->cluster_sectors ||
                    block >= at->mft->data->total_sectors)
                    return ERROR_OBJECT_WRONG_TYPE;
                at->mft->cblock = Cache_GetBlock(at->mft->data->cache,
                    block, &at->mft->cbuf);
                if (at->mft->cblock == NULL)
                    return IoErr() ? IoErr() : ERROR_UNKNOWN;
                CopyMem(at->mft->cbuf + offset, dest, copy);
                Cache_FreeBlock(at->mft->data->cache, at->mft->cblock);
                at->mft->cblock = NULL;
            }
            dest += copy;
            ofs += copy;
            remaining -= copy;
        }
        return 0;
    }

    /* Warning : TODO - decompress block */
    D(bug("[NTFS] %s: cannot decompress\n", __func__));
    return ~0;
}

IPTR ReadMFTAttrib(struct NTFSMFTAttr *at, UBYTE *dest, UQUAD ofs, ULONG len, int cached)
{
    struct MFTAttr *save_cur;
    UBYTE attr;
    struct MFTAttr *attrentry;
    IPTR ret;

    D(bug("[NTFS]: %s(NTFSMFTAttr @ 0x%p; ofs = %d; len = %d)\n", __func__, at, (IPTR)ofs, len));

    if (at == NULL || dest == NULL || at->attr_cur == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ~0;
    }

    save_cur = at->attr_cur;
    at->attr_nxt = at->attr_cur;
    attr = *(UBYTE *)at->attr_nxt;
    if (at->flags & AF_ALST) {
        UQUAD vcn;

        D(bug("[NTFS] %s: AF_ALST\n", __func__));

        vcn = ofs / (at->mft->data->cluster_sectors << SECTORSIZE_SHIFT);
        {
            ULONG step = NTFSListEntryLength(at->attr_nxt, at->attr_end);
            if (step == 0)
                return ERROR_OBJECT_WRONG_TYPE;
            attrentry = (struct MFTAttr *)((UBYTE *)at->attr_nxt + step);
            while ((UBYTE *)attrentry < (UBYTE *)at->attr_end) {
                step = NTFSListEntryLength(attrentry, at->attr_end);
                if (step == 0)
                    return ERROR_OBJECT_WRONG_TYPE;
                if (*(UBYTE *)attrentry != attr ||
                    AROS_LE2QUAD(*(UQUAD *)((UBYTE *)attrentry + 8)) > vcn)
                    break;
                at->attr_nxt = attrentry;
                attrentry = (struct MFTAttr *)((UBYTE *)attrentry + step);
            }
        }
    }
    attrentry = FindMFTAttrib(at, attr);
    if (attrentry)
        ret = ReadMFTAttribData(at, attrentry, dest, ofs, len, cached);
    else {
        D(bug("[NTFS] %s: attribute %u not found\n", __func__, attr));
        ret = ~0;
    }
    at->attr_cur = save_cur;
    return ret;
}

static IPTR ReadMFTRecord(struct NTFSMFTEntry *mft, UBYTE *buf, ULONG mft_id)
{
    IPTR err;

    D(bug("[NTFS]: %s(%d)\n", __func__, mft_id));

    if (mft == NULL || buf == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return ~0;
    }

    if (ReadMFTAttrib
            (&mft->data->mft.attr, buf, mft_id * ((UQUAD) mft->data->mft_size << SECTORSIZE_SHIFT),
             mft->data->mft_size << SECTORSIZE_SHIFT, 0)) {
        D(bug("[NTFS] %s: failed to read MFT #%d\n", __func__, mft_id));
        return ~0;
    }
#if defined(DEBUG_MFT)
    D(
        int dumpx;

        bug("[NTFS] %s: MFTRecord #%d Dump -:\n", __func__, mft_id);
        bug("[NTFS] %s: MFTRecord #%d buf @ 0x%p, size %d x %d", __func__, mft_id, buf, mft->data->mft_size, mft->data->sectorsize);

    for (dumpx = 0; dumpx < (mft->data->mft_size * mft->data->sectorsize) ; dumpx ++) {
    if ((dumpx%16) == 0) {
            bug("\n[NTFS] %s:\t%03x:", __func__, dumpx);
        }
        bug(" %02x", ((UBYTE*)buf)[dumpx]);
    }
    bug("\n");
    )
#endif
    err = NTFSRestoreRecord(buf, mft->data->mft_size << SECTORSIZE_SHIFT, "FILE");

    if (err == 0) {
        if (!ValidateMFTRecord((struct MFTRecordEntry *)buf, mft->data->mft_size << SECTORSIZE_SHIFT)) {
            D(bug("[NTFS] %s: MFT record validation failed\n", __func__));
            return ERROR_OBJECT_WRONG_TYPE;
        }
    }

    return err;
}

/* Inhibition permits another program to change this file's data run. */
LONG RecheckOverwriteMFT(struct NTFSMFTEntry *mft)
{
    ULONG bytes = mft->data->mft_size << SECTORSIZE_SHIFT;
    UBYTE *current;
    LONG err;

    if (!mft->buf || mft->mftrec_no > 0xffffffffUL)
        return ERROR_OBJECT_WRONG_TYPE;
    current = AllocMem(bytes, MEMF_ANY);
    if (!current)
        return ERROR_NO_FREE_STORE;
    err = ReadMFTRecord(mft, current, mft->mftrec_no);
    if (!err && memcmp(mft->buf, current, bytes))
        err = ERROR_OBJECT_IN_USE;
    FreeMem(current, bytes);
    return err < 0 ? ERROR_UNKNOWN : err;
}

/* Bootstrap $MFT extension reads without following its attribute list. */
static struct MFTAttr *FindBaseMFTData(struct NTFSMFTAttr *at)
{
    UBYTE *base = at->mft->buf;
    UBYTE *end = base + AROS_LE2LONG(((struct MFTRecordEntry *)base)->bytes_in_use);
    struct MFTAttr *entry = at->attr_nxt;

    while ((UBYTE *)entry < end) {
        if ((ULONG)(end - (UBYTE *)entry) < sizeof(ULONG) ||
            AROS_LE2LONG(entry->type) == 0xffffffffUL ||
            !NTFSAttributeFits(at, entry))
            return NULL;
        if (AROS_LE2LONG(entry->type) == AT_DATA &&
            entry->residentflag == ATTR_NONRESIDENT_FORM &&
            AROS_LE2QUAD(entry->data.non_resident.lowest_vcn) == 0)
            return entry;
        entry = (struct MFTAttr *)((UBYTE *)entry + AROS_LE2LONG(entry->length));
    }
    return NULL;
}

struct MFTAttr *FindMFTAttrib(struct NTFSMFTAttr *at, UBYTE attr)
{
    struct MFTAttr *entry;
    ULONG record_size;
    UBYTE *base, *end;
    D(bug("[NTFS]: %s(attribute %u)\n", __func__, attr));
    if (at == NULL || at->mft == NULL || at->mft->data == NULL || at->mft->buf == NULL)
        return NULL;
    record_size = at->mft->data->mft_size << SECTORSIZE_SHIFT;
    base = at->mft->buf;
    if (!ValidateMFTRecord((struct MFTRecordEntry *)base, record_size))
        return NULL;
    end = base + AROS_LE2LONG(((struct MFTRecordEntry *)base)->bytes_in_use);

    if (!(at->flags & AF_ALST)) {
        while ((UBYTE *)at->attr_nxt >= base && (UBYTE *)at->attr_nxt < end) {
            entry = at->attr_nxt;
            if ((ULONG)(end - (UBYTE *)entry) < sizeof(ULONG))
                return NULL;
            if (AROS_LE2LONG(entry->type) == 0xffffffffUL)
                break;
            if (!NTFSAttributeFits(at, entry))
                return NULL;
            at->attr_cur = entry;
            at->attr_nxt = (struct MFTAttr *)((UBYTE *)entry + AROS_LE2LONG(entry->length));
            if (AROS_LE2LONG(entry->type) == AT_ATTRIBUTE_LIST)
                at->attr_end = entry;
            if (AROS_LE2LONG(entry->type) == attr || attr == 0)
                return entry;
        }
        entry = at->attr_end;
        if (entry == NULL || !NTFSAttributeFits(at, entry))
            return NULL;
        if (at->emft_buf == NULL)
            at->emft_buf = AllocMem(record_size, MEMF_ANY);
        if (at->emft_buf == NULL)
            return NULL;
        if (entry->residentflag == ATTR_NONRESIDENT_FORM) {
            UQUAD length = AROS_LE2QUAD(entry->data.non_resident.data_size);
            if (length == 0 || length > 256 * 1024)
                return NULL;
            at->edat_buf = AllocVec((ULONG)length, MEMF_ANY);
            if (at->edat_buf == NULL)
                return NULL;
            if (ReadMFTAttribData(at, entry, (UBYTE *)at->edat_buf, 0, (ULONG)length, 0))
                return NULL;
            at->attr_nxt = at->edat_buf;
            at->attr_end = (struct MFTAttr *)((UBYTE *)at->edat_buf + (ULONG)length);
        } else {
            at->attr_nxt = (struct MFTAttr *)((UBYTE *)entry + AROS_LE2WORD(entry->data.resident.value_offset));
            at->attr_end = (struct MFTAttr *)((UBYTE *)at->attr_nxt + AROS_LE2LONG(entry->data.resident.value_length));
        }
        at->flags |= AF_ALST;
    }
    while ((UBYTE *)at->attr_nxt < (UBYTE *)at->attr_end) {
        ULONG length = NTFSListEntryLength(at->attr_nxt, at->attr_end);
        UBYTE *list_entry = (UBYTE *)at->attr_nxt;
        UQUAD reference;
        if (length == 0)
            return NULL;
        at->attr_cur = at->attr_nxt;
        at->attr_nxt = (struct MFTAttr *)(list_entry + length);
        if (AROS_LE2LONG(*(ULONG *)list_entry) != attr && attr != 0)
            continue;
        reference = AROS_LE2QUAD(*(UQUAD *)(list_entry + 0x10)) & MFTREF_MASK;
        /* ReadMFTRecord's current API supports 32-bit MFT record numbers. */
        if (reference > 0xffffffffUL)
            return NULL;
        if (at->flags & AF_MMFT) {
            /* Bootstrap an extension record from the base MFT data extent.
             * Using this list again here would recursively read the same record. */
            struct NTFSMFTAttr base_at;
            struct MFTAttr *data;
            INIT_MFTATTRIB(&base_at, at->mft);
            data = FindBaseMFTData(&base_at);
            if (data == NULL)
                return NULL;
            if (ReadMFTAttribData(&base_at, data, (UBYTE *)at->emft_buf,
                reference * record_size, record_size, 0)) {
                FreeMFTAttrib(&base_at);
                return NULL;
            }
            FreeMFTAttrib(&base_at);
            if (NTFSRestoreRecord(at->emft_buf, record_size, "FILE"))
                return NULL;
        } else if (ReadMFTRecord(at->mft, (UBYTE *)at->emft_buf, (ULONG)reference))
            return NULL;
        if (!ValidateMFTRecord((struct MFTRecordEntry *)at->emft_buf, record_size))
            return NULL;
        base = (UBYTE *)at->emft_buf;
        end = base + AROS_LE2LONG(((struct MFTRecordEntry *)base)->bytes_in_use);
        entry = (struct MFTAttr *)(base + AROS_LE2WORD(((struct MFTRecordEntry *)base)->attrs_offset));
        while ((UBYTE *)entry < end) {
            if ((ULONG)(end - (UBYTE *)entry) < sizeof(ULONG) || AROS_LE2LONG(entry->type) == 0xffffffffUL)
                break;
            if (!NTFSAttributeFits(at, entry))
                return NULL;
            if (AROS_LE2LONG(entry->type) == AROS_LE2LONG(*(ULONG *)list_entry) &&
                AROS_LE2WORD(entry->instance) == AROS_LE2WORD(*(UWORD *)(list_entry + 0x18)))
                return entry;
            entry = (struct MFTAttr *)((UBYTE *)entry + AROS_LE2LONG(entry->length));
        }
        return NULL;
    }
    return NULL;
}

struct MFTAttr *MapMFTAttrib(struct NTFSMFTAttr *at, struct NTFSMFTEntry *mft, UBYTE attr)
{
    struct MFTAttr *attrentry;

    D(bug("[NTFS]: %s(%ld)\n", __func__, attr));

    if (at == NULL || mft == NULL) {
        D(bug("[NTFS] %s: NULL pointer parameter\n", __func__));
        return NULL;
    }

    INIT_MFTATTRIB(at, mft);
    if ((attrentry = FindMFTAttrib(at, attr)) == NULL)
        return NULL;

    if ((at->flags & AF_ALST) == 0) {
        while (1) {
            if ((attrentry = FindMFTAttrib(at, attr)) == NULL)
                break;
            if (at->flags & AF_ALST)
                return attrentry;
        }
        FreeMFTAttrib(at);
        INIT_MFTATTRIB(at, mft);
        attrentry = FindMFTAttrib(at, attr);
    }
    return attrentry;
}

IPTR InitMFTEntry(struct NTFSMFTEntry *mft, ULONG mft_id)
{
    struct MFTRecordEntry *record;
    unsigned short flag;

    D(bug("[NTFS]: %s(%ld)\n", __func__, mft_id));

    if (mft == NULL) {
        D(bug("[NTFS] %s: NULL MFT entry pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    mft->buf_filled = 1;

    if (mft->buf != NULL) {
        D(bug("[NTFS] %s: NTFSMFTEntry @ 0x%p in use? (mft->buf != NULL)\n", __func__, mft));
        return ~0;
    }

    mft->buf = AllocMem(mft->data->mft_size << SECTORSIZE_SHIFT, MEMF_ANY);
    if ((record = (struct MFTRecordEntry *)mft->buf) == NULL) {
        return ERROR_NO_FREE_STORE;
    }

    if (ReadMFTRecord(mft, mft->buf, mft_id)) {
        D(bug("[NTFS] %s: failed to read MFT #%d\n", __func__, mft_id));
        FreeMem(mft->buf, mft->data->mft_size << SECTORSIZE_SHIFT);
        mft->buf = NULL;
        return ~0;
    }

    flag = AROS_LE2WORD(record->flags);
    if ((flag & FILERECORD_SEGMENT_IN_USE) == 0) {
        D(bug("[NTFS] %s: MFT not in use!\n", __func__));
        FreeMem(mft->buf, mft->data->mft_size << SECTORSIZE_SHIFT);
        mft->buf = NULL;
        return ~0;
    }

    if ((flag & FILERECORD_NAME_INDEX_PRESENT) == 0) {
        struct MFTAttr *attrentry;

        attrentry = MapMFTAttrib(&mft->attr, mft, AT_DATA);
        if (attrentry == NULL) {
            D(bug("[NTFS] %s: No $DATA in MFT #%d\n", __func__, mft_id));
            FreeMem(mft->buf, mft->data->mft_size << SECTORSIZE_SHIFT);
            mft->buf = NULL;
            return ~0;
        }

        if (attrentry->residentflag == ATTR_RESIDENT_FORM) {
            mft->size = AROS_LE2LONG(*(ULONG *)((IPTR)attrentry + 0x10));
        } else {
            mft->size = AROS_LE2QUAD(*(UQUAD *)((IPTR)attrentry + 0x30));
        }

        if ((mft->attr.flags & AF_ALST) == 0)
            mft->attr.attr_end = 0;	/*  Don't jump to attribute list */
    } else {
        INIT_MFTATTRIB(&mft->attr, mft);
    }

    return 0;
}
LONG
ProcessFSEntry(struct NTFSMFTEntry *diro, struct DirEntry *de, ULONG **countptr,
    UBYTE *idx_base, ULONG idx_bytes)
{
    ULONG *count = NULL;
    UBYTE *np;
    int ns_len;

    D(bug("[NTFS]: %s(NTFSMFTEntry @ %p)\n", __func__, (void *)diro));

    if (!diro || !de)
        return ERROR_REQUIRED_ARG_MISSING;

    if (countptr)
        count = *countptr;

    if (!de->key || !de->key->indx || !diro->data || !idx_base || !idx_bytes)
        return ERROR_INVALID_COMPONENT_NAME;

    UBYTE *idx_end = idx_base + idx_bytes;

    while (1) {
        if (!de->key->pos)
            return ERROR_INVALID_COMPONENT_NAME;

        if (de->key->pos >= idx_end || de->key->pos < idx_base) {
            de->key->pos = NULL;
            return 0;
        }

        if (idx_end - de->key->pos < 0x10)
            return ERROR_INVALID_COMPONENT_NAME;

        if (de->key->pos[0xC] & INDEX_ENTRY_END) {
            de->key->pos = NULL;
            return 0;
        }

        if (de->key->pos + 8 + sizeof(UWORD) > idx_end)
            return ERROR_INVALID_COMPONENT_NAME;

        UWORD step_tmp;
        memcpy(&step_tmp, de->key->pos + 8, sizeof(UWORD));
        UWORD step = AROS_LE2WORD(step_tmp);
        if (step < 0x10 || step > idx_end - de->key->pos)
            return ERROR_INVALID_COMPONENT_NAME;

        if (de->key->pos + 0x50 + 2 > idx_end) {
            de->key->pos += step;
            continue;
        }

        np = de->key->pos + 0x50;
        ns_len = (UBYTE)*np++;
        UBYTE ns_type = *np++;

        if (ns_len <= 0 || ns_len > 255) {
            de->key->pos += step;
            continue;
        }

        size_t name_bytes = (size_t)ns_len * 2;
        if (np + name_bytes > idx_end) {
            de->key->pos += step;
            continue;
        }

        if (ns_type != 2) {
            if (de->key->pos + 4 + sizeof(UWORD) > idx_end) {
                de->key->pos += step;
                continue;
            }

            UWORD mft_high_tmp;
            memcpy(&mft_high_tmp, de->key->pos + 4, sizeof(UWORD));
            if (AROS_LE2WORD(mft_high_tmp)) {
                de->key->pos += step;
                continue;
            }

            if (de->key->pos + 0x48 + sizeof(ULONG) > idx_end) {
                de->key->pos += step;
                continue;
            }

            ULONG entrytype_tmp;
            memcpy(&entrytype_tmp, de->key->pos + 0x48, sizeof(ULONG));
            ULONG entrytype = AROS_LE2LONG(entrytype_tmp);

            if (de->data) {
                if (count)
                    (*count)++;

                if (!de->entry)
                    de->entry = AllocMem(sizeof(struct NTFSMFTEntry), MEMF_ANY | MEMF_CLEAR);
                if (!de->entry)
                    return ERROR_NO_FREE_STORE;

                de->entry->data = diro->data;

                ULONG mftrec_tmp;
                memcpy(&mftrec_tmp, de->key->pos, sizeof(ULONG));
                de->entry->mftrec_no = AROS_LE2LONG(mftrec_tmp);
                de->entry->index_vcn = de->key->indx == diro->buf ? ~(UQUAD)0 :
                    NTFSGet64(de->key->indx + 16);
                if (diro->data->timestamps) {
                    UWORD sequence;
                    memcpy(&sequence, de->key->pos + 6, sizeof(sequence));
                    de->entry->indexed_sequence = AROS_LE2WORD(sequence);
                }
                de->entrytype = entrytype;

                char *entrynamestr = AllocVec(ns_len + 1, MEMF_ANY);
                if (!entrynamestr)
                    return ERROR_NO_FREE_STORE;

                if (de->entryname)
                    FreeVec(de->entryname);
                de->entryname = entrynamestr;

                const UBYTE *charset = glob->from_unicode;
                for (int i = 0; i < ns_len; i++) {
                    UWORD code_tmp;
                    memcpy(&code_tmp, np + (i * 2), sizeof(UWORD));
                    UWORD unicode_char = AROS_LE2WORD(code_tmp);
                    de->entryname[i] = charset[unicode_char];
                }
                de->entryname[ns_len] = '\0';

                D(
                    bug("[NTFS] %s: ", __func__);
                    if (count)
                        bug("<#%lu>", (unsigned long)*count);
                    bug(" Label '%s'\n", de->entryname);
                )

                if ((!count) || (*count == de->no))
                    return 1;
            }
        }

        de->key->pos += step;
    }
    return 0;
}

static int bitcount(ULONG n)
{
#if defined(HAVE_BUILTIN_POPCOUNTL)
    return __builtin_popcount(n);
#else
#if defined(NTFSFS_USEBCHACK)
    unsigned long tmp;

    tmp = n - ((n >> 1) & 0x55555555UL)
            - ((n >> 2) & 0x11111111UL);
    return ((tmp + (tmp >> 3)) & 0x03070707UL) % 63;
#else
    int count = 0;
    while (n) {
        n &= (n - 1);
        count++;
    }
    return count;
#endif
#endif
}

static BOOL NTFSRecordSectors(BYTE encoded, ULONG cluster_sectors, ULONG *sectors)
{
    ULONG count;
    if (encoded > 0)
        count = cluster_sectors * (ULONG)encoded;
    else {
        int bits = -(int)encoded;
        if (bits < SECTORSIZE_SHIFT || bits >= 32)
            return FALSE;
        count = 1UL << (bits - SECTORSIZE_SHIFT);
    }
    if (count == 0 || count > (0xffffffffUL >> SECTORSIZE_SHIFT) ||
        (count & (count - 1)) != 0)
        return FALSE;
    *sectors = count;
    return TRUE;
}

LONG NTFSPartitionRange(struct FSData *fs_data, UQUAD *count)
{
    struct DosEnvec *de = BADDR(glob->fssm->fssm_Environ);
    ULONG bsize = 1UL << SECTORSIZE_SHIFT;
    UQUAD sectors_per_cyl, partition_sectors;
    const UQUAD sector_limit = (~(UQUAD)0 >> SECTORSIZE_SHIFT) + 1;

    /* The rest of this handler currently uses fixed 512-byte sector offsets. */
    if (de->de_SizeBlock != bsize / 4)
        return ERROR_NOT_IMPLEMENTED;
    if (de->de_HighCyl < de->de_LowCyl ||
        !de->de_BlocksPerTrack || !de->de_Surfaces ||
        de->de_Surfaces > sector_limit / de->de_BlocksPerTrack)
        return ERROR_NOT_A_DOS_DISK;

    sectors_per_cyl = (UQUAD)de->de_BlocksPerTrack * de->de_Surfaces;
    if (de->de_HighCyl >= sector_limit / sectors_per_cyl)
        return IOERR_BADADDRESS;

    fs_data->first_device_sector = sectors_per_cyl * de->de_LowCyl;
    partition_sectors = sectors_per_cyl * ((UQUAD)de->de_HighCyl - de->de_LowCyl + 1);
    *count = partition_sectors;

    return 0;
}

LONG ReadBootSector(struct FSData *fs_data )
{
    LONG err;
    ULONG bsize = 1UL << SECTORSIZE_SHIFT;
    UQUAD partition_sectors;
    struct NTFSBootSector *boot;
    UQUAD volserial;
    BOOL invalid = FALSE;
    BOOL clean_volume = FALSE, hibernation_file = FALSE;
    struct JournalReplay replay = {0};
    int i;

    D(bug("[NTFS]: %s()\n", __func__));

    if (fs_data == NULL) {
        D(bug("[NTFS] %s: NULL fs_data pointer\n", __func__));
        return ERROR_REQUIRED_ARG_MISSING;
    }

    err = NTFSPartitionRange(fs_data, &partition_sectors);
    if (err)
        return err;
    fs_data->total_sectors = partition_sectors;
    fs_data->sectorsize = bsize;
    fs_data->overwrite = MountControlIs("overwrite") && ProbeWriteMedia(fs_data);
    {
        struct DosEnvec *env = BADDR(glob->fssm->fssm_Environ);

        fs_data->timestamps = MountControlIs("timestamp-journal") ||
            (env->de_TableSize >= DE_DOSTYPE && env->de_DosType == ID_AROS_NTFS_DISK);
    }
    boot = AllocMem(bsize, MEMF_ANY);
    if (!boot)
        return ERROR_NO_FREE_STORE;

    /*
     * Read the boot sector. We go direct because we don't have a cache yet,
     * and can't create one until we know the sector size, which is held in
     * the boot sector. In practice it doesn't matter - we're going to use
     * this once and once only.
     */
    if ((err = AccessDisk(fs_data, FALSE, 0, 1, (UBYTE *)boot)) != 0) {
        D(bug("[NTFS] %s: failed to read boot block (%ld)\n", __func__, err));
        goto cleanup;
    }

    /* check for  NTFS signature */
    if (boot->oem_name[0] != 'N' || boot->oem_name[1] != 'T' || boot->oem_name[2] != 'F' || boot->oem_name[3] != 'S')
        invalid = TRUE;

    if (invalid) {
        D(bug("[NTFS] %s: invalid NTFS bootsector\n", __func__));
        err = ERROR_NOT_A_DOS_DISK;
        goto cleanup;
    }

    D(bug("[NTFS] %s: NTFSBootsector:\n", __func__));

    fs_data->sectorsize = AROS_LE2WORD(boot->bytes_per_sector);
    if (fs_data->sectorsize != bsize) {
        D(bug("[NTFS] %s: invalid sector size %ld\n", __func__, fs_data->sectorsize));
        err = ERROR_NOT_A_DOS_DISK;
        goto cleanup;
    }

    fs_data->sectorsize_bits = ilog2(fs_data->sectorsize);
    D(bug("[NTFS] %s:\tSectorSize = %ld\n", __func__, fs_data->sectorsize));
    D(bug("[NTFS] %s:\tSectorSize Bits = %ld\n", __func__, fs_data->sectorsize_bits));

    fs_data->cluster_sectors = boot->sectors_per_cluster;
    if (fs_data->cluster_sectors == 0 || (fs_data->cluster_sectors & (fs_data->cluster_sectors - 1)) != 0) {
        D(bug("[NTFS] %s: invalid sectors per cluster\n", __func__));
        err = ERROR_NOT_A_DOS_DISK;
        goto cleanup;
    }

    fs_data->clustersize = fs_data->sectorsize * fs_data->cluster_sectors;
    fs_data->clustersize_bits = ilog2(fs_data->clustersize);
    fs_data->cluster_sectors_bits = fs_data->clustersize_bits - fs_data->sectorsize_bits;

    D(bug("[NTFS] %s:\tSectorsPerCluster = %ld\n", __func__, fs_data->cluster_sectors));
    D(bug("[NTFS] %s:\tClusterSize = %ld\n", __func__, fs_data->clustersize));
    D(bug("[NTFS] %s:\tClusterSize Bits = %ld\n", __func__, fs_data->clustersize_bits));
    D(bug("[NTFS] %s:\tCluster Sectors Bits = %ld\n", __func__, fs_data->cluster_sectors_bits));

    fs_data->total_sectors = AROS_LE2QUAD(boot->number_of_sectors);

    D(bug("[NTFS] %s:\tVolumeSize in sectors = %ld\n", __func__, fs_data->total_sectors));
    D(bug("[NTFS] %s:\t                in bytes = %ld\n", __func__, fs_data->total_sectors * fs_data->sectorsize));
    if (fs_data->total_sectors == 0 || fs_data->total_sectors > partition_sectors) {
        err = IOERR_BADADDRESS;
        goto cleanup;
    }

    if (!NTFSRecordSectors(boot->clusters_per_mft_record, fs_data->cluster_sectors, &fs_data->mft_size) ||
        !NTFSRecordSectors(boot->clusters_per_index_record, fs_data->cluster_sectors, &fs_data->idx_size)) {
        err = ERROR_NOT_A_DOS_DISK;
        goto cleanup;
    }

    if (AROS_LE2QUAD(boot->mft_lcn) >= fs_data->total_sectors / fs_data->cluster_sectors) {
        err = IOERR_BADADDRESS;
        goto cleanup;
    }
    fs_data->mft_start = AROS_LE2QUAD(boot->mft_lcn) * fs_data->cluster_sectors;
    if (fs_data->mft_size > fs_data->total_sectors - fs_data->mft_start) {
        err = IOERR_BADADDRESS;
        goto cleanup;
    }

    D(bug("[NTFS] %s:\tMFTStart = %ld\n", __func__, fs_data->mft_start));

    volserial = AROS_LE2QUAD(boot->volume_serial_number);
    fs_data->cache = Cache_CreateCache(fs_data, 64, 64);
    if (fs_data->cache == NULL) {
        D(bug("[NTFS] %s: failed to create cache\n", __func__));
        err = ERROR_NO_FREE_STORE;
        goto cleanup;
    }

    D(bug("[NTFS] %s: allocated cache @ 0x%p (64,64,%d)\n", __func__, fs_data->cache, fs_data->sectorsize));

    fs_data->mft.buf = AllocMem(fs_data->mft_size * fs_data->sectorsize, MEMF_ANY);
    if (!fs_data->mft.buf) {
        err = ERROR_NO_FREE_STORE;
        goto cleanup;
    }

    fs_data->serial = volserial;

    for (i = 0; i < fs_data->mft_size; i++) {
        if ((fs_data->mft.cblock = Cache_GetBlock(fs_data->cache, fs_data->mft_start + i, &fs_data->mft.cbuf)) == NULL) {
            err = IoErr();
            D(bug("[NTFS] %s: failed to read MFT (error:%ld)\n", __func__, err));
            goto cleanup;
        }
        CopyMem(fs_data->mft.cbuf, fs_data->mft.buf + (i * fs_data->sectorsize), fs_data->sectorsize);
        Cache_FreeBlock(fs_data->cache, fs_data->mft.cblock);
        fs_data->mft.cblock = NULL;
    }

#if defined(DEBUG_MFT)
    D(
        int dumpx;

        bug("[NTFS] %s: MFTRecord Dump -:\n", __func__);
        bug("[NTFS] %s: MFTRecord buf @ 0x%p, size %d x %d", __func__, fs_data->mft.buf, fs_data->mft_size, fs_data->sectorsize);

    for (dumpx = 0; dumpx < (fs_data->mft_size * fs_data->sectorsize) ; dumpx ++) {
    if ((dumpx%16) == 0) {
            bug("\n[NTFS] %s:\t%03x:", __func__, dumpx);
        }
        bug(" %02x", ((UBYTE*)fs_data->mft.buf)[dumpx]);
    }
    bug("\n");
    )
#endif

    fs_data->mft.data = fs_data;
    if ((err = NTFSRestoreRecord(fs_data->mft.buf, fs_data->mft_size << SECTORSIZE_SHIFT, "FILE")) != 0) {
        goto cleanup;
    }

#if defined(DEBUG_MFT)
    D(
        bug("[NTFS] %s: MFTRecord Dump (Post Processing) -:\n", __func__);
        bug("[NTFS] %s: MFTRecord buf @ 0x%p, size %d x %d", __func__, fs_data->mft.buf, fs_data->mft_size, fs_data->sectorsize);

    for (dumpx = 0; dumpx < (fs_data->mft_size * fs_data->sectorsize) ; dumpx ++) {
    if ((dumpx%16) == 0) {
            bug("\n[NTFS] %s:\t%03x:", __func__, dumpx);
        }
        bug(" %02x", ((UBYTE*)fs_data->mft.buf)[dumpx]);
    }
    bug("\n");
    )
#endif

    if (!ValidateMFTRecord((struct MFTRecordEntry *)fs_data->mft.buf,
        fs_data->mft_size << SECTORSIZE_SHIFT)) {
        err = ERROR_OBJECT_WRONG_TYPE;
        goto cleanup;
    }
    if (!MapMFTAttrib(&fs_data->mft.attr, &fs_data->mft, AT_DATA)) {
        D(bug("[NTFS] %s: no $DATA in MFT\n", __func__));
        err = ERROR_NO_FREE_STORE;
        goto cleanup;
    }

    if (fs_data->timestamps) {
        err = StartJournal(fs_data, partition_sectors, volserial, &replay);
        if (err)
            goto cleanup;
    }

    struct DirHandle dh;
    dh.ioh.mft.buf = NULL;
    dh.ioh.mft.mftrec_no = FILE_ROOT;
    if ((err = InitDirHandle(fs_data, &dh, FALSE)) != 0)
        goto cleanup;

    struct DirEntry dir_entry;
    memset(&dir_entry, 0, sizeof(struct DirEntry));
    dir_entry.data = fs_data;
    while ((err = GetDirEntry(&dh, dh.cur_no + 1, &dir_entry)) == 0) {
        struct MFTAttr *attrentry;

        if ((fs_data->overwrite || fs_data->timestamps) && stricmp(dir_entry.entryname, "hiberfil.sys") == 0)
            hibernation_file = TRUE;

        if (strcmp(dir_entry.entryname, "$MFT") == 0) {
            D(bug("[NTFS] %s: ## found $MFT entry\n", __func__));

            INIT_MFTATTRIB(&dir_entry.entry->attr, dir_entry.entry);
            attrentry = FindMFTAttrib(&dir_entry.entry->attr, AT_STANDARD_INFORMATION);
            if ((attrentry) && (attrentry->residentflag == ATTR_RESIDENT_FORM) && (AROS_LE2LONG(attrentry->data.resident.value_length) > 0)) {
                UQUAD ntfstv;
                attrentry = (struct MFTAttr *)((IPTR)attrentry + AROS_LE2WORD(attrentry->data.resident.value_offset));
                ntfstv = *(UQUAD *)attrentry;

                D(bug("[NTFS] %s: nfstime     = %d\n", __func__, ntfstv));

                NTFS2DateStamp(&ntfstv, &fs_data->volume.create_time);

                D(bug("[NTFS] %s:\tVolumeDate: %ld days, %ld, minutes, %ld ticks \n", __func__, fs_data->volume.create_time.ds_Days, fs_data->volume.create_time.ds_Minute, fs_data->volume.create_time.ds_Tick));
            }
        } else if (strcmp(dir_entry.entryname, "$Volume") == 0) {
            D(bug("[NTFS] %s: ## found $Volume label entry\n", __func__));

            if ((fs_data->overwrite || fs_data->timestamps) && dir_entry.entry->mftrec_no == MFT_REC_VOLUME) {
                UBYTE information[12];
                struct NTFSMFTAttr info = {0};
                if (MapMFTAttrib(&info, dir_entry.entry, AT_VOLUME_INFORMATION) &&
                    ReadMFTAttrib(&info, information, 0, sizeof(information), 0) == 0) {
                    /* NTFS 3.1 major/minor and volume flags follow eight reserved bytes. */
                    clean_volume = information[8] == 3 && information[9] == 1 &&
                        information[10] == 0 && information[11] == 0;
                }
                FreeMFTAttrib(&info);
            }

            INIT_MFTATTRIB(&dir_entry.entry->attr, dir_entry.entry);
            attrentry = FindMFTAttrib(&dir_entry.entry->attr, AT_VOLUME_NAME);
            if ((attrentry) && (attrentry->residentflag == ATTR_RESIDENT_FORM) && (AROS_LE2LONG(attrentry->data.resident.value_length) > 0)) {
                int i;
                int name_len = AROS_LE2LONG(attrentry->data.resident.value_length) / 2;
                fs_data->volume.name[0] = (UBYTE)(name_len + 1);
                attrentry = (struct MFTAttr *)((IPTR)attrentry + AROS_LE2WORD(attrentry->data.resident.value_offset));

                if (fs_data->volume.name[0] > 30)
                    fs_data->volume.name[0] = 30;

                for (i = 0; i < fs_data->volume.name[0] - 1; i++) {
                    UWORD unicode_char = AROS_LE2WORD(*((UWORD *)((IPTR)attrentry + (i * 2))));
                    if (unicode_char <= 65535 && glob->from_unicode)
                        fs_data->volume.name[i + 1] = glob->from_unicode[unicode_char];
                    else
                        fs_data->volume.name[i + 1] = '?';
                }
                fs_data->volume.name[fs_data->volume.name[0]] = '\0';

                D(bug("[NTFS] %s:\tVolumeLabel = '%s'\n", __func__, &fs_data->volume.name[1]));
            }
        } else if (strcmp(dir_entry.entryname, "$Bitmap") == 0) {
            struct NTFSMFTAttr bitmapatrr;
            UBYTE *MFTBitmap;
            int i, allocated = 0;

            D(bug("[NTFS] %s: ## found $Bitmap entry\n", __func__));
            D(bug("[NTFS] %s: ## size = %u\n", __func__, dir_entry.entry->size));

            MFTBitmap = AllocVec(dir_entry.entry->size, MEMF_ANY);
            if (MFTBitmap == NULL) {
                D(bug("[NTFS] %s: failed to allocate bitmap buffer\n", __func__));
                continue;
            }

            INIT_MFTATTRIB(&bitmapatrr, dir_entry.entry);
            if (MapMFTAttrib (&bitmapatrr, dir_entry.entry, AT_DATA)) {
                if (ReadMFTAttrib(&bitmapatrr, MFTBitmap, 0, dir_entry.entry->size, 0) == 0) {
                    D(bug("[NTFS] %s: read $Bitmap into buffer @ 0x%p\n", __func__, MFTBitmap));
                    for (i = 0; i < (dir_entry.entry->size / 4); i++) {
                        allocated += bitcount(*(ULONG *)(MFTBitmap + (i * 4)));
                    }
                    D(bug("[NTFS] %s: allocated = %u\n", __func__, allocated));
                    fs_data->used_sectors = allocated * fs_data->cluster_sectors;
                }
            }
            FreeVec(MFTBitmap);
        }
    }

    ReleaseDirHandle(&dh);
    if (err != ERROR_OBJECT_NOT_FOUND)
        goto cleanup;

    if (!fs_data->volume.name[0]) {
        const char digits[] = "0123456789abcdef";

        for (i = 0; i < 16; ++i)
            fs_data->volume.name[i + 1] = digits[(volserial >> (60 - i * 4)) & 15];
        fs_data->volume.name[0] = 17;
        fs_data->volume.name[17] = 0;
    }

    fs_data->timestamps = fs_data->timestamps && clean_volume && !hibernation_file;
    if (replay.mask) {
        err = fs_data->timestamps ? ReplayJournal(fs_data, &replay) : ERROR_DISK_WRITE_PROTECTED;
        if (err)
            goto cleanup;
        ReleaseJournalReplay(fs_data, &replay);
    }
    fs_data->overwrite = clean_volume && !hibernation_file && CheckWriteMedia(fs_data);
    bug("[NTFS] %s: successfully detected NTFS Filesystem.\n", __func__);

    FreeMem(boot, bsize);
    return 0;

cleanup:
    ReleaseJournalReplay(fs_data, &replay);
    if (boot)
        FreeMem(boot, bsize);

    FreeBootSector(fs_data);

    return err;
}

void FreeBootSector(struct FSData *fs_data)
{
    D(bug("[NTFS]: %s()\n", __func__));

    if (fs_data == NULL)
        return;

    D(bug("[NTFS] %s: removing NTFSBootsector from memory\n", __func__));

    FreeMFTAttrib(&fs_data->mft.attr);
    if (fs_data->mft.buf) {
        FreeMem(fs_data->mft.buf, fs_data->mft_size << SECTORSIZE_SHIFT);
        fs_data->mft.buf = NULL;
    }

    if (fs_data->cache) {
        Cache_DestroyCache(fs_data->cache);
        fs_data->cache = NULL;
    }
}
