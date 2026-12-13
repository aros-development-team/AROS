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
#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "cache.h"

#include "ntfs_fs.h"
#include "charset.h"
#include "journal.h"
#include "ntfs_protos.h"
#include "ntfs_record.h"
#include "ntfs_log_write.h"

#include "debug.h"

LONG InitDirHandle(struct FSData *fs_data, struct DirHandle *dh, BOOL reuse)
{
    struct MFTAttr *curattr;
    UBYTE *bmp;
    UQUAD bitmap_len;
    ULONG root_len, root_offset;
    UBYTE *root_value;
    LONG ret = 0;

    D(bug("[NTFS]: %s(%u)\n", __func__, dh->ioh.mft.mftrec_no));

    /* dh may or may not be initialised when this is called. if it is, then it
     * probably has a valid cache block that we need to free, but we wouldn't
     * know. we test the superblock pointer to figure out if it's valid or
     * not */
    if (reuse && (dh->ioh.data == fs_data)) {
        D(bug("[NTFS] %s: re-using directory handle\n", __func__));
        if (dh->ioh.mft.cblock != NULL) {
            Cache_FreeBlock(fs_data->cache, dh->ioh.mft.cblock);
            dh->ioh.mft.cblock = NULL;
        }
        if (dh->idx_attr.mft == &dh->ioh.mft)
            FreeMFTAttrib(&dh->idx_attr);
        FreeMFTAttrib(&dh->ioh.mft.attr);
        FreeVec(dh->idx_root_buf);
        FreeVec(dh->ioh.bitmap);
        FreeVec(dh->listed_records);
        FreeVec(dh->listed_names);
    } else {
        dh->ioh.data = fs_data;
        dh->ioh.mft.cblock = NULL;
    }
    dh->index_stale = FALSE;
    dh->listed_records = NULL;
    dh->listed_bytes = 0;
    dh->listed_names = NULL;
    dh->listed_name_count = 0;
    dh->listed_name_limit = 0;
    dh->listing_reordered = FALSE;
    dh->idx_root_buf = NULL;
    dh->idx_root = NULL;
    dh->idx_root_len = 0;
    dh->ioh.bitmap = NULL;
    dh->ioh.bitmap_len = 0;
    dh->idx_attr.mft = NULL;
    memset(&dh->ioh.mft.attr, 0, sizeof(dh->ioh.mft.attr));

    RESET_DIRHANDLE(dh);

    dh->ioh.mft.data = fs_data;
    dh->ioh.first_cluster = dh->ioh.mft.mftrec_no * fs_data->mft_size;

    ret = InitMFTEntry(&dh->ioh.mft, dh->ioh.mft.mftrec_no);
    if (ret != 0)
        return ret == ~0 ? ERROR_UNKNOWN : ret;

    INIT_MFTATTRIB(&dh->ioh.mft.attr, &dh->ioh.mft);

    while(1) {
        if ((curattr = FindMFTAttrib(&dh->ioh.mft.attr, AT_INDEX_ROOT)) == NULL) {
            D(bug("[NTFS] %s: no $INDEX_ROOT found!\n", __func__));
            ret = ERROR_OBJECT_WRONG_TYPE;
            goto done;
        }

        if ((curattr->residentflag != ATTR_RESIDENT_FORM) ||
                (curattr->attrname_length != 4) ||
                (AROS_LE2WORD(curattr->attrname_offset) != 0x18) ||
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + 0x18))) != 0x00490024) ||
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + 0x1c))) != 0x00300033)) {
            continue;
        }
        root_len = AROS_LE2LONG(curattr->data.resident.value_length);
        root_value = (UBYTE *)curattr + AROS_LE2WORD(curattr->data.resident.value_offset);
        if (root_len < 0x12) {
            ret = ERROR_OBJECT_WRONG_TYPE;
            goto done;
        }
        if (*root_value != 0x30) {	/* Not filename index */
            continue;
        }
        break;
    }

    root_offset = 0x10 + AROS_LE2WORD(*(UWORD *)(root_value + 0x10));
    if (root_offset > root_len || root_len - root_offset < sizeof(struct MFTIndexEntry)) {
        ret = ERROR_OBJECT_WRONG_TYPE;
        goto done;
    }
    dh->idx_root_buf = AllocVec(root_len, MEMF_ANY);
    if (dh->idx_root_buf == NULL) {
        ret = ERROR_NO_FREE_STORE;
        goto done;
    }
    CopyMem(root_value, dh->idx_root_buf, root_len);
    dh->idx_root = dh->idx_root_buf + root_offset;
    dh->idx_root_len = root_len;

    D(bug("[NTFS] %s: idx_root @ 0x%p\n", __func__, dh->idx_root));

    FreeMFTAttrib(&dh->ioh.mft.attr);
    INIT_MFTATTRIB(&dh->ioh.mft.attr, &dh->ioh.mft);
    while ((curattr = FindMFTAttrib(&dh->ioh.mft.attr, AT_BITMAP)) != NULL) {
        int ofs;

        ofs = ((UBYTE *)curattr)[0xA];
        if ((curattr->attrname_length == 4) &&
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + ofs))) == 0x00490024) &&
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + ofs + 4))) == 0x00300033)) { /* "$I30" */
            int is_resident = (curattr->residentflag == ATTR_RESIDENT_FORM);

            bitmap_len = (is_resident) ? AROS_LE2LONG(curattr->data.resident.value_length) : AROS_LE2QUAD(curattr->data.non_resident.data_size);

            if (bitmap_len == 0 || bitmap_len > (UQUAD)~(ULONG)0) {
                ret = ERROR_OBJECT_WRONG_TYPE;
                goto done;
            }

            D(bug("[NTFS] %s: bitmap_len = %d\n", __func__, bitmap_len));

            if ((bmp = AllocVec((ULONG)bitmap_len, MEMF_ANY)) == NULL) {
                ret = ERROR_NO_FREE_STORE;
                goto done;
            }

            if (is_resident) {
                CopyMem((UBYTE *) ((IPTR)curattr + AROS_LE2WORD(curattr->data.resident.value_offset)), bmp, bitmap_len);
                dh->ioh.bitmap_len = bitmap_len;
            } else {
                if (ReadMFTAttribData(&dh->ioh.mft.attr, curattr, bmp, 0, bitmap_len, 0)) {
                    D(bug("[NTFS] %s: failed to read $BITMAP\n", __func__));
                    FreeVec(bmp);
                    ret = ERROR_UNKNOWN;
                    goto done;
                }
                dh->ioh.bitmap_len = bitmap_len;
            }

            dh->ioh.bitmap = (UBYTE *) bmp;
            break;
        }
    }

    FreeMFTAttrib(&dh->ioh.mft.attr);
    INIT_MFTATTRIB(&dh->idx_attr, &dh->ioh.mft);
    curattr = MapMFTAttrib (&dh->idx_attr, &dh->ioh.mft, AT_INDEX_ALLOCATION);
    while (curattr != NULL) {
        if ((curattr->residentflag == ATTR_NONRESIDENT_FORM) &&
                (curattr->attrname_length == 4) &&
                (AROS_LE2WORD(curattr->attrname_offset) == 0x40) &&
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + 0x40))) == 0x00490024) &&
                (AROS_LE2LONG(*((ULONG *)((IPTR)curattr + 0x44))) == 0x00300033)) /* "$I30" */
            break;
        curattr = FindMFTAttrib(&dh->idx_attr, AT_INDEX_ALLOCATION);
    }

    if ((!curattr) && (dh->ioh.bitmap)) {
        D(bug("[NTFS] %s: $BITMAP without $INDEX_ALLOCATION\n", __func__));
        ret = ERROR_OBJECT_WRONG_TYPE;
        goto done;
    }

    D(bug("[NTFS] %s: initialised dir handle\n", __func__));

