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
#include <stdlib.h>
#include "ntfs_log_memory.h"
#include <string.h>
#include <ctype.h>

#include "ntfs_fs.h"
#include "ntfs_constants.h"
#include "ntfs_protos.h"
#include "journal.h"
#include "ntfs_record.h"
#include "ntfs_log.h"
#include "ntfs_log_image.h"
#include "ntfs_log_write.h"
#include "ntfs_format.h"
#include "charset.h"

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

/* A type may have several named streams, each starting at VCN zero. */
static BOOL SameAttributeListStream(const struct MFTAttr *left, const struct MFTAttr *right)
{
    const UBYTE *a = (const UBYTE *)left, *b = (const UBYTE *)right;

    return NTFSGet32(a) == NTFSGet32(b) && a[6] == b[6] &&
        (!a[6] || !memcmp(a + a[7], b + b[7], 2u * a[6]));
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
    if (!memcmp(magic, "FILE", 4) && !NTFSOrderFileNames(record, disk_record, bytes))
        return ERROR_OBJECT_WRONG_TYPE;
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

            if (!NTFSListEntryLength(rle->attr->attr_cur, rle->attr->attr_end) ||
                !NTFSListEntryLength(rle->attr->attr_nxt, rle->attr->attr_end) ||
                !SameAttributeListStream(rle->attr->attr_cur, rle->attr->attr_nxt))
                return ~0;
            mappos = FindMFTAttrib(rle->attr, *(UBYTE *)rle->attr->attr_cur);

            if (mappos) {
                D(bug("[NTFS] %s: 'RUN'\n", __func__));
                if (mappos->residentflag == ATTR_RESIDENT_FORM) {
                    D(bug("[NTFS] %s: $DATA should be non-resident\n", __func__));
                    return ~0;
                }

                if (!NTFSAttributeFits(rle->attr, mappos) ||
                    AROS_LE2QUAD(mappos->data.non_resident.lowest_vcn) != rle->next_vcn)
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

/* Overwrite initialized data. Compressed units go through the native log. */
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
    UQUAD size, initialized, allocated, clusters;
    struct NTFSNativeDataRun runs[NTFS_NATIVE_INLINE_BITMAPS - 1];
    unsigned count = 0, i;

    if (mft->mftrec_no < MFT_FIRST_USER_RECORD ||
        !ValidateMFTRecord(record, volume->mft_size << SECTORSIZE_SHIFT) ||
        !record->link_count || (!volume->native_logging && AROS_LE2WORD(record->link_count) != 1) ||
        (AROS_LE2WORD(record->flags) & FILERECORD_NAME_INDEX_PRESENT))
        return ERROR_NOT_IMPLEMENTED;

    INIT_MFTATTRIB(&at, mft);
    end = mft->buf + AROS_LE2LONG(record->bytes_in_use);
    entry = at.attr_nxt;
    while ((UBYTE *)entry < end && end - (UBYTE *)entry >= sizeof(ULONG)) {
        ULONG type = AROS_LE2LONG(entry->type);
        if (type == 0xffffffffUL)
            break;
        if (!NTFSAttributeFits(&at, entry) || type == AT_REPARSE_POINT)
            return ERROR_NOT_IMPLEMENTED;
        if (type == AT_ATTRIBUTE_LIST)
            return volume->native_logging ? OverwriteNativeExtents(mft, pos, src, bytes, written) :
                ERROR_NOT_IMPLEMENTED;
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
        AROS_LE2QUAD(data->data.non_resident.lowest_vcn) != 0 ||
        (file_attributes & (ATTR_SYSTEM | ATTR_DOSDIRECTORY | ATTR_DEVICE |
            ATTR_REPARSE | ATTR_OFFLINE | ATTR_ENCRYPTED)))
        return ERROR_NOT_IMPLEMENTED;
    if (file_attributes & ATTR_READ_ONLY)
        return ERROR_WRITE_PROTECTED;
    if (file_attributes & ATTR_COMPRESSED)
        return volume->native_logging ? WriteNativeCompressed(mft, pos, src, bytes, written) :
            ERROR_NOT_IMPLEMENTED;
    if (file_attributes & ATTR_SPARSE)
        return volume->native_logging ? OverwriteNativeExtents(mft, pos, src, bytes, written) :
            ERROR_NOT_IMPLEMENTED;
    if (AROS_LE2WORD(data->attrflags))
        return ERROR_NOT_IMPLEMENTED;

    size = AROS_LE2QUAD(data->data.non_resident.data_size);
    initialized = AROS_LE2QUAD(data->data.non_resident.valid_size);
    allocated = AROS_LE2QUAD(data->data.non_resident.allocated_size);
    if (initialized > size || size > allocated || pos > size || bytes > size - pos)
        return ERROR_SEEK_ERROR;
    /* Bytes above the valid length need a log record to become valid. */
    if (pos > initialized || bytes > initialized - pos)
        return ERROR_NOT_IMPLEMENTED;

    run.mappingpair = (UBYTE *)data + AROS_LE2WORD(data->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)data + AROS_LE2LONG(data->length);
    clusters = volume->total_sectors / volume->cluster_sectors;
    do {
        UQUAD length;

        if (count == (volume->native_logging ? sizeof(runs) / sizeof(runs[0]) : 1u))
            return volume->native_logging ? OverwriteNativeExtents(mft, pos, src, bytes, written) :
                ERROR_NOT_IMPLEMENTED;
        if (ReadNTFSRunList(&run) || (run.flags & RLEFLAG_SPARSE) || run.mappingpair >= run.mappingend ||
            !run.curr_lcn || run.curr_lcn >= clusters)
            return ERROR_NOT_IMPLEMENTED;
        length = run.next_vcn - run.curr_vcn;
        if (length > clusters - run.curr_lcn || run.next_vcn > clusters)
            return ERROR_NOT_IMPLEMENTED;
        for (i = 0; i < count; ++i)
            if (run.curr_lcn < runs[i].lcn + runs[i].clusters && runs[i].lcn < run.curr_lcn + length)
                return ERROR_NOT_IMPLEMENTED;
        runs[count++] = (struct NTFSNativeDataRun){ run.curr_lcn, length };
    } while (*run.mappingpair);
    if (run.next_vcn - 1 != AROS_LE2QUAD(data->data.non_resident.highest_vcn) ||
        allocated != run.next_vcn * volume->clustersize)
        return ERROR_NOT_IMPLEMENTED;

    for (i = 0; i < count && bytes; ++i) {
        UQUAD remaining = runs[i].clusters * volume->clustersize;
        ULONG part;
        LONG err;

        if (pos >= remaining) {
            pos -= remaining;
            continue;
        }
        remaining -= pos;
        part = remaining < bytes ? (ULONG)remaining : bytes;
        err = Cache_Overwrite(volume->cache, runs[i].lcn * volume->cluster_sectors + (pos >> SECTORSIZE_SHIFT),
                              pos & (volume->sectorsize - 1), src, part, written);
        if (err)
            return err;
        src += part;
        bytes -= part;
        pos = 0;
    }
    return bytes ? ERROR_SEEK_ERROR : 0;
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
static struct MFTAttr *FindJournalAttribute(struct NTFSMFTEntry *mft, ULONG type, const char *name, UWORD flags)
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
    return pos < end && end - pos >= sizeof(ULONG) && selected &&
        !(AROS_LE2WORD(selected->attrflags) & ~flags) ? selected : NULL;
}

static struct MFTAttr *JournalAttribute(struct NTFSMFTEntry *mft, ULONG type, const char *name)
{
    return FindJournalAttribute(mft, type, name, 0);
}

static BOOL SparseData(const struct MFTAttr *attr)
{
    return attr->residentflag == ATTR_NONRESIDENT_FORM &&
        AROS_LE2WORD(attr->attrflags) == FLAG_SPARSE;
}

static BOOL CompressedData(const struct MFTAttr *attr)
{
    return attr->residentflag == ATTR_NONRESIDENT_FORM &&
        AROS_LE2WORD(attr->attrflags) == FLAG_COMPRESSED;
}

static UQUAD DataAllocationBytes(const struct MFTAttr *attr)
{
    if (SparseData(attr) || CompressedData(attr)) {
        if (AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset) < 72 ||
            AROS_LE2LONG(attr->length) <= 72)
            return 0;
        return AROS_LE2QUAD(attr->data.non_resident.actual_size);
    }
    return AROS_LE2QUAD(attr->data.non_resident.allocated_size);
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
_Static_assert(DOS_COMMENT_LIMIT == NTFS_NATIVE_COMMENT_MAX, "DOS metadata must fit in FileInfoBlock");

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

static struct DataRun *LoadJournalMFT(struct FSData *volume, struct JournalRun *first,
                                     ULONG *count)
{
    const struct MFTAttr *data = JournalAttribute(&volume->mft, AT_DATA, "");
    struct NTFSRunLstEntry run = {0};
    UQUAD bytes, clusters, limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;
    ULONG i, used = 0, capacity, offset, length;
    struct DataRun *runs;

    if (!data || data->residentflag != ATTR_NONRESIDENT_FORM || data->data.non_resident.lowest_vcn)
        return NULL;
    bytes = AROS_LE2QUAD(data->data.non_resident.valid_size);
    if (!bytes || bytes % NTFS_JOURNAL_BYTES ||
        bytes != AROS_LE2QUAD(data->data.non_resident.data_size) ||
        bytes != AROS_LE2QUAD(data->data.non_resident.allocated_size))
        return NULL;
    clusters = bytes / NTFS_JOURNAL_BYTES;
    offset = AROS_LE2WORD(data->data.non_resident.mapping_pairs_offset);
    length = AROS_LE2LONG(data->length);
    if ((bytes >> 10) > NTFS_PROFILE_MAX_MFT_RECORDS ||
        clusters > limit || AROS_LE2QUAD(data->data.non_resident.highest_vcn) != clusters - 1 ||
        offset >= length)
        return NULL;

    capacity = (length - offset - 1) / 3;
    if (!capacity || !(runs = AllocVec(capacity * sizeof(*runs), MEMF_ANY)))
        return NULL;
    run.mappingpair = (UBYTE *)data + offset;
    run.mappingend = (UBYTE *)data + length;
    while (run.next_vcn < clusters) {
        UQUAD span;

        if (used == capacity || ReadNTFSRunList(&run) || (run.flags & RLEFLAG_SPARSE) ||
            run.next_vcn > clusters || run.curr_lcn >= limit)
            goto fail;
        span = run.next_vcn - run.curr_vcn;
        if (span > limit - run.curr_lcn || (!used && run.curr_lcn * NTFS_JOURNAL_SECTORS != volume->mft_start))
            goto fail;
        for (i = 0; i < used; ++i)
            if (run.curr_lcn < runs[i].lcn + runs[i].clusters && runs[i].lcn < run.curr_lcn + span)
                goto fail;
        runs[used++] = (struct DataRun){run.curr_lcn, span};
    }
    if (run.mappingpair >= run.mappingend || *run.mappingpair)
        goto fail;
    first->sector = volume->mft_start;
    first->sectors = runs[0].clusters * NTFS_JOURNAL_SECTORS;
    first->size = bytes;
    *count = used;
    return runs;

fail:
    FreeVec(runs);
    return NULL;
}

UQUAD JournalMFTRecordSector(const struct FSData *volume, UQUAD number)
{
    UQUAD sector = number * volume->mft_size;
    ULONG i;

    if (volume->journal_units != NTFS_JOURNAL_UNITS)
        return volume->mft_start + sector;
    if (number >= volume->journal_mft_records)
        return 0;
    for (i = 0; i < volume->journal_mft_run_count; ++i) {
        const struct DataRun *run = &volume->journal_mft_runs[i];
        UQUAD span = run->clusters * NTFS_JOURNAL_SECTORS;

        if (sector < span)
            return run->lcn * NTFS_JOURNAL_SECTORS + sector;
        sector -= span;
    }
    return 0;
}

BOOL JournalMFTPage(const struct FSData *volume, UQUAD sector, UQUAD *number)
{
    UQUAD logical = 0;
    ULONG i;

    for (i = 0; i < volume->journal_mft_run_count; ++i) {
        const struct DataRun *run = &volume->journal_mft_runs[i];
        UQUAD first = run->lcn * NTFS_JOURNAL_SECTORS;
        UQUAD span = run->clusters * NTFS_JOURNAL_SECTORS;

        if (sector >= first && sector - first < span) {
            logical += sector - first;
            if (logical < (UQUAD)MFT_FIRST_USER_RECORD * volume->mft_size)
                return FALSE;
            if (number)
                *number = logical / volume->mft_size;
            return TRUE;
        }
        logical += span;
    }
    return FALSE;
}

/* The first run is already excluded by journal_data_first. */
BOOL JournalMFTExtentOverlap(const struct FSData *volume, UQUAD lcn, UQUAD clusters)
{
    UQUAD first = volume->journal_home[JOURNAL_MFT_BITMAP] / NTFS_JOURNAL_SECTORS;
    UQUAD end = volume->journal_limit[JOURNAL_MFT_BITMAP] / NTFS_JOURNAL_SECTORS;
    ULONG i;

    if (lcn < end && first < lcn + clusters)
        return TRUE;

    for (i = 1; i < volume->journal_mft_run_count; ++i) {
        const struct DataRun *part = &volume->journal_mft_runs[i];

        if (lcn < part->lcn + part->clusters && part->lcn < lcn + clusters)
            return TRUE;
    }
    return FALSE;
}

/* The formatter publishes exactly one live leaf at VCN zero. */
static BOOL JournalRootIndex(struct NTFSMFTEntry *mft)
{
    struct MFTAttr *root = FindJournalAttribute(mft, AT_INDEX_ROOT, "$I30", FLAG_COMPRESSED);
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

struct NativeLogStream {
    struct FSData *volume;
    UQUAD sector;
};

static int ReadNativeLog(void *context, uint64_t offset, void *buffer, uint32_t bytes)
{
    struct NativeLogStream *stream = context;

    return !AccessDisk(stream->volume, FALSE, stream->sector + (offset >> SECTORSIZE_SHIFT),
                       bytes >> SECTORSIZE_SHIFT, buffer);
}

static BOOL NativeLogIsClean(struct FSData *volume, BOOL windows_flags)
{
    struct JournalRun data;
    struct NativeLogStream stream = { .volume = volume };
    struct NTFSLogSource source = { .context = &stream, .read = ReadNativeLog };

    if (!JournalRecordRun(volume, FILE_LOGFILE, AT_DATA, "", &data))
        return CheckNativeLogClean(volume, NULL, windows_flags);
    stream.sector = data.sector;
    source.size = NTFSLogBytes(data.size);
    return CheckNativeLogClean(volume, &source, windows_flags);
}

static UWORD FoldASCII(UWORD ch)
{
    return ch >= 'a' && ch <= 'z' ? ch - ('a' - 'A') : ch;
}

static BOOL LoadNameCollation(struct FSData *volume, const struct JournalRun *stream)
{
    UBYTE page[1u << SECTORSIZE_SHIFT];
    ULONG i;

    if (stream->size != 65536u * 2 || AccessDisk(volume, FALSE, stream->sector, 1, page))
        return FALSE;
    volume->upcase_sector = stream->sector;
    for (i = 0; i < 128 && NTFSGet16(page + 2 * i) == FoldASCII(i); ++i)
        ;
    volume->ascii_upcase = i == 128;
    return TRUE;
}

static BOOL SectorInRuns(UQUAD sector, const struct JournalRun *runs, ULONG count)
{
    ULONG i;

    for (i = 0; i < count; ++i)
        if (sector >= runs[i].sector && sector - runs[i].sector < runs[i].sectors)
            return TRUE;
    return FALSE;
}

BOOL JournalHomePages(struct FSData *volume, UQUAD mft_home)
{
    struct JournalRun mft, mirror, index = {0}, mft_bitmap, volume_bitmap;
    struct DataRun *mft_runs = NULL;
    UQUAD homes[JOURNAL_PAGES];
    ULONG i, j, mft_run_count = 0;

    if (!TimestampMFTPage(volume, mft_home))
        return FALSE;
    if (volume->journal_units == NTFS_JOURNAL_V3_UNITS) {
        volume->journal_home[JOURNAL_MFT] = mft_home;
        return TRUE;
    }
    if (volume->idx_size != NTFS_JOURNAL_SECTORS)
        return FALSE;
    if (volume->journal_units == NTFS_JOURNAL_UNITS) {
        mft_runs = LoadJournalMFT(volume, &mft, &mft_run_count);
        if (!mft_runs)
            return FALSE;
    } else if (!JournalRun(&volume->mft, AT_DATA, "", &mft) || mft.sector != volume->mft_start) {
        return FALSE;
    }
    if (!JournalRun(&volume->mft, AT_BITMAP, "", &mft_bitmap) ||
        mft_bitmap.size < ((mft.size >> 10) + 7) / 8 ||
        (volume->journal_units == NTFS_JOURNAL_V4_UNITS && mft_bitmap.sectors != NTFS_JOURNAL_SECTORS) ||
        !JournalRecordRun(volume, MFT_REC_MFTMIRR, AT_DATA, "", &mirror) ||
        mirror.size != NTFS_JOURNAL_BYTES ||
        !JournalRecordRun(volume, MFT_REC_BITMAP, AT_DATA, "", &volume_bitmap) ||
        volume_bitmap.size < (volume->total_sectors / volume->cluster_sectors + 7) / 8)
        goto fail;

    if (!JournalRecordRun(volume, MFT_REC_ROOT, AT_INDEX_ALLOCATION, "$I30", &index) ||
        index.size != NTFS_JOURNAL_BYTES || index.sectors != NTFS_JOURNAL_SECTORS) {
        if (volume->journal_units != NTFS_JOURNAL_UNITS)
            goto fail;
        memset(&index, 0, sizeof(index));
    }

    /* The fixed streams must be distinct, and beyond the boot file. */
    {
        const struct JournalRun runs[] = {mft, mirror, index, mft_bitmap, volume_bitmap};

        for (i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
            if (!runs[i].sectors)
                continue;
            if (runs[i].sector < 2 * NTFS_JOURNAL_SECTORS)
                goto fail;
            for (j = 0; j < i; ++j)
                if (runs[i].sector < runs[j].sector + runs[j].sectors &&
                    runs[j].sector < runs[i].sector + runs[i].sectors)
                    goto fail;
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
                goto fail;
            if (stream->sector + stream->sectors > end)
                end = stream->sector + stream->sectors;
            if (system[i].number == MFT_REC_ATTRDEF)
                reserved = stream->sector + stream->sectors;
            if (system[i].number == MFT_REC_UPCASE && !LoadNameCollation(volume, stream))
                goto fail;
        }
        if (reserved && reserved < volume->total_sectors / NTFS_JOURNAL_SECTORS * NTFS_JOURNAL_SECTORS) {
            const struct JournalRun fixed[] = {mft, mirror, mft_bitmap, volume_bitmap};

            if (!SectorInRuns(reserved, fixed, sizeof(fixed) / sizeof(fixed[0])) &&
                !SectorInRuns(reserved, streams, sizeof(streams) / sizeof(streams[0])))
                volume->journal_root_reserved = reserved;
        }
        {
            const UQUAD original = NTFS_FORMAT_MFT_BITMAP_LCN * NTFS_JOURNAL_SECTORS;
            const struct JournalRun fixed[] = {mft, mirror, index, mft_bitmap, volume_bitmap};
            struct JournalRun boot;

            volume->journal_reclaimed_bitmap = 0;
            if (!SectorInRuns(original, fixed, sizeof(fixed) / sizeof(fixed[0])) &&
                !SectorInRuns(original, streams, sizeof(streams) / sizeof(streams[0])) &&
                JournalRecordRun(volume, MFT_REC_BOOT, AT_DATA, "", &boot) &&
                !SectorInRuns(original, &boot, 1))
                volume->journal_reclaimed_bitmap = NTFS_FORMAT_MFT_BITMAP_LCN;
        }
        if (mft.sector + mft.sectors > end)
            end = mft.sector + mft.sectors;
        for (i = 1; i < mft_run_count; ++i) {
            UQUAD start = mft_runs[i].lcn * NTFS_JOURNAL_SECTORS;
            UQUAD stop = start + mft_runs[i].clusters * NTFS_JOURNAL_SECTORS;

            if (start < end || (mirror.sector >= start && mirror.sector < stop) ||
                (index.sector >= start && index.sector < stop) ||
                (start < mft_bitmap.sector + mft_bitmap.sectors && mft_bitmap.sector < stop))
                goto fail;
        }
        volume->journal_data_first = end / NTFS_JOURNAL_SECTORS;
        volume->journal_mirror = mirror.sector / NTFS_JOURNAL_SECTORS;

        FreeVec(volume->journal_mft_runs);
        volume->journal_mft_runs = mft_runs;
        volume->journal_mft_run_count = mft_run_count;
        volume->journal_mft_records = mft.size >> 10;
        volume->journal_limit[JOURNAL_ROOT_INDEX] = index.sector + index.sectors;
        volume->journal_limit[JOURNAL_MFT_BITMAP] = mft_bitmap.sector + mft_bitmap.sectors;
        volume->journal_limit[JOURNAL_VOLUME_BITMAP] = volume_bitmap.sector + volume_bitmap.sectors;
    }
    memcpy(volume->journal_home, homes, sizeof(homes));
    return TRUE;

fail:
    FreeVec(mft_runs);
    return FALSE;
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
    if (directory >= volume->journal_mft_records ||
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
    ULONG alias;
    ULONG alias_size;
};

static LONG FindJournalFields(struct NTFSMFTEntry *mft, const struct ExtFileLock *lock,
                              BOOL multi, BOOL directory, struct TimestampFields *fields)
{
    struct MFTRecordEntry *record = (struct MFTRecordEntry *)mft->buf;
    struct NTFSMFTAttr at;
    UBYTE *end, *pos;
    UBYTE *info = NULL;
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS];
    UQUAD parent = lock ? lock->gl->dir_cluster / mft->data->mft_size : 0;
    ULONG attributes, links, units = 0, names = 0, first_name = 0, first_size = 0;

    if (!ValidateMFTRecord(record, mft->data->mft_size << SECTORSIZE_SHIFT) ||
        AROS_LE2WORD(record->flags) != (FILERECORD_SEGMENT_IN_USE |
                                      (directory ? FILERECORD_NAME_INDEX_PRESENT : 0)) ||
        mft->indexed_sequence == 0 ||
        mft->indexed_sequence != AROS_LE2WORD(record->sequence_number) ||
        record->base_mft_record.seg_low || record->base_mft_record.seg_high ||
        record->base_mft_record.seg_sn)
        return ERROR_NOT_IMPLEMENTED;

    links = AROS_LE2WORD(record->link_count);
    if (!links || (!multi && links != 1))
        return ERROR_NOT_IMPLEMENTED;
    if (!directory && links > 1 && lock && lock->entry->entryname)
        units = NTFSNameToDisk(mft->data, (const UBYTE *)lock->entry->entryname,
                               strlen(lock->entry->entryname), encoded, FALSE);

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
            if (attributes & (ATTR_SYSTEM | ATTR_DEVICE | ATTR_REPARSE | ATTR_OFFLINE | ATTR_ENCRYPTED |
                              (directory ? 0 : ATTR_DOSDIRECTORY)))
                return ERROR_NOT_IMPLEMENTED;
            fields->standard = info - mft->buf + STDINFO_MODIFIED_TIME;
            if (multi) {
                if (!names || links != names + !!fields->alias_size ||
                    ((directory || fields->alias_size) && names != 1))
                    break;
                if (names == 1) {
                    fields->name = first_name;
                    fields->name_size = first_size;
                }
                if (!fields->name_size)
                    break;
            }
            if (fields->alias_size) {
                const UBYTE *name = mft->buf + fields->name, *alias = mft->buf + fields->alias;

                /* A single Win32 name and its DOS alias describe one link. */
                if (name[65] != 1 || NTFSGet64(name) != NTFSGet64(alias))
                    break;
            }
            if (fields->standard + sizeof(UQUAD) <= AROS_LE2LONG(record->bytes_in_use))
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

            if (entry->residentflag != ATTR_RESIDENT_FORM || entry->attrname_length || entry->attrflags || size < NTFS_FILE_NAME_FIXED)
                break;
            value = pos + AROS_LE2WORD(entry->data.resident.value_offset);
            if (!value[64] || size != NTFS_FILE_NAME_FIXED + 2u * value[64] || value[65] > 3)
                break;
            if (value[65] == 2) {
                if (fields->alias_size)
                    break;
                fields->alias = value - mft->buf;
                fields->alias_size = size;
            } else {
                if (!names++) {
                    first_name = value - mft->buf;
                    first_size = size;
                }
                /* For a hard-linked file, update the name used to open the file. */
                if (units == value[64] && (NTFSGet64(value) & MFTREF_MASK) == parent &&
                    !memcmp(value + NTFS_FILE_NAME_FIXED, encoded, 2 * units)) {
                    if (fields->name_size)
                        break;
                    fields->name = value - mft->buf;
                    fields->name_size = size;
                }
            }
        }
        pos += AROS_LE2LONG(entry->length);
    }
    return ERROR_NOT_IMPLEMENTED;
}

static LONG FindTimestamp(struct ExtFileLock *lock, BOOL multi, struct TimestampFields *fields)
{
    return FindJournalFields(lock->entry->entry, lock, multi, FALSE, fields);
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
        if (NTFSGet64(entry) == reference && key_size == name_size &&
            !memcmp(key, name, sizeof(UQUAD)) && !memcmp(key + 64, name + 64, name_size - 64)) {
            if (found)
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

static void RefreshTimestampLocks(struct NTFSMFTEntry *mft, const UBYTE *record, ULONG bytes, BOOL size_changed)
{
    struct GlobalLock *global_lock;

    ForeachNode(&mft->data->info->locks, global_lock) {
        struct MinNode *node;
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);
            struct NTFSMFTEntry *entry = peer->entry ? peer->entry->entry : NULL;
            if (entry && entry->buf && entry->mftrec_no == mft->mftrec_no &&
                entry->indexed_sequence == mft->indexed_sequence) {
                if (entry->buf != record)
                    memcpy(entry->buf, record, bytes);
                if (size_changed) {
                    entry->size = mft->size;
                    global_lock->size = mft->size;
                }
            }
            if (peer->dir->ioh.mft.mftrec_no == mft->mftrec_no)
                peer->dir->index_stale = TRUE;
        }
    }
}

/* Every handle on a file keeps its own copy of the FILE record. Give the
 * others the record and size that a write through one handle produced.
 */
void RefreshFileLocks(struct NTFSMFTEntry *mft)
{
    if (mft && mft->buf)
        RefreshTimestampLocks(mft, mft->buf, mft->data->mft_size << SECTORSIZE_SHIFT, TRUE);
}

struct WriteIndex {
    struct JournalImages *image;
    UBYTE *record;
    UBYTE *header;
    UQUAD reference;
    ULONG offset;
    ULONG bytes;
    ULONG tail;
    BOOL resize;
    BOOL compressed;
};