done:
    if (ret) {
        ReleaseDirHandle(dh);
    }

    return ret;
}

LONG ReleaseDirHandle(struct DirHandle *dh)
{
    D(bug("[NTFS] %s: releasing dir handle (cluster %ld)\n", __func__, dh->ioh.first_cluster));

    RESET_DIRHANDLE(dh);
    FreeVec(dh->listed_records);
    dh->listed_records = NULL;
    FreeVec(dh->listed_names);
    dh->listed_names = NULL;

    if (dh->idx_attr.mft == &dh->ioh.mft) {
        FreeMFTAttrib(&dh->idx_attr);
        dh->idx_attr.mft = NULL;
    }
    FreeMFTAttrib(&dh->ioh.mft.attr);

    if (dh->ioh.mft.buf != NULL) {
        FreeMem(dh->ioh.mft.buf, dh->ioh.data->mft_size << SECTORSIZE_SHIFT);
        dh->ioh.mft.buf = NULL;
    }
    FreeVec(dh->idx_root_buf);
    dh->idx_root_buf = NULL;
    dh->idx_root_len = 0;
    FreeVec(dh->ioh.bitmap);
    dh->ioh.bitmap = NULL;
    dh->ioh.bitmap_len = 0;
    dh->idx_root = NULL;

    return 0;
}

static void ReleaseIndexKey(const struct DirHandle *dir, struct DirEntry *entry)
{
    if (entry->key) {
        if (entry->key->indx && entry->key->indx != dir->ioh.mft.buf)
            FreeMem(entry->key->indx, dir->ioh.data->idx_size << SECTORSIZE_SHIFT);
        FreeMem(entry->key, sizeof(*entry->key));
        entry->key = NULL;
    }
}

/* Release the objects a path lookup allocated, before its directory handle. */
void ReleaseDirEntry(const struct DirHandle *dir, struct DirEntry *entry)
{
    struct FSData *volume = dir->ioh.data;

    ReleaseIndexKey(dir, entry);
    if (entry->entry) {
        if (entry->entry->cblock)
            Cache_FreeBlock(volume->cache, entry->entry->cblock);
        FreeMFTAttrib(&entry->entry->attr);
        if (entry->entry->buf)
            FreeMem(entry->entry->buf, volume->mft_size << SECTORSIZE_SHIFT);
        FreeMem(entry->entry, sizeof(*entry->entry));
        entry->entry = NULL;
    }
    FreeVec(entry->entryname);
    entry->entryname = NULL;
}

static LONG RefreshDirHandle(struct DirHandle *dir)
{
    struct FSData *volume = dir->ioh.data;
    ULONG cursor = dir->cur_no, listed_bytes = dir->listed_bytes;
    UBYTE *listed_records = dir->listed_records;
    struct ListedName *listed_names = dir->listed_names;
    ULONG listed_name_count = dir->listed_name_count, listed_name_limit = dir->listed_name_limit;
    BOOL listing_reordered = dir->listing_reordered;
    LONG err;

    if (!dir->index_stale)
        return 0;
    dir->listed_records = NULL;
    dir->listed_names = NULL;
    ReleaseDirHandle(dir);
    err = InitDirHandle(volume, dir, FALSE);
    dir->index_stale = err != 0;
    dir->cur_no = cursor;
    dir->listed_records = listed_records;
    dir->listed_bytes = listed_bytes;
    dir->listed_names = listed_names;
    dir->listed_name_count = listed_name_count;
    dir->listed_name_limit = listed_name_limit;
    dir->listing_reordered = listing_reordered;
    return err;
}

static LONG ReadDirEntry(struct DirHandle *dh, ULONG no, struct DirEntry *de,
                         struct NTFSNameLookup *lookup)
{
    ULONG *count = &dh->cur_no;
    LONG ret = ~0;

    D(bug("[NTFS]: %s(dh @ 0x%p, de @ 0x%p, no #%ld)\n", __func__, dh, de, no));

    ret = RefreshDirHandle(dh);
    if (ret)
        return ret;
    ret = ~0;
    /* setup the return object */
    de->data = dh->ioh.data;
    de->no = no;
    de->cluster = dh->ioh.first_cluster;

    if (de->key == NULL) {
        de->key = AllocMem(sizeof(struct Index_Key), MEMF_ANY|MEMF_CLEAR);
        if (de->key == NULL)
            return ERROR_NO_FREE_STORE;
        dh->cur_no = -1;
        de->key->indx = dh->ioh.mft.buf;
        de->key->pos = dh->idx_root;
    }