/* Check that only attributes sorting after $BITMAP follow a directory index. */
static LONG IndexTrailerBytes(const UBYTE *from, const UBYTE *end, ULONG *bytes)
{
    const UBYTE *at;

    for (at = from; at < end; at += NTFSGet32(at + 4)) {
        ULONG length;

        if (end - at < 24)
            return ERROR_OBJECT_WRONG_TYPE;
        length = NTFSGet32(at + 4);
        if (length < 24 || (length & 7) || length > (ULONG)(end - at))
            return ERROR_OBJECT_WRONG_TYPE;
        if (NTFSGet32(at) <= AT_BITMAP || NTFSGet32(at) == 0xffffffffUL)
            return ERROR_NOT_IMPLEMENTED;
    }
    *bytes = end - from;
    return 0;
}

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
    index->tail = 0;
    index->resize = resize;
    if (volume->journal_units != NTFS_JOURNAL_UNITS ||
        directory >= volume->journal_mft_records)
        return ERROR_NOT_IMPLEMENTED;
    sector = JournalMFTRecordSector(volume, directory);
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
        !NTFSGet16(scratch + 16) || NTFSGet64(scratch + 32) ||
        NTFSGet32(scratch + 44) != directory)
        return ERROR_OBJECT_WRONG_TYPE;

    if (NTFSGet16(scratch + 18) != 1) {
        struct TimestampFields fields = {0};
        LONG err;

        entry.indexed_sequence = NTFSGet16(scratch + 16);
        err = FindJournalFields(&entry, NULL, TRUE, TRUE, &fields);
        if (err)
            return err;
    }
    attribute = FindJournalAttribute(&entry, AT_INDEX_ROOT, "$I30", FLAG_COMPRESSED);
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
    if (resize) {
        UBYTE *after = (UBYTE *)attribute + AROS_LE2LONG(attribute->length), *end = scratch + used - 8;
        UBYTE *stash;
        ULONG tail;
        LONG err;

        if (value[28] || after > end || NTFSGet32(end) != 0xffffffffUL)
            return ERROR_NOT_IMPLEMENTED;
        err = IndexTrailerBytes(after, end, &tail);
        if (err)
            return err;
        /* Park the attributes that follow at the end of the buffer while the
         * index grows or shrinks; StoreWriteIndex puts them back after it. */
        stash = scratch + index->bytes - tail;
        memmove(stash, after, tail);
        memset(after, 0, stash - after);
        NTFSPut32(after, 0xffffffffUL);
        NTFSPut32(scratch + 24, after + 8 - scratch);
        index->tail = tail;
    }
    index->reference = ((UQUAD)NTFSGet16(scratch + 16) << 48) | directory;
    index->header = value + 16;
    index->compressed = !!(AROS_LE2WORD(attribute->attrflags) & FLAG_COMPRESSED);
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
    if (!err) {
        const struct MFTAttr *attribute = FindJournalAttribute(&root, AT_INDEX_ROOT, "$I30", FLAG_COMPRESSED);

        index->reference = ((UQUAD)NTFSGet16(root.buf + 16) << 48) | MFT_REC_ROOT;
        index->compressed = attribute && (AROS_LE2WORD(attribute->attrflags) & FLAG_COMPRESSED);
    }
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

static LONG ReadWriteIndexBlock(struct FSData *volume, ULONG directory, UQUAD vcn,
                                UBYTE *scratch, struct WriteIndex *index, struct JournalImages *image)
{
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
    return ReadWriteIndexBlock(volume, directory, vcn, scratch, index, image);
}

/* If both names share a block, return the alias in the caller's buffer.
 * Otherwise stage its block separately, using the unused MFT bitmap slot.
 */
static LONG ReadAliasIndexKey(struct FSData *volume, const struct WriteIndex *long_index,
                              const UBYTE *name, ULONG size, UQUAD reference,
                              struct WriteIndex *index, struct JournalImages *image,
                              UBYTE **storage, UBYTE **alias)
{
    UQUAD parent = NTFSGet64(name), directory = parent & MFTREF_MASK;
    UBYTE *scratch;
    ULONG depth;
    LONG err;

    *alias = IndexFileName(long_index->header, name, size, reference);
    if (*alias)
        return 0;
    if (volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_NOT_IMPLEMENTED;
    *storage = AllocVec(3 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!*storage)
        return ERROR_NO_FREE_STORE;
    image->before = *storage;
    image->after = *storage + NTFS_JOURNAL_BYTES;
    scratch = *storage + 2 * NTFS_JOURNAL_BYTES;

    err = ReadResidentWriteIndex(volume, directory, scratch, index, image, FALSE);
    for (depth = 0; !err && depth <= 16; ++depth) {
        UBYTE *header = index->header;
        ULONG pos = NTFSGet32(header), used = NTFSGet32(header + 4);

        if (index->reference != parent)
            return ERROR_OBJECT_WRONG_TYPE;
        *alias = IndexFileName(header, name, size, reference);
        if (*alias)
            return 0;
        if (!header[12])
            return ERROR_OBJECT_WRONG_TYPE;
        while (used - pos >= 24) {
            const UBYTE *entry = header + pos, *key = entry + 16;
            ULONG bytes = NTFSGet16(entry + 8), length = NTFSGet16(entry + 10);
            ULONG flags = NTFSGet16(entry + 12);
            LONG order = -1;

            if (bytes < 24 || (bytes & 7) || bytes > used - pos ||
                (flags & ~3u) || !(flags & INDEX_ENTRY_NODE))
                return ERROR_OBJECT_WRONG_TYPE;
            if (flags & INDEX_ENTRY_END) {
                if (bytes != 24 || length || bytes != used - pos)
                    return ERROR_OBJECT_WRONG_TYPE;
            } else {
                if (length < NTFS_FILE_NAME_FIXED || length > bytes - 24 ||
                    length != NTFS_FILE_NAME_FIXED + 2u * key[64])
                    return ERROR_OBJECT_WRONG_TYPE;
                err = CompareNTFSName(volume, name + NTFS_FILE_NAME_FIXED, name[64],
                                      key + NTFS_FILE_NAME_FIXED, key[64], &order);
                if (err)
                    return err;
                if (!order)
                    return ERROR_OBJECT_WRONG_TYPE;
            }
            if (order < 0) {
                err = ReadWriteIndexBlock(volume, directory, NTFSGet64(entry + bytes - 8),
                                          scratch, index, image);
                break;
            }
            pos += bytes;
        }
        if (used - pos < 24)
            return ERROR_OBJECT_WRONG_TYPE;
    }
    return err ? err : ERROR_OBJECT_WRONG_TYPE;
}

static ULONG WriteIndexCapacity(const struct WriteIndex *index)
{
    if (index->image->kind == JOURNAL_ROOT_INDEX || index->image->kind == JOURNAL_INDEX_BLOCK)
        return NTFSGet32(index->header + 8);
    return ((index->record + index->bytes - index->tail - 8) - index->header) & ~7u;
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
            if (index->tail) {
                UBYTE *stash = index->record + index->bytes - index->tail;

                memmove(end, stash, index->tail);
                end += index->tail;
                memset(end, 0, index->record + index->bytes - end);
                NTFSPut32(index->record + 24, end + 8 - index->record);
                index->tail = 0;
            }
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
    struct WriteIndex directory, alias_index = {0};
    BOOL multi = volume->journal_units >= NTFS_JOURNAL_V4_UNITS;
    UQUAD sector, home, time;
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT, mask = 0;
    UBYTE *storage, *decoded, *record;
    UBYTE *alias_storage = NULL;
    LONG err;

    if (!DateStampToNTFS(date, &time))
        return ERROR_BAD_NUMBER;
    if (!volume->timestamps && volume->native_logging && volume->overwrite) {
        UBYTE updated[NTFS_NATIVE_FILE_BYTES];

        err = SetNativeFileDate(mft, NTFSGet64((const UBYTE *)&time), updated, changed);
        if (!err && *changed)
            RefreshTimestampLocks(mft, updated, sizeof(updated), FALSE);
        return err;
    }
    if (lock->gl->attr & ATTR_DIRECTORY)
        return ERROR_OBJECT_WRONG_TYPE;
    sector = JournalMFTRecordSector(volume, mft->mftrec_no);
    home = volume->journal_home[JOURNAL_MFT];
    if (volume->journal_units == NTFS_JOURNAL_UNITS) {
        home = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
        if (!JournalPageFits(volume, JOURNAL_MFT, home))
            return ERROR_NOT_IMPLEMENTED;
    }
    if (mft->mftrec_no < MFT_FIRST_USER_RECORD || sector < home ||
        sector - home > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    err = FindTimestamp(lock, multi, &fields);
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
        UBYTE *field, *alias = NULL;
        BOOL index_changed = FALSE;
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
        if (fields.alias_size) {
            err = ReadAliasIndexKey(volume, &directory, decoded + fields.alias, fields.alias_size,
                                    reference, &alias_index, &images[JOURNAL_MFT_BITMAP], &alias_storage, &alias);
            if (err)
                goto done;
        }
        err = ERROR_UNKNOWN;
        field += NTFS_FILE_NAME_MODIFIED;
        if (memcmp(field, &time, sizeof(time))) {
            memcpy(field, &time, sizeof(time));
            index_changed = TRUE;
        }
        if (alias && memcmp(alias + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time))) {
            memcpy(alias + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time));
            if (alias_storage) {
                if (StoreWriteIndex(&alias_index, images, NTFSGet32(alias_index.header + 4), &mask))
                    goto done;
            } else {
                index_changed = TRUE;
            }
        }
        if (index_changed && StoreWriteIndex(&directory, images, NTFSGet32(directory.header + 4), &mask))
            goto done;
    }

    if (memcmp(decoded + fields.standard, &time, sizeof(time)) ||
        (multi && memcmp(decoded + fields.name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time))) ||
        (fields.alias_size && memcmp(decoded + fields.alias + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time)))) {
        memcpy(decoded + fields.standard, &time, sizeof(time));
        if (multi)
            memcpy(decoded + fields.name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time));
        if (fields.alias_size)
            memcpy(decoded + fields.alias + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time));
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
            RefreshTimestampLocks(mft, decoded, bytes, FALSE);
    }

done:
    FreeVec(alias_storage);
    FreeVec(storage);
    return err;
}

struct DataPlan {
    struct DataRun *old, *next;
    ULONG old_limit, next_limit;
    ULONG old_count, next_count;
    UQUAD old_clusters;
};

/* Every mapping pair has a header and a length. Allocated runs also have
 * an LCN delta. Allow room for the mapping-pairs terminator.
 */
static BOOL AllocateDataRuns(struct DataPlan *plan, ULONG old_bytes, ULONG next_bytes, BOOL sparse)
{
    ULONG entries, minimum = sparse ? 2 : 3;

    plan->old_limit = old_bytes ? (old_bytes - 1) / minimum : 0;
    plan->next_limit = next_bytes ? (next_bytes - 1) / minimum : 0;
    entries = plan->old_limit + plan->next_limit;
    if (entries) {
        plan->old = AllocVec(entries * sizeof(*plan->old), MEMF_ANY);
        if (!plan->old)
            return FALSE;
        plan->next = plan->old + plan->old_limit;
    }
    return TRUE;
}

static ULONG MappingBytes(const struct MFTAttr *attr)
{
    ULONG length = AROS_LE2LONG(attr->length);
    ULONG offset = AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset);

    return offset < length ? length - offset : 0;
}

static UQUAD ClustersForData(UQUAD bytes)
{
    return (bytes + NTFS_JOURNAL_BYTES - 1) / NTFS_JOURNAL_BYTES;
}

#define COMPRESSED_UNIT_BYTES (NTFS_COMPRESSION_CLUSTERS * NTFS_JOURNAL_BYTES)

static UQUAD CompressedClusters(UQUAD bytes)
{
    return ((bytes + COMPRESSED_UNIT_BYTES - 1) / COMPRESSED_UNIT_BYTES) * NTFS_COMPRESSION_CLUSTERS;
}

/* Windows allocates a sparse stream with compression unit 4 in whole units,
 * and ntfs-3g just in clusters. Keep the unit, and allocate the way
 * Windows does for it. */
static BOOL SparseUnits(const struct MFTAttr *attr)
{
    return SparseData(attr) && attr->data.non_resident.compression_unit == 4;
}

static UQUAD StreamClusters(UQUAD bytes, BOOL units)
{
    return units ? CompressedClusters(bytes) : ClustersForData(bytes);
}

static BOOL LoadDataRuns(struct FSData *volume, const struct MFTAttr *attr, struct DataPlan *plan,
                         BOOL root_index)
{
    struct NTFSRunLstEntry run = {0};
    UQUAD size = AROS_LE2QUAD(attr->data.non_resident.data_size);
    BOOL compressed = CompressedData(attr);
    UQUAD clusters = AROS_LE2QUAD(attr->data.non_resident.highest_vcn) + 1;
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;
    UQUAD valid = AROS_LE2QUAD(attr->data.non_resident.valid_size), allocated = 0;
    BOOL sparse = SparseData(attr), previous_hole = FALSE;

    /* Windows leaves valid_size below the size of preallocated streams,
     * and a sparse stream truncated to zero without clusters. */
    if ((!clusters && (!sparse || size)) || attr->data.non_resident.lowest_vcn || valid > size ||
        (compressed ? clusters != CompressedClusters(size) :
         clusters < ClustersForData(size) || clusters > StreamClusters(size, SparseUnits(attr))) ||
        ((sparse || compressed) && (AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset) < 72 ||
            (attr->data.non_resident.compression_unit != 4 &&
             (compressed || attr->data.non_resident.compression_unit != 0)))) ||
        AROS_LE2QUAD(attr->data.non_resident.allocated_size) != clusters * NTFS_JOURNAL_BYTES)
        return FALSE;
    run.mappingpair = (UBYTE *)attr + AROS_LE2WORD(attr->data.non_resident.mapping_pairs_offset);
    run.mappingend = (UBYTE *)attr + AROS_LE2LONG(attr->length);
    while (run.next_vcn < clusters) {
        struct DataRun *range;
        UQUAD last;
        ULONG i;

        if (plan->old_count == plan->old_limit || ReadNTFSRunList(&run) || run.next_vcn > clusters)
            return FALSE;
        range = &plan->old[plan->old_count++];
        range->clusters = run.next_vcn - run.curr_vcn;
        if (run.flags & RLEFLAG_SPARSE) {
            if (!sparse && !compressed)
                return FALSE;
            previous_hole = TRUE;
            range->lcn = 0;
            continue;
        }
        if (compressed && previous_hole && run.curr_vcn % NTFS_COMPRESSION_CLUSTERS)
            return FALSE;
        previous_hole = FALSE;
        range->lcn = run.curr_lcn;
        allocated += range->clusters;
        if (range->lcn >= limit || range->clusters > limit - range->lcn)
            return FALSE;
        last = range->lcn + range->clusters - 1;
        if (!JournalDataCluster(volume, range->lcn) || !JournalDataCluster(volume, last)) {
            if (!root_index || range->clusters != 1 ||
                !JournalPageFits(volume, JOURNAL_INDEX_BLOCK, range->lcn * NTFS_JOURNAL_SECTORS))
                return FALSE;
        }
        if (JournalMFTExtentOverlap(volume, range->lcn, range->clusters) ||
            (range->lcn <= volume->journal_mirror && volume->journal_mirror <= last) ||
            (!root_index && volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS >= range->lcn &&
             volume->journal_home[JOURNAL_ROOT_INDEX] / NTFS_JOURNAL_SECTORS <= last))
            return FALSE;
        for (i = 0; i + 1 < plan->old_count; ++i)
            if (plan->old[i].lcn && range->lcn < plan->old[i].lcn + plan->old[i].clusters &&
                last >= plan->old[i].lcn)
                return FALSE;
    }
    plan->old_clusters = clusters;
    return run.mappingpair < run.mappingend && !*run.mappingpair &&
        ((!sparse && !compressed) || DataAllocationBytes(attr) == allocated * NTFS_JOURNAL_BYTES);
}

static UQUAD DataCluster(const struct DataRun *runs, ULONG count, UQUAD vcn)
{
    ULONG i;

    for (i = 0; i < count; ++i) {
        if (vcn < runs[i].clusters)
            return runs[i].lcn ? runs[i].lcn + vcn : 0;
        vcn -= runs[i].clusters;
    }
    return 0;
}