    if (de->key->indx == dh->ioh.mft.buf) {
        while (de->key->pos != NULL) {
            ret = ProcessFSEntry(&dh->ioh.mft, de, &count,
                dh->idx_root_buf, dh->idx_root_len, lookup);
            if (ret != 0 && ret != 1)
                goto done;
            if (de->key->pos != NULL)
                de->key->pos += AROS_LE2WORD(*((UWORD *)(de->key->pos + 8)));
            if (ret)
                goto done;
        }
        de->key->indx = NULL;
    }

    if (de->key->bitmap == NULL)
        de->key->bitmap = dh->ioh.bitmap;

    if (de->key->bitmap != NULL) {
        UQUAD i;

        if (de->key->indx == NULL)
            de->key->indx = AllocMem(dh->ioh.data->idx_size << SECTORSIZE_SHIFT, MEMF_ANY);

        if (de->key->indx == NULL) {
            ret = ERROR_NO_FREE_STORE;
            goto done;
        }

        if (de->key->i == 0) {
            de->key->v = 1;
        }

        i = de->key->i;

        for (; i < (dh->ioh.bitmap_len * 8); i++) {
            de->key->i = i;

            if (*de->key->bitmap & de->key->v) {
                if ((de->key->pos) && (de->key->pos < de->key->indx + (dh->ioh.data->idx_size << SECTORSIZE_SHIFT)))
                    de->key->pos += AROS_LE2WORD(*((UWORD *)(de->key->pos + 8)));
                else {
                    D(bug("[NTFS] %s: key @ 0x%p [index #%u @ 0x%p - 0x%p]\n", __func__, de->key, (IPTR)i, de->key->indx, de->key->indx + (dh->ioh.data->idx_size << SECTORSIZE_SHIFT)));

                    if ((ReadMFTAttrib
                            (&dh->idx_attr, de->key->indx, i * (dh->ioh.data->idx_size << SECTORSIZE_SHIFT),
                             (dh->ioh.data->idx_size << SECTORSIZE_SHIFT), 0))
                            || (NTFSRestoreRecord(de->key->indx, dh->ioh.data->idx_size << SECTORSIZE_SHIFT, "INDX"))) {
                        ret = ERROR_UNKNOWN;
                        goto done;
                    }
                    de->key->pos = &de->key->indx[0x18 + AROS_LE2WORD(*((UWORD *)(de->key->indx + 0x18)))];
                }
                ret = ProcessFSEntry(&dh->ioh.mft, de, &count,
                    de->key->indx, dh->ioh.data->idx_size << SECTORSIZE_SHIFT, lookup);
                if (ret)
                    goto done;
            }
            de->key->v <<= 1;
            if (de->key->v >= 0x100) {
                de->key->v = 1;
                de->key->bitmap++;
            }
        }
        D(bug("[NTFS] %s: Reached End\n", __func__));
    }
    ret = ~0;
    de->key->i = 0;
    de->key->bitmap = dh->ioh.bitmap;

done:
    if (ret == 1) {
        ret = 0;
        if (de->entry->buf != NULL) {
            FreeMem(de->entry->buf, dh->ioh.data->mft_size << SECTORSIZE_SHIFT);
            de->entry->buf = NULL;
        }
        ret = InitMFTEntry(de->entry, de->entry->mftrec_no);
        if (ret == ~0)
            ret = ERROR_UNKNOWN;

        D(bug("[NTFS] %s: entry initialised\n", __func__));
    }

    return ret == ~0 ? ERROR_OBJECT_NOT_FOUND : ret;
}

LONG GetDirEntry(struct DirHandle *dh, ULONG no, struct DirEntry *de)
{
    return ReadDirEntry(dh, no, de, NULL);
}

static struct ListedName *ListedNameSlot(struct ListedName *names, ULONG limit,
                                          struct ListedName name)
{
    ULONG hash = (ULONG)name.reference ^ (ULONG)(name.reference >> 32) ^
                 (ULONG)name.instance * 2654435761u ^ (ULONG)(name.instance >> 32);
    ULONG slot = (hash ^ (hash >> 16)) & (limit - 1);

    while (names[slot].reference &&
           (names[slot].reference != name.reference || names[slot].instance != name.instance))
        slot = (slot + 1) & (limit - 1);
    return names + slot;
}

static LONG RememberListedName(struct DirHandle *dir, struct ListedName name, BOOL *seen)
{
    struct ListedName *slot;

    *seen = FALSE;
    if (dir->listed_name_limit) {
        slot = ListedNameSlot(dir->listed_names, dir->listed_name_limit, name);
        if (slot->reference) {
            *seen = TRUE;
            return 0;
        }
    }
    if (dir->listed_name_count >= dir->listed_name_limit / 2) {
        ULONG limit = dir->listed_name_limit ? 2 * dir->listed_name_limit : 8, i;
        struct ListedName *names;

        if (limit <= dir->listed_name_limit || limit > UINT32_MAX / sizeof(*names))
            return ERROR_NO_FREE_STORE;
        names = AllocVec(limit * sizeof(*names), MEMF_CLEAR);
        if (!names)
            return ERROR_NO_FREE_STORE;
        for (i = 0; i < dir->listed_name_limit; ++i) {
            struct ListedName previous = dir->listed_names[i];

            if (previous.reference)
                *ListedNameSlot(names, limit, previous) = previous;
        }
        FreeVec(dir->listed_names);
        dir->listed_names = names;
        dir->listed_name_limit = limit;
    }
    *ListedNameSlot(dir->listed_names, dir->listed_name_limit, name) = name;
    ++dir->listed_name_count;
    return 0;
}

LONG UpdateListedLink(struct DirHandle *dir, UQUAD parent, struct ListedName name, BOOL multiple)
{
    UQUAD record = name.reference & MFTREF_MASK;
    UBYTE *entry, bit = 1u << (record % 8);
    BOOL seen;

    if (dir->ioh.first_cluster != parent)
        return 0;
    if (multiple && dir->ioh.data->native_logging && dir->listed_name_limit) {
        struct ListedName single = { .reference = name.reference };

        if (ListedNameSlot(dir->listed_names, dir->listed_name_limit, single)->reference)
            return RememberListedName(dir, name, &seen);
    }
    if (!dir->listed_records || record / 8 >= dir->listed_bytes)
        return 0;
    entry = &dir->listed_records[record / 8];
    if (multiple) {
        if (*entry & bit)
            return RememberListedName(dir, name, &seen);
    } else {
        if (dir->listed_name_limit &&
            ListedNameSlot(dir->listed_names, dir->listed_name_limit, name)->reference)
            *entry |= bit;
        else
            *entry &= ~bit;
    }
    return 0;
}

static LONG TrackListedName(struct DirHandle *dir, const struct DirEntry *entry, BOOL *seen)
{
    UQUAD record = entry->entry->mftrec_no;

    *seen = FALSE;
    if (!(entry->entrytype & ATTR_DIRECTORY) && NTFSGet16(entry->entry->buf + 18) > 1) {
        struct ListedName name = { .reference = record | ((UQUAD)entry->entry->indexed_sequence << 48) };

        if (!name.reference || !GetIndexNameInstance(dir, entry, &name.instance))
            return 0;
        return RememberListedName(dir, name, seen);
    }
    if (record / 8 < dir->listed_bytes) {
        UBYTE bit = 1u << (record % 8);

        *seen = (dir->listed_records[record / 8] & bit) != 0;
        dir->listed_records[record / 8] |= bit;
    }
    return 0;
}

/* Remember names while a native index can be repacked. The sparse
 * table avoids allocating a bitmap sized to the volume's MFT. A volume
 * with the AROS journal writes through the journal even when mounted
 * with native-log, and its listings are tracked by record instead. */
static BOOL TracksNativeIndexOrder(const struct DirHandle *dir)
{
    const struct FSData *volume = dir->ioh.data;

    return volume->native_logging &&
        !(volume->timestamps && volume->journal_units == NTFS_JOURNAL_UNITS) &&
        (dir->listing_reordered || (volume->overwrite && dir->ioh.bitmap_len <= NTFS_NATIVE_INDEX_MAX_BLOCKS / 8));
}

LONG GetNextDirEntry(struct DirHandle *dh, struct DirEntry *de, BOOL skipsys)
{
    LONG err;

    struct FSData *volume = dh->ioh.data;
    BOOL track_native = skipsys && TracksNativeIndexOrder(dh);

    D(bug("[NTFS] %s: looking for next entry after #%ld\n", __func__, dh->cur_no));

    if (skipsys && volume->timestamps && volume->journal_units == NTFS_JOURNAL_UNITS) {
        ULONG bytes = (volume->journal_mft_records + 7) / 8;

        if (bytes > dh->listed_bytes) {
            UBYTE *listed = AllocVec(bytes, MEMF_CLEAR);

            if (!listed)
                return ERROR_NO_FREE_STORE;
            if (dh->listed_records)
                memcpy(listed, dh->listed_records, dh->listed_bytes);
            FreeVec(dh->listed_records);
            dh->listed_records = listed;
            dh->listed_bytes = bytes;
        }
    }

    while ((err = GetDirEntry(dh, dh->cur_no + 1, de)) == 0) {
        if (dh->ioh.first_cluster == (FILE_ROOT * dh->ioh.data->mft_size)) {
            D(bug("[NTFS] %s: in ROOT dir\n", __func__));
            if (skipsys) {
                if ((de->entryname[0] == '.' && de->entryname[1] == '\0')) {
                    D(bug("[NTFS] %s: skipping special entry '.'\n", __func__));
                    continue;
                } else if (de->entryname[0] == '$') {
                    if (
                        (de->entryname[1] == 'B' && de->entryname[2] == 'a' && de->entryname[3] == 'd' && de->entryname[4] == 'C' && de->entryname[5] == 'l' && de->entryname[6] == 'u' && de->entryname[7] == 's' && de->entryname[8] == '\0') ||
                        // $BadClus
                        (de->entryname[1] == 'A' && de->entryname[2] == 't' && de->entryname[3] == 't' && de->entryname[4] == 'r' && de->entryname[5] == 'D' && de->entryname[6] == 'e' && de->entryname[7] == 'f' && de->entryname[8] == '\0') ||
                        // $AttrDef
                        (de->entryname[1] == 'B' && de->entryname[2] == 'i' && de->entryname[3] == 't' && de->entryname[4] == 'm' && de->entryname[5] == 'a' && de->entryname[6] == 'p' && de->entryname[7] == '\0') ||
                        // $Bitmap
                        (de->entryname[1] == 'B' && de->entryname[2] == 'o' && de->entryname[3] == 'o' && de->entryname[4] == 't' && de->entryname[5] == '\0') ||
                        // $Boot
                        (de->entryname[1] == 'E' && de->entryname[2] == 'x' && de->entryname[3] == 't' && de->entryname[4] == 'e' && de->entryname[5] == 'n' && de->entryname[6] == 'd' && de->entryname[7] == '\0') ||
                        // $Extend
                        (de->entryname[1] == 'L' && de->entryname[2] == 'o' && de->entryname[3] == 'g' && de->entryname[4] == 'F' && de->entryname[5] == 'i' && de->entryname[6] == 'l' && de->entryname[7] == 'e' && de->entryname[8] == '\0') ||
                        // $LogFile
                        (de->entryname[1] == 'M' && de->entryname[2] == 'F' && de->entryname[3] == 'T' && de->entryname[4] == '\0') ||
                        // $MFT
                        (de->entryname[1] == 'M' && de->entryname[2] == 'F' && de->entryname[3] == 'T' && de->entryname[4] == 'M' && de->entryname[5] == 'i' && de->entryname[6] == 'r' && de->entryname[7] == 'r' && de->entryname[8] == '\0') ||
                        // $MFTMirr
                        (de->entryname[1] == 'S' && de->entryname[2] == 'e' && de->entryname[3] == 'c' && de->entryname[4] == 'u' && de->entryname[5] == 'r' && de->entryname[6] == 'e' && de->entryname[7] == '\0') ||
                        // $Secure
                        (de->entryname[1] == 'U' && de->entryname[2] == 'p' && de->entryname[3] == 'C' && de->entryname[4] == 'a' && de->entryname[5] == 's' && de->entryname[6] == 'e' && de->entryname[7] == '\0') ||
                        // $UpCase
                        (de->entryname[1] == 'V' && de->entryname[2] == 'o' && de->entryname[3] == 'l' && de->entryname[4] == 'u' && de->entryname[5] == 'm' && de->entryname[6] == 'e' && de->entryname[7] == '\0')
                        // $Volume
                    ) {
                        D(bug("[NTFS] %s: skipping special entry '%s'\n", __func__, de->entryname));
                        continue;
                    }
                }
            }
        }

        D(bug("[NTFS] %s: returning entry #%u\n", __func__, dh->cur_no));

        if (track_native || (skipsys && dh->listed_records)) {
            BOOL seen;

            if (track_native) {
                struct ListedName name = {
                    .reference = de->entry->mftrec_no | ((UQUAD)de->entry->indexed_sequence << 48)
                };

                if (NTFSGet16(de->entry->buf + 18) > 1) {
                    if (!GetIndexNameInstance(dh, de, &name.instance))
                        return 0;
                } else if (dh->listing_reordered && dh->listed_name_limit &&
                    !ListedNameSlot(dh->listed_names, dh->listed_name_limit, name)->reference) {
                    /* A formerly shared file can now have one name.
                     * Suppress that same name if this scan already saw it. */
                    struct ListedName previous = name;

                    if (GetIndexNameInstance(dh, de, &previous.instance) &&
                        ListedNameSlot(dh->listed_names, dh->listed_name_limit, previous)->reference)
                        continue;
                }
                err = RememberListedName(dh, name, &seen);
            } else {
                err = TrackListedName(dh, de, &seen);
            }
            if (err)
                return err;
            if (dh->listing_reordered && seen)
                continue;
        }
        return 0;
    }

    return err;
}