static BOOL AppendDataRun(struct DataPlan *plan, UQUAD lcn, UQUAD clusters)
{
    if (plan->next_count) {
        struct DataRun *last = &plan->next[plan->next_count - 1];

        if (last->lcn ? lcn && last->lcn + last->clusters == lcn : !lcn) {
            last->clusters += clusters;
            return TRUE;
        }
    }
    if (plan->next_count == plan->next_limit)
        return FALSE;
    plan->next[plan->next_count++] = (struct DataRun){lcn, clusters};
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
        ULONG len_bytes = 1, delta_bytes = run->lcn != 0, j;
        QUAD sign_limit = 128;

        /* NTFS mapping pairs encode positive lengths with a clear sign bit. */
        while (rest >= 0x80) {
            rest >>= 8;
            ++len_bytes;
        }
        while (delta_bytes && delta_bytes < sizeof(delta) &&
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
        if (run->lcn)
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

/* One transaction may edit several bitmap pages, regardless of the size of
 * the volume bitmap. Keep original bits for allocation decisions until commit.
 */
struct VolumeBitmap {
    struct FSData *volume;
    struct JournalImages *images;
    UBYTE *read_buffer;
    UQUAD read_sector;
    struct JournalRelease *releases;
    ULONG release_count;
    ULONG changed_pages;
};

static LONG ReadVolumeBitmapPage(struct VolumeBitmap *bitmap, UQUAD lcn, BOOL change,
                                 UBYTE **before, UBYTE **after)
{
    struct FSData *volume = bitmap->volume;
    UQUAD sector = volume->journal_home[JOURNAL_VOLUME_BITMAP] +
        (lcn / (NTFS_JOURNAL_BYTES * 8)) * NTFS_JOURNAL_SECTORS;
    struct JournalImages *page = bitmap->images + JOURNAL_PAGES;
    ULONG i;

    for (i = 0; i < bitmap->changed_pages; ++i, ++page) {
        if (page->sector == sector) {
            *before = page->before;
            *after = page->after;
            return 0;
        }
    }
    if (!JournalPageFits(volume, JOURNAL_VOLUME_BITMAP, sector))
        return ERROR_OBJECT_WRONG_TYPE;
    if (!bitmap->read_buffer) {
        bitmap->read_buffer = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
        if (!bitmap->read_buffer)
            return ERROR_NO_FREE_STORE;
    }
    if (bitmap->read_sector != sector) {
        bitmap->read_sector = 0;
        if (AccessJournalBlock(volume, FALSE, sector, bitmap->read_buffer))
            return ERROR_UNKNOWN;
        bitmap->read_sector = sector;
    }
    if (!change) {
        *before = *after = bitmap->read_buffer;
        return 0;
    }

    if (bitmap->changed_pages == NTFS_JOURNAL_SLOTS - JOURNAL_PAGES)
        return ERROR_NOT_IMPLEMENTED;
    page->before = AllocVec(2 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!page->before)
        return ERROR_NO_FREE_STORE;
    page->after = page->before + NTFS_JOURNAL_BYTES;
    memcpy(page->before, bitmap->read_buffer, NTFS_JOURNAL_BYTES);
    memcpy(page->after, bitmap->read_buffer, NTFS_JOURNAL_BYTES);
    page->kind = JOURNAL_VOLUME_BITMAP;
    page->sector = sector;
    ++bitmap->changed_pages;
    *before = page->before;
    *after = page->after;
    return 0;
}

static LONG VolumeClusterUsed(struct VolumeBitmap *bitmap, UQUAD lcn, BOOL *used)
{
    UBYTE *before, *after;
    LONG err = ReadVolumeBitmapPage(bitmap, lcn, FALSE, &before, &after);

    if (!err) {
        ULONG bit = lcn % (NTFS_JOURNAL_BYTES * 8);

        *used = ClusterAllocated(before, bit) || ClusterAllocated(after, bit);
    }
    return err;
}

static LONG ChangeVolumeCluster(struct VolumeBitmap *bitmap, UQUAD lcn, BOOL used)
{
    UBYTE *before, *after;
    ULONG bit = lcn % (NTFS_JOURNAL_BYTES * 8);
    LONG err = ReadVolumeBitmapPage(bitmap, lcn, TRUE, &before, &after);

    if (err)
        return err;
    if (ClusterAllocated(before, bit) == used || ClusterAllocated(after, bit) == used)
        return ERROR_OBJECT_WRONG_TYPE;
    SetClusterUsed(after, bit, used);
    return 0;
}

static LONG FindFreeVolumeCluster(struct VolumeBitmap *bitmap, UQUAD *cursor, UQUAD *cluster)
{
    struct FSData *volume = bitmap->volume;
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS;

    while (*cursor < limit) {
        UQUAD candidate = (*cursor)++;
        BOOL used;
        LONG err;

        if (!JournalDataCluster(volume, candidate))
            continue;
        err = VolumeClusterUsed(bitmap, candidate, &used);
        if (err)
            return err;
        if (!used) {
            *cluster = candidate;
            return 0;
        }
    }
    return ERROR_DISK_FULL;
}

/* Keep normal streaming allocations contiguous. Use the former MFT
 * bitmap cluster as a last resort for file data after it was relocated. */
static LONG FindFreeFileCluster(struct VolumeBitmap *bitmap, UQUAD *cursor, UQUAD *lcn)
{
    UQUAD reclaimed = bitmap->volume->journal_reclaimed_bitmap;
    LONG err = FindFreeVolumeCluster(bitmap, cursor, lcn);
    BOOL used;

    if (err != ERROR_DISK_FULL || !reclaimed || !JournalDataCluster(bitmap->volume, reclaimed))
        return err;
    err = VolumeClusterUsed(bitmap, reclaimed, &used);
    if (err)
        return err;
    if (used)
        return ERROR_DISK_FULL;
    *lcn = reclaimed;
    return 0;
}

static void StageVolumeBitmap(const struct VolumeBitmap *bitmap, ULONG *mask)
{
    ULONG i;

    for (i = JOURNAL_PAGES; i < JOURNAL_PAGES + bitmap->changed_pages; ++i) {
        const struct JournalImages *page = &bitmap->images[i];

        if (memcmp(page->before, page->after, NTFS_JOURNAL_BYTES))
            *mask |= 1u << i;
    }
}

static void ReleaseVolumeBitmap(struct VolumeBitmap *bitmap)
{
    ULONG i;

    for (i = JOURNAL_PAGES; i < JOURNAL_PAGES + bitmap->changed_pages; ++i)
        FreeVec(bitmap->images[i].before);
    FreeVec(bitmap->releases);
    FreeVec(bitmap->read_buffer);
}

/* Scan the original bitmap a page at a time, checking whole bytes wherever
 * possible. A clear bit in a retained run must never be offered to the allocator.
 */
static LONG CheckFileRun(struct VolumeBitmap *bitmap, const struct DataRun *run)
{
    const ULONG bits = NTFS_JOURNAL_BYTES * 8;
    UQUAD lcn = run->lcn, end = lcn + run->clusters;

    while (lcn < end) {
        ULONG first = lcn % bits, last = bits;
        UBYTE *before, *after;
        LONG err = ReadVolumeBitmapPage(bitmap, lcn, FALSE, &before, &after);

        if (err)
            return err;
        if (end - lcn < bits - first)
            last = first + end - lcn;
        lcn += last - first;
        while (first < last && (first % 8)) {
            if (!ClusterAllocated(before, first++))
                return ERROR_OBJECT_WRONG_TYPE;
        }
        while (first + 8 <= last) {
            if (before[first / 8] != 0xff)
                return ERROR_OBJECT_WRONG_TYPE;
            first += 8;
        }
        while (first < last)
            if (!ClusterAllocated(before, first++))
                return ERROR_OBJECT_WRONG_TYPE;
    }
    return 0;
}

static LONG ReleaseFileRun(struct VolumeBitmap *bitmap, UQUAD first, UQUAD length)
{
    UQUAD end = first + length;
    ULONG pos;
    struct JournalRelease *runs;
    LONG err;

    if (bitmap->volume->journal_units != NTFS_JOURNAL_UNITS ||
        bitmap->volume->total_sectors < NTFS_BITMAP_IMAGE_MIB * (1024ULL * 1024 >> SECTORSIZE_SHIFT)) {
        for (; first < end; ++first) {
            err = ChangeVolumeCluster(bitmap, first, FALSE);
            if (err)
                return err;
        }
        return 0;
    }

    if (end > UINT32_MAX)
        return ERROR_OBJECT_TOO_LARGE;
    err = CheckFileRun(bitmap, &(struct DataRun){first, length});
    if (err)
        return err;
    if (!bitmap->releases) {
        bitmap->releases = AllocVec(JOURNAL_RELEASE_LIMIT * sizeof(*bitmap->releases), MEMF_ANY);
        if (!bitmap->releases)
            return ERROR_NO_FREE_STORE;
    }
    runs = bitmap->releases;
    for (pos = 0; pos < bitmap->release_count &&
            (UQUAD)runs[pos].first + runs[pos].count < first; ++pos)
        ;
    if (pos < bitmap->release_count && runs[pos].first < end) {
        UQUAD stop = (UQUAD)runs[pos].first + runs[pos].count;

        if (stop != first)
            return ERROR_OBJECT_WRONG_TYPE;
        if (pos + 1 < bitmap->release_count && runs[pos + 1].first < end)
            return ERROR_OBJECT_WRONG_TYPE;
        runs[pos].count += length;
        if (pos + 1 < bitmap->release_count && runs[pos + 1].first == end) {
            runs[pos].count += runs[pos + 1].count;
            --bitmap->release_count;
            memmove(runs + pos + 1, runs + pos + 2,
                    (bitmap->release_count - pos - 1) * sizeof(*runs));
        }
    } else if (pos < bitmap->release_count && runs[pos].first == end) {
        runs[pos].first = first;
        runs[pos].count += length;
    } else {
        if (bitmap->release_count == JOURNAL_RELEASE_LIMIT)
            return ERROR_NOT_IMPLEMENTED;
        memmove(runs + pos + 1, runs + pos, (bitmap->release_count - pos) * sizeof(*runs));
        runs[pos] = (struct JournalRelease){first, length};
        ++bitmap->release_count;
    }
    return 0;
}

/* The old file remains authoritative until the metadata transaction commits. */
static LONG PlanFileClusters(struct VolumeBitmap *bitmap, struct DataPlan *plan,
                             UQUAD clusters, UQUAD first, UQUAD last,
                             BOOL sparse, BOOL keep_resident, UQUAD write_first, UQUAD write_last)
{
    struct FSData *volume = bitmap->volume;
    UQUAD cursor = volume->journal_data_first, vcn = 0, old_vcn = 0;
    ULONG i, old_index = 0;

    for (i = 0; i < plan->old_count; ++i) {
        LONG err = plan->old[i].lcn ? CheckFileRun(bitmap, &plan->old[i]) : 0;

        if (err)
            return err;
    }
    while (vcn < clusters || vcn < plan->old_clusters) {
        UQUAD original = 0, replacement = 0, run_end = clusters;
        LONG err;

        if (old_index < plan->old_count) {
            const struct DataRun *run = &plan->old[old_index];
            run_end = old_vcn + run->clusters;

            if (vcn == run_end) {
                old_vcn = run_end;
                ++old_index;
                continue;
            }
            if (run->lcn)
                original = run->lcn + vcn - old_vcn;
            if (original && vcn < clusters && (first >= last || vcn < first || vcn >= last)) {
                UQUAD keep = run_end < clusters ? run_end : clusters;

                if (first < last && vcn < first && first < keep)
                    keep = first;
                if (!AppendDataRun(plan, original, keep - vcn))
                    return ERROR_NOT_IMPLEMENTED;
                vcn = keep;
                continue;
            }
        }
        if (vcn >= clusters) {
            if (run_end <= vcn)
                return ERROR_OBJECT_WRONG_TYPE;
            if (original) {
                err = ReleaseFileRun(bitmap, original, run_end - vcn);
                if (err)
                    return err;
            }
            vcn = run_end;
            continue;
        }
        if (vcn < clusters) {
            if (sparse && !original && !(keep_resident && !vcn) &&
                (write_first >= write_last || vcn < write_first || vcn >= write_last)) {
                UQUAD keep = run_end < clusters ? run_end : clusters;

                if (write_first < write_last && vcn < write_first && write_first < keep)
                    keep = write_first;
                if (!AppendDataRun(plan, 0, keep - vcn))
                    return ERROR_NOT_IMPLEMENTED;
                vcn = keep;
                continue;
            }
            if (!original && plan->next_count && plan->next[plan->next_count - 1].lcn) {
                const struct DataRun *tail = &plan->next[plan->next_count - 1];
                UQUAD next = tail->lcn + tail->clusters;

                if (JournalDataCluster(volume, next)) {
                    BOOL used;

                    err = VolumeClusterUsed(bitmap, next, &used);
                    if (err)
                        return err;
                    if (!used)
                        replacement = next;
                }
            }
            if (!replacement) {
                err = FindFreeFileCluster(bitmap, &cursor, &replacement);
                if (err)
                    return err;
            }
            err = ChangeVolumeCluster(bitmap, replacement, TRUE);
            if (err)
                return err;
            if (!AppendDataRun(plan, replacement, 1))
                return ERROR_NOT_IMPLEMENTED;
        }
        if (original) {
            err = ReleaseFileRun(bitmap, original, 1);
            if (err)
                return err;
        }
        ++vcn;
    }
    return 0;
}

static LONG WriteFileClusters(struct FSData *volume, const struct DataPlan *plan,
                                 const UBYTE *resident, UBYTE *page, UQUAD old_size,
                                 const UBYTE *source, UQUAD offset, ULONG count,
                                 UQUAD first, UQUAD last, BOOL extend_tail)
{
    UQUAD vcn = 0;
    ULONG i;
    BOOL written = FALSE;

    if (first > plan->old_clusters)
        first = plan->old_clusters;
    for (i = 0; i < plan->next_count && vcn < last; ++i) {
        const struct DataRun *run = &plan->next[i];
        UQUAD at = vcn > first ? vcn : first;
        UQUAD end = vcn + run->clusters;

        for (; run->lcn && at < end && at < last; ++at) {
            UQUAD lcn = run->lcn + at - vcn, start = at * NTFS_JOURNAL_BYTES;
            UQUAD original = DataCluster(plan->old, plan->old_count, at);
            ULONG keep = 0;

            /* A kept cluster wholly above the old valid length holds no
             * data and is written in place, like an extended tail. */
            if (lcn == original && start < old_size &&
                (!extend_tail || at != old_size / NTFS_JOURNAL_BYTES))
                continue;
            if (start < old_size) {
                UQUAD bytes = old_size - start;

                keep = bytes < NTFS_JOURNAL_BYTES ? bytes : NTFS_JOURNAL_BYTES;
                if (original) {
                    if (AccessDisk(volume, FALSE, original * NTFS_JOURNAL_SECTORS, NTFS_JOURNAL_SECTORS, page))
                        return ERROR_UNKNOWN;
                } else if (resident) {
                    memcpy(page, resident + start, keep);
                } else {
                    keep = 0;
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
        vcn = end;
    }
    return !written || FlushJournalDevice(volume) ? 0 : ERROR_UNKNOWN;
}

/* Prepare the allocation bitmap images, and flush newly allocated data
 * before the caller can publish its new runlist and directory entry.
 */
static LONG UpdateDataAllocation(struct FSData *volume, const struct MFTAttr *data,
                                 UBYTE *attr, ULONG available, UQUAD old_size, UQUAD size,
                                 BOOL resident, BOOL sparse, const UBYTE *source, UQUAD offset, ULONG count,
                                 struct VolumeBitmap *bitmap, ULONG *new_length, UQUAD *allocated,
                                 UQUAD *valid)
{
    struct DataPlan plan = {0};
    UBYTE *page = NULL;
    BOOL was_resident = data->residentflag == ATTR_RESIDENT_FORM;
    UQUAD clusters = resident ? 0 : StreamClusters(size, sparse && SparseUnits(data));
    BOOL was_sparse = SparseData(data);
    UQUAD old_valid = was_resident ? old_size : AROS_LE2QUAD(data->data.non_resident.valid_size);
    UQUAD first = source && offset < old_valid ? offset : old_valid;
    UQUAD last = source ? offset + count : old_valid;
    UQUAD write_first = source ? offset / NTFS_JOURNAL_BYTES : 0;
    UQUAD write_last = source ? ClustersForData(last) : 0;
    ULONG header = sparse ? 72 : 64;
    BOOL extend_tail;
    LONG err;

    if (old_size > (was_sparse ? NTFS_PROFILE_MAX_BYTES : volume->total_sectors << SECTORSIZE_SHIFT) ||
        (!resident && available < header + 8))
        return ERROR_NOT_IMPLEMENTED;
    if (size > (sparse ? NTFS_PROFILE_MAX_BYTES : volume->total_sectors << SECTORSIZE_SHIFT))
        return sparse ? ERROR_OBJECT_TOO_LARGE : ERROR_DISK_FULL;
    if (!source && (sparse || size <= old_size))
        first = last = 0;
    else if (last < size && size > old_size)
        last = size;
    /* Bytes from the old valid length up to the end of the write read as
     * zero. Writing them, as Windows does, makes them valid. */
    *valid = last > old_valid ? last : old_valid;
    if (*valid > size)
        *valid = size;
    if (!AllocateDataRuns(&plan, was_resident ? 0 : MappingBytes(data), resident ? 0 : available - header,
                          sparse || was_sparse))
        return ERROR_NO_FREE_STORE;
    if (!was_resident && !LoadDataRuns(volume, data, &plan, FALSE)) {
        err = ERROR_NOT_IMPLEMENTED;
        goto done;
    }
    extend_tail = !was_resident && !resident && last > old_valid &&
        first == old_valid && old_valid % NTFS_JOURNAL_BYTES &&
        DataCluster(plan.old, plan.old_count, old_valid / NTFS_JOURNAL_BYTES);
    page = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!page) {
        err = ERROR_NO_FREE_STORE;
        goto done;
    }
    /* The tail can stay at its current location when its committed prefix
     * stays byte-for-byte identical. Clusters above the old valid length
     * hold no committed data and stay too. Flush the new bytes before
     * publishing EOF.
     */
    err = PlanFileClusters(bitmap, &plan, clusters,
                           extend_tail ? ClustersForData(first) : first / NTFS_JOURNAL_BYTES,
                           ClustersForData(last < old_valid ? last : old_valid), sparse,
                           was_resident && old_valid, write_first, write_last);
    if (err)
        goto done;

    if (resident) {
        ULONG keep = old_valid < size ? old_valid : size;
        UQUAD first_cluster = DataCluster(plan.old, plan.old_count, 0);
        UBYTE *value = attr + 24;

        if (keep && first_cluster && AccessDisk(volume, FALSE, first_cluster * NTFS_JOURNAL_SECTORS,
                               NTFS_JOURNAL_SECTORS, page)) {
            err = ERROR_UNKNOWN;
            goto done;
        }
        memset(attr, 0, available);
        if (keep && first_cluster)
            memcpy(value, page, keep);
        if (source)
            memcpy(value + offset, source, count);
        *new_length = (24 + (ULONG)size + 7u) & ~7u;
        *allocated = *new_length - 24;
    } else {
        ULONG pair_bytes, i;
        UQUAD last_cluster = ClustersForData(last);

        if (!last_cluster && was_resident && old_valid)
            last_cluster = 1;
        memset(attr, 0, available);
        pair_bytes = StoreDataRuns(attr + header, available - header, &plan);
        if (!pair_bytes) {
            err = ERROR_NOT_IMPLEMENTED;
            goto done;
        }
        *new_length = (header + pair_bytes + 7u) & ~7u;
        *allocated = 0;
        for (i = 0; i < plan.next_count; ++i)
            if (plan.next[i].lcn)
                *allocated += plan.next[i].clusters * NTFS_JOURNAL_BYTES;
        err = WriteFileClusters(volume, &plan,
            was_resident ? (const UBYTE *)data + AROS_LE2WORD(data->data.resident.value_offset) : NULL,
            page, old_valid, source, offset, count, first / NTFS_JOURNAL_BYTES,
            last_cluster, extend_tail);
    }

done:
    FreeVec(page);
    FreeVec(plan.old);
    return err;
}

#define LZNT1_HASH_ENTRIES 1024

static LONG ReadCompressedUnit(struct FSData *volume, struct NTFSRunLstEntry *run,
                               UQUAD vcn, UBYTE *packed, UBYTE *output);

/* Keep the latest position of each three-byte sequence in this chunk. If a
 * chunk expands, its full uncompressed form is cheaper than literal tokens.
 */
static ULONG PackLZNT1Chunk(const UBYTE *input, UBYTE *packed, UWORD *seen)
{
    ULONG position = 0, used = 2;
    const ULONG bytes = LZNT1_CHUNK_BYTES;

    memset(seen, 0xff, LZNT1_HASH_ENTRIES * sizeof(*seen));
    while (position < bytes && used < bytes) {
        ULONG flags_at = used++, flags = 0, bit;

        for (bit = 1; bit < 0x100 && position < bytes && used < bytes; bit <<= 1) {
            ULONG length = 0, distance = 0, length_bits = 12, bound;

            if (position + 3 <= bytes) {
                ULONG hash = ((input[position] * 37 + input[position + 1]) * 37 +
                              input[position + 2]) & (LZNT1_HASH_ENTRIES - 1);
                ULONG previous = seen[hash];

                seen[hash] = position;
                for (bound = 16; position > bound; bound <<= 1)
                    --length_bits;
                if (previous < position) {
                    ULONG limit = (1u << length_bits) + 2;

                    distance = position - previous;
                    if (limit > bytes - position)
                        limit = bytes - position;
                    if (distance <= (1u << (16 - length_bits))) {
                        while (length < limit && input[previous + length] == input[position + length])
                            ++length;
                    }
                }
            }
            if (length >= 3) {
                flags |= bit;
                NTFSPut16(packed + used, ((distance - 1) << length_bits) | (length - 3));
                used += 2;
                position += length;
            } else {
                packed[used++] = input[position++];
            }
        }
        packed[flags_at] = flags;
    }
    if (used >= bytes + 2 || position < bytes) {
        NTFSPut16(packed, 0x3000 | (bytes - 1));
        memcpy(packed + 2, input, bytes);
        return bytes + 2;
    }
    NTFSPut16(packed, 0xb000 | (used - 3));
    return used;
}

static ULONG PackCompressedUnit(const UBYTE *input, UBYTE *packed, UWORD *seen)
{
    ULONG offset, used = 0;

    for (offset = 0; offset < COMPRESSED_UNIT_BYTES && input[offset] == 0; ++offset)
        ;
    if (offset == COMPRESSED_UNIT_BYTES)
        return 0;
    for (offset = 0; offset < COMPRESSED_UNIT_BYTES; offset += LZNT1_CHUNK_BYTES) {
        used += PackLZNT1Chunk(input + offset, packed + used, seen);
        if (used > COMPRESSED_UNIT_BYTES - NTFS_JOURNAL_BYTES)
            return NTFS_COMPRESSION_CLUSTERS;
    }
    {
        ULONG clusters = ClustersForData(used);

        memset(packed + used, 0, clusters * NTFS_JOURNAL_BYTES - used);
        return clusters;
    }
}

LONG ResizeNativeCompressed(struct NTFSMFTEntry *mft, UQUAD size)
{
    struct NTFSNativeCompressedChange change = { .offset = UINT64_MAX, .end = size };
    struct MFTAttr *attr = FindJournalAttribute(mft, AT_DATA, "", FLAG_COMPRESSED);
    UBYTE *storage, *packed;
    UWORD *seen;
    ULONG length, at;
    LONG err;

    if (!attr)
        return ERROR_NOT_IMPLEMENTED;
    if (attr->residentflag != ATTR_RESIDENT_FORM || !mft->size || size <= mft->size)
        return CommitNativeCompressed(mft, &change, NULL);

    if (mft->size != AROS_LE2LONG(attr->data.resident.value_length))
        return ERROR_OBJECT_WRONG_TYPE;
    at = AROS_LE2WORD(attr->data.resident.value_offset);
    length = AROS_LE2LONG(attr->length);
    if (size <= NTFS_NATIVE_FILE_BYTES - NTFSGet32(mft->buf + 24) + length - at)
        return CommitNativeCompressed(mft, &change, NULL);

    storage = AllocVec(2 * COMPRESSED_UNIT_BYTES + (LZNT1_HASH_ENTRIES + 1) * sizeof(*seen), MEMF_CLEAR);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    packed = storage + COMPRESSED_UNIT_BYTES;
    seen = (UWORD *)(packed + COMPRESSED_UNIT_BYTES + sizeof(*seen));
    memcpy(storage, (UBYTE *)attr + at, mft->size);
    change.stored = PackCompressedUnit(storage, packed, seen);
    err = CommitNativeCompressed(mft, &change,
        change.stored == NTFS_COMPRESSION_CLUSTERS ? storage : packed);
    FreeVec(storage);
    return err;
}

LONG WriteNativeCompressed(struct NTFSMFTEntry *mft, UQUAD offset, const UBYTE *source, ULONG bytes, ULONG *written)
{
    struct NTFSMFTAttr at;
    struct MFTAttr *attr = FindJournalAttribute(mft, AT_DATA, "", FLAG_COMPRESSED);
    UBYTE *storage, *packed;
    UWORD *seen;
    UQUAD valid;
    LONG err = 0;

    if (mft->data->clustersize != NTFS_JOURNAL_BYTES || !attr ||
        !NTFSLogImageIsCompressed(mft->buf))
        return ERROR_NOT_IMPLEMENTED;
    valid = attr->residentflag == ATTR_RESIDENT_FORM ? AROS_LE2LONG(attr->data.resident.value_length) :
        AROS_LE2QUAD(attr->data.non_resident.valid_size);
    if (valid > mft->size)
        return ERROR_OBJECT_WRONG_TYPE;
    if (offset > mft->size || offset > INT64_MAX || bytes > INT64_MAX - offset)
        return ERROR_SEEK_ERROR;
    storage = AllocVec(2 * COMPRESSED_UNIT_BYTES + (LZNT1_HASH_ENTRIES + 1) * sizeof(*seen), MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    packed = storage + COMPRESSED_UNIT_BYTES;
    seen = (UWORD *)(packed + COMPRESSED_UNIT_BYTES + sizeof(*seen));
    while (bytes) {
        UQUAD first = offset & ~(UQUAD)(COMPRESSED_UNIT_BYTES - 1);
        UQUAD valid_unit = valid & ~(UQUAD)(COMPRESSED_UNIT_BYTES - 1), end;
        ULONG within = offset - first, count = COMPRESSED_UNIT_BYTES - within, available = 0;

        if (bytes < count)
            count = bytes;
        if (valid_unit < first && valid != valid_unit) {
            /* Clear the unread tail of the preceding initialized unit
             * before advancing the initialized length across full units. */
            first = valid_unit;
            end = first + COMPRESSED_UNIT_BYTES;
            count = within = 0;
        } else {
            end = offset + count;
        }
        if (first < valid) {
            available = valid - first < COMPRESSED_UNIT_BYTES ? valid - first : COMPRESSED_UNIT_BYTES;
            INIT_MFTATTRIB(&at, mft);
            err = ReadMFTAttribData(&at, attr, storage, first, available, 0);
            if (err)
                break;
        }
        memset(storage + available, 0, COMPRESSED_UNIT_BYTES - available);
        if (end > valid || memcmp(storage + within, source, count)) {
            struct NTFSNativeCompressedChange change = { .offset = first, .end = end };

            memcpy(storage + within, source, count);
            change.stored = PackCompressedUnit(storage, packed, seen);
            err = CommitNativeCompressed(mft, &change,
                change.stored == NTFS_COMPRESSION_CLUSTERS ? storage : packed);
            if (err)
                break;
            if (end > valid)
                valid = end;
            attr = FindJournalAttribute(mft, AT_DATA, "", FLAG_COMPRESSED);
        }
        *written += count;
        source += count;
        offset += count;
        bytes -= count;
        if (bytes && !attr) {
            err = ERROR_OBJECT_WRONG_TYPE;
            break;
        }
    }
    FreeVec(storage);
    return err;
}

/* Slice the old mapping at cluster boundaries. Original clusters stay
 * allocated in the before-image, including those released by this edit.
 */
static LONG StageCompressedRange(struct VolumeBitmap *bitmap, struct DataPlan *plan,
                                 UQUAD first, UQUAD end, BOOL retain)
{
    UQUAD vcn = 0;
    ULONG i;

    for (i = 0; i < plan->old_count && first < end; ++i) {
        const struct DataRun *run = plan->old + i;
        UQUAD stop = vcn + run->clusters;

        if (first < stop) {
            UQUAD count = (end < stop ? end : stop) - first;
            UQUAD lcn = run->lcn ? run->lcn + first - vcn : 0;

            if (retain) {
                if (!AppendDataRun(plan, lcn, count))
                    return ERROR_NOT_IMPLEMENTED;
            } else if (lcn) {
                LONG err = ReleaseFileRun(bitmap, lcn, count);

                if (err)
                    return err;
            }
            first += count;
        }
        vcn = stop;
    }
    if (retain && first < end && !AppendDataRun(plan, 0, end - first))
        return ERROR_NOT_IMPLEMENTED;
    return 0;
}

static LONG StoreCompressedUnit(struct VolumeBitmap *bitmap, struct DataPlan *plan,
                                UQUAD *cursor, UBYTE *unit, UBYTE *packed, UWORD *seen)
{
    ULONG clusters = PackCompressedUnit(unit, packed, seen), i;
    UBYTE *data = clusters == NTFS_COMPRESSION_CLUSTERS ? unit : packed;

    for (i = 0; i < clusters; ++i) {
        UQUAD lcn;
        LONG err = FindFreeFileCluster(bitmap, cursor, &lcn);

        if (err)
            return err;
        err = ChangeVolumeCluster(bitmap, lcn, TRUE);
        if (err)
            return err;
        if (!AppendDataRun(plan, lcn, 1))
            return ERROR_NOT_IMPLEMENTED;
        if (WriteJournalDataCluster(bitmap->volume, lcn, data + i * NTFS_JOURNAL_BYTES))
            return ERROR_UNKNOWN;
    }
    if (clusters < NTFS_COMPRESSION_CLUSTERS &&
        !AppendDataRun(plan, 0, NTFS_COMPRESSION_CLUSTERS - clusters))
        return ERROR_NOT_IMPLEMENTED;
    return 0;
}

/* The caller bounds writes to size and discards all staged changes on error.
 * The returned allocation counts physical clusters, excluding sparse tails.
 */
static LONG UpdateCompressedAllocation(struct VolumeBitmap *bitmap, const struct MFTAttr *data,
                                       UBYTE *attr, ULONG available, UQUAD size,
                                       const UBYTE *source, UQUAD offset, ULONG count,
                                       ULONG *new_length, UQUAD *allocated)
{
    struct FSData *volume = bitmap->volume;
    struct DataPlan plan = {0};
    struct NTFSRunLstEntry run = {0};
    BOOL old_resident = data->residentflag == ATTR_RESIDENT_FORM;
    const UBYTE *old_value = old_resident ?
        (const UBYTE *)data + AROS_LE2WORD(data->data.resident.value_offset) : NULL;
    UQUAD old_size = old_resident ? AROS_LE2LONG(data->data.resident.value_length) :
        AROS_LE2QUAD(data->data.non_resident.data_size);
    UQUAD valid = old_resident ? old_size : AROS_LE2QUAD(data->data.non_resident.valid_size);
    UQUAD clusters = CompressedClusters(size), kept = 0;
    UBYTE *storage = NULL;
    ULONG i, length;
    LONG err = ERROR_NOT_IMPLEMENTED;

    if (size > NTFS_PROFILE_MAX_BYTES || old_size > NTFS_PROFILE_MAX_BYTES)
        return ERROR_OBJECT_TOO_LARGE;
    if (size && available < 80)
        return ERROR_NOT_IMPLEMENTED;
    if (!AllocateDataRuns(&plan, old_resident ? 0 : MappingBytes(data),
                          size ? available - 72 : 0, TRUE))
        return ERROR_NO_FREE_STORE;
    if (!old_resident) {
        if (!CompressedData(data) || !LoadDataRuns(volume, data, &plan, FALSE))
            goto done;
        for (i = 0; i < plan.old_count; ++i) {
            if (plan.old[i].lcn) {
                err = CheckFileRun(bitmap, &plan.old[i]);
                if (err)
                    goto done;
            }
        }
        run.mappingpair = (UBYTE *)data + AROS_LE2WORD(data->data.non_resident.mapping_pairs_offset);
        run.mappingend = (UBYTE *)data + AROS_LE2LONG(data->length);
    }
    if (size && old_resident && valid && !source) {
        source = old_value;
        offset = 0;
        count = valid < size ? valid : size;
    }
    if (source) {
        UQUAD first = (offset < valid ? offset : valid) / COMPRESSED_UNIT_BYTES;
        UQUAD first_write = offset / COMPRESSED_UNIT_BYTES;
        UQUAD end = offset + count, cursor = volume->journal_data_first;
        UQUAD last = (end + COMPRESSED_UNIT_BYTES - 1) / COMPRESSED_UNIT_BYTES;
        UBYTE *unit, *packed;
        UWORD *seen;

        /* Keep two bytes beyond the packed buffer for a raw chunk header. */
        storage = AllocVec(2 * COMPRESSED_UNIT_BYTES + (LZNT1_HASH_ENTRIES + 1) * sizeof(*seen), MEMF_ANY);
        if (!storage) {
            err = ERROR_NO_FREE_STORE;
            goto done;
        }
        unit = storage;
        packed = unit + COMPRESSED_UNIT_BYTES;
        seen = (UWORD *)(packed + COMPRESSED_UNIT_BYTES + sizeof(*seen));
        err = StageCompressedRange(bitmap, &plan, 0, first * NTFS_COMPRESSION_CLUSTERS, TRUE);
        if (err)
            goto done;
        while (first < last) {
            UQUAD start = first * COMPRESSED_UNIT_BYTES;
            UQUAD lo = start > offset ? start : offset;
            UQUAD hi = end < start + COMPRESSED_UNIT_BYTES ? end : start + COMPRESSED_UNIT_BYTES;
            UQUAD vcn = first * NTFS_COMPRESSION_CLUSTERS;
            ULONG keep = 0;

            if (first < first_write && start >= valid) {
                UQUAD next = first_write * NTFS_COMPRESSION_CLUSTERS;

                err = StageCompressedRange(bitmap, &plan, vcn, next, FALSE);
                if (err)
                    goto done;
                if (!AppendDataRun(&plan, 0, next - vcn)) {
                    err = ERROR_NOT_IMPLEMENTED;
                    goto done;
                }
                first = first_write;
                continue;
            }
            if (start < valid && (lo != start || hi - start != COMPRESSED_UNIT_BYTES)) {
                keep = valid - start < COMPRESSED_UNIT_BYTES ? valid - start : COMPRESSED_UNIT_BYTES;
                if (old_resident) {
                    memcpy(unit, old_value, keep);
                } else {
                    err = ReadCompressedUnit(volume, &run, vcn, packed, unit);
                    if (err)
                        goto done;
                }
            }
            memset(unit + keep, 0, COMPRESSED_UNIT_BYTES - keep);
            if (lo < hi)
                memcpy(unit + lo - start, source + lo - offset, hi - lo);
            err = StageCompressedRange(bitmap, &plan, vcn, vcn + NTFS_COMPRESSION_CLUSTERS, FALSE);
            if (!err)
                err = StoreCompressedUnit(bitmap, &plan, &cursor, unit, packed, seen);
            if (err)
                goto done;
            ++first;
        }
        kept = last * NTFS_COMPRESSION_CLUSTERS;
    }
    err = StageCompressedRange(bitmap, &plan, kept, clusters, TRUE);
    if (!err)
        err = StageCompressedRange(bitmap, &plan, clusters, plan.old_clusters, FALSE);
    if (err)
        goto done;

    memset(attr, 0, available);
    *allocated = 0;
    if (!size) {
        *new_length = 24;
        goto done;
    }
    length = StoreDataRuns(attr + 72, available - 72, &plan);
    if (!length) {
        err = ERROR_NOT_IMPLEMENTED;
        goto done;
    }
    *new_length = (72 + length + 7u) & ~7u;
    for (i = 0; i < plan.next_count; ++i)
        if (plan.next[i].lcn)
            *allocated += plan.next[i].clusters * NTFS_JOURNAL_BYTES;
    if (source && !FlushJournalDevice(volume))
        err = ERROR_UNKNOWN;

done:
    FreeVec(storage);
    FreeVec(plan.old);
    return err;
}

static BOOL UpdateFileNameData(UBYTE *name, UQUAD time, UQUAD allocated, UQUAD size, ULONG flags)
{
    if (!memcmp(name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time)) &&
        NTFSGet64(name + 40) == allocated && NTFSGet64(name + 48) == size && NTFSGet32(name + 56) == flags)
        return FALSE;

    memcpy(name + NTFS_FILE_NAME_MODIFIED, &time, sizeof(time));
    NTFSPut64(name + 40, allocated);
    NTFSPut64(name + 48, size);
    NTFSPut32(name + 56, flags);
    return TRUE;
}

/* Change the unnamed data stream and preserve any following named streams. */
LONG UpdateJournalFile(struct ExtFileLock *lock, const UBYTE *source, ULONG count, UQUAD size,
                       BOOL replace)
{
    struct NTFSMFTEntry *mft;
    struct FSData *volume = lock->data;
    struct TimestampFields fields = {0};
    const struct MFTAttr *data, *protection, *metadata;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct DateStamp date;
    struct WriteIndex directory, alias_index = {0};
    UQUAD when, sector, home, reference, old_size, allocated, old_sectors, new_sectors, valid = 0;
    ULONG bytes, used, attr_at, available, new_length, tail, protection_offset = 0;
    ULONG metadata_offset = 0, metadata_bytes = 0, attributes, set_flags, clear_flags;
    ULONG mask = 1u << JOURNAL_MFT;
    UBYTE *storage, *record, *target, *index, *key, *attr, *alias_key = NULL;
    BOOL resident, was_resident, sparse, compressed, index_changed;
    UBYTE *alias_storage = NULL;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (!lock->entry || !(mft = lock->entry->entry) || lock->gl->attr & ATTR_DIRECTORY)
        return ERROR_OBJECT_WRONG_TYPE;
    if (replace && lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    if (!replace && lock->gl->protection & FIBF_WRITE)
        return ERROR_WRITE_PROTECTED;

    err = FindTimestamp(lock, TRUE, &fields);
    if (err)
        return err;
    data = FindJournalAttribute(mft, AT_DATA, "", FLAG_SPARSE | FLAG_COMPRESSED);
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
        protection = ProtectionAttribute(mft);
        while (position < used - 8) {
            const struct MFTAttr *stream;
            ULONG remaining = used - 8 - position, length;

            if (remaining < 24)
                return ERROR_NOT_IMPLEMENTED;
            stream = (const struct MFTAttr *)(mft->buf + position);
            length = AROS_LE2LONG(stream->length);
            if (length < 24 || (length & 7) || length > remaining ||
                AROS_LE2LONG(stream->type) != AT_DATA || !stream->attrname_length)
                return ERROR_NOT_IMPLEMENTED;
            if (stream == metadata) {
                metadata_offset = position - tail;
                metadata_bytes = length;
            }
            if (stream == protection)
                protection_offset = position - tail + AROS_LE2WORD(protection->data.resident.value_offset);
            position += length;
        }
        if (position + 8 != used)
            return ERROR_NOT_IMPLEMENTED;
    }
    tail = used - tail - 8;
    available = bytes - attr_at - tail - 8;
    attributes = NTFSGet32(mft->buf + fields.standard - STDINFO_MODIFIED_TIME + STDINFO_FILE_ATTRIBUTES);
    sparse = (attributes & ATTR_SPARSE) != 0;
    compressed = (attributes & ATTR_COMPRESSED) != 0;
    if ((compressed && sparse) ||
        (!was_resident && (sparse != SparseData(data) || compressed != CompressedData(data))) ||
        (was_resident && data->attrflags))
        return ERROR_NOT_IMPLEMENTED;
    resident = size <= available - 24 && (!sparse || was_resident || size == 0) && (!compressed || !size);
    if (!replace && !source && size == old_size)
        return 0;
    old_sectors = was_resident ? 0 :
        DataAllocationBytes(data) >> SECTORSIZE_SHIFT;

    DateStamp(&date);
    if (!DateStampToNTFS(&date, &when))
        return ERROR_BAD_NUMBER;
    sector = JournalMFTRecordSector(volume, mft->mftrec_no);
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
    if (fields.alias_size) {
        err = ReadAliasIndexKey(volume, &directory, record + fields.alias, fields.alias_size,
                                reference, &alias_index, &images[JOURNAL_MFT_BITMAP], &alias_storage, &alias_key);
        if (err)
            goto done;
    }
    err = ERROR_UNKNOWN;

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
        if (compressed)
            err = UpdateCompressedAllocation(&bitmap, data, attr, available, size,
                                             source, lock->pos, count, &new_length, &allocated);
        else
            err = UpdateDataAllocation(volume, data, attr, available, old_size, size,
                                       resident, sparse, source, lock->pos, count, &bitmap,
                                       &new_length, &allocated, &valid);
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
        BOOL units = sparse && !was_resident && SparseUnits(data);
        UQUAD clusters = compressed ? CompressedClusters(size) : StreamClusters(size, units);

        attr[8] = ATTR_NONRESIDENT_FORM;
        NTFSPut64(attr + 24, clusters - 1);
        NTFSPut16(attr + 32, sparse || compressed ? 72 : 64);
        NTFSPut64(attr + 40, clusters * NTFS_JOURNAL_BYTES);
        NTFSPut64(attr + 48, size);
        if (compressed) {
            valid = was_resident ? old_size : AROS_LE2QUAD(data->data.non_resident.valid_size);
            if (source && lock->pos + count > valid)
                valid = lock->pos + count;
            if (valid > size)
                valid = size;
        }
        NTFSPut64(attr + 56, valid);
        if (sparse || compressed) {
            NTFSPut64(attr + 64, allocated);
            NTFSPut16(attr + 12, compressed ? FLAG_COMPRESSED : FLAG_SPARSE);
            if (compressed || units)
                attr[34] = 4;
        }
    }
    if (tail) {
        UBYTE *next = attr + new_length;
        const UBYTE *saved = mft->buf + used - 8 - tail;

        if (replace && metadata_bytes) {
            memcpy(next, saved, metadata_offset);
            tail -= metadata_bytes;
            memcpy(next + metadata_offset, saved + metadata_offset + metadata_bytes, tail - metadata_offset);
            if (protection_offset > metadata_offset)
                protection_offset -= metadata_bytes;
        } else {
            memcpy(next, saved, tail);
        }
        if (protection_offset)
            NTFSPut32(next + protection_offset, replace ? 0 : lock->gl->protection & ~FIBF_ARCHIVE);
    }
    memset(attr + new_length + tail, 0, bytes - attr_at - new_length - tail);
    NTFSPut32(attr + new_length + tail, 0xffffffffUL);
    NTFSPut32(record + 24, attr_at + new_length + tail + 8);

    memcpy(record + fields.standard, &when, sizeof(when));
    set_flags = sparse ? ATTR_SPARSE : 0;
    clear_flags = replace ? ATTR_READ_ONLY : 0;
    UpdateFileNameData(record + fields.name, when, allocated, size,
                       (NTFSGet32(record + fields.name + 56) | set_flags) & ~clear_flags);
    if (fields.alias_size)
        UpdateFileNameData(record + fields.alias, when, allocated, size,
                           (NTFSGet32(record + fields.alias + 56) | set_flags) & ~clear_flags);
    if (replace) {
        UBYTE *file_attributes = record + fields.standard - STDINFO_MODIFIED_TIME + STDINFO_FILE_ATTRIBUTES;

        NTFSPut32(file_attributes, NTFSGet32(file_attributes) & ~ATTR_READ_ONLY);
    }
    index_changed = UpdateFileNameData(key, when, allocated, size,
                                     (NTFSGet32(key + 56) | set_flags) & ~clear_flags);
    if (alias_key && UpdateFileNameData(alias_key, when, allocated, size,
                                      (NTFSGet32(alias_key + 56) | set_flags) & ~clear_flags)) {
        if (alias_storage) {
            if (StoreWriteIndex(&alias_index, images, NTFSGet32(alias_index.header + 4), &mask))
                goto done;
        } else {
            index_changed = TRUE;
        }
    }
    if (index_changed && StoreWriteIndex(&directory, images, NTFSGet32(directory.header + 4), &mask))
        goto done;
    if (NTFSProtectRecord(record, target, bytes, "FILE"))
        goto done;
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE"))
        goto done;

    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournalWithReleases(volume, images, mask, bitmap.releases, bitmap.release_count);
    if (!err) {
        mft->size = size;
        lock->gl->size = size;
        RefreshTimestampLocks(mft, record, bytes, TRUE);
        if (replace || protection_offset) {
            struct GlobalLock *peer;
            ULONG protection = replace ?
                (protection_offset ? 0 : NTFSProtection(mft, lock->gl->attr & ~ATTR_READ_ONLY)) :
                lock->gl->protection & ~FIBF_ARCHIVE;

            ForeachNode(&volume->info->locks, peer) {
                if (peer->first_cluster == lock->gl->first_cluster) {
                    peer->protection = protection;
                    if (replace)
                        peer->attr &= ~ATTR_READ_ONLY;
                }
            }
        }
        new_sectors = resident ? 0 : allocated >> SECTORSIZE_SHIFT;
        if (old_sectors <= volume->used_sectors)
            volume->used_sectors = volume->used_sectors - old_sectors + new_sectors;
        if (lock->pos > size)
            lock->pos = size;
        lock->do_notify = TRUE;
    }

done:
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(alias_storage);
    FreeVec(storage);
    return err;
}

static LONG FoldNTFSNameUnit(struct FSData *volume, UWORD unit, UWORD *folded)
{
    ULONG offset = 2u * unit;
    UBYTE *data;
    APTR block;

    /* A read-only mount can lack a usable $UpCase table. Match exact
     * UTF-16 units there, with case folding limited to ASCII.
     */
    if (!volume->upcase_sector || (unit < 128 && volume->ascii_upcase)) {
        *folded = FoldASCII(unit);
        return 0;
    }
    block = Cache_GetBlock(volume->cache, volume->upcase_sector + (offset >> SECTORSIZE_SHIFT), &data);
    if (!block)
        return IoErr() ? IoErr() : ERROR_UNKNOWN;
    *folded = NTFSGet16(data + (offset & (volume->sectorsize - 1)));
    Cache_FreeBlock(volume->cache, block);
    return 0;
}

/* Compare UTF-16LE keys using this volume's $UpCase. */
LONG CompareNTFSName(struct FSData *volume, const UBYTE *name, ULONG length,
                     const UBYTE *key, ULONG units, LONG *order)
{
    ULONG i;

    for (i = 0; i < length && i < units; ++i) {
        UWORD a = NTFSGet16(name + 2 * i), b = NTFSGet16(key + 2 * i);
        LONG err;

        if (a == b)
            continue;
        err = FoldNTFSNameUnit(volume, a, &a);
        if (!err)
            err = FoldNTFSNameUnit(volume, b, &b);
        if (err)
            return err;
        if (a != b) {
            *order = (LONG)a - b;
            return 0;
        }
    }
    *order = (LONG)length - (LONG)units;
    return 0;
}

/* DOS aliases require coordinated edits to their file and index keys. */
static LONG FindLeafInsertion(struct FSData *volume, UBYTE *header, const UBYTE *name, ULONG length,
                              ULONG *position, ULONG *ordinal, ULONG *used)
{
    ULONG first = NTFSGet32(header);
    ULONG pos, number = 0;
    BOOL found = FALSE;

    *used = NTFSGet32(header + 4);

    for (pos = first; *used - pos >= 16;) {
        UBYTE *entry = header + pos, *key = entry + 16;
        ULONG bytes = NTFSGet16(entry + 8), key_size = NTFSGet16(entry + 10);
        ULONG flags = NTFSGet16(entry + 12);
        LONG err, order;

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
            key_size > bytes - 16 || !key[64] || key[65] > 3 ||
            key_size != NTFS_FILE_NAME_FIXED + 2u * key[64])
            return ERROR_NOT_IMPLEMENTED;
        err = CompareNTFSName(volume, name, length, key + NTFS_FILE_NAME_FIXED, key[64], &order);
        if (err)
            return err;
        if (!order)
            return ERROR_OBJECT_EXISTS;
        if (!found && order < 0) {
            *position = pos;
            *ordinal = number;
            found = TRUE;
        }
        if (key[65] != 2)
            ++number;
        pos += bytes;
    }
    return ERROR_OBJECT_WRONG_TYPE;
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

/* A leaf edit changes disk ordinals. Promotion keeps the name order,
 * and stale cursors reopen the directory at its new index layout.
 */
static void PublishIndexEdit(struct FSData *volume, UQUAD parent, struct GlobalLock *edited,
                             ULONG ordinal, BOOL inserted, BOOL promoted)
{
    struct GlobalLock *global_lock;
    struct MinNode *node;

    ForeachNode(&volume->info->root_lock.locks, node)
        UpdateIndexCursor(LOCKFROMNODE(node)->dir, parent, ordinal, inserted);
    ForeachNode(&volume->info->locks, global_lock) {
        BOOL sibling = global_lock->dir_cluster == parent && global_lock->dir_entry != ~(ULONG)0;

        if (global_lock == edited)
            global_lock->dir_entry = inserted ? ordinal : ~(ULONG)0;
        else if (sibling && global_lock->dir_entry >= ordinal)
            global_lock->dir_entry += inserted ? 1 : -1;

        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if (sibling && peer->entry) {
                peer->entry->no = global_lock->dir_entry;
                if (promoted && peer->entry->entry)
                    peer->entry->entry->index_vcn = 0;
            }
            UpdateIndexCursor(peer->dir, parent, ordinal, inserted);
        }
    }
}

struct IndexLocation {
    ULONG offset;
    ULONG ordinal;
    ULONG vcn;
    ULONG source_ordinal;
};

enum {
    COLLECTED_LEAF = 1,
    COLLECTED_BRANCH
};

struct PackedIndexKey {
    ULONG location;
    ULONG child;
};

struct DirectoryGrowth {
    struct FSData *volume;
    struct DataPlan runs;
    struct WriteIndex root;
    struct PackedIndexKey *keys;
    struct IndexLocation *locations;
    ULONG *block_starts;
    UBYTE *entries;
    UBYTE *page;
    UBYTE *encoded;
    UBYTE *visited;
    UBYTE *trailer;
    UQUAD cursor;
    ULONG trailer_bytes;
    ULONG records;
    ULONG capacity;
    ULONG key_count;
    ULONG block_count;
    ULONG ordinal;
    UWORD root_instance;
    UWORD allocation_instance;
    UWORD bitmap_instance;
    BOOL new_allocation;
};

static void ReleaseDirectoryGrowth(struct DirectoryGrowth *growth)
{
    if (!growth)
        return;
    FreeVec(growth->runs.old);
    FreeVec(growth->visited);
    FreeVec(growth->trailer);
    FreeVec(growth->page);
    FreeVec(growth->entries);
    FreeVec(growth->keys);
    FreeVec(growth->locations);
    FreeVec(growth->block_starts);
    FreeVec(growth);
}

static LONG CollectIndexKeys(struct DirectoryGrowth *, const UBYTE *, ULONG, ULONG, ULONG, ULONG);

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
        err = CollectIndexKeys(growth, block + 24, NTFS_JOURNAL_BYTES - 24, depth + 1, 40, vcn);
    FreeVec(block);
    return err;
}

/* Flatten the keys in the order by which NTFS searches the tree. */
static LONG CollectIndexKeys(struct DirectoryGrowth *growth, const UBYTE *header, ULONG available,
                             ULONG depth, ULONG minimum, ULONG vcn)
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
            key[65] > 3 || value != NTFS_FILE_NAME_FIXED + 2u * key[64] ||
            NTFSGet64(key) != growth->root.reference)
            return ERROR_OBJECT_WRONG_TYPE;
        if (branch) {
            err = CollectIndexChild(growth, NTFSGet64(entry + bytes - 8), depth);
            if (err)
                return err;
            next = NTFSGet32(flat + 4);
        }
        bytes -= child_bytes;
        if (growth->key_count) {
            const struct IndexLocation *last = growth->locations + growth->key_count - 1;
            const UBYTE *previous = flat + last->offset + 16;
            LONG order;

            err = CompareNTFSName(growth->volume, previous + NTFS_FILE_NAME_FIXED, previous[64],
                                  key + NTFS_FILE_NAME_FIXED, key[64], &order);
            if (err)
                return err;
            /* DOS looks up a single name for any spelling that folds to this key. */
            if (order >= 0)
                return ERROR_OBJECT_WRONG_TYPE;
        }
        if (bytes > growth->capacity - next)
            return ERROR_DISK_FULL;
        /* The root comes first in DOS enumeration, followed by increasing VCN. */
        growth->locations[growth->key_count++] = (struct IndexLocation){
            next, branch ? COLLECTED_BRANCH : COLLECTED_LEAF, vcn,
            key[65] == 2 ? ~(ULONG)0 : growth->block_starts[vcn + 1]++
        };
        memcpy(flat + next, entry, bytes);
        NTFSPut16(flat + next + 8, bytes);
        NTFSPut16(flat + next + 12, 0);
        NTFSPut32(flat + 4, next + bytes);
        pos += bytes + child_bytes;
    }
    return ERROR_OBJECT_WRONG_TYPE;
}