static LONG ReadParentRecord(struct DirHandle *dir, UQUAD *parent)
{
    struct NTFSMFTAttr name;
    struct MFTAttr *attr;
    UBYTE reference[8];
    LONG err = ERROR_OBJECT_WRONG_TYPE;

    INIT_MFTATTRIB(&name, &dir->ioh.mft);
    attr = FindMFTAttrib(&name, AT_FILENAME);
    if (attr && attr->residentflag == ATTR_RESIDENT_FORM &&
        !ReadMFTAttribData(&name, attr, reference, 0, sizeof(reference), 0)) {
        *parent = NTFSGet64(reference) & MFTREF_MASK;
        if (*parent == 2)
            *parent = FILE_ROOT;
        err = 0;
    }
    FreeMFTAttrib(&name);
    return err;
}

LONG GetDirectoryEntry(struct FSData *volume, UQUAD record, struct DirEntry *entry)
{
    struct DirHandle dir = {0};
    UQUAD parent;
    LONG err;

    if (record == FILE_ROOT) {
        /* The volume root has no containing directory or index key. */
        entry->data = volume;
        entry->cluster = FILE_ROOT * volume->mft_size;
        entry->entrytype = ATTR_DIRECTORY;
        entry->no = -1;
        return 0;
    }

    dir.ioh.mft.mftrec_no = record;
    err = InitDirHandle(volume, &dir, FALSE);
    if (!err)
        err = ReadParentRecord(&dir, &parent);
    ReleaseDirHandle(&dir);
    if (err)
        return err;

    dir.ioh.mft.mftrec_no = parent;
    err = InitDirHandle(volume, &dir, FALSE);
    if (!err)
        err = GetDirEntryByCluster(&dir, record * volume->mft_size, entry);
    ReleaseIndexKey(&dir, entry);
    if (err)
        ReleaseDirEntry(&dir, entry);
    ReleaseDirHandle(&dir);
    return err;
}

static LONG GetParentDir(struct DirHandle *dir, struct DirEntry *entry)
{
    UQUAD parent;
    LONG err;

    if (dir->ioh.mft.mftrec_no == FILE_ROOT)
        return ERROR_OBJECT_NOT_FOUND;

    err = ReadParentRecord(dir, &parent);
    if (err)
        return err;

    ReleaseDirEntry(dir, entry);
    return GetDirectoryEntry(dir->ioh.data, parent, entry);
}

LONG GetDirEntryByCluster(struct DirHandle *dh, UQUAD cluster, struct DirEntry *de)
{
    LONG err = 0;

    D(bug("[NTFS] %s: looking for dir entry with first cluster %lu\n", __func__, cluster));

    // start at the start
    RESET_DIRHANDLE(dh);

    // loop through the entries until we find a match
    while ((err = GetNextDirEntry(dh, de, FALSE)) == 0) {
        if (cluster == (de->entry->mftrec_no * glob->data->mft_size)) {
            D(bug("[NTFS] %s: matched starting cluster at entry %ld, returning\n", __func__, de->no));
            break;
        }
    }

    D(bug("[NTFS] %s: dir entry with first cluster %lu not found\n", __func__, cluster));
    return err;
}

static LONG GetDirEntryByName(struct DirHandle *dh, CONST_STRPTR name, ULONG length, struct DirEntry *de)
{
    struct FSData *volume = dh->ioh.data;
    struct NTFSNameLookup lookup = { .name = (const UBYTE *)name, .length = length };
    UBYTE encoded[2 * NTFS_MAX_NAME_UNITS];
    LONG err;

    if (volume->utf8_names || (volume->timestamps && volume->upcase_sector)) {
        lookup.length = NTFSNameToDisk(volume, lookup.name, length, encoded, FALSE);
        if (!lookup.length)
            return ERROR_OBJECT_NOT_FOUND;
        lookup.name = encoded;
        lookup.utf16 = TRUE;
    }

    ReleaseIndexKey(dh, de);
    RESET_DIRHANDLE(dh);
    err = ReadDirEntry(dh, 0, de, &lookup);
    if (err == ERROR_OBJECT_NOT_FOUND && lookup.alias_reference && !lookup.ambiguous_alias) {
        /* A short name must resolve to its Win32 partner even when
         * another hard link in this directory has the same reference. */
        lookup.by_reference = TRUE;
        if (volume->native_logging && volume->mft_size == NTFS_NATIVE_FILE_BYTES >> SECTORSIZE_SHIFT) {
            err = ResolveNativeDOSAlias(dh, &lookup, encoded);
            if (err && err != ERROR_OBJECT_NOT_FOUND)
                return err;
            if (err == ERROR_OBJECT_NOT_FOUND) {
                /* Extended records may lack a base-record pair. A single
                 * visible key for this reference is still unambiguous. */
                lookup.count_alias_targets = TRUE;
                ReleaseIndexKey(dh, de);
                RESET_DIRHANDLE(dh);
                err = ReadDirEntry(dh, 0, de, &lookup);
                if (err != ERROR_OBJECT_NOT_FOUND || lookup.alias_targets != 1)
                    return err;
                lookup.count_alias_targets = FALSE;
            }
        }
        ReleaseIndexKey(dh, de);
        RESET_DIRHANDLE(dh);
        err = ReadDirEntry(dh, 0, de, &lookup);
    }
    return err;
}

static BOOL IsReparseLink(const struct DirEntry *entry)
{
    return entry->reparse_tag == NTFS_REPARSE_SYMLINK || entry->reparse_tag == NTFS_REPARSE_MOUNT_POINT;
}

struct LinkLocation {
    ULONG start, suffix;
};

static LONG FindDirEntryByPath(struct DirHandle *dh, CONST_STRPTR path, ULONG pathlen, struct DirEntry *de,
                               BOOL follow_final_link, struct LinkLocation *link)
{
    CONST_STRPTR first = path;
    LONG err;
    ULONG len, i;

    D(bug("[NTFS]: %s('", __func__); RawPutChars(path, pathlen); bug("')\n"));

    // if it starts with a volume specifier (or just a :), remove it and get
    // us back to the root dir
    for (i = 0; i < pathlen; i++) {
        if (path[i] == ':') {
            D(bug("[NTFS] %s: path has volume specifier, moving to the root dir\n", __func__));

            pathlen -= (i+1);
            path = &path[i+1];

            dh->ioh.mft.mftrec_no = FILE_ROOT;
            if (dh->ioh.mft.buf)
                ReleaseDirHandle(dh);
            err = InitDirHandle(dh->ioh.data, dh, TRUE);
            if (err != 0)
                return err;

            /* If we were called with simply ":" as the name we will return
               immediately after this, so we prepare a fictional direntry for
               such a case.
               Note that we fill only fields which are actually used in our handler */
            de->no = -1;			/* WARNING! Dummy index */
            de->entrytype = ATTR_DIRECTORY;

            break;
        }
    }

    D(bug("[NTFS] %s: looking for entry '", __func__); RawPutChars(path, pathlen); bug("'\n"));

    // get back to the start of the dir
    RESET_DIRHANDLE(dh);

    /* each time around the loop we find one dir/file in the full path */
    while (pathlen > 0) {
        /* zoom forward and find the first dir separator */
        for (len = 0; (len < pathlen) && (path[len] != '/') && (path[len] != '\0'); len++)
            ;

        D(bug("[NTFS] %s: remaining path is '", __func__); RawPutChars(path, pathlen);
          bug("' (%d bytes), current chunk is '", pathlen); RawPutChars(path, (len == 0) ? 1 : len);
          bug("' (%d bytes)\n", (len == 0) ? 1 : len));

        /* if the first character is a /, then we have to go up a level */
        if (path[0] == '/') {
            /* get the parent dir, and bale if we've gone past it (i.e. we are
             * the root) */
            if ((err = GetParentDir(dh, de)) != 0)
                return err;
        }
        /* otherwise, we want to search the current directory for this name */
        else {
            if ((err = GetDirEntryByName(dh, path, len, de)) != 0)
                return err;
            if (IsReparseLink(de) && (follow_final_link || (len < pathlen && pathlen - len > 1))) {
                if (link) {
                    link->start = path - first;
                    link->suffix = link->start + len + (len < pathlen && path[len] == '/');
                }
                return ERROR_IS_SOFT_LINK;
            }
            D(bug("[NTFS] %s: #%d\n", __func__, de->no));
        }

        /* move up the buffer */
        path += len;
        pathlen -= len;

        /* a / here is either the path separator or the directory we just went
         * up. either way, we have to ignore it */
        if (pathlen > 0 && path[0] == '/') {
            path++;
            pathlen--;
        }

        if (pathlen > 0) {
            D(bug("[NTFS] %s: next part.. (%u bytes)\n", __func__, pathlen));
            /* more to do, so this entry had better be a directory */
            if (!(de->entrytype & ATTR_DIRECTORY)) {
                D(bug("[NTFS] %s: '%.*s' is not a directory, so can't go any further\n", __func__, len, path));
                return ERROR_OBJECT_WRONG_TYPE;
            }

            ReleaseIndexKey(dh, de);
            dh->ioh.mft.mftrec_no = de->entry ? de->entry->mftrec_no : FILE_ROOT;
            ReleaseDirHandle(dh);
            err = InitDirHandle(dh->ioh.data, dh, TRUE);
            if (err != 0)
                return err;
        }
    }

    /* nothing left, so we've found it */
    D(bug("[NTFS] %s: found the entry, returning it\n", __func__));
    return 0;
}

LONG GetDirEntryByPath(struct DirHandle *dh, STRPTR path, ULONG pathlen, struct DirEntry *de,
                       BOOL follow_final_link)
{
    return FindDirEntryByPath(dh, path, pathlen, de, follow_final_link, NULL);
}

#define NTFS_REPARSE_MAX_BYTES 16384u