/* Windows adds attributes such as $LOGGED_UTILITY_STREAM after a directory's
 * index. Keep a copy so the regrown index can be written in front of them.
 */
static LONG SaveIndexTrailer(struct DirectoryGrowth *growth, const UBYTE *from, const UBYTE *end)
{
    LONG err = IndexTrailerBytes(from, end, &growth->trailer_bytes);

    if (err || !growth->trailer_bytes)
        return err;
    growth->trailer = AllocVec(growth->trailer_bytes, MEMF_ANY);
    if (!growth->trailer)
        return ERROR_NO_FREE_STORE;
    memcpy(growth->trailer, from, growth->trailer_bytes);
    return 0;
}

static LONG PrepareDirectoryGrowth(struct FSData *volume, ULONG directory, ULONG extra,
                                   UBYTE *scratch, struct JournalImages *image,
                                   struct DirectoryGrowth **result)
{
    struct DirectoryGrowth *growth;
    struct NTFSMFTEntry record = { .data = volume };
    const struct MFTAttr *allocation, *bitmap;
    UBYTE *root, *entries;
    ULONG used, root_bytes, i, count, bitmap_bytes = 0;
    UQUAD capacity;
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
    allocation = JournalAttribute(&record, AT_INDEX_ALLOCATION, "$I30");
    bitmap = JournalAttribute(&record, AT_BITMAP, "$I30");
    growth->new_allocation = !growth->root.header[12] && !allocation && !bitmap;
    if (used < 8 || used > growth->root.bytes || NTFSGet32(scratch + used - 8) != 0xffffffffUL)
        return ERROR_OBJECT_WRONG_TYPE;
    if (growth->new_allocation) {
        if (NTFSGet16(scratch + 40) > 0xfffd)
            return ERROR_NOT_IMPLEMENTED;
        err = SaveIndexTrailer(growth, root + root_bytes, scratch + used - 8);
        growth->allocation_instance = NTFSGet16(scratch + 40);
        growth->bitmap_instance = growth->allocation_instance + 1;
    } else {
        if (!allocation || !bitmap || allocation->residentflag != ATTR_NONRESIDENT_FORM ||
            bitmap->residentflag != ATTR_RESIDENT_FORM ||
            (const UBYTE *)allocation != root + root_bytes ||
            (const UBYTE *)bitmap != (const UBYTE *)allocation + AROS_LE2LONG(allocation->length))
            return ERROR_NOT_IMPLEMENTED;
        err = SaveIndexTrailer(growth, (const UBYTE *)bitmap + AROS_LE2LONG(bitmap->length),
                               scratch + used - 8);
    }
    if (err)
        return err;
    if (!AllocateDataRuns(&growth->runs, growth->new_allocation ? 0 : MappingBytes(allocation),
                          (volume->mft_size << SECTORSIZE_SHIFT) - 72, FALSE))
        return ERROR_NO_FREE_STORE;
    if (!growth->new_allocation) {
        if (AROS_LE2QUAD(allocation->data.non_resident.valid_size) !=
                AROS_LE2QUAD(allocation->data.non_resident.data_size) ||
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
    growth->records = volume->journal_mft_records;
    capacity = (growth->runs.old_clusters + 1) * NTFS_JOURNAL_BYTES + extra + 32;
    if (capacity > UINT32_MAX)
        return ERROR_NO_FREE_STORE;
    growth->capacity = capacity;
    growth->entries = AllocVec(growth->capacity, MEMF_ANY);
    /* An aligned index entry with a single UTF-16 unit occupies 88 bytes. */
    growth->locations = AllocVec((growth->capacity / 88u) * sizeof(*growth->locations), MEMF_ANY);
    growth->block_starts = AllocVec((growth->runs.old_clusters + 1) * sizeof(*growth->block_starts),
                                   MEMF_CLEAR);
    if (!growth->entries || !growth->locations || !growth->block_starts)
        return ERROR_NO_FREE_STORE;
    entries = growth->entries;
    memset(entries, 0, 16);
    NTFSPut32(entries, 16);
    NTFSPut32(entries + 4, 16);
    NTFSPut32(entries + 8, growth->capacity);
    err = CollectIndexKeys(growth, growth->root.header, root_bytes - 48, 0, 16, ~(ULONG)0);
    if (err)
        return err;
    if (!growth->new_allocation) {
        const UBYTE *on_disk = (const UBYTE *)bitmap + AROS_LE2WORD(bitmap->data.resident.value_offset);

        if (memcmp(on_disk, growth->visited, bitmap_bytes))
            return ERROR_OBJECT_WRONG_TYPE;
    }
    count = 0;
    for (i = 0; i <= growth->runs.old_clusters; ++i) {
        ULONG keys = growth->block_starts[i];

        growth->block_starts[i] = count;
        count += keys;
    }
    for (i = 0; i < growth->key_count; ++i) {
        struct IndexLocation *location = growth->locations + i;

        if (location->source_ordinal != ~(ULONG)0)
            location->source_ordinal += growth->block_starts[location->vcn + 1];
    }
    used = NTFSGet32(entries + 4);
    if (used > growth->capacity - 16)
        return ERROR_DISK_FULL;
    memset(entries + used, 0, 16);
    NTFSPut16(entries + used + 8, 16);
    NTFSPut16(entries + used + 12, INDEX_ENTRY_END);
    NTFSPut32(entries + 4, used + 16);
    return 0;
}

static LONG ReleaseIndexAllocation(struct DirectoryGrowth *growth, struct VolumeBitmap *bitmap)
{
    ULONG i;

    for (i = 0; i < growth->runs.old_count; ++i) {
        const struct DataRun *run = &growth->runs.old[i];
        UQUAD lcn;

        for (lcn = run->lcn; lcn < run->lcn + run->clusters; ++lcn) {
            LONG err = ChangeVolumeCluster(bitmap, lcn, FALSE);

            if (err)
                return err;
        }
    }
    growth->cursor = growth->volume->journal_data_first;
    return 0;
}

static LONG WriteIndexNode(struct DirectoryGrowth *growth, struct VolumeBitmap *bitmap,
                           ULONG first, ULONG end, BOOL branch,
                           ULONG last_child)
{
    struct FSData *volume = growth->volume;
    UBYTE *page = growth->page;
    UBYTE *header = page + 24, *out = header + 40;
    ULONG child_bytes = branch ? 8 : 0, i;
    UQUAD lcn;

    LONG err = FindFreeVolumeCluster(bitmap, &growth->cursor, &lcn);

    if (err)
        return err;
    if (!AppendDataRun(&growth->runs, lcn, 1))
        return ERROR_NOT_IMPLEMENTED;
    err = ChangeVolumeCluster(bitmap, lcn, TRUE);
    if (err)
        return err;
    memset(page, 0, NTFS_JOURNAL_BYTES);
    memcpy(page, "INDX", 4);
    NTFSPut16(page + 4, 40);
    NTFSPut16(page + 6, 9);
    NTFSPut64(page + 16, growth->block_count);
    NTFSPut32(header, 40);
    NTFSPut32(header + 8, NTFS_JOURNAL_BYTES - 24);
    header[12] = branch;
    for (i = first; i < end; ++i) {
        struct IndexLocation *location = growth->locations + growth->keys[i].location;
        const UBYTE *entry = growth->entries + location->offset;
        ULONG bytes = NTFSGet16(entry + 8);

        memcpy(out, entry, bytes);
        if (branch) {
            NTFSPut16(out + 8, bytes + 8);
            NTFSPut16(out + 12, INDEX_ENTRY_NODE);
            NTFSPut64(out + bytes, growth->keys[i].child);
        }
        location->ordinal = entry[16 + 65] == 2 ? 0 : ++growth->ordinal;
        location->vcn = growth->block_count;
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

static void ResetIndexKeys(struct DirectoryGrowth *growth)
{
    ULONG i;

    for (i = 0; i < growth->key_count; ++i)
        growth->keys[i] = (struct PackedIndexKey){ .location = i };
}

/* Count the nodes PackIndexTree writes, packing the same way. */
static ULONG CountIndexNodes(struct DirectoryGrowth *growth)
{
    ULONG count = growth->key_count, nodes = 0;
    BOOL branch = FALSE;

    ResetIndexKeys(growth);
    for (;;) {
        ULONG first = 0, above = 0, child_bytes = branch ? 8 : 0;

        while (first < count) {
            ULONG end = first, occupied = 24 + 40 + 16 + child_bytes;

            while (end < count) {
                ULONG bytes = NTFSGet16(growth->entries + growth->locations[growth->keys[end].location].offset + 8) + child_bytes;

                if (bytes > NTFS_JOURNAL_BYTES - occupied)
                    break;
                occupied += bytes;
                ++end;
            }
            if (end + 1 == count)
                --end;
            if (end == first)
                return 0;
            ++nodes;
            if (end == count)
                break;
            growth->keys[above++].location = growth->keys[end].location;
            first = end + 1;
        }
        if (!above)
            return nodes;
        count = above;
        branch = TRUE;
    }
}

/* A repacked tree cannot reuse its old clusters in the same transaction.
 * First fit around them splits the allocation a little more on every
 * edit, and the longer run list leaves the directory's MFT record no
 * room for a longer name. Start the tree in a free extent that holds it.
 */
static LONG PlaceIndexTree(struct DirectoryGrowth *growth, struct VolumeBitmap *bitmap)
{
    struct FSData *volume = growth->volume;
    UQUAD limit = volume->total_sectors / NTFS_JOURNAL_SECTORS, lcn, start = 0;
    ULONG nodes = CountIndexNodes(growth), run = 0;

    ResetIndexKeys(growth);
    if (nodes < 2)
        return 0;
    for (lcn = growth->cursor; lcn < limit; ++lcn) {
        BOOL used = TRUE;

        if (JournalDataCluster(volume, lcn)) {
            LONG err = VolumeClusterUsed(bitmap, lcn, &used);

            if (err)
                return err;
        }
        if (used) {
            run = 0;
            continue;
        }
        if (!run++)
            start = lcn;
        if (run == nodes) {
            growth->cursor = start;
            break;
        }
    }
    return 0;
}

/* Each pair of nodes promotes its separator to the next level. Move only
 * PackedIndexKey entries so IndexLocation pointers still identify the same names.
 * The root record keeps one terminal pointer to the final external node.
 */
static LONG PackIndexTree(struct DirectoryGrowth *growth, struct VolumeBitmap *bitmap)
{
    ULONG count = growth->key_count, root_child = 0;
    BOOL branch = FALSE;
    LONG err;

    if (!count)
        return 0;
    growth->keys = AllocVec(count * sizeof(*growth->keys), MEMF_ANY);
    growth->page = AllocVec(2 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!growth->keys || !growth->page)
        return ERROR_NO_FREE_STORE;
    growth->encoded = growth->page + NTFS_JOURNAL_BYTES;
    err = PlaceIndexTree(growth, bitmap);
    if (err)
        return err;

    for (;;) {
        ULONG first = 0, above = 0, child_bytes = branch ? 8 : 0;

        while (first < count) {
            ULONG end = first, occupied = 24 + 40 + 16 + child_bytes;
            ULONG node = growth->block_count;
            ULONG stop_child;

            while (end < count) {
                ULONG bytes = NTFSGet16(growth->entries + growth->locations[growth->keys[end].location].offset + 8) + child_bytes;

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
            err = WriteIndexNode(growth, bitmap, first, end, branch, stop_child);
            if (err)
                return err;
            if (end == count) {
                root_child = node;
                break;
            }
            growth->keys[above++] = (struct PackedIndexKey){ growth->keys[end].location, node };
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
    UBYTE *record = growth->root.record, *attr = growth->root.header - 48;
    ULONG bitmap_bytes = ((growth->block_count + 7) / 8 + 7u) & ~7u;
    ULONG cleared = record + growth->root.bytes - attr;
    ULONG available = cleared - growth->trailer_bytes;
    ULONG pairs_bytes, allocation_bytes, i;
    UWORD root_flags = NTFSGet16(attr + 12);
    UBYTE *value, *bitmap;
    UQUAD stream_bytes = (UQUAD)growth->block_count * NTFS_JOURNAL_BYTES;

    if (growth->block_count) {
        if (cleared < growth->trailer_bytes || available < 88 + 80 + 32 + bitmap_bytes + 8)
            return ERROR_DISK_FULL;
        memset(attr, 0, cleared);
        value = WriteResidentNamedAttribute(attr, AT_INDEX_ROOT, "$I30", 4, 56, growth->root_instance);
        NTFSPut16(attr + 12, root_flags);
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
        memcpy(attr, growth->trailer, growth->trailer_bytes);
        attr += growth->trailer_bytes;
        NTFSPut32(attr, 0xffffffffUL);
        NTFSPut32(record + 24, attr + 8 - record);
        if (growth->new_allocation)
            NTFSPut16(record + 40, growth->bitmap_instance + 1);

    } else {
        /* An emptied directory can release every index block. */
        if (cleared < growth->trailer_bytes || available < 88)
            return ERROR_DISK_FULL;
        memset(attr, 0, cleared);
        value = WriteResidentNamedAttribute(attr, AT_INDEX_ROOT, "$I30", 4, 48, growth->root_instance);
        NTFSPut16(attr + 12, root_flags);
        NTFSPut32(value, AT_FILENAME);
        NTFSPut32(value + 4, 1);
        NTFSPut32(value + 8, NTFS_JOURNAL_BYTES);
        value[12] = 1;
        memcpy(value + 16, growth->entries, 32);
        NTFSPut32(value + 24, 32);
        memcpy(attr + 80, growth->trailer, growth->trailer_bytes);
        NTFSPut32(attr + 80 + growth->trailer_bytes, 0xffffffffUL);
        NTFSPut32(record + 24, attr + 88 + growth->trailer_bytes - record);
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

static struct IndexLocation *InsertNamespaceKey(UBYTE *header, struct DirectoryGrowth *tree,
                                                 ULONG position, ULONG used, const UBYTE *key,
                                                 ULONG value_bytes, UQUAD reference, ULONG bytes)
{
    struct IndexLocation *location = NULL;

    if (tree) {
        ULONG i = 0, next;

        while (i < tree->key_count && tree->locations[i].offset < position)
            ++i;
        memmove(tree->locations + i + 1, tree->locations + i,
                (tree->key_count - i) * sizeof(*tree->locations));
        location = tree->locations + i;
        *location = (struct IndexLocation){
            .offset = position, .vcn = ~(ULONG)0, .source_ordinal = ~(ULONG)0
        };
        ++tree->key_count;
        for (next = i + 1; next < tree->key_count; ++next)
            tree->locations[next].offset += bytes;
    }
    InsertLeafKey(header, position, used, key, value_bytes, reference, bytes);
    return location;
}

static BOOL RemoveNamespaceKey(struct NamespaceIndex *namespace, const UBYTE *name,
                               ULONG length, UQUAD reference)
{
    UBYTE *key = IndexFileName(namespace->index.header, name, length, reference);

    if (!key)
        return FALSE;
    if (namespace->tree) {
        struct DirectoryGrowth *tree = namespace->tree;
        ULONG position = key - 16 - namespace->index.header;
        ULONG bytes = NTFSGet16(namespace->index.header + position + 8), i = 0;

        while (i < tree->key_count && tree->locations[i].offset != position)
            ++i;
        if (i == tree->key_count)
            return FALSE;
        --tree->key_count;
        memmove(tree->locations + i, tree->locations + i + 1,
                (tree->key_count - i) * sizeof(*tree->locations));
        for (; i < tree->key_count; ++i)
            tree->locations[i].offset -= bytes;
    }
    RemoveLeafKey(namespace->index.header, key);
    return TRUE;
}

static BOOL RemoveNamespaceNames(struct NamespaceIndex *index, const UBYTE *name, ULONG size,
                                 const UBYTE *alias, ULONG alias_size, UQUAD reference)
{
    return NTFSGet64(name) == index->index.reference &&
        RemoveNamespaceKey(index, name, size, reference) &&
        (!alias || (NTFSGet64(alias) == index->index.reference &&
                    RemoveNamespaceKey(index, alias, alias_size, reference)));
}

static LONG StoreNamespaceIndex(struct NamespaceIndex *namespace, struct JournalImages *images,
                                ULONG *mask, struct VolumeBitmap *bitmap)
{
    struct DirectoryGrowth *tree = namespace->tree;
    LONG err;

    if (!tree)
        return StoreWriteIndex(&namespace->index, images, NTFSGet32(namespace->index.header + 4), mask);
    err = ReleaseIndexAllocation(tree, bitmap);
    if (!err)
        err = PackIndexTree(tree, bitmap);
    if (!err)
        err = StoreGrownDirectory(tree, images, mask);
    return err;
}

static void RestartIndexListing(struct DirHandle *dir, UQUAD parent)
{
    if (dir->ioh.first_cluster != parent)
        return;

    /* Repacking can move any key past the old cursor in either direction.
     * Scan the new order and suppress records already returned by this listing.
     */
    dir->index_stale = TRUE;
    dir->cur_no = ~(ULONG)0;
    dir->listing_reordered = TRUE;
}

/* DOS lists a separator before both children. Map the two possible
 * separator positions to sorted ordinals around the namespace edit. */
static void PublishNativeRepackedIndex(struct FSData *volume, struct GlobalLock *edited, ULONG ordinal,
                                        ULONG old_pivot, ULONG new_pivot)
{
    UQUAD parent = edited->dir_cluster;
    BOOL deleting = ordinal == ~(ULONG)0;
    ULONG insertion = new_pivot == ~(ULONG)0 ? ordinal :
        ordinal == 0 ? new_pivot : ordinal <= new_pivot ? ordinal - 1 : ordinal;
    struct GlobalLock *global_lock;
    struct MinNode *node;

    ForeachNode(&volume->info->root_lock.locks, node)
        RestartIndexListing(LOCKFROMNODE(node)->dir, parent);
    ForeachNode(&volume->info->locks, global_lock) {
        BOOL sibling = global_lock->dir_cluster == parent && global_lock->dir_entry != ~(ULONG)0;

        if (global_lock == edited) {
            global_lock->dir_entry = ordinal;
        } else if (sibling) {
            ULONG old = global_lock->dir_entry;
            ULONG position = old;

            if (old_pivot != ~(ULONG)0) {
                position = old == 0 ? old_pivot : old - (old <= old_pivot);
                position -= position > old_pivot;
            }
            if (!deleting)
                position += position >= insertion;
            if (new_pivot != ~(ULONG)0)
                position = position == new_pivot ? 0 : position + (position < new_pivot);
            global_lock->dir_entry = position;
        }
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if ((sibling || global_lock == edited) && peer->entry) {
                ULONG position = global_lock->dir_entry;

                peer->entry->no = position;
                if (peer->entry->entry && position != ~(ULONG)0)
                    peer->entry->entry->index_vcn = new_pivot == ~(ULONG)0 ? 0 :
                        position == 0 ? ~(UQUAD)0 : position <= new_pivot ? 0 : 1;
            }
            RestartIndexListing(peer->dir, parent);
        }
    }
}

static void PublishNativeTreeEdit(struct FSData *volume, UQUAD parent, struct GlobalLock *edited,
                                  ULONG ordinal, const struct NTFSNativeIndexPositions *positions)
{
    struct GlobalLock *global_lock;
    struct MinNode *node;

    ForeachNode(&volume->info->root_lock.locks, node)
        RestartIndexListing(LOCKFROMNODE(node)->dir, parent);
    ForeachNode(&volume->info->locks, global_lock) {
        BOOL sibling = global_lock->dir_cluster == parent;
        const struct NTFSNativeIndexPosition *position = NULL;

        if (global_lock == edited) {
            global_lock->dir_entry = ordinal;
        } else if (sibling && global_lock->dir_entry < positions->count) {
            position = &positions->entries[global_lock->dir_entry];
            global_lock->dir_entry = position->ordinal;
        }
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if ((position || global_lock == edited) && peer->entry) {
                peer->entry->no = global_lock->dir_entry;
                if (position && peer->entry->entry)
                    peer->entry->entry->index_vcn = position->vcn == UINT32_MAX ? ~(UQUAD)0 : position->vcn;
            }
            RestartIndexListing(peer->dir, parent);
        }
    }
}

static const struct IndexLocation *RepackedLocation(const struct DirectoryGrowth *growth,
                                                    const struct GlobalLock *lock)
{
    UQUAD id = lock->first_cluster / growth->volume->mft_size;
    const struct IndexLocation *only = NULL;
    BOOL multiple = FALSE;
    ULONG i;

    for (i = 0; i < growth->key_count; ++i) {
        const struct IndexLocation *location = growth->locations + i;

        if (!location->ordinal || (NTFSGet64(growth->entries + location->offset) & MFTREF_MASK) != id)
            continue;
        if (location->source_ordinal == lock->dir_entry && location->source_ordinal != ~(ULONG)0)
            return location;
        multiple |= only != NULL;
        only = location;
    }
    /* Newly created entries and single-name renames have no source ordinal. */
    return only && !multiple && only->source_ordinal == ~(ULONG)0 ? only : NULL;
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
        RestartIndexListing(LOCKFROMNODE(node)->dir, parent);
    ForeachNode(&volume->info->locks, global_lock) {
        BOOL in_directory = global_lock->dir_cluster == parent;
        const struct IndexLocation *key = in_directory ? RepackedLocation(growth, global_lock) : NULL;

        if (in_directory)
            global_lock->dir_entry = key ? key->ordinal - 1 : ~(ULONG)0;
        ForeachNode(&global_lock->locks, node) {
            struct ExtFileLock *peer = LOCKFROMNODE(node);

            if (in_directory && peer->entry) {
                peer->entry->no = global_lock->dir_entry;
                if (peer->entry->entry)
                    peer->entry->entry->index_vcn = key ? key->vcn : ~(UQUAD)1;
            }
            RestartIndexListing(peer->dir, parent);
        }
    }
    if (released <= volume->used_sectors)
        volume->used_sectors = volume->used_sectors - released + allocated;
}

/* A leaf adjacent to the insertion point can hold the new key without
 * changing any separators. Use disk order for the DOS enumeration ordinal.
 */
static LONG ReadSplitLeafInsertion(const struct DirectoryGrowth *growth, ULONG directory,
                                   const UBYTE *name, ULONG length, ULONG bytes, ULONG flat_position,
                                   struct WriteIndex *index, struct JournalImages *image, UBYTE **buffer,
                                   ULONG *position, ULONG *ordinal, ULONG *used, UQUAD *index_vcn)
{
    const struct IndexLocation *candidate = NULL;
    ULONG at, i, leaf_position, leaf_ordinal, leaf_used;
    LONG err;

    for (i = 0; i < growth->key_count; ++i) {
        const struct IndexLocation *location = growth->locations + i;

        at = location->offset;
        if (at > flat_position)
            break;
        if (location->ordinal == COLLECTED_LEAF && location->vcn != ~(ULONG)0)
            candidate = location;
        else if (at < flat_position)
            candidate = NULL;
    }
    if (!candidate)
        return ERROR_NOT_IMPLEMENTED;

    *buffer = AllocVec(NTFS_JOURNAL_BYTES, MEMF_ANY);
    if (!*buffer)
        return ERROR_NO_FREE_STORE;
    err = ReadWriteIndexBlock(growth->volume, directory, candidate->vcn, *buffer, index, image);
    if (err)
        return err;
    err = FindLeafInsertion(growth->volume, index->header, name, length,
                             &leaf_position, &leaf_ordinal, &leaf_used);
    if (err)
        return err;
    if (bytes > WriteIndexCapacity(index) - leaf_used)
        return ERROR_NOT_IMPLEMENTED;
    leaf_ordinal += growth->block_starts[candidate->vcn + 1];
    *position = leaf_position;
    *ordinal = leaf_ordinal;
    *used = leaf_used;
    *index_vcn = candidate->vcn;
    return 0;
}

#define MFT_BITMAP_RECORDS (NTFS_JOURNAL_BYTES * 8u)

static LONG ReadMountMFT(struct FSData *, UQUAD);

LONG RefreshMFT(struct FSData *volume, BOOL journal)
{
    struct NTFSMFTEntry old = volume->mft;
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;
    UBYTE *buffer = AllocMem(bytes, MEMF_ANY);
    LONG err;

    if (!buffer)
        return ERROR_NO_FREE_STORE;
    memset(&volume->mft, 0, sizeof(volume->mft));
    volume->mft.buf = buffer;
    err = ReadMountMFT(volume, volume->mft_start);
    if (!err && journal && !JournalHomePages(volume, volume->journal_home[JOURNAL_MFT]))
        err = ERROR_OBJECT_WRONG_TYPE;
    if (err) {
        FreeMFTAttrib(&volume->mft.attr);
        FreeMem(buffer, bytes);
        volume->mft = old;
    } else {
        FreeMFTAttrib(&old.attr);
        FreeMem(old.buf, bytes);
    }
    return err;
}

static UQUAD MFTBitmapSector(const struct FSData *volume, ULONG record)
{
    return volume->journal_home[JOURNAL_MFT_BITMAP] +
        (UQUAD)(record / MFT_BITMAP_RECORDS) * NTFS_JOURNAL_SECTORS;
}

static LONG FindMFTRecord(struct FSData *volume, struct JournalImages *bitmap, ULONG *number)
{
    ULONG id = (volume->journal_home[JOURNAL_MFT] - volume->mft_start) / volume->mft_size;

    while (id < volume->journal_mft_records) {
        ULONG page_end = (id / MFT_BITMAP_RECORDS + 1) * MFT_BITMAP_RECORDS;

        if (page_end > volume->journal_mft_records)
            page_end = volume->journal_mft_records;
        bitmap->sector = MFTBitmapSector(volume, id);
        if (AccessJournalBlock(volume, FALSE, bitmap->sector, bitmap->before))
            return ERROR_UNKNOWN;
        while (id < page_end) {
            ULONG bit = id % MFT_BITMAP_RECORDS;

            if (!(bit % 8) && bitmap->before[bit / 8] == 0xff) {
                id += 8;
                continue;
            }
            if (!ClusterAllocated(bitmap->before, bit)) {
                *number = id;
                return 0;
            }
            ++id;
        }
    }
    return ERROR_DISK_FULL;
}

static LONG ReserveMFTRun(struct VolumeBitmap *bitmap, UQUAD cursor, ULONG wanted,
                          BOOL contiguous, struct DataRun *run)
{
    struct FSData *volume = bitmap->volume;
    LONG err;

    for (;;) {
        ULONG length, i;

        err = FindFreeVolumeCluster(bitmap, &cursor, &run->lcn);
        if (err)
            return err;
        for (length = 1; length < wanted && JournalDataCluster(volume, cursor); ++length, ++cursor) {
            BOOL used;

            err = VolumeClusterUsed(bitmap, cursor, &used);
            if (err)
                return err;
            if (used)
                break;
        }
        if (contiguous && length < wanted)
            continue;
        for (i = 0; i < length; ++i) {
            err = ChangeVolumeCluster(bitmap, run->lcn + i, TRUE);
            if (err)
                return err;
        }
        run->clusters = length;
        return 0;
    }
}

static LONG StoreMFTStream(struct NTFSMFTEntry *mft, ULONG type, const struct DataPlan *plan,
                           UQUAD clusters, UQUAD bytes, UBYTE *scratch)
{
    UBYTE *record = mft->buf, *attr = (UBYTE *)JournalAttribute(mft, type, "");
    ULONG used = NTFSGet32(record + 24);
    ULONG record_bytes = mft->data->mft_size << SECTORSIZE_SHIFT;
    ULONG old_length, offset, capacity, pairs, length, tail;

    if (!attr || attr[8] != ATTR_NONRESIDENT_FORM || !clusters)
        return ERROR_OBJECT_WRONG_TYPE;
    old_length = NTFSGet32(attr + 4);
    offset = NTFSGet16(attr + 32);
    capacity = (record_bytes - used + old_length) & ~7u;
    if (offset >= capacity)
        return ERROR_OBJECT_WRONG_TYPE;
    pairs = StoreDataRuns(scratch, capacity - offset, plan);
    if (!pairs)
        return ERROR_OBJECT_TOO_LARGE;
    length = (offset + pairs + 7u) & ~7u;
    tail = used - (attr - record) - old_length;
    memmove(attr + length, attr + old_length, tail);
    memset(attr + offset, 0, length - offset);
    memcpy(attr + offset, scratch, pairs);
    NTFSPut32(record + 24, used - old_length + length);
    NTFSPut32(attr + 4, length);
    NTFSPut64(attr + 24, clusters - 1);
    NTFSPut64(attr + 40, clusters * NTFS_JOURNAL_BYTES);
    NTFSPut64(attr + 48, bytes);
    NTFSPut64(attr + 56, bytes);
    return 0;
}

static void ClearUnusedMFTBits(UBYTE *block, ULONG page, ULONG records)
{
    ULONG first = page * MFT_BITMAP_RECORDS, used;

    if (records >= first + MFT_BITMAP_RECORDS)
        return;
    used = records > first ? records - first : 0;
    if (used % 8)
        block[used / 8] &= (1u << (used % 8)) - 1;
    used = (used + 7) / 8;
    memset(block + used, 0, NTFS_JOURNAL_BYTES - used);
}

/* Publish the additional records before attempting the create that needs
 * them. Until commit, every new page still belongs to free space.
 */
static LONG GrowJournalMFT(struct FSData *volume)
{
    const ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;
    const ULONG per_cluster = NTFS_JOURNAL_BYTES / bytes;
    const ULONG old_records = volume->journal_mft_records;
    const ULONG old_pages = (volume->journal_limit[JOURNAL_MFT_BITMAP] - MFTBitmapSector(volume, 0)) /
        NTFS_JOURNAL_SECTORS;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct NTFSMFTEntry mft = { .data = volume };
    struct DataRun extent, bitmap_run;
    struct DataPlan data = {0}, bitmap_data = { .next = &bitmap_run, .next_count = 1 };
    UBYTE *storage, *scratch, *record, *filename;
    UQUAD preferred, free_clusters;
    ULONG i, j, wanted, records, bitmap_bytes, pages, mask = 3;
    LONG err;

    if (old_records >= NTFS_PROFILE_MAX_MFT_RECORDS)
        return ERROR_OBJECT_TOO_LARGE;
    if (!JournalPageFits(volume, JOURNAL_MFT_HEADER, volume->mft_start))
        return ERROR_NOT_IMPLEMENTED;
    storage = AllocVec(9 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    scratch = storage + 8 * NTFS_JOURNAL_BYTES;
    record = scratch + NTFS_JOURNAL_BYTES;
    mft.buf = record;
    for (i = 0; i < 4; ++i) {
        images[i].before = storage + 2 * i * NTFS_JOURNAL_BYTES;
        images[i].after = images[i].before + NTFS_JOURNAL_BYTES;
    }
    images[0].kind = JOURNAL_MFT_HEADER;
    images[0].sector = volume->mft_start;
    images[1].kind = JOURNAL_MFT_MIRROR;
    images[1].sector = volume->mft_mirror_sector;

    wanted = (NTFS_PROFILE_MAX_MFT_RECORDS - old_records) / per_cluster;
    if (wanted > 32)
        wanted = 32;
    free_clusters = volume->used_sectors < volume->total_sectors ?
        (volume->total_sectors - volume->used_sectors) / NTFS_JOURNAL_SECTORS : 0;
    /* Keep room for the index edit that follows the table extension. */
    if (wanted > 1 && free_clusters / 4 < wanted)
        wanted = free_clusters < 4 ? 1 : free_clusters / 4;
    i = volume->journal_mft_run_count - 1;
    preferred = volume->journal_mft_runs[i].lcn + volume->journal_mft_runs[i].clusters;
    err = ReserveMFTRun(&bitmap, preferred, wanted, FALSE, &extent);
    if (err == ERROR_DISK_FULL)
        err = ReserveMFTRun(&bitmap, volume->journal_data_first, wanted, FALSE, &extent);
    if (err)
        goto done;
    records = old_records + extent.clusters * per_cluster;
    bitmap_bytes = (((records + 7) / 8) + 7u) & ~7u;
    pages = (bitmap_bytes + NTFS_JOURNAL_BYTES - 1) / NTFS_JOURNAL_BYTES;
    bitmap_run.lcn = MFTBitmapSector(volume, 0) / NTFS_JOURNAL_SECTORS;
    bitmap_run.clusters = old_pages;
    if (pages > old_pages) {
        err = ReserveMFTRun(&bitmap, volume->journal_data_first, pages, TRUE, &bitmap_run);
        if (err)
            goto done;
        for (i = 0; i < old_pages; ++i) {
            err = ChangeVolumeCluster(&bitmap, MFTBitmapSector(volume, 0) / NTFS_JOURNAL_SECTORS + i, FALSE);
            if (err)
                goto done;
        }
    }

    data.next_count = volume->journal_mft_run_count;
    data.next_limit = data.next_count + 1;
    data.next = AllocVec(data.next_limit * sizeof(*data.next), MEMF_ANY);
    if (!data.next) {
        err = ERROR_NO_FREE_STORE;
        goto done;
    }
    memcpy(data.next, volume->journal_mft_runs, data.next_count * sizeof(*data.next));
    if (!AppendDataRun(&data, extent.lcn, extent.clusters)) {
        err = ERROR_OBJECT_TOO_LARGE;
        goto done;
    }

    err = ERROR_UNKNOWN;
    if (AccessDisk(volume, FALSE, images[0].sector, NTFS_JOURNAL_SECTORS, images[0].before) ||
        AccessDisk(volume, FALSE, images[1].sector, NTFS_JOURNAL_SECTORS, images[1].before))
        goto done;
    memcpy(record, images[0].before, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, volume->mft.buf, bytes)) {
        err = ERROR_OBJECT_WRONG_TYPE;
        goto done;
    }
    err = StoreMFTStream(&mft, AT_DATA, &data, records / per_cluster, (UQUAD)records * bytes, scratch);
    if (!err)
        err = StoreMFTStream(&mft, AT_BITMAP, &bitmap_data, bitmap_run.clusters, bitmap_bytes, scratch);
    if (err)
        goto done;
    filename = (UBYTE *)JournalAttribute(&mft, AT_FILENAME, "");
    if (!filename || filename[8] != ATTR_RESIDENT_FORM || NTFSGet32(filename + 16) < NTFS_FILE_NAME_FIXED) {
        err = ERROR_OBJECT_WRONG_TYPE;
        goto done;
    }
    filename += NTFSGet16(filename + 20);
    NTFSPut64(filename + 40, (UQUAD)records * bytes);
    NTFSPut64(filename + 48, (UQUAD)records * bytes);
    for (i = 0; i < 2; ++i)
        memcpy(images[i].after, images[i].before, NTFS_JOURNAL_BYTES);
    err = NTFSProtectRecord(record, images[0].after, bytes, "FILE");
    if (err)
        goto done;
    memcpy(images[1].after, images[0].after, bytes);

    err = ERROR_UNKNOWN;
    if (pages > old_pages) {
        for (i = 0; i < pages; ++i) {
            if (i < old_pages) {
                if (AccessJournalBlock(volume, FALSE, MFTBitmapSector(volume, i * MFT_BITMAP_RECORDS), scratch))
                    goto done;
            } else {
                memset(scratch, 0, NTFS_JOURNAL_BYTES);
            }
            ClearUnusedMFTBits(scratch, i, old_records);
            if (WriteJournalDataCluster(volume, bitmap_run.lcn + i, scratch))
                goto done;
        }
    } else {
        for (i = old_records / MFT_BITMAP_RECORDS, j = 2; i < pages; ++i, ++j) {
            struct JournalImages *image = &images[j];

            image->sector = MFTBitmapSector(volume, i * MFT_BITMAP_RECORDS);
            image->kind = JOURNAL_MFT_BITMAP;
            if (AccessJournalBlock(volume, FALSE, image->sector, image->before))
                goto done;
            memcpy(image->after, image->before, NTFS_JOURNAL_BYTES);
            ClearUnusedMFTBits(image->after, i, old_records);
            if (memcmp(image->before, image->after, NTFS_JOURNAL_BYTES))
                mask |= 1u << j;
        }
    }

    for (i = 0; i < extent.clusters; ++i) {
        for (j = 0; j < per_cluster; ++j) {
            NTFSInitEmptyFileRecord(record, bytes, old_records + i * per_cluster + j);
            err = NTFSProtectRecord(record, scratch + j * bytes, bytes, "FILE");
            if (err)
                goto done;
        }
        err = ERROR_UNKNOWN;
        if (WriteJournalDataCluster(volume, extent.lcn + i, scratch))
            goto done;
    }
    if (!FlushJournalDevice(volume))
        goto done;
    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournal(volume, images, mask);
    if (!err) {
        err = RefreshMFT(volume, TRUE);
        if (err) {
            volume->journal_failed = TRUE;
            volume->timestamps = FALSE;
        } else {
            volume->used_sectors += (extent.clusters + bitmap_run.clusters - old_pages) * NTFS_JOURNAL_SECTORS;
        }
    }

done:
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(data.next);
    FreeVec(storage);
    return err;
}

LONG CreateJournalEntry(struct ExtFileLock *relative, UBYTE *name, ULONG length,
                        BOOL is_directory, struct ExtFileLock **result)
{
    struct FSData *volume = glob->data;
    struct DirEntry entry = { .data = volume, .no = 0xfffffffeUL };
    struct WriteIndex index;
    struct DirectoryGrowth *growth = NULL;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct ExtFileLock *created = NULL;
    struct DateStamp date;
    UQUAD now, home, directory, index_vcn;
    UBYTE filename[NTFS_MAX_UTF8_NAME + 1], encoded[2 * NTFS_MAX_NAME_UNITS];
    UBYTE *storage, *record, *scratch, *index_header, *next, *key, *info;
    UBYTE *leaf_buffer = NULL;
    ULONG units, bytes, key_size, position, ordinal, used, index_length, id, j;
    ULONG mask = (1u << JOURNAL_MFT) | (1u << JOURNAL_MFT_BITMAP);
    ULONG attributes = is_directory ? ATTR_DIRECTORY : ATTR_ARCHIVE;
    UWORD sequence, update;
    BOOL grew_mft = FALSE, compressed;
    LONG err;

    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS)
        return ERROR_DISK_WRITE_PROTECTED;
    if (relative && !(relative->gl->attr & ATTR_DIRECTORY))
        return ERROR_OBJECT_WRONG_TYPE;
    directory = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    index_vcn = directory == MFT_REC_ROOT ? 0 : ~(UQUAD)0;
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;
    memcpy(filename, name, length);
    filename[length] = 0;
    entry.entryname = (char *)filename;
    entry.cluster = directory * volume->mft_size;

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

    key_size = NTFS_FILE_NAME_FIXED + 2 * units;
    index_length = (16 + key_size + 7u) & ~7u;
prepare_index:
    compressed = FALSE;
    err = ReadWriteIndex(volume, directory, scratch, &index, &images[JOURNAL_ROOT_INDEX]);
    if (!err) {
        compressed = index.compressed;
        index_header = index.header;
        err = FindLeafInsertion(volume, index_header, encoded, units, &position, &ordinal, &used);
        if (!err && index_length > WriteIndexCapacity(&index) - used)
            err = ERROR_NOT_IMPLEMENTED;
    }
    if (err == ERROR_NOT_IMPLEMENTED) {
        err = PrepareDirectoryGrowth(volume, directory, index_length, scratch,
                                     &images[JOURNAL_ROOT_INDEX], &growth);
        if (!err) {
            compressed = growth->root.compressed;
            index.reference = growth->root.reference;
            index_header = growth->entries;
            err = FindLeafInsertion(volume, index_header, encoded, units, &position, &ordinal, &used);
            if (!err) {
                LONG leaf_error = ReadSplitLeafInsertion(growth, directory, encoded, units, index_length,
                    position, &index, &images[JOURNAL_VOLUME_BITMAP], &leaf_buffer,
                    &position, &ordinal, &used, &index_vcn);

                if (!leaf_error) {
                    index_header = index.header;
                    ReleaseDirectoryGrowth(growth);
                    growth = NULL;
                } else if (leaf_error != ERROR_NOT_IMPLEMENTED) {
                    err = leaf_error;
                } else if (index_length > growth->capacity - used) {
                    err = ERROR_DISK_FULL;
                }
            }
        }
    }
    if (err)
        goto done;

    err = FindMFTRecord(volume, &images[JOURNAL_MFT_BITMAP], &id);
    if (err == ERROR_DISK_FULL && !grew_mft) {
        err = GrowJournalMFT(volume);
        if (!err) {
            FreeVec(leaf_buffer);
            leaf_buffer = NULL;
            ReleaseDirectoryGrowth(growth);
            growth = NULL;
            index_vcn = directory == MFT_REC_ROOT ? 0 : ~(UQUAD)0;
            grew_mft = TRUE;
            goto prepare_index;
        }
    }
    if (err)
        goto done;
    if (compressed)
        attributes |= ATTR_COMPRESSED;
    entry.entrytype = attributes;

    home = JournalMFTRecordSector(volume, id);
    images[JOURNAL_MFT].sector = home & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, images[JOURNAL_MFT].sector, images[JOURNAL_MFT].before))
        goto done;
    memcpy(images[JOURNAL_MFT].after, images[JOURNAL_MFT].before, NTFS_JOURNAL_BYTES);
    next = images[JOURNAL_MFT].after + ((home - images[JOURNAL_MFT].sector) << SECTORSIZE_SHIFT);
    memcpy(record, next, bytes);
    /* Windows leaves the directory flag and link count in a deleted record. */
    if (NTFSRestoreRecord(record, bytes, "FILE") || (NTFSGet16(record + 22) & FILERECORD_SEGMENT_IN_USE) ||
        NTFSGet32(record + 44) != id)
        goto done;

    sequence = NTFSGet16(record + 16) + 1;
    update = NTFSGet16(record + NTFSGet16(record + 4));
    if (!sequence)
        sequence = 1;
    NTFSInitEmptyFileRecord(record, bytes, id);
    NTFSPut16(record + 16, sequence);
    NTFSPut16(record + 18, 1);
    NTFSPut16(record + 22, FILERECORD_SEGMENT_IN_USE |
        (is_directory ? FILERECORD_NAME_INDEX_PRESENT : 0));
    NTFSPut16(record + 40, 4);
    NTFSPut16(record + 48, update);
    {
        UBYTE *attr = record + 56;

        info = CreateResidentAttribute(&attr, AT_STANDARD_INFORMATION, 72, 0);
        NTFSPut32(info + 32, attributes & ~ATTR_DIRECTORY);
        /* The volume formatter assigns this descriptor to ordinary files. */
        NTFSPut32(info + 52, 256);
        key = CreateResidentAttribute(&attr, AT_FILENAME, key_size, 1);
        NTFSPut64(key, index.reference);
        for (j = 0; j < 4; ++j) {
            memcpy(info + 8 * j, &now, sizeof(now));
            memcpy(key + 8 + 8 * j, &now, sizeof(now));
        }
        NTFSPut32(key + 56, attributes);
        key[64] = units;
        key[65] = NTFS_NAME_POSIX; /* This name has no DOS alias. */
        memcpy(key + NTFS_FILE_NAME_FIXED, encoded, 2 * units);
        if (is_directory) {
            UBYTE *header, *value;

            CreateProtectionAttribute(&attr, 0, 2);
            header = attr;
            value = CreateResidentAttribute(&attr, AT_INDEX_ROOT, 56, 3) + 8;

            header[9] = 4;
            NTFSPut16(header + 10, 24);
            if (compressed)
                NTFSPut16(header + 12, FLAG_COMPRESSED);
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

    InsertNamespaceKey(index_header, growth, position, used, key, key_size,
                       ((UQUAD)sequence << 48) | id, index_length);
    err = NTFSProtectRecord(record, next, bytes, "FILE");
    if (err)
        goto done;
    if (growth) {
        err = ReleaseIndexAllocation(growth, &bitmap);
        if (!err)
            err = PackIndexTree(growth, &bitmap);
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
    SetClusterUsed(images[JOURNAL_MFT_BITMAP].after, id % MFT_BITMAP_RECORDS, TRUE);

    /* Reserve the open handle before publishing the directory entry. */
    err = ERROR_NO_FREE_STORE;
    entry.entry = AllocMem(sizeof(*entry.entry), MEMF_ANY | MEMF_CLEAR);
    if (!entry.entry)
        goto done;
    entry.entry->data = volume;
    entry.entry->mftrec_no = id;
    entry.entry->indexed_sequence = sequence;
    entry.entry->index_vcn = index_vcn;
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

    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournal(volume, images, mask);
    if (err) {
        FreeLock(created);
        goto done;
    }
    if (growth)
        PublishDirectoryGrowth(created->gl->dir_cluster, growth);
    else
        PublishIndexEdit(volume, created->gl->dir_cluster, created->gl, ordinal, TRUE, FALSE);
    created->can_overwrite = !is_directory;
    NotifyNameChanged(volume, id, directory);
    *result = created;

done:
    if (entry.entry) {
        if (entry.entry->buf)
            FreeMem(entry.entry->buf, bytes);
        FreeMem(entry.entry, sizeof(*entry.entry));
    }
    FreeVec(leaf_buffer);
    ReleaseDirectoryGrowth(growth);
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(storage);
    return err;
}

/* A live listing tracks single names in its bitmap and multiple names by instance. */
static LONG UpdateLinkListings(struct FSData *volume, UQUAD parent, struct ListedName name,
                               BOOL multiple)
{
    struct GlobalLock *global_lock;
    struct MinNode *node;
    LONG err;

    ForeachNode(&volume->info->root_lock.locks, node) {
        err = UpdateListedLink(LOCKFROMNODE(node)->dir, parent, name, multiple);
        if (err)
            return err;
    }
    ForeachNode(&volume->info->locks, global_lock) {
        ForeachNode(&global_lock->locks, node) {
            err = UpdateListedLink(LOCKFROMNODE(node)->dir, parent, name, multiple);
            if (err)
                return err;
        }
    }
    return 0;
}

LONG LinkJournalEntry(struct ExtFileLock *relative, const UBYTE *name, ULONG length,
                      struct ExtFileLock *target)
{
    struct FSData *volume = target->data;
    struct NTFSMFTEntry *mft = target->entry ? target->entry->entry : NULL;
    struct TimestampFields fields = {0};
    struct DateStamp date;
    struct NamespaceIndex destination = {0};
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    const struct MFTAttr *data;
    struct JournalImages *page = &images[JOURNAL_MFT];
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS];
    UBYTE *storage, *record, *output, *scratch, *new_attr, *key, *standard;
    UQUAD directory, id, reference, sector, changed;
    ULONG bytes, used, attr_at, attr_bytes, key_bytes, index_bytes, position, ordinal, index_used, units;
    ULONG mask = 1u << JOURNAL_MFT;
    UWORD links, instance;
    LONG err;

    if (!mft || (target->gl->attr & ATTR_DIRECTORY) ||
        (relative && !(relative->gl->attr & ATTR_DIRECTORY)))
        return ERROR_OBJECT_WRONG_TYPE;
    if (mft->mftrec_no < MFT_FIRST_USER_RECORD)
        return ERROR_OBJECT_WRONG_TYPE;
    err = FindTimestamp(target, TRUE, &fields);
    if (err)
        return err;
    /* The current data writer can update one Win32 name with a DOS twin. */
    if (fields.alias_size)
        return ERROR_NOT_IMPLEMENTED;
    data = FindJournalAttribute(mft, AT_DATA, "", FLAG_SPARSE | FLAG_COMPRESSED);
    if (!data)
        return ERROR_NOT_IMPLEMENTED;
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    used = NTFSGet32(mft->buf + 24);
    links = NTFSGet16(mft->buf + 18);
    instance = NTFSGet16(mft->buf + 40);
    key_bytes = NTFS_FILE_NAME_FIXED + 2u * units;
    attr_bytes = (24 + key_bytes + 7u) & ~7u;
    if (attr_bytes > bytes - used)
        return ERROR_NOT_IMPLEMENTED;
    DateStamp(&date);
    if (!DateStampToNTFS(&date, &changed))
        return ERROR_BAD_NUMBER;
    if (instance == 0xffff || links >= 1024 || NTFSGet32(mft->buf + used - 8) != 0xffffffffUL)
        return ERROR_NOT_IMPLEMENTED;
    /* FindTimestamp has validated the lengths of the existing attributes. */
    attr_at = NTFSGet16(mft->buf + 20);
    {
        ULONG offset = attr_at;

        while (offset < used - 8) {
            const UBYTE *attr = mft->buf + offset;

            if (NTFSGet16(attr + 14) == instance)
                return ERROR_NOT_IMPLEMENTED;
            offset += NTFSGet32(attr + 4);
            if (NTFSGet32(attr) <= AT_FILENAME)
                attr_at = offset;
        }
    }

    id = mft->mftrec_no;
    reference = ((UQUAD)mft->indexed_sequence << 48) | id;
    sector = JournalMFTRecordSector(volume, id);
    page->kind = JOURNAL_MFT;
    page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    if (!JournalPageFits(volume, JOURNAL_MFT, page->sector) ||
        sector - page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    storage = AllocVec(5 * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    page->before = storage;
    page->after = storage + NTFS_JOURNAL_BYTES;
    images[1].before = storage + 2 * NTFS_JOURNAL_BYTES;
    images[1].after = images[1].before + NTFS_JOURNAL_BYTES;
    scratch = storage + 4 * NTFS_JOURNAL_BYTES;
    record = scratch + NTFS_JOURNAL_BYTES;

    directory = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    index_bytes = (16 + key_bytes + 7u) & ~7u;
    err = ReadNamespaceIndex(volume, directory, index_bytes, scratch, &images[1], &destination, FALSE);
    if (err)
        goto done;
    err = FindLeafInsertion(volume, destination.index.header, encoded, units, &position, &ordinal, &index_used);
    if (err)
        goto done;
    if (!destination.tree && index_bytes > WriteIndexCapacity(&destination.index) - index_used) {
        err = ReadNamespaceIndex(volume, directory, index_bytes, scratch, &images[1], &destination, TRUE);
        if (err)
            goto done;
        err = FindLeafInsertion(volume, destination.index.header, encoded, units, &position, &ordinal, &index_used);
        if (err)
            goto done;
    }
    if (destination.tree && index_bytes > destination.tree->capacity - index_used) {
        err = ERROR_DISK_FULL;
        goto done;
    }

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, page->sector, page->before))
        goto done;
    memcpy(page->after, page->before, NTFS_JOURNAL_BYTES);
    output = page->after + ((sector - page->sector) << SECTORSIZE_SHIFT);
    memcpy(record, output, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, mft->buf, bytes))
        goto done;

    new_attr = record + attr_at;
    memmove(new_attr + attr_bytes, new_attr, used - attr_at);
    memset(new_attr, 0, attr_bytes);
    key = CreateResidentAttribute(&new_attr, AT_FILENAME, key_bytes, instance);
    memcpy(key, mft->buf + fields.name, NTFS_FILE_NAME_FIXED);
    NTFSPut64(key, destination.index.reference);
    standard = record + fields.standard - STDINFO_MODIFIED_TIME;
    memcpy(standard + STDINFO_MFT_CHANGED_TIME, &changed, sizeof(changed));
    memcpy(key + 8, standard, 4 * sizeof(UQUAD));
    NTFSPut64(key + 40, data->residentflag == ATTR_RESIDENT_FORM ?
        AROS_LE2LONG(data->length) - AROS_LE2WORD(data->data.resident.value_offset) : DataAllocationBytes(data));
    NTFSPut64(key + 48, target->gl->size);
    key[64] = units;
    key[65] = NTFS_NAME_POSIX;
    memcpy(key + NTFS_FILE_NAME_FIXED, encoded, 2 * units);
    NTFSPut16(record + 18, links + 1);
    NTFSPut16(record + 40, instance + 1);
    NTFSPut32(record + 24, used + attr_bytes);

    if (links == 1) {
        const struct MFTAttr *original = JournalAttribute(mft, AT_FILENAME, "");
        struct ListedName listed;

        if (!original) {
            err = ERROR_OBJECT_WRONG_TYPE;
            goto done;
        }
        listed = (struct ListedName){ reference, (id << 16) | AROS_LE2WORD(original->instance) };
        err = UpdateLinkListings(volume, target->gl->dir_cluster, listed, TRUE);
        if (err)
            goto done;
    }
    InsertNamespaceKey(destination.index.header, destination.tree, position, index_used, key,
                       key_bytes, reference, index_bytes);
    err = NTFSProtectRecord(record, output, bytes, "FILE");
    if (err)
        goto done;
    err = StoreNamespaceIndex(&destination, images, &mask, &bitmap);
    if (err)
        goto done;
    if (destination.tree && !FlushJournalDevice(volume)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournal(volume, images, mask);
    if (!err) {
        if (destination.tree)
            PublishDirectoryGrowth(directory * volume->mft_size, destination.tree);
        else
            PublishIndexEdit(volume, directory * volume->mft_size, NULL, ordinal, TRUE, FALSE);
        RefreshTimestampLocks(mft, record, bytes, FALSE);
        NotifyNameChanged(volume, id, directory);
    }

done:
    ReleaseDirectoryGrowth(destination.tree);
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(storage);
    return err;
}

/* Namespace and metadata writers recognise these streams in a base record.
 * For multiple names, selected is the visible value validated by FindJournalFields.
 */
static const UBYTE *GetSupportedEntryName(struct NTFSMFTEntry *entry, BOOL directory,
                                         const struct MFTAttr **data, ULONG *name_size,
                                         const UBYTE *selected, BOOL allow_named_data)
{
    const struct MFTRecordEntry *record = (const struct MFTRecordEntry *)entry->buf;
    struct NTFSMFTAttr at;
    const struct MFTAttr *protection, *metadata, *index = NULL, *bitmap = NULL;
    const UBYTE *name = NULL;
    UBYTE *pos, *end;
    ULONG streams = 0, names = 0;
    UWORD links = AROS_LE2WORD(record->link_count);

    if (!ValidateMFTRecord((struct MFTRecordEntry *)entry->buf, entry->data->mft_size << SECTORSIZE_SHIFT) ||
        AROS_LE2WORD(record->flags) != (FILERECORD_SEGMENT_IN_USE |
                                      (directory ? FILERECORD_NAME_INDEX_PRESENT : 0)) ||
        !entry->indexed_sequence || entry->indexed_sequence != AROS_LE2WORD(record->sequence_number) ||
        (!selected && links != 1) || NTFSGet64(entry->buf + 32))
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
            return streams == 3 && names == links ? name : NULL;
        if (!NTFSAttributeFits(&at, attr))
            return NULL;
        if (attr->attrflags && !(directory && type == AT_INDEX_ROOT &&
            AROS_LE2WORD(attr->attrflags) == FLAG_COMPRESSED) &&
            (type != AT_DATA || (attr->attrname_length && !allow_named_data) ||
             (!SparseData(attr) && !CompressedData(attr))))
            return NULL;
        if (attr == protection || attr == metadata || attr == index || attr == bitmap ||
            (type == AT_SECURITY_DESCRIPTOR && !attr->attrname_length)) {
            pos += AROS_LE2LONG(attr->length);
            continue;
        }
        switch (type) {
            case AT_STANDARD_INFORMATION:
                if (attr->attrname_length || attr->residentflag != ATTR_RESIDENT_FORM)
                    return NULL;
                break;
            case AT_FILENAME: {
                const UBYTE *value;

                value_length = AROS_LE2LONG(attr->data.resident.value_length);
                if (attr->attrname_length || attr->residentflag != ATTR_RESIDENT_FORM ||
                    value_length < NTFS_FILE_NAME_FIXED)
                    return NULL;
                value = pos + AROS_LE2WORD(attr->data.resident.value_offset);
                if (!value[64] || value[65] > 3 || value_length != NTFS_FILE_NAME_FIXED + 2u * value[64])
                    return NULL;
                ++names;
                if (selected && value != selected) {
                    pos += AROS_LE2LONG(attr->length);
                    continue;
                }
                if (name || value[65] == 2)
                    return NULL;
                name = value;
                *name_size = value_length;
                break;
            }
            case AT_DATA:
                if (directory)
                    return NULL;
                if (attr->attrname_length) {
                    if (!allow_named_data)
                        return NULL;
                    pos += AROS_LE2LONG(attr->length);
                    continue;
                }
                if (*data)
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

struct RemainingLink {
    struct ListedName name;
    UQUAD parent;
};

static LONG RemoveHardLinkName(UBYTE *record, UQUAD reference, const struct TimestampFields *fields,
                               struct RemainingLink *remaining)
{
    ULONG used = NTFSGet32(record + 24), offset, removed_at = 0, removed_bytes = 0;
    UWORD links = NTFSGet16(record + 18);
    struct DateStamp date;
    UQUAD changed;

    /* FindTimestamp verified the name count and all attribute lengths. */
    for (offset = NTFSGet16(record + 20); offset < used - 8;) {
        const UBYTE *attr = record + offset;
        ULONG length = NTFSGet32(attr + 4);

        if (NTFSGet32(attr) == AT_FILENAME) {
            ULONG value = offset + NTFSGet16(attr + 20);

            if (value == fields->name) {
                removed_at = offset;
                removed_bytes = length;
            } else if (links == 2) {
                remaining->name.reference = reference;
                remaining->name.instance = ((reference & MFTREF_MASK) << 16) | NTFSGet16(attr + 14);
                remaining->parent = NTFSGet64(record + value) & MFTREF_MASK;
            }
        }
        offset += length;
    }
    if (!removed_bytes || (links == 2 && !remaining->name.reference))
        return ERROR_OBJECT_WRONG_TYPE;
    DateStamp(&date);
    if (!DateStampToNTFS(&date, &changed))
        return ERROR_BAD_NUMBER;
    memcpy(record + fields->standard - STDINFO_MODIFIED_TIME + STDINFO_MFT_CHANGED_TIME,
           &changed, sizeof(changed));
    memmove(record + removed_at, record + removed_at + removed_bytes, used - removed_at - removed_bytes);
    memset(record + used - removed_bytes, 0, removed_bytes);
    NTFSPut32(record + 24, used - removed_bytes);
    NTFSPut16(record + 18, links - 1);
    return 0;
}

/* The last visible name also owns any named data allocations. */
static LONG ReleaseNamedDataStreams(struct NTFSMFTEntry *entry, struct VolumeBitmap *bitmap, UQUAD *sectors)
{
    struct NTFSMFTAttr at;
    const struct MFTAttr *data;
    LONG err = 0;

    INIT_MFTATTRIB(&at, entry);
    while ((data = FindMFTAttrib(&at, AT_DATA))) {
        struct DataPlan plan = {0};
        ULONG i;

        if (!data->attrname_length || data->residentflag == ATTR_RESIDENT_FORM)
            continue;
        if (!AllocateDataRuns(&plan, MappingBytes(data), 0, SparseData(data) || CompressedData(data))) {
            err = ERROR_NO_FREE_STORE;
            break;
        }
        if (!LoadDataRuns(entry->data, data, &plan, FALSE)) {
            err = ERROR_NOT_IMPLEMENTED;
        } else {
            for (i = 0; i < plan.old_count && !err; ++i) {
                const struct DataRun *run = &plan.old[i];

                if (!run->lcn)
                    continue;
                err = ReleaseFileRun(bitmap, run->lcn, run->clusters);
                *sectors += run->clusters * NTFS_JOURNAL_SECTORS;
            }
        }
        FreeVec(plan.old);
        if (err)
            break;
    }
    FreeMFTAttrib(&at);
    return err;
}

LONG DeleteJournalEntry(struct ExtFileLock *lock)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct JournalImages *mft_bitmap = &images[JOURNAL_MFT_BITMAP];
    struct NamespaceIndex parent = {0};
    struct TimestampFields fields = {0};
    struct RemainingLink remaining = {0};
    struct DirectoryGrowth *child_tree = NULL;
    const struct MFTAttr *data = NULL;
    const UBYTE *name, *alias = NULL;
    UBYTE *storage, *scratch, *record, *target, *at;
    UQUAD sector, id, parent_id, reference, old_sectors = 0;
    BOOL unlink;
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
    if (id == parent_id || id >= volume->journal_mft_records)
        return ERROR_NOT_IMPLEMENTED;
    sector = JournalMFTRecordSector(volume, id);
    file_page->kind = JOURNAL_MFT;
    file_page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    if (!JournalPageFits(volume, JOURNAL_MFT, file_page->sector) ||
        sector - file_page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;
    reference = ((UQUAD)entry->indexed_sequence << 48) | id;
    if (NTFSGet16(entry->buf + 18) > 1) {
        err = FindJournalFields(entry, lock, TRUE, directory, &fields);
        if (err)
            return err;
        if (fields.alias_size)
            alias = entry->buf + fields.alias;
    }
    unlink = fields.name_size && !alias;
    if (unlink) {
        name = entry->buf + fields.name;
        name_size = fields.name_size;
    } else {
        name = GetSupportedEntryName(entry, directory, &data, &name_size,
                                     alias ? entry->buf + fields.name : NULL, !directory);
        if (!name || (!directory && !data))
            return ERROR_NOT_IMPLEMENTED;
    }

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    storage = AllocVec((2 * JOURNAL_PAGES + 1) * NTFS_JOURNAL_BYTES + bytes, MEMF_ANY);
    if (!storage)
        return ERROR_NO_FREE_STORE;
    file_page->before = storage;
    file_page->after = storage + NTFS_JOURNAL_BYTES;
    mft_bitmap->kind = JOURNAL_MFT_BITMAP;
    mft_bitmap->sector = MFTBitmapSector(volume, id);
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
        if (child.header[12] || JournalAttribute(entry, AT_INDEX_ALLOCATION, "$I30")) {
            /* A foreign writer may retain external blocks after the last entry.
             * Validate the tree and its allocation before releasing any blocks.
             */
            err = PrepareDirectoryGrowth(volume, id, 0, scratch, &images[JOURNAL_ROOT_INDEX], &child_tree);
            if (err)
                goto done;
            if (child_tree->key_count) {
                err = ERROR_DIRECTORY_NOT_EMPTY;
                goto done;
            }
        } else if (NTFSGet32(child.header + 4) - NTFSGet32(child.header) != 16 ||
                   NTFSGet16(at + 8) != 16 || NTFSGet16(at + 10) || NTFSGet16(at + 12) != INDEX_ENTRY_END) {
            err = ERROR_DIRECTORY_NOT_EMPTY;
            goto done;
        }
    }
    err = ReadWriteIndex(volume, parent_id, scratch, &parent.index, &images[JOURNAL_ROOT_INDEX]);
    if (err == ERROR_NOT_IMPLEMENTED && !alias) {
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
    }
    if (err == ERROR_NOT_IMPLEMENTED)
        err = ReadNamespaceIndex(volume, parent_id, 0, scratch, &images[JOURNAL_ROOT_INDEX], &parent, TRUE);
    if (err)
        goto done;
    err = ERROR_OBJECT_WRONG_TYPE;
    if (!RemoveNamespaceNames(&parent, name, name_size, alias, fields.alias_size, reference))
        goto done;
    ordinal = lock->gl->dir_entry;

    err = ERROR_UNKNOWN;
    if (AccessJournalBlock(volume, FALSE, file_page->sector, file_page->before) ||
        AccessJournalBlock(volume, FALSE, mft_bitmap->sector, mft_bitmap->before) ||
        !ClusterAllocated(mft_bitmap->before, id % MFT_BITMAP_RECORDS))
        goto done;
    memcpy(file_page->after, file_page->before, NTFS_JOURNAL_BYTES);
    target = file_page->after + ((sector - file_page->sector) << SECTORSIZE_SHIFT);
    memcpy(record, target, bytes);
    if (NTFSRestoreRecord(record, bytes, "FILE") || memcmp(record, entry->buf, bytes))
        goto done;

    mask = 1u << JOURNAL_MFT;
    if (child_tree) {
        err = ReleaseIndexAllocation(child_tree, &bitmap);
        if (err)
            goto done;
        old_sectors = child_tree->runs.old_clusters * NTFS_JOURNAL_SECTORS;
    }
    if (data && data->residentflag == ATTR_NONRESIDENT_FORM) {
        UBYTE *attribute = record + ((const UBYTE *)data - entry->buf);
        ULONG ignored_length;
        UQUAD ignored_size, ignored_valid;

        old_sectors = DataAllocationBytes(data) >> SECTORSIZE_SHIFT;
        /* Use the same allocation checks as a normal truncate. */
        if (CompressedData(data))
            err = UpdateCompressedAllocation(&bitmap, data, attribute, AROS_LE2LONG(data->length),
                0, NULL, 0, 0, &ignored_length, &ignored_size);
        else
            err = UpdateDataAllocation(volume, data, attribute, AROS_LE2LONG(data->length), entry->size,
                0, TRUE, FALSE, NULL, 0, 0, &bitmap, &ignored_length, &ignored_size, &ignored_valid);
        if (err)
            goto done;
        memcpy(record, entry->buf, bytes);
    }

    if (!directory && !unlink) {
        err = ReleaseNamedDataStreams(entry, &bitmap, &old_sectors);
        if (err)
            goto done;
    }

    if (unlink) {
        err = RemoveHardLinkName(record, reference, &fields, &remaining);
        if (err)
            goto done;
    } else {
        NTFSPut16(record + 18, 0);
        NTFSPut16(record + 22, 0);
        memcpy(mft_bitmap->after, mft_bitmap->before, NTFS_JOURNAL_BYTES);
        SetClusterUsed(mft_bitmap->after, id % MFT_BITMAP_RECORDS, FALSE);
        mask |= 1u << JOURNAL_MFT_BITMAP;
    }
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    err = StoreNamespaceIndex(&parent, images, &mask, &bitmap);
    if (err)
        goto done;
    if (parent.tree && parent.tree->block_count && !FlushJournalDevice(volume)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournalWithReleases(volume, images, mask, bitmap.releases, bitmap.release_count);
    if (!err) {
        if (parent.tree)
            PublishDirectoryGrowth(lock->gl->dir_cluster, parent.tree);
        else
            PublishIndexEdit(volume, lock->gl->dir_cluster, lock->gl, ordinal, FALSE, FALSE);
        if (old_sectors <= volume->used_sectors)
            volume->used_sectors -= old_sectors;
        if (unlink) {
            /* The exclusive lock covers every name. Demotion does not allocate. */
            if (remaining.name.reference)
                (void)UpdateLinkListings(volume, remaining.parent * volume->mft_size, remaining.name, FALSE);
            NotifyNameChanged(volume, id, parent_id);
        } else {
            NotifyEntryRemoved(lock);
        }
    }

done:
    ReleaseDirectoryGrowth(child_tree);
    ReleaseDirectoryGrowth(parent.tree);
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(storage);
    return err;
}

LONG CreateNativeEntry(struct ExtFileLock *relative, UBYTE *name, ULONG length,
                       BOOL is_directory, struct ExtFileLock **result)
{
    struct FSData *volume = glob->data;
    struct ExtFileLock *created;
    UBYTE filename[NTFS_MAX_UTF8_NAME + 1], encoded[2 * NTFS_MAX_NAME_UNITS];
    UQUAD parent = MFT_REC_ROOT, reference;
    unsigned ordinal, units, pivot_ordinal;
    BOOL promoted;
    struct NTFSNativeIndexPositions *positions = NULL;
    LONG err;

    if (relative) {
        const struct NTFSMFTEntry *entry = relative->entry ? relative->entry->entry : NULL;

        if (relative->data != volume)
            return ERROR_DEVICE_NOT_MOUNTED;
        if (!(relative->gl->attr & ATTR_DIRECTORY))
            return ERROR_OBJECT_WRONG_TYPE;
        parent = relative->gl->first_cluster / volume->mft_size;
        if (parent != MFT_REC_ROOT && (!entry || entry->mftrec_no != parent || !entry->indexed_sequence))
            return ERROR_DEVICE_NOT_MOUNTED;
        reference = parent | (entry ? (UQUAD)entry->indexed_sequence << 48 : 0);
    } else {
        reference = parent;
    }
    if (length >= sizeof(filename))
        return ERROR_INVALID_COMPONENT_NAME;
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;
    memcpy(filename, name, length);
    filename[length] = 0;
    err = CreateNativeFileRecord(volume, reference, encoded, units, (const char *)filename,
                                 is_directory, &created, &ordinal, &promoted, &pivot_ordinal, &positions);
    if (err)
        return err;
    if (positions) {
        PublishNativeTreeEdit(volume, created->gl->dir_cluster, created->gl, ordinal, positions);
        free(positions);
    } else if (pivot_ordinal != UINT32_MAX)
        PublishNativeRepackedIndex(volume, created->gl, ordinal, UINT32_MAX, pivot_ordinal);
    else
        PublishIndexEdit(volume, created->gl->dir_cluster, created->gl, ordinal, TRUE, promoted);
    created->can_overwrite = !is_directory;
    NotifyNameChanged(volume, created->entry->entry->mftrec_no, parent);
    *result = created;
    return 0;
}

LONG LinkNativeEntry(struct ExtFileLock *relative, const UBYTE *name, ULONG length,
                     struct ExtFileLock *target)
{
    struct FSData *volume = target->data;
    struct NTFSMFTEntry *mft = target->entry ? target->entry->entry : NULL;
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS], *record;
    UQUAD parent = MFT_REC_ROOT, reference;
    ULONG units;
    unsigned ordinal;
    LONG err;
    struct NTFSNativeIndexPositions *positions = NULL;

    if (!mft || !mft->buf || mft->mftrec_no < MFT_FIRST_USER_RECORD ||
        (target->gl->attr & ATTR_DIRECTORY) || (relative && !(relative->gl->attr & ATTR_DIRECTORY)))
        return ERROR_OBJECT_WRONG_TYPE;
    if (relative && relative->data != volume)
        return ERROR_RENAME_ACROSS_DEVICES;
    if (relative)
        parent = relative->gl->first_cluster / volume->mft_size;
    reference = parent;
    if (relative && parent != MFT_REC_ROOT) {
        const struct NTFSMFTEntry *entry = relative->entry ? relative->entry->entry : NULL;
        UWORD sequence = 0;

        if (entry && entry->mftrec_no == parent)
            sequence = entry->indexed_sequence;
        else if (relative->dir->ioh.mft.mftrec_no == parent && relative->dir->ioh.mft.buf)
            sequence = NTFSGet16(relative->dir->ioh.mft.buf + 16);
        if (!sequence)
            return ERROR_DEVICE_NOT_MOUNTED;
        reference |= (UQUAD)sequence << 48;
    }
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;
    if (NTFSGet16(mft->buf + 18) == 1) {
        const struct MFTAttr *original = JournalAttribute(mft, AT_FILENAME, "");
        struct ListedName listed;

        if (!original)
            return ERROR_NOT_IMPLEMENTED;
        listed = (struct ListedName){ mft->mftrec_no | ((UQUAD)mft->indexed_sequence << 48),
                                     (mft->mftrec_no << 16) | AROS_LE2WORD(original->instance) };
        err = UpdateLinkListings(volume, target->gl->dir_cluster, listed, TRUE);
        if (err)
            return err;
    }
    record = AllocVec(2 * NTFS_NATIVE_FILE_BYTES, MEMF_ANY);
    if (!record)
        return ERROR_NO_FREE_STORE;
    err = LinkNativeFileRecord(mft, reference, encoded, units, record, &ordinal, &positions);
    if (!err) {
        if (positions) {
            PublishNativeTreeEdit(volume, parent * volume->mft_size, NULL, ordinal, positions);
            free(positions);
        } else {
            PublishIndexEdit(volume, parent * volume->mft_size, NULL, ordinal, TRUE, FALSE);
        }
        RefreshTimestampLocks(mft, record, NTFS_NATIVE_FILE_BYTES, FALSE);
        NotifyNameChanged(volume, mft->mftrec_no, parent);
    }
    FreeVec(record);
    return err;
}

static LONG NativeNameInstance(struct ExtFileLock *lock, unsigned *instance)
{
    struct NTFSMFTEntry *entry = lock->entry->entry;

    *instance = UINT32_MAX;
    if (!(lock->gl->attr & ATTR_DIRECTORY) && NTFSGet16(entry->buf + 18) > 1) {
        struct DirEntry selected = {0};
        UQUAD identity;
        LONG err;

        /* Select by the exact UTF-16 index key. A legacy charset can
         * translate two distinct names to the same AmigaDOS spelling. */
        err = GetDirEntry(lock->dir, lock->gl->dir_entry, &selected);
        if (!err && (!selected.entry || selected.entry->mftrec_no != entry->mftrec_no ||
            selected.entry->indexed_sequence != entry->indexed_sequence ||
            !GetIndexNameInstance(lock->dir, &selected, &identity) || (identity >> 16) != entry->mftrec_no))
            err = ERROR_OBJECT_WRONG_TYPE;
        if (!err)
            *instance = identity & 0xffff;
        ReleaseDirEntry(lock->dir, &selected);
        if (err)
            return err;
    }
    return 0;
}

LONG DeleteNativeEntry(struct ExtFileLock *lock)
{
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    LONG err;
    unsigned old_pivot, new_pivot, instance = UINT32_MAX;
    struct NTFSNativeIndexPositions *positions = NULL;

    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD ||
        (lock->gl->attr & ATTR_SYSTEM) || (lock->gl->protection & FIBF_DELETE))
        return ERROR_DELETE_PROTECTED;
    if (lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    err = NativeNameInstance(lock, &instance);
    if (err)
        return err;
    err = DeleteNativeFileRecord(entry, instance, &old_pivot, &new_pivot, &positions);
    if (!err) {
        if (positions) {
            PublishNativeTreeEdit(lock->data, lock->gl->dir_cluster, lock->gl, UINT32_MAX, positions);
            free(positions);
        } else if (old_pivot != UINT32_MAX)
            PublishNativeRepackedIndex(lock->data, lock->gl, UINT32_MAX, old_pivot, new_pivot);
        else
            PublishIndexEdit(lock->data, lock->gl->dir_cluster, lock->gl, lock->gl->dir_entry, FALSE, FALSE);
        if (instance != UINT32_MAX)
            NotifyNameChanged(lock->data, entry->mftrec_no, lock->gl->dir_cluster / lock->data->mft_size);
        else
            NotifyEntryRemoved(lock);
    }
    return err;
}

static LONG CheckMoveAncestry(struct FSData *volume, UQUAD source, UQUAD parent_reference)
{
    UQUAD records = volume->journal_mft_records;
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
        if (!parent || parent >= volume->journal_mft_records)
            return ERROR_OBJECT_WRONG_TYPE;
        err = InitMFTEntry(&entry, parent);
        if (!err && NTFSGet16(entry.buf + 18) > 1) {
            struct TimestampFields fields = {0};

            err = FindJournalFields(&entry, NULL, TRUE, TRUE, &fields);
            if (!err)
                name = GetSupportedEntryName(&entry, TRUE, &data, &name_size, entry.buf + fields.name, FALSE);
        } else if (!err) {
            name = GetSupportedEntryName(&entry, TRUE, &data, &name_size, NULL, FALSE);
        }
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

/* FindJournalFields has already validated the attributes in the base record. */
static const struct MFTAttr *NameAttributeAtValue(const UBYTE *record, ULONG value)
{
    ULONG offset, used = NTFSGet32(record + 24);

    for (offset = NTFSGet16(record + 20); offset < used - 8;) {
        const UBYTE *attr = record + offset;

        if (NTFSGet32(attr) == AT_FILENAME && offset + NTFSGet16(attr + 20) == value)
            return (const struct MFTAttr *)attr;
        offset += NTFSGet32(attr + 4);
    }
    return NULL;
}

LONG RenameNativeEntry(struct ExtFileLock *lock, struct ExtFileLock *relative, const UBYTE *name, ULONG length)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS];
    ULONG units, visible;
    UQUAD old_parent, parent;
    UWORD parent_sequence = 0;
    unsigned ordinal, old_pivot, new_pivot, instance;
    struct NTFSNativeIndexPositions *positions = NULL, *target_positions = NULL, *own_positions = NULL;
    BOOL repacked;
    BOOL changed, directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    LONG err;

    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD ||
        (lock->gl->attr & ATTR_SYSTEM) || (lock->gl->protection & FIBF_DELETE))
        return ERROR_DELETE_PROTECTED;
    if (lock->fl_Access != EXCLUSIVE_LOCK)
        return ERROR_OBJECT_IN_USE;
    if (relative && relative->data != volume)
        return ERROR_RENAME_ACROSS_DEVICES;
    if (relative && !(relative->gl->attr & ATTR_DIRECTORY))
        return ERROR_OBJECT_WRONG_TYPE;
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;
    old_parent = lock->gl->dir_cluster / volume->mft_size;
    parent = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    if (relative && parent != MFT_REC_ROOT) {
        const struct NTFSMFTEntry *locked = relative->entry ? relative->entry->entry : NULL;

        if (locked && locked->mftrec_no == parent)
            parent_sequence = locked->indexed_sequence;
        else if (relative->dir->ioh.mft.mftrec_no == parent && relative->dir->ioh.mft.buf)
            parent_sequence = NTFSGet16(relative->dir->ioh.mft.buf + 16);
        if (!parent_sequence)
            return ERROR_DEVICE_NOT_MOUNTED;
    }
    err = NativeNameInstance(lock, &instance);
    if (err)
        return err;
    err = RenameNativeFileRecord(entry, instance, parent | ((UQUAD)parent_sequence << 48), encoded, units, &ordinal,
                                 &changed, &old_pivot, &new_pivot, &positions, &target_positions, &own_positions);
    if (err || !changed)
        return err;

    /* A longer directory name can move the directory's own keys. */
    if (own_positions) {
        PublishNativeTreeEdit(volume, entry->mftrec_no * volume->mft_size, NULL, UINT32_MAX, own_positions);
        free(own_positions);
    }

    repacked = positions != NULL || old_pivot != UINT32_MAX;
    if (positions) {
        PublishNativeTreeEdit(volume, lock->gl->dir_cluster, lock->gl,
                              old_parent == parent ? ordinal : UINT32_MAX, positions);
        free(positions);
    } else if (old_pivot != UINT32_MAX) {
        PublishNativeRepackedIndex(volume, lock->gl, old_parent == parent ? ordinal : UINT32_MAX,
                                   old_pivot, new_pivot);
    } else {
        PublishIndexEdit(volume, lock->gl->dir_cluster, lock->gl, lock->gl->dir_entry, FALSE, FALSE);
    }
    lock->gl->dir_cluster = parent * volume->mft_size;
    if (target_positions) {
        PublishNativeTreeEdit(volume, lock->gl->dir_cluster, lock->gl, ordinal, target_positions);
        free(target_positions);
    } else if (!repacked || old_parent != parent) {
        PublishIndexEdit(volume, lock->gl->dir_cluster, lock->gl, ordinal, TRUE, FALSE);
    }
    lock->entry->cluster = lock->gl->dir_cluster;
    lock->entry->no = ordinal;
    visible = NTFSNamePrefix(volume, (const char *)name, length, sizeof(lock->gl->name) - 1);
    memcpy(lock->gl->name, name, visible);
    lock->gl->name[visible] = '\0';
    NotifyEntryMoved(lock, old_parent, directory);
    return 0;
}

/* A longer name for a directory with a resident index can need the room
 * its keys take. Move them to an index block first, as the native path
 * and Windows do, in a transaction of its own.
 */
static LONG MoveJournalIndexRoot(struct ExtFileLock *lock)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry->entry;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct NamespaceIndex own = {0};
    ULONG mask = 0;
    UBYTE *storage = AllocVec(3 * NTFS_JOURNAL_BYTES, MEMF_ANY);
    LONG err;

    if (!storage)
        return ERROR_NO_FREE_STORE;
    images[1].before = storage;
    images[1].after = storage + NTFS_JOURNAL_BYTES;
    err = ReadNamespaceIndex(volume, entry->mftrec_no, 0, storage + 2 * NTFS_JOURNAL_BYTES,
                             &images[1], &own, TRUE);
    if (!err && (!own.tree->new_allocation || !own.tree->key_count))
        err = ERROR_DISK_FULL;
    if (!err)
        err = StoreNamespaceIndex(&own, images, &mask, &bitmap);
    if (!err && !FlushJournalDevice(volume))
        err = ERROR_UNKNOWN;
    if (!err) {
        StageVolumeBitmap(&bitmap, &mask);
        err = CommitJournal(volume, images, mask);
    }
    if (!err) {
        struct WriteIndex *root = &own.tree->root;

        /* Locks compare their record with the disk copy, update sequence array included. */
        PublishDirectoryGrowth(entry->mftrec_no * volume->mft_size, own.tree);
        memcpy(root->record, root->image->after + root->offset, root->bytes);
        if (NTFSRestoreRecord(root->record, root->bytes, "FILE"))
            err = ERROR_UNKNOWN;
        else
            RefreshTimestampLocks(entry, root->record, root->bytes, FALSE);
    }
    ReleaseDirectoryGrowth(own.tree);
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(storage);
    return err;
}

LONG RenameJournalEntry(struct ExtFileLock *lock, struct ExtFileLock *relative,
                        const UBYTE *name, ULONG length)
{
    struct FSData *volume = lock->data;
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS];
    ULONG units;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct JournalImages images[NTFS_JOURNAL_SLOTS] = {0};
    struct VolumeBitmap bitmap = { .volume = volume, .images = images };
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct NamespaceIndex source = {0}, destination = {0};
    struct NamespaceIndex *output = &source;
    struct TimestampFields fields = {0};
    const struct MFTAttr *data = NULL, *name_attr, *alias_attr = NULL;
    const struct IndexLocation *new_location;
    const UBYTE *old_name, *alias = NULL;
    UBYTE *storage, *record, *target, *attr, *key, *scratch;
    UQUAD id, reference, sector, parent, new_parent;
    ULONG bytes, old_used, old_key_size, new_key_size, name_at, old_length, new_length;
    ULONG new_ordinal, position, used, index_bytes, i, alias_length = 0;
    ULONG mask = 1u << JOURNAL_MFT;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    UWORD name_instance;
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
    units = NTFSNameToDisk(volume, name, length, encoded, TRUE);
    if (!units)
        return ERROR_INVALID_COMPONENT_NAME;
    id = entry->mftrec_no;
    parent = lock->gl->dir_cluster / volume->mft_size;
    new_parent = relative ? relative->gl->first_cluster / volume->mft_size : MFT_REC_ROOT;
    if (id == parent || id == new_parent)
        return ERROR_OBJECT_IN_USE;
    if (NTFSGet16(entry->buf + 18) > 1) {
        err = FindJournalFields(entry, lock, TRUE, directory, &fields);
        if (err)
            return err;
        if (fields.alias_size) {
            alias = entry->buf + fields.alias;
            alias_attr = NameAttributeAtValue(entry->buf, fields.alias);
            if (!alias_attr)
                return ERROR_OBJECT_WRONG_TYPE;
            alias_length = AROS_LE2LONG(alias_attr->length);
        }
        old_name = entry->buf + fields.name;
        old_key_size = fields.name_size;
        name_attr = NameAttributeAtValue(entry->buf, fields.name);
    } else {
        old_name = GetSupportedEntryName(entry, directory, &data, &old_key_size, NULL, !directory);
        name_attr = JournalAttribute(entry, AT_FILENAME, "");
    }
    if (!old_name || !name_attr || AROS_LE2WORD(name_attr->data.resident.value_offset) != 24)
        return ERROR_NOT_IMPLEMENTED;
    reference = ((UQUAD)entry->indexed_sequence << 48) | id;
    sector = JournalMFTRecordSector(volume, id);
    file_page->sector = sector & ~(UQUAD)(NTFS_JOURNAL_SECTORS - 1);
    file_page->kind = JOURNAL_MFT;
    if (!JournalPageFits(volume, JOURNAL_MFT, file_page->sector) ||
        sector - file_page->sector > NTFS_JOURNAL_SECTORS - volume->mft_size)
        return ERROR_NOT_IMPLEMENTED;

    bytes = volume->mft_size << SECTORSIZE_SHIFT;
    old_used = NTFSGet32(entry->buf + 24);
    name_at = (const UBYTE *)name_attr - entry->buf;
    old_length = AROS_LE2LONG(name_attr->length);
    new_key_size = NTFS_FILE_NAME_FIXED + 2 * units;
    new_length = (24 + new_key_size + 7u) & ~7u;
    if (new_length > bytes - old_used + old_length + alias_length) {
        if (!directory || JournalAttribute(entry, AT_INDEX_ALLOCATION, "$I30"))
            return ERROR_DISK_FULL;
        err = MoveJournalIndexRoot(lock);
        return err ? err : RenameJournalEntry(lock, relative, name, length);
    }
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
    if (!RemoveNamespaceNames(&source, old_name, old_key_size, alias, fields.alias_size, reference))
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
    err = FindLeafInsertion(volume, output->index.header, encoded, units, &position, &new_ordinal, &used);
    if (err)
        goto done;
    if (!output->tree && index_bytes > WriteIndexCapacity(&output->index) - used) {
        ULONG slot = output == &source ? 1 : 2;

        err = ReadNamespaceIndex(volume, new_parent, index_bytes,
                                 scratch + (slot - 1) * NTFS_JOURNAL_BYTES, &images[slot], output, TRUE);
        if (err)
            goto done;
        if (output == &source &&
            !RemoveNamespaceNames(output, old_name, old_key_size, alias, fields.alias_size, reference)) {
            err = ERROR_OBJECT_WRONG_TYPE;
            goto done;
        }
        err = FindLeafInsertion(volume, output->index.header, encoded, units, &position, &new_ordinal, &used);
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
    if (alias_attr) {
        ULONG alias_at = (const UBYTE *)alias_attr - entry->buf;

        memmove(record + alias_at, record + alias_at + alias_length, old_used - alias_at - alias_length);
        old_used -= alias_length;
        memset(record + old_used, 0, alias_length);
        if (alias_at < name_at)
            name_at -= alias_length;
        NTFSPut16(record + 18, 1);
    }
    attr = record + name_at;
    name_instance = NTFSGet16(attr + 14);
    memmove(attr + new_length, attr + old_length, old_used - name_at - old_length);
    if (new_length < old_length)
        memset(record + old_used - (old_length - new_length), 0, old_length - new_length);
    NTFSPut32(attr + 4, new_length);
    NTFSPut32(attr + 16, new_key_size);
    NTFSPut32(record + 24, old_used - old_length + new_length);
    key = attr + 24;
    NTFSPut64(key, output->index.reference);
    key[64] = units;
    key[65] = NTFS_NAME_POSIX; /* The old DOS alias was removed. */
    memset(key + NTFS_FILE_NAME_FIXED, 0, new_length - 24 - NTFS_FILE_NAME_FIXED);
    memcpy(key + NTFS_FILE_NAME_FIXED, encoded, 2 * units);

    new_location = InsertNamespaceKey(output->index.header, output->tree, position, used, key,
                                     new_key_size, reference, index_bytes);
    err = NTFSProtectRecord(record, target, bytes, "FILE");
    if (err)
        goto done;
    if (output != &source) {
        err = StoreNamespaceIndex(&source, images, &mask, &bitmap);
        if (err)
            goto done;
    }
    err = StoreNamespaceIndex(output, images, &mask, &bitmap);
    if (err)
        goto done;
    if ((source.tree || destination.tree) && !FlushJournalDevice(volume)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    StageVolumeBitmap(&bitmap, &mask);
    err = CommitJournal(volume, images, mask);
    if (!err) {
        if (!source.tree)
            PublishIndexEdit(volume, lock->gl->dir_cluster, lock->gl, lock->gl->dir_entry, FALSE, FALSE);
        else if (output != &source)
            PublishDirectoryGrowth(lock->gl->dir_cluster, source.tree);
        lock->gl->dir_cluster = new_parent * volume->mft_size;
        if (output->tree) {
            PublishDirectoryGrowth(lock->gl->dir_cluster, output->tree);
            lock->gl->dir_entry = new_location->ordinal - 1;
            entry->index_vcn = new_location->vcn;
        } else {
            PublishIndexEdit(volume, lock->gl->dir_cluster, lock->gl, new_ordinal, TRUE, FALSE);
            entry->index_vcn = new_parent == MFT_REC_ROOT ? 0 : ~(UQUAD)0;
        }
        lock->entry->cluster = lock->gl->dir_cluster;
        lock->entry->no = lock->gl->dir_entry;
        /* Directory listings always track a directory by its record number. */
        if (alias_attr && !directory) {
            struct ListedName listed = { reference, (id << 16) | name_instance };

            (void)UpdateLinkListings(volume, lock->gl->dir_cluster, listed, FALSE);
        }
        RefreshTimestampLocks(entry, record, bytes, FALSE);
        {
            ULONG visible = NTFSNamePrefix(volume, (const char *)name, length, sizeof(lock->gl->name) - 1);

            memcpy(lock->gl->name, name, visible);
            lock->gl->name[visible] = '\0';
        }
        NotifyEntryMoved(lock, parent, directory);
    }

done:
    ReleaseDirectoryGrowth(source.tree);
    ReleaseDirectoryGrowth(destination.tree);
    ReleaseVolumeBitmap(&bitmap);
    FreeVec(storage);
    return err;
}

static LONG FindMetadataName(struct ExtFileLock *lock, struct NTFSMFTEntry *entry,
                             BOOL directory, const struct MFTAttr **data, struct TimestampFields *fields)
{
    const UBYTE *name, *selected = NULL;

    if (NTFSGet16(entry->buf + 18) > 1) {
        LONG err = FindJournalFields(entry, lock, TRUE, directory, fields);

        if (err)
            return err;
        selected = entry->buf + fields->name;
    }
    name = GetSupportedEntryName(entry, directory, data, &fields->name_size, selected, FALSE);
    if (!name)
        return ERROR_NOT_IMPLEMENTED;
    fields->name = name - entry->buf;
    return 0;
}

static void RefreshProtectionLocks(struct ExtFileLock *lock, ULONG protection, const UBYTE *record, ULONG bytes)
{
    struct GlobalLock *peer;
    ULONG attributes = (protection & (FIBF_DELETE | FIBF_WRITE)) == (FIBF_DELETE | FIBF_WRITE) ? ATTR_READ_ONLY : 0;

    ForeachNode(&lock->data->info->locks, peer) {
        if (peer->first_cluster == lock->gl->first_cluster) {
            peer->attr = (peer->attr & ~ATTR_READ_ONLY) | attributes;
            peer->protection = protection;
        }
    }
    RefreshTimestampLocks(lock->entry->entry, record, bytes, FALSE);
    SendNotifyForDate(lock);
}

LONG SetJournalProtection(struct ExtFileLock *lock, ULONG protection)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct JournalImages images[3] = {0};
    struct TimestampFields fields = {0};
    struct JournalImages *file_page = &images[JOURNAL_MFT];
    struct WriteIndex parent, alias_index = {0};
    const struct MFTAttr *unnamed = NULL, *saved, *standard, *position;
    const UBYTE *name;
    UBYTE *storage, *record, *target, *key, *info, *attr, *alias_key = NULL, *alias_storage = NULL;
    UQUAD sector, id, reference;
    ULONG bytes, attributes, mask = 1u << JOURNAL_MFT;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0, key_changed, alias_changed = FALSE;
    LONG err;

    if ((!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS) &&
        !(volume->native_logging && volume->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD || lock->gl->attr & ATTR_SYSTEM)
        return ERROR_OBJECT_WRONG_TYPE;
    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS) {
        BOOL changed = FALSE;

        _Static_assert((FIBF_DELETE | FIBF_WRITE) == NTFS_NATIVE_DELETE_WRITE_MASK &&
                       FIBF_ARCHIVE == NTFS_NATIVE_ARCHIVE_MASK, "native DOS protection mask");
        storage = AllocVec(NTFS_NATIVE_FILE_BYTES, MEMF_ANY);
        if (!storage)
            return ERROR_NO_FREE_STORE;
        err = SetNativeProtection(entry, protection, storage, &changed);
        if (!err && (changed || lock->gl->protection != protection))
            RefreshProtectionLocks(lock, protection, storage, NTFS_NATIVE_FILE_BYTES);
        FreeVec(storage);
        return err;
    }
    if (lock->gl->protection == protection)
        return 0;
    err = FindMetadataName(lock, entry, directory, &unnamed, &fields);
    if (err)
        return err;
    name = entry->buf + fields.name;
    standard = JournalAttribute(entry, AT_STANDARD_INFORMATION, "");
    if (!standard || AROS_LE2LONG(standard->data.resident.value_length) <
                     STDINFO_FILE_ATTRIBUTES + sizeof(ULONG))
        return ERROR_NOT_IMPLEMENTED;
    saved = ProtectionAttribute(entry);
    position = directory ? FindJournalAttribute(entry, AT_INDEX_ROOT, "$I30", FLAG_COMPRESSED) : unnamed;
    if (!position)
        return ERROR_NOT_IMPLEMENTED;
    id = entry->mftrec_no;
    reference = ((UQUAD)entry->indexed_sequence << 48) | id;
    sector = JournalMFTRecordSector(volume, id);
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
    key = IndexFileName(parent.header, name, fields.name_size, reference);
    if (!key)
        goto done;
    if (fields.alias_size) {
        err = ReadAliasIndexKey(volume, &parent, entry->buf + fields.alias, fields.alias_size,
                                reference, &alias_index, &images[JOURNAL_MFT_BITMAP], &alias_storage, &alias_key);
        if (err)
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

    /* Reflect a DOS mask that denies both changes in the native NTFS bit. */
    info = record + ((const UBYTE *)standard - entry->buf) + AROS_LE2WORD(standard->data.resident.value_offset);
    attributes = (protection & (FIBF_DELETE | FIBF_WRITE)) == (FIBF_DELETE | FIBF_WRITE) ? ATTR_READ_ONLY : 0;
    NTFSPut32(info + STDINFO_FILE_ATTRIBUTES,
        (NTFSGet32(info + STDINFO_FILE_ATTRIBUTES) & ~ATTR_READ_ONLY) | attributes);
    NTFSPut32(record + (name - entry->buf) + 56, (NTFSGet32(name + 56) & ~ATTR_READ_ONLY) | attributes);
    key_changed = (NTFSGet32(key + 56) & ATTR_READ_ONLY) != attributes;
    if (key_changed)
        NTFSPut32(key + 56, (NTFSGet32(key + 56) & ~ATTR_READ_ONLY) | attributes);
    if (alias_key) {
        UBYTE *alias = record + fields.alias + 56;

        NTFSPut32(alias, (NTFSGet32(alias) & ~ATTR_READ_ONLY) | attributes);
        alias_changed = (NTFSGet32(alias_key + 56) & ATTR_READ_ONLY) != attributes;
        if (alias_changed)
            NTFSPut32(alias_key + 56, (NTFSGet32(alias_key + 56) & ~ATTR_READ_ONLY) | attributes);
    }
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
    if (key_changed || (alias_changed && !alias_storage)) {
        err = StoreWriteIndex(&parent, images, NTFSGet32(parent.header + 4), &mask);
        if (err)
            goto done;
    }
    if (alias_changed && alias_storage) {
        err = StoreWriteIndex(&alias_index, images, NTFSGet32(alias_index.header + 4), &mask);
        if (err)
            goto done;
    }
    err = CommitJournal(volume, images, mask);
    if (!err)
        RefreshProtectionLocks(lock, protection, record, bytes);

done:
    FreeVec(alias_storage);
    FreeVec(storage);
    return err;
}

LONG SetJournalMetadata(struct ExtFileLock *lock, const UBYTE *comment, ULONG length, ULONG owner)
{
    struct FSData *volume = lock->data;
    struct NTFSMFTEntry *entry = lock->entry ? lock->entry->entry : NULL;
    struct TimestampFields fields = {0};
    struct JournalImages images[1] = {{ .kind = JOURNAL_MFT }};
    const struct MFTAttr *unnamed = NULL, *metadata, *at;
    const UBYTE *previous = NULL;
    UBYTE *storage, *record, *target, *attr;
    ULONG components = sizeof(DOS_METADATA_STREAM) - 1;
    ULONG bytes, offset, used, retained_owner = 0, retained_length = 0;
    ULONG old_bytes = 0, new_bytes = 0;
    UWORD instance;
    UQUAD sector, home;
    BOOL directory = (lock->gl->attr & ATTR_DIRECTORY) != 0;
    LONG err;

    if ((!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS) &&
        !(volume->native_logging && volume->overwrite))
        return ERROR_DISK_WRITE_PROTECTED;
    if (!entry || entry->mftrec_no < MFT_FIRST_USER_RECORD || lock->gl->attr & ATTR_SYSTEM)
        return ERROR_OBJECT_WRONG_TYPE;
    if (length > DOS_COMMENT_LIMIT)
        return ERROR_COMMENT_TOO_BIG;
    if (comment && memchr(comment, 0, length))
        return ERROR_INVALID_COMPONENT_NAME;
    if (!volume->timestamps || volume->journal_units != NTFS_JOURNAL_UNITS) {
        BOOL changed = FALSE;

        storage = AllocVec(NTFS_NATIVE_FILE_BYTES, MEMF_ANY);
        if (!storage)
            return ERROR_NO_FREE_STORE;
        err = SetNativeDOSMetadata(entry, comment, length, owner, storage, &changed);
        if (!err && changed) {
            RefreshTimestampLocks(entry, storage, NTFS_NATIVE_FILE_BYTES, FALSE);
            SendNotifyForDate(lock);
        }
        FreeVec(storage);
        return err;
    }
    err = FindMetadataName(lock, entry, directory, &unnamed, &fields);
    if (err)
        return err;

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
            at = FindJournalAttribute(entry, AT_INDEX_ROOT, "$I30", FLAG_COMPRESSED);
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
    sector = JournalMFTRecordSector(volume, entry->mftrec_no);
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
        RefreshTimestampLocks(entry, record, bytes, FALSE);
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
}

/* MS-XCA 2.5. Each 4 KiB chunk resets the range for its back references. */
static BOOL DecodeLZNT1(const UBYTE *input, ULONG size, UBYTE *output, ULONG bytes)
{
    ULONG produced;

    for (produced = 0; produced < bytes; produced += LZNT1_CHUNK_BYTES) {
        UBYTE *chunk = output + produced;
        ULONG header, length, used = 0;
        const UBYTE *end;

        /* A packed unit can end at an odd offset in its final cluster. */
        if (size < 2)
            break;
        header = NTFSGet16(input);
        if (!header)
            break;
        length = (header & 0xfff) + 1;
        if ((header & 0x7000) != 0x3000 || length > size - 2)
            return FALSE;
        input += 2;
        size -= length + 2;
        end = input + length;
        if (header & 0x8000) {
            while (input < end) {
                ULONG flags = *input++, bit;

                for (bit = 1; bit != 0x100 && input < end; bit <<= 1) {
                    if (used == LZNT1_CHUNK_BYTES)
                        return FALSE;
                    if (flags & bit) {
                        ULONG match, offset, count, bound, length_bits = 12;

                        if (end - input < 2)
                            return FALSE;
                        match = NTFSGet16(input);
                        input += 2;
                        for (bound = 16; used > bound; bound <<= 1)
                            --length_bits;
                        offset = (match >> length_bits) + 1;
                        count = (match & ((1u << length_bits) - 1)) + 3;
                        if (offset > used || count > LZNT1_CHUNK_BYTES - used)
                            return FALSE;
                        while (count--) {
                            chunk[used] = chunk[used - offset];
                            ++used;
                        }
                    } else {
                        chunk[used++] = *input++;
                    }
                }
            }
        } else {
            memcpy(chunk, input, length);
            input = end;
            used = length;
        }
        memset(chunk + used, 0, LZNT1_CHUNK_BYTES - used);
    }
    memset(output + produced, 0, bytes - produced);
    return TRUE;
}

/* A compression unit is entirely sparse, entirely raw, or a packed prefix
 * followed by a sparse run. Runs can cross unit boundaries.
 */
static LONG ReadCompressedUnit(struct FSData *volume, struct NTFSRunLstEntry *run,
                               UQUAD vcn, UBYTE *packed, UBYTE *output)
{
    UQUAD end = vcn + NTFS_COMPRESSION_CLUSTERS;
    ULONG used = 0, bytes = NTFS_COMPRESSION_CLUSTERS * volume->clustersize;
    BOOL sparse = FALSE;

    while (vcn < end) {
        ULONG count;
        while (vcn >= run->next_vcn)
            if (ReadNTFSRunList(run))
                return ERROR_OBJECT_WRONG_TYPE;
        if (vcn < run->curr_vcn)
            return ERROR_OBJECT_WRONG_TYPE;
        count = (run->next_vcn < end ? run->next_vcn : end) - vcn;
        if (run->flags & RLEFLAG_SPARSE) {
            sparse = TRUE;
        } else {
            UQUAD limit = volume->total_sectors / volume->cluster_sectors;
            UQUAD lcn = run->curr_lcn, delta = vcn - run->curr_vcn;
            LONG err;

            if (sparse || lcn >= limit || delta >= limit - lcn || count > limit - lcn - delta)
                return ERROR_OBJECT_WRONG_TYPE;
            err = AccessDisk(volume, FALSE, (lcn + delta) * volume->cluster_sectors,
                             count * volume->cluster_sectors, packed + used);
            if (err)
                return err;
            used += count * volume->clustersize;
        }
        vcn += count;
    }
    if (used == bytes) {
        memcpy(output, packed, bytes);
    } else if (!DecodeLZNT1(packed, used, output, bytes)) {
        return ERROR_OBJECT_WRONG_TYPE;
    }
    return 0;
}

static LONG ReadCompressedAttribute(struct NTFSMFTAttr *at, const struct MFTAttr *attr,
                                    struct NTFSRunLstEntry *run, UBYTE *dest, UQUAD ofs, ULONG len)
{
    struct FSData *volume = at->mft->data;
    ULONG bytes = NTFS_COMPRESSION_CLUSTERS * volume->clustersize;
    UQUAD initial_vcn = run->next_vcn, record = at->mft->mftrec_no;
    UWORD sequence = 0, instance = AROS_LE2WORD(attr->instance);
    struct NTFSCompressionCache *cache = NULL;
    UBYTE *storage = NULL, *unit;
    LONG err = 0;

    if (AROS_LE2LONG(attr->type) != AT_DATA ||
        (!initial_vcn && attr->data.non_resident.compression_unit != 4) ||
        volume->clustersize > LZNT1_CHUNK_BYTES || bytes < LZNT1_CHUNK_BYTES ||
        (at->flags & AF_GPOS) || run->next_vcn % NTFS_COMPRESSION_CLUSTERS)
        return ERROR_NOT_IMPLEMENTED;
    if (!(at->flags & AF_ALST) && at->mft->buf) {
        sequence = NTFSGet16(at->mft->buf + 16);
        if (!volume->compressed)
            volume->compressed = AllocVec(sizeof(*cache) + bytes, MEMF_CLEAR);
        cache = volume->compressed;
    }
    if (cache) {
        unit = cache->data;
    } else {
        storage = AllocVec(2 * bytes, MEMF_ANY);
        if (!storage)
            return ERROR_NO_FREE_STORE;
        unit = storage + bytes;
    }
    while (len) {
        ULONG offset = ofs % bytes, copy = bytes - offset;
        UQUAD vcn = (ofs / bytes) * NTFS_COMPRESSION_CLUSTERS;

        if (copy > len)
            copy = len;
        if (vcn < initial_vcn) {
            err = ERROR_OBJECT_WRONG_TYPE;
            break;
        }
        if (!cache || !cache->valid || cache->record != record || cache->vcn != vcn ||
            cache->sequence != sequence || cache->instance != instance) {
            if (!storage) {
                storage = AllocVec(bytes, MEMF_ANY);
                if (!storage) {
                    err = ERROR_NO_FREE_STORE;
                    break;
                }
            }
            if (cache)
                cache->valid = FALSE;
            err = ReadCompressedUnit(volume, run, vcn, storage, unit);
            if (err)
                break;
            if (cache) {
                cache->record = record;
                cache->vcn = vcn;
                cache->sequence = sequence;
                cache->instance = instance;
                cache->valid = TRUE;
            }
        }
        memcpy(dest, unit + offset, copy);
        dest += copy;
        len -= copy;
        ofs += copy;
    }
    FreeVec(storage);
    return err;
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

    /* An encrypted stream requires EFS decryption before exposing its bytes. */
    if (AROS_LE2WORD(attrentry->attrflags) & FLAG_ENCRYPTED)
        return ERROR_READ_PROTECTED;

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

    (void)cached;
    rle->mappingpair = (UBYTE *)attrentry + AROS_LE2WORD(attrentry->data.non_resident.mapping_pairs_offset);
    rle->mappingend = (UBYTE *)attrentry + AROS_LE2LONG(attrentry->length);
    rle->next_vcn = AROS_LE2QUAD(attrentry->data.non_resident.lowest_vcn);
    if (AROS_LE2WORD(attrentry->attrflags) & FLAG_COMPRESSED)
        return ReadCompressedAttribute(at, attrentry, rle, dest, ofs, len);
    rle->target_vcn = (ofs >> SECTORSIZE_SHIFT) / at->mft->data->cluster_sectors;
    D(vcn = rle->target_vcn);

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
                if (!SameAttributeListStream(save_cur, attrentry) ||
                    NTFSGet64((const UBYTE *)attrentry + 8) > vcn)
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
LONG ResolveNativeDOSAlias(const struct DirHandle *dir, struct NTFSNameLookup *lookup, UBYTE *text)
{
    struct FSData *volume = dir->ioh.mft.data;
    struct NTFSMFTEntry file = { .data = volume, .indexed_sequence = lookup->alias_reference >> 48 };
    UQUAD number = lookup->alias_reference & MFTREF_MASK;
    UQUAD parent = dir->ioh.mft.mftrec_no | ((UQUAD)NTFSGet16(dir->ioh.mft.buf + 16) << 48);
    LONG err = InitMFTEntry(&file, number);

    if (err == (LONG)~0)
        err = ERROR_UNKNOWN;
    if (!err && file.indexed_sequence != NTFSGet16(file.buf + 16))
        err = ERROR_OBJECT_WRONG_TYPE;
    if (!err && NTFSGet16(file.buf + 18) > 2) {
        lookup->alias_units = NTFSNativeDOSAlias(file.buf, parent, text);
        if (lookup->alias_units)
            lookup->alias_name = text;
        else
            err = ERROR_OBJECT_NOT_FOUND;
    }
    FreeMFTAttrib(&file.attr);
    if (file.buf)
        FreeMem(file.buf, volume->mft_size << SECTORSIZE_SHIFT);
    return err;
}

/* Attribute instances distinguish visible names of the same file. */
BOOL GetIndexNameInstance(const struct DirHandle *dir, const struct DirEntry *entry, UQUAD *id)
{
    struct NTFSMFTEntry *mft = entry->entry;
    struct NTFSMFTAttr at;
    struct MFTAttr *attr;
    BOOL found = FALSE;

    INIT_MFTATTRIB(&at, mft);
    while ((attr = FindMFTAttrib(&at, AT_FILENAME))) {
        ULONG size = AROS_LE2LONG(attr->data.resident.value_length);
        const UBYTE *name;

        if (attr->residentflag != ATTR_RESIDENT_FORM ||
            size != NTFS_FILE_NAME_FIXED + 2u * entry->key->name_length)
            continue;
        name = (const UBYTE *)attr + AROS_LE2WORD(attr->data.resident.value_offset);
        if ((NTFSGet64(name) & MFTREF_MASK) == dir->ioh.mft.mftrec_no &&
            name[65] != 2 && name[64] == entry->key->name_length &&
            !memcmp(name + NTFS_FILE_NAME_FIXED, entry->key->name, 2u * name[64])) {
            UQUAD record = (at.flags & AF_ALST) ? NTFSGet64((const UBYTE *)at.attr_cur + 0x10) & MFTREF_MASK : mft->mftrec_no;

            *id = (record << 16) | AROS_LE2WORD(attr->instance);
            found = TRUE;
            break;
        }
    }
    FreeMFTAttrib(&at);
    return found;
}

static BOOL IsRecycleBin(const UBYTE *name, ULONG length)
{
    const char *recycle = "$Recycle.Bin";
    ULONG i;

    if (length != 12)
        return FALSE;
    for (i = 0; i < length; ++i)
        if (NTFSGet16(name + 2 * i) != (UBYTE)recycle[i])
            return FALSE;
    return TRUE;
}

static LONG MatchIndexName(struct FSData *volume, const struct NTFSNameLookup *lookup,
                           const UBYTE *name, ULONG length, BOOL *match)
{
    ULONG i;
    LONG order, err;
    char legacy[NTFS_MAX_NAME_UNITS];

    *match = FALSE;
    if (lookup->length != length)
        return 0;
    if (lookup->utf16) {
        err = CompareNTFSName(volume, lookup->name, length, name, length, &order);
        if (err)
            return err;
        *match = order == 0;
    } else {
        /* Legacy mappings use one DOS byte for each UTF-16 unit. */
        for (i = 0; i < length; ++i)
            legacy[i] = glob->from_unicode[NTFSGet16(name + 2 * i)];
        *match = !strnicmp((const char *)lookup->name, legacy, length);
    }
    return 0;
}

LONG
ProcessFSEntry(struct NTFSMFTEntry *diro, struct DirEntry *de, ULONG **countptr,
    UBYTE *idx_base, ULONG idx_bytes, struct NTFSNameLookup *lookup)
{
    ULONG *count = NULL;
    UBYTE *np;
    ULONG ns_len;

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

        UWORD step = NTFSGet16(de->key->pos + 8);

        if (step < 0x10 || step > idx_end - de->key->pos)
            return ERROR_INVALID_COMPONENT_NAME;
        if (step < 0x52) {
            de->key->pos += step;
            continue;
        }

        np = de->key->pos + 0x50;
        ns_len = *np++;
        UBYTE ns_type = *np++;

        /* The key header and name must fit inside this index entry. */
        if (!ns_len || step < 0x52 + 2 * ns_len) {
            de->key->pos += step;
            continue;
        }

        if (ns_type <= 3 && de->data) {
            UQUAD reference = NTFSGet64(de->key->pos);
            UQUAD id = reference & MFTREF_MASK;
            BOOL alias = ns_type == 2;
            BOOL matches = !alias;

            if (id > UINT32_MAX) {
                de->key->pos += step;
                continue;
            }
            if (!alias && count)
                ++*count;
            if (!alias && diro->mftrec_no == FILE_ROOT && IsRecycleBin(np, ns_len)) {
                --ns_len;
                np += 2;
            }
            if (lookup) {
                if (lookup->by_reference) {
                    matches = !alias && lookup->alias_reference == reference &&
                        (!lookup->alias_name || (ns_type == 1 && ns_len == lookup->alias_units &&
                          !memcmp(np, lookup->alias_name, 2u * ns_len)));
                    if (matches && lookup->count_alias_targets) {
                        if (++lookup->alias_targets == 2)
                            return ERROR_OBJECT_NOT_FOUND;
                        matches = FALSE;
                    }
                } else {
                    LONG err = MatchIndexName(diro->data, lookup, np, ns_len, &matches);

                    if (err)
                        return err;
                }
            }

            if (alias && matches) {
                if (lookup->alias_reference && lookup->alias_reference != reference)
                    lookup->ambiguous_alias = TRUE;
                lookup->alias_reference = reference;
            }
            if (!alias && matches && (lookup || !count || *count == de->no)) {
                char *name = NTFSNameFromDisk(diro->data, np, ns_len);

                if (!name)
                    return ERROR_NO_FREE_STORE;
                if (!de->entry)
                    de->entry = AllocMem(sizeof(*de->entry), MEMF_ANY | MEMF_CLEAR);
                if (!de->entry) {
                    FreeVec(name);
                    return ERROR_NO_FREE_STORE;
                }
                if (lookup && count)
                    de->no = *count;

                de->entry->data = diro->data;
                de->entry->mftrec_no = id;
                de->entry->index_vcn = de->key->indx == diro->buf ? ~(UQUAD)0 :
                    NTFSGet64(de->key->indx + 16);
                de->entry->indexed_sequence = reference >> 48;
                de->entrytype = NTFSGet32(de->key->pos + 0x48);
                de->reparse_tag = de->entrytype & ATTR_REPARSE ?
                    NTFSGet32(de->key->pos + 16 + FILENAME_REPARSE_VALUE) : 0;
                de->key->name = np;
                de->key->name_length = ns_len;
                FreeVec(de->entryname);
                de->entryname = name;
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

static void ReadVolumeUsage(struct FSData *volume)
{
    const ULONG buffer_size = 4096;
    struct NTFSMFTEntry entry = { .data = volume, .mftrec_no = MFT_REC_BITMAP };
    UQUAD clusters = volume->total_sectors / volume->cluster_sectors;
    UQUAD bytes = clusters / 8 + (clusters % 8 != 0);
    UQUAD used = 0, offset;
    struct JournalRun run;
    UBYTE *buffer = NULL;
    BOOL contiguous;

    if (InitMFTEntry(&entry, MFT_REC_BITMAP) || entry.size < bytes)
        goto done;
    buffer = AllocVec(buffer_size, MEMF_ANY);
    if (!buffer)
        goto done;
    contiguous = JournalRun(&entry, AT_DATA, "", &run);
    if (contiguous && run.size < bytes)
        goto done;
    for (offset = 0; offset < bytes;) {
        ULONG size = bytes - offset < buffer_size ? bytes - offset : buffer_size;
        ULONG i;

        if (contiguous) {
            ULONG sectors = (size + volume->sectorsize - 1) >> SECTORSIZE_SHIFT;

            if (AccessDisk(volume, FALSE, run.sector + (offset >> SECTORSIZE_SHIFT), sectors, buffer))
                goto done;
        } else if (ReadMFTAttrib(&entry.attr, buffer, offset, size, 0)) {
            goto done;
        }
        offset += size;
        if (offset == bytes && clusters % 8)
            buffer[size - 1] &= (1u << (clusters % 8)) - 1;
        for (i = 0; i + sizeof(ULONG) <= size; i += sizeof(ULONG))
            used += bitcount(((const ULONG *)buffer)[i / sizeof(ULONG)]);
        for (; i < size; ++i)
            used += bitcount(buffer[i]);
    }
    volume->used_sectors = used * volume->cluster_sectors;

done:
    FreeVec(buffer);
    FreeMFTAttrib(&entry.attr);
    if (entry.buf)
        FreeMem(entry.buf, volume->mft_size << SECTORSIZE_SHIFT);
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

static LONG ReadMountMFT(struct FSData *volume, UQUAD sector)
{
    ULONG bytes = volume->mft_size << SECTORSIZE_SHIFT;
    LONG err;

    FreeMFTAttrib(&volume->mft.attr);
    memset(&volume->mft.attr, 0, sizeof(volume->mft.attr));
    err = AccessDisk(volume, FALSE, sector, volume->mft_size, volume->mft.buf);
    if (!err)
        err = NTFSRestoreRecord(volume->mft.buf, bytes, "FILE");
    if (err)
        return err;
    if (!ValidateMFTRecord((struct MFTRecordEntry *)volume->mft.buf, bytes))
        return ERROR_OBJECT_WRONG_TYPE;
    volume->mft.data = volume;
    if (!MapMFTAttrib(&volume->mft.attr, &volume->mft, AT_DATA))
        return ERROR_OBJECT_WRONG_TYPE;
    return 0;
}

LONG ReadBootSector(struct FSData *fs_data )
{
    LONG err;
    ULONG bsize = 1UL << SECTORSIZE_SHIFT, initial_change;
    UQUAD partition_sectors, mirror_lcn;
    struct NTFSBootSector *boot;
    UQUAD volserial;
    BOOL invalid = FALSE, using_mirror = FALSE;
    BOOL clean_volume = FALSE, hibernation_file = FALSE, windows_flags = FALSE, known_change;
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
    fs_data->native_logging = MountControlIs("native-log");
    fs_data->overwrite = (fs_data->native_logging || MountControlIs("overwrite")) &&
        ProbeWriteMedia(fs_data);
    fs_data->utf8_names = MountControlIs("utf8");
    {
        struct DosEnvec *env = BADDR(glob->fssm->fssm_Environ);

        fs_data->timestamps = MountControlIs("timestamp-journal") ||
            (env->de_TableSize >= DE_DOSTYPE && env->de_DosType == ID_AROS_NTFS_DISK);
    }
    boot = AllocMem(bsize, MEMF_ANY);
    if (!boot)
        return ERROR_NO_FREE_STORE;

    known_change = NTFSReadChangeNumber(&initial_change);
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

    mirror_lcn = AROS_LE2QUAD(boot->mftmirr_lcn);
    if (mirror_lcn && mirror_lcn != AROS_LE2QUAD(boot->mft_lcn) &&
        mirror_lcn < fs_data->total_sectors / fs_data->cluster_sectors)
        fs_data->mft_mirror_sector = mirror_lcn * fs_data->cluster_sectors;

    volserial = AROS_LE2QUAD(boot->volume_serial_number);
    if (known_change) {
        err = MountNativeLogRecovery(fs_data, partition_sectors, initial_change);
        if (err)
            goto cleanup;
    }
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

    err = ReadMountMFT(fs_data, fs_data->mft_start);
    if (err && fs_data->timestamps && fs_data->mft_mirror_sector &&
        fs_data->mft_size == 2 && fs_data->cluster_sectors == NTFS_JOURNAL_SECTORS) {
        err = ReadMountMFT(fs_data, fs_data->mft_mirror_sector);
        using_mirror = !err;
    }
    if (err)
        goto cleanup;

    if (fs_data->timestamps) {
        err = StartJournal(fs_data, partition_sectors, volserial, &replay);
        if (err)
            goto cleanup;
        if (using_mirror && !replay.grows_mft) {
            err = ERROR_NOT_A_DOS_DISK;
            goto cleanup;
        }
    }

    if (fs_data->utf8_names && !fs_data->upcase_sector) {
        struct JournalRun upcase;

        if (JournalRecordRun(fs_data, MFT_REC_UPCASE, AT_DATA, "", &upcase))
            LoadNameCollation(fs_data, &upcase);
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
                    UWORD flags = NTFSGet16(information + 10);
                    UWORD allowed = fs_data->native_logging ? NTFS_VOLUME_FLAG_WINDOWS : 0;

                    /* NTFS 3.1 major/minor and volume flags follow eight reserved bytes. */
                    windows_flags = (flags & NTFS_VOLUME_FLAG_WINDOWS) != 0;
                    clean_volume = information[8] == 3 && information[9] == 1 && !(flags & ~allowed);
                }
                FreeMFTAttrib(&info);
            }

            INIT_MFTATTRIB(&dir_entry.entry->attr, dir_entry.entry);
            attrentry = FindMFTAttrib(&dir_entry.entry->attr, AT_VOLUME_NAME);
            if ((attrentry) && (attrentry->residentflag == ATTR_RESIDENT_FORM) && (AROS_LE2LONG(attrentry->data.resident.value_length) > 0)) {
                ULONG units = AROS_LE2LONG(attrentry->data.resident.value_length) / 2;
                const UBYTE *name = (const UBYTE *)attrentry + AROS_LE2WORD(attrentry->data.resident.value_offset);
                char *label;
                ULONG name_len;

                if (units > NTFS_MAX_NAME_UNITS)
                    units = NTFS_MAX_NAME_UNITS;
                label = NTFSNameFromDisk(fs_data, name, units);
                if (!label) {
                    err = ERROR_NO_FREE_STORE;
                    break;
                }
                name_len = NTFSNamePrefix(fs_data, label, strlen(label), NTFS_FORMAT_MAX_LABEL);
                fs_data->volume.name[0] = name_len;
                memcpy(fs_data->volume.name + 1, label, name_len);
                fs_data->volume.name[name_len + 1] = '\0';
                FreeVec(label);

                D(bug("[NTFS] %s:\tVolumeLabel = '%s'\n", __func__, &fs_data->volume.name[1]));
            }
        }
    }

    ReleaseDirHandle(&dh);
    if (err != ERROR_OBJECT_NOT_FOUND)
        goto cleanup;

    if (!fs_data->volume.name[0]) {
        const char digits[] = "0123456789abcdef";

        for (i = 0; i < 16; ++i)
            fs_data->volume.name[i + 1] = digits[(volserial >> (60 - i * 4)) & 15];
        fs_data->volume.name[0] = 16;
        fs_data->volume.name[17] = 0;
    }

    if (clean_volume && !hibernation_file && (fs_data->overwrite || fs_data->timestamps))
        clean_volume = NativeLogIsClean(fs_data, windows_flags);
    fs_data->timestamps = fs_data->timestamps && clean_volume && !hibernation_file;
    if (replay.mask) {
        err = fs_data->timestamps ? ReplayJournal(fs_data, &replay) : ERROR_DISK_WRITE_PROTECTED;
        if (err)
            goto cleanup;
        if (replay.grows_mft) {
            err = RefreshMFT(fs_data, TRUE);
            if (err)
                goto cleanup;
        }
        ReleaseJournalReplay(fs_data, &replay);
    }
    /* Resolve a published transaction before enforcing the write geometry. */
    if (fs_data->journal_units == NTFS_JOURNAL_UNITS &&
        fs_data->total_sectors >= (NTFS_FORMAT_MAX_BYTES >> SECTORSIZE_SHIFT))
        fs_data->timestamps = FALSE;
    ReadVolumeUsage(fs_data);
    fs_data->overwrite = clean_volume && !hibernation_file && CheckWriteMedia(fs_data) &&
        (!fs_data->native_logging || (known_change && partition_sectors == fs_data->total_sectors + 1));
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

    NTFSFreeLogRecovery(fs_data->native_replay);
    fs_data->native_replay = NULL;
    FreeVec(fs_data->compressed);
    fs_data->compressed = NULL;
    FreeVec(fs_data->journal_mft_runs);
    fs_data->journal_mft_runs = NULL;
    fs_data->journal_mft_run_count = 0;
    fs_data->journal_mft_records = 0;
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