static LONG LoadReparseData(struct DirEntry *entry, UBYTE **data, ULONG *bytes)
{
    struct NTFSMFTAttr at = {0};
    struct MFTAttr *attr = MapMFTAttrib(&at, entry->entry, AT_REPARSE_POINT);
    UQUAD size = 0;
    LONG err = ERROR_OBJECT_WRONG_TYPE;

    *data = NULL;
    if (!attr || attr->attrname_length || AROS_LE2WORD(attr->attrflags))
        goto done;
    if (attr->residentflag == ATTR_RESIDENT_FORM)
        size = AROS_LE2LONG(attr->data.resident.value_length);
    else if (!AROS_LE2QUAD(attr->data.non_resident.lowest_vcn) &&
             AROS_LE2QUAD(attr->data.non_resident.valid_size) >= AROS_LE2QUAD(attr->data.non_resident.data_size))
        size = AROS_LE2QUAD(attr->data.non_resident.data_size);
    if (size < 8 || size > NTFS_REPARSE_MAX_BYTES)
        goto done;
    *data = AllocVec((ULONG)size, MEMF_ANY);
    if (!*data) {
        err = ERROR_NO_FREE_STORE;
        goto done;
    }
    if (ReadMFTAttribData(&at, attr, *data, 0, (ULONG)size, 0)) {
        err = ERROR_UNKNOWN;
        goto done;
    }
    *bytes = size;
    err = 0;
done:
    FreeMFTAttrib(&at);
    return err;
}

static BOOL LinkSeparator(UWORD unit)
{
    return unit == '\\' || unit == '/';
}

static BOOL AppendLinkText(STRPTR buffer, ULONG size, ULONG *at, CONST_STRPTR text, ULONG length)
{
    if (*at >= size || length >= size - *at)
        return FALSE;
    memcpy(buffer + *at, text, length);
    *at += length;
    return TRUE;
}

static LONG AppendLinkComponent(const struct FSData *volume, STRPTR buffer, ULONG size, ULONG *at,
                                const UBYTE *text, ULONG units)
{
    UBYTE round_trip[2 * NTFS_MAX_NAME_UNITS];
    char *name;
    ULONG length;
    LONG err = 0;

    if (units > NTFS_MAX_NAME_UNITS)
        return ERROR_OBJECT_WRONG_TYPE;
    name = NTFSNameFromDisk(volume, text, units);
    if (!name)
        return ERROR_NO_FREE_STORE;
    length = strlen(name);
    /* Refuse lossy charset translations. A fallback character must
     * never turn a link into a reference to a different file. */
    if (strchr(name, ':') || strchr(name, '/') || strchr(name, '\\') ||
        NTFSNameToDisk(volume, (const UBYTE *)name, length, round_trip, FALSE) != units ||
        memcmp(text, round_trip, 2 * units))
        err = ERROR_OBJECT_WRONG_TYPE;
    else if (!AppendLinkText(buffer, size, at, name, length))
        err = ERROR_BUFFER_OVERFLOW;
    FreeVec(name);
    return err;
}

static LONG ResolveReparsePath(const struct DirEntry *entry, const UBYTE *data, ULONG bytes,
                               CONST_STRPTR name, ULONG prefix, ULONG suffix, STRPTR buffer,
                               ULONG size, LONG *length)
{
    const UBYTE *path, *end;
    const ULONG head = 20;
    ULONG offset, units, at = 0, depth = 0, flags;
    BOOL rooted, separator = FALSE;

    /* A junction's target needs a Windows volume mapping. Keep the
     * object visible as a link so callers do not enter its placeholder. */
    if (entry->reparse_tag != NTFS_REPARSE_SYMLINK)
        return ERROR_NOT_IMPLEMENTED;
    if (bytes < head || NTFSGet32(data) != entry->reparse_tag || NTFSGet16(data + 4) != bytes - 8)
        return ERROR_OBJECT_WRONG_TYPE;
    flags = NTFSGet32(data + 16);
    if (flags > 1)
        return ERROR_OBJECT_WRONG_TYPE;
    if (!flags)
        return ERROR_NOT_IMPLEMENTED;
    offset = NTFSGet16(data + 8);
    units = NTFSGet16(data + 10);
    if (!units || ((offset | units) & 1) || offset > bytes - head || units > bytes - head - offset)
        return ERROR_OBJECT_WRONG_TYPE;
    path = data + head + offset;
    end = path + units;

    rooted = LinkSeparator(NTFSGet16(path));
    if (rooted) {
        path += 2;
        /* UNC and NT object-manager names need a Windows namespace. */
        if ((path < end && LinkSeparator(NTFSGet16(path))) ||
            (end - path >= 6 && NTFSGet16(path) == '?' && NTFSGet16(path + 2) == '?' &&
             LinkSeparator(NTFSGet16(path + 4))))
            return ERROR_NOT_IMPLEMENTED;
        if (!AppendLinkText(buffer, size, &at, ":", 1))
            return ERROR_BUFFER_OVERFLOW;
    } else if (!AppendLinkText(buffer, size, &at, name, prefix)) {
        return ERROR_BUFFER_OVERFLOW;
    }

    while (path < end) {
        const UBYTE *component = path;
        BOOL parent;
        LONG err;

        while (path < end && !LinkSeparator(NTFSGet16(path)))
            path += 2;
        units = (path - component) / 2;
        if (path < end)
            path += 2;
        if (!units || (units == 1 && NTFSGet16(component) == '.'))
            continue;
        parent = units == 2 && NTFSGet16(component) == '.' && NTFSGet16(component + 2) == '.';
        if (rooted && parent && !depth)
            continue;
        if (separator && !AppendLinkText(buffer, size, &at, "/", 1))
            return ERROR_BUFFER_OVERFLOW;
        if (parent) {
            /* An empty DOS path component goes up one directory. */
            if (rooted)
                --depth;
            if (!AppendLinkText(buffer, size, &at, "/", 1))
                return ERROR_BUFFER_OVERFLOW;
            separator = FALSE;
        } else {
            err = AppendLinkComponent(entry->data, buffer, size, &at, component, units);
            if (err)
                return err;
            ++depth;
            separator = TRUE;
        }
    }
    if ((name[suffix] && separator && !AppendLinkText(buffer, size, &at, "/", 1)) ||
        !AppendLinkText(buffer, size, &at, name + suffix, strlen(name + suffix)))
        return ERROR_BUFFER_OVERFLOW;
    buffer[at] = 0;
    *length = at;
    return 0;
}

LONG ReadDirEntryLink(struct DirHandle *dh, CONST_STRPTR name, ULONG skip, STRPTR buffer, ULONG size, LONG *length)
{
    struct DirEntry entry = {0};
    struct LinkLocation link;
    UBYTE *data = NULL;
    ULONG bytes;
    LONG err = FindDirEntryByPath(dh, name + skip, strlen(name + skip), &entry, TRUE, &link);

    if (err == ERROR_IS_SOFT_LINK) {
        err = LoadReparseData(&entry, &data, &bytes);
        if (!err)
            err = ResolveReparsePath(&entry, data, bytes, name, skip + link.start, skip + link.suffix,
                                     buffer, size, length);
        FreeVec(data);
    } else if (!err) {
        err = ERROR_OBJECT_WRONG_TYPE;
    }
    ReleaseDirEntry(dh, &entry);
    return err;
}

LONG UpdateDirEntry(struct DirEntry *de)
{
//    struct DirHandle dh;
    LONG err = 0;
//    ULONG nwritten;

    D(bug("[NTFS] %s: writing dir entry %ld in dir starting at cluster %ld\n", __func__, de->no, de->cluster));

#if defined(NTFS_NO_METADATA_WRITES)
    err = ERROR_DISK_WRITE_PROTECTED;
#else
    InitDirHandle(glob->data, &dh, FALSE);

//    err = WriteFileChunk(&(dh.ioh), de->pos, sizeof(struct FATDirEntry), (UBYTE *) &(de->e.entry), &nwritten);
    if (err != 0) {
        D(bug("[NTFS] %s: dir entry update failed\n", __func__));
        ReleaseDirHandle(&dh);
        return err;
    }

    ReleaseDirHandle(&dh);

#endif
    return err;
}

#define fs_data glob->data

LONG FillDirEntryFIB(struct DirEntry *entry, struct FileInfoBlock *fib)
{
    struct GlobalLock info = {0};
    struct ExtFileLock view = { .gl = &info, .entry = entry, .data = entry->data };
    ULONG length;

    if (!entry->entry || !entry->entryname)
        return ERROR_OBJECT_WRONG_TYPE;
    info.size = entry->entry->size;
    info.protection = NTFSProtection(entry->entry, entry->entrytype);
    length = NTFSNamePrefix(entry->data, entry->entryname, strlen(entry->entryname), sizeof(info.name) - 1);
    memcpy(info.name, entry->entryname, length);
    return FillFIB(&view, fib);
}

LONG FillFIB (struct ExtFileLock *fl, struct FileInfoBlock *fib)
{
    struct GlobalLock *gl = (fl != NULL ? fl->gl : &fs_data->info->root_lock);
    LONG result = 0;
    int len;

    D(bug("[NTFS]: %s()\n", __func__));

    if (gl == &fs_data->info->root_lock) {
        D(bug("[NTFS] %s:\t\ttype: root directory\n", __func__));
        fib->fib_DirEntryType = ST_ROOT;
    } else if (fl->entry && IsReparseLink(fl->entry)) {
        fib->fib_DirEntryType = ST_SOFTLINK;
    } else if ((fl->entry == NULL) || (fl->entry->entrytype & ATTR_DIRECTORY)) {
        D(bug("[NTFS] %s:\t\ttype: directory\n", __func__));
        fib->fib_DirEntryType = ST_USERDIR;
    } else {
        D(bug("[NTFS] %s:\t\ttype: file\n", __func__));
        fib->fib_DirEntryType = ST_FILE;
    }

    D(bug("[NTFS] %s:\t\tsize: %llu\n", __func__, gl->size));

    /* Mark >32bit sizes so that software knows to use the 64bit packets to get the file size */
    fib->fib_Size = gl->size >= 0x7fffffff ? 0x7fffffff : gl->size;
    fib->fib_Comment[0] = 0;
    fib->fib_OwnerUID = 0;
    fib->fib_OwnerGID = 0;

    /* Warning: TODO - technically if the $data is resident it doesnt take any space (since its embeded in the mft record) */
    fib->fib_NumBlocks = gl->size / (fs_data->mft_size << SECTORSIZE_SHIFT);
    if (fib->fib_NumBlocks << SECTORSIZE_SHIFT != gl->size)
        fib->fib_NumBlocks += 1;

    fib->fib_EntryType = fib->fib_DirEntryType;

    if (fib->fib_DirEntryType == ST_ROOT)
        CopyMem(&fs_data->volume.create_time, &fib->fib_Date, sizeof(struct DateStamp));
    else {
        struct MFTAttr *attrentry;
        struct NTFSMFTAttr  *mftattr, dirattr;
        struct NTFSMFTEntry *mft;
        if (fl->entry) {
            if (!(fl->entry->entry)) {
                D(bug("[NTFS] %s:\t\tNO MFT ENTRY\n", __func__));
                return result;
            }
            mftattr = &fl->entry->entry->attr;
            mft = fl->entry->entry;
        } else {
            result = RefreshDirHandle(fl->dir);
            if (result)
                return result;
            mftattr = &dirattr;
            mft = &fl->dir->ioh.mft;
        }
        ReadDOSMetadata(mft, fib);
        D(bug("[NTFS] %s:\t\tNTFSMFTEntry @ 0x%p, NTFSMFTAttr @ 0x%p\n", __func__, mft, mftattr));

        INIT_MFTATTRIB(mftattr, mft);
        attrentry = FindMFTAttrib(mftattr, AT_STANDARD_INFORMATION);
        attrentry = (struct MFTAttr *)((IPTR)attrentry + AROS_LE2WORD(attrentry->data.resident.value_offset));

        D(bug("[NTFS] %s: nfstime     = %d\n", __func__, *((UQUAD *)(attrentry + 8))));

        NTFS2DateStamp((UBYTE *)attrentry + STDINFO_MODIFIED_TIME, &fib->fib_Date);

        D(bug("[NTFS] %s:\t Date: days %ld minutes %ld ticks %ld\n", __func__, fib->fib_Date.ds_Days, fib->fib_Date.ds_Minute, fib->fib_Date.ds_Tick));
    }

    len = NTFSNamePrefix(fs_data, gl->name, strlen(gl->name), sizeof(fib->fib_FileName) - 2);
    fib->fib_FileName[0] = len;
    memcpy(fib->fib_FileName + 1, gl->name, len);
    fib->fib_FileName[len + 1] = '\0';
    D(bug("[NTFS] %s:\t\tname (len %ld) %s\n", __func__, len, fib->fib_FileName + 1));

    fib->fib_Protection = gl->protection;

    return result;
}
