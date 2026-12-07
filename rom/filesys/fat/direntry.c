/*
 * fat-handler - FAT12/16/32 filesystem handler
 *
 * Copyright (C) 2007-2020 The AROS Development Team
 * Copyright (C) 2006 Marek Szyprowski
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the same terms as AROS itself.
 *
 * $Id$
 */
 
#include <proto/exec.h>
#include <proto/utility.h>
#include <proto/dos.h>

#include <aros/macros.h>
#include <exec/types.h>
#include <dos/dos.h>

#include <string.h>

#include "cache.h"

#include "fat_fs.h"
#include "fat_protos.h"

#define DEBUG DEBUG_DIRENTRY
#include "debug.h"

void InitDirHandle(struct FSSuper *sb, ULONG cluster, struct DirHandle *dh,
    BOOL reuse, struct Globals *glob)
{
    /* 'dh' may or may not be initialised when this is called. if it is, then
     * it probably has a valid cache block that we need to free, but we
     * wouldn't know. we test the superblock pointer to figure out if it's
     * valid or not */
    if (reuse && (dh->ioh.sb == sb))
    {
        D(bug("[fat] reusing directory handle\n"));
        if (dh->ioh.block != NULL)
        {
            Cache_FreeBlock(sb->cache, dh->ioh.block);
            dh->ioh.block = NULL;
        }
    }
    else
    {
        dh->ioh.sb = sb;
        dh->ioh.block = NULL;
    }

    if (cluster == 0)
    {
        dh->ioh.first_cluster = sb->rootdir_cluster;
        dh->ioh.first_sector = sb->rootdir_sector;
    }
    else
    {
        dh->ioh.first_cluster = cluster;
        dh->ioh.first_sector = 0;
    }

    RESET_DIRHANDLE(dh);
    dh->ioh.cur_sector = dh->ioh.first_sector;
    dh->ioh.sector_offset = 0;

    D(bug("[fat] initialised dir handle, first cluster is %ld,"
        " first sector is %ld\n", dh->ioh.first_cluster,
        dh->ioh.first_sector));
}

LONG ReleaseDirHandle(struct DirHandle *dh, struct Globals *glob)
{
    D(bug("[fat] releasing dir handle (cluster %ld)\n",
        dh->ioh.first_cluster));
    RESET_DIRHANDLE(dh);

    return 0;
}

LONG GetDirEntry(struct DirHandle *dh, ULONG index, struct DirEntry *de,
    struct Globals *glob)
{
    LONG err = 0;
    ULONG nread;

    D(bug("[fat] looking for dir entry %ld in dir starting at cluster %ld\n",
        index, dh->ioh.first_cluster));

    /* FAT dirs are limited to 2^16 entries */
    if (index >= 0x10000)
    {
        D(bug("[fat] request for out-of-range index, returning not found\n"));
        return ERROR_OBJECT_NOT_FOUND;
    }

    /* Set up the return object */
    de->sb = dh->ioh.sb;
    de->cluster = dh->ioh.first_cluster;
    de->index = index;
    de->pos = index * sizeof(struct FATDirEntry);

    /* Get the data directly into the entry */
    err = ReadFileChunk(&(dh->ioh), de->pos, sizeof(struct FATDirEntry),
        (UBYTE *) &(de->e.entry), &nread);
    if (err != 0)
    {
        D(bug("[fat] dir entry lookup failed\n"));
        return err;
    }

    /* Remember where we are for GetNextDirEntry() */
    dh->cur_index = index;

    /* Done! */
    return 0;
}

LONG GetNextDirEntry(struct DirHandle *dh, struct DirEntry *de,
    struct Globals *glob)
{
    LONG err;

    D(bug("[fat] looking for next entry after index %ld\n", dh->cur_index));

    /* 'cur_index' defaults to -1, so this will do the right thing even on a
     * fresh dirhandle */
    while ((err = GetDirEntry(dh, dh->cur_index + 1, de, glob)) == 0)
    {
        /* End of directory, there is no next entry */
        if (de->e.entry.name[0] == 0x00)
        {
            D(bug("[fat] entry %ld is end-of-directory marker, we're done\n",
                dh->cur_index));
            RESET_DIRHANDLE(dh);
            return ERROR_OBJECT_NOT_FOUND;
        }

        /* Skip unused entries */
        if (de->e.entry.name[0] == 0xe5)
        {
            D(bug("[fat] entry %ld is empty, skipping it\n", dh->cur_index));
            continue;
        }

        /* This flag will be set for both volume name entries and long
         * filename entries. Either way we want to skip them */
        if (de->e.entry.attr & ATTR_VOLUME_ID)
        {
            D(bug("[fat] entry %ld is a volume name or long filename,"
                " skipping it\n", dh->cur_index));
            continue;
        }

        /* Ignore the . and .. entries */
        if (de->e.entry.name[0] == '.' && ((de->index == 0
            && strncmp((char *)de->e.entry.name, ".          ",
                FAT_MAX_SHORT_NAME) == 0)
            || (de->index == 1
            && strncmp((char *)de->e.entry.name, "..         ",
                FAT_MAX_SHORT_NAME) == 0)))
        {
            D(bug("[fat] skipping . or .. entry\n"));
            continue;
        }

        D(bug("[fat] returning entry %ld\n", dh->cur_index));

        return 0;
    }

    return err;
}

LONG GetParentDir(struct DirHandle *dh, struct DirEntry *de,
    struct Globals *glob)
{
    LONG err = 0;
    ULONG cluster;

    D(bug("[fat] getting parent for directory at cluster %ld\n",
        dh->ioh.first_cluster));

    /* If we're already at the root, then we can't go any further */
    if (dh->ioh.first_cluster == dh->ioh.sb->rootdir_cluster)
    {
        D(bug("[fat] trying to go up past the root, so entry not found\n"));
        return ERROR_OBJECT_NOT_FOUND;
    }

    /* Otherwise, the next cluster is held in the '..' entry, which is
     * entry #1 */
    GetDirEntry(dh, 1, de, glob);

    /* Make sure it's actually the parent dir entry */
    if (((de->e.entry.attr & ATTR_DIRECTORY) == 0) ||
        strncmp((char *)de->e.entry.name, "..         ", FAT_MAX_SHORT_NAME)
        != 0)
    {
        D(bug("[fat] entry index 1 does not have name '..', can't go up\n"));
        D(bug("[fat] actual name: '%.*s', attrs: 0x%x\n", FAT_MAX_SHORT_NAME,
            de->e.entry.name, de->e.entry.attr));
        return ERROR_OBJECT_NOT_FOUND;
    }

    /* Take us up */
    InitDirHandle(dh->ioh.sb, FIRST_FILE_CLUSTER(de), dh, TRUE, glob);

    /* Get handle on grandparent dir so we can find entry with parent's
     * name */
    if (dh->ioh.first_cluster != dh->ioh.sb->rootdir_cluster)
    {
        D(bug("[fat] getting grandparent, first cluster is %ld,"
            " root cluster is %ld\n", dh->ioh.first_cluster,
            dh->ioh.sb->rootdir_cluster));
        cluster = dh->ioh.first_cluster;
        GetDirEntry(dh, 1, de, glob);
        InitDirHandle(dh->ioh.sb, FIRST_FILE_CLUSTER(de), dh, TRUE, glob);

        err = GetDirEntryByCluster(dh, cluster, de, glob);
    }

    return err;
}

LONG GetDirEntryByCluster(struct DirHandle *dh, ULONG cluster,
    struct DirEntry *de, struct Globals *glob)
{
    LONG err;

    D(bug("[fat] looking for dir entry with first cluster %lu\n", cluster));

    /* Start at the start */
    RESET_DIRHANDLE(dh);

    /* Compare decoded cluster numbers, since the entry stores little-endian
     * halves even when the host is big-endian. */
    while ((err = GetNextDirEntry(dh, de, glob)) == 0)
    {
        if (FIRST_FILE_CLUSTER(de) == cluster)
        {
            D(bug("[fat] matched starting cluster at entry %ld, returning\n",
                dh->cur_index));
            return 0;
        }
    }

    D(bug("[fat] dir entry with first cluster %lu not found\n", cluster));
    return err;
}

LONG GetDirEntryByName(struct DirHandle *dh, STRPTR name, ULONG namelen,
    struct DirEntry *de, struct Globals *glob)
{
    UBYTE buf[256];
    ULONG buflen;
    LONG err;
    struct DirHandle lfn_dh;

    D(bug("[fat] looking for dir entry with name '%s'\n", name));

    /* Start at the start */
    RESET_DIRHANDLE(dh);

    /* One handle for all long names: it stays near the scan position, so
     * the lookup does not walk the cluster chain once per entry */
    InitDirHandle(dh->ioh.sb, dh->ioh.first_cluster, &lfn_dh, FALSE, glob);

    /* Loop through the entries until we find a match */
    while ((err = GetNextDirEntry(dh, de, glob)) == 0)
    {
        /* Compare with the short name first, since we already have it */
        GetDirEntryShortName(de, buf, &buflen, glob);
        if (namelen == buflen
            && strnicmp((char *)name, (char *)buf, buflen) == 0)
        {
            D(bug("[fat] matched short name '%s' at entry %ld, returning\n",
                buf, dh->cur_index));
            ReleaseDirHandle(&lfn_dh, glob);
            return 0;
        }

        /* No match, extract the long name and compare with that instead */
        err = GetDirEntryLongNameFrom(&lfn_dh, de, buf, &buflen);
        if (err != 0 && err != ERROR_OBJECT_NOT_FOUND)
        {
            ReleaseDirHandle(&lfn_dh, glob);
            return err;
        }
        if (err == 0 && namelen == buflen
            && strnicmp((char *)name, (char *)buf, buflen) == 0)
        {
            D(bug("[fat] matched long name '%s' at entry %ld, returning\n",
                buf, dh->cur_index));
            ReleaseDirHandle(&lfn_dh, glob);
            return 0;
        }
    }

    ReleaseDirHandle(&lfn_dh, glob);
    return err;
}

LONG GetDirEntryByPath(struct DirHandle *dh, STRPTR path, ULONG pathlen,
    struct DirEntry *de, struct Globals *glob)
{
    LONG err;
    ULONG len, i;

    D(
        bug("[fat] looking for entry with path '");
        RawPutChars(path, pathlen);
        bug("' from dir at cluster %ld\n", dh->ioh.first_cluster);
    )

    /* Get back to the start of the dir */
    RESET_DIRHANDLE(dh);

    /* If it starts with a volume specifier (or just a :), remove it and get
     * us back to the root dir */
    for (i = 0; i < pathlen; i++)
        if (path[i] == ':')
        {
            D(bug(
                "[fat] path has volume specifier, moving to the root dir\n"));

            pathlen -= (i + 1);
            path = &path[i + 1];

            InitDirHandle(dh->ioh.sb, 0, dh, TRUE, glob);

            /* If we were called with simply ":" as the name we will return
               immediately after this, so we prepare a fictional direntry for
               such a case. Note that we fill only fields which are actually
               used in our handler */
            de->cluster = 0;
            de->index = -1;     /* WARNING! Dummy index */
            de->e.entry.attr = ATTR_DIRECTORY;
            de->e.entry.first_cluster_hi = 0;
            de->e.entry.first_cluster_lo = 0;

            break;
        }

    D(
        bug("[fat] now looking for entry with path '");
        RawPutChars(path, pathlen);
        bug("' from dir at cluster %ld\n", dh->ioh.first_cluster);
    )

    /* Each time around the loop we find one dir/file in the full path */
    while (pathlen > 0)
    {

        /* Zoom forward and find the first dir separator */
        for (len = 0; len < pathlen && path[len] != '/'; len++);

        D(
            bug("[fat] remaining path is '");
            RawPutChars(path, pathlen);
            bug("' (%d bytes), current chunk is '", pathlen);
            RawPutChars(path, len); bug("' (%d bytes)\n", len);
        )

        /* If the first character is a '/', then we have to go up a level */
        if (len == 0)
        {
            /* Get the parent dir, and bale if we've gone past it (i.e. we are
             * the root) */
            if ((err = GetParentDir(dh, de, glob)) != 0)
                return err;
        }

        /* Otherwise, we want to search the current directory for this name */
        else
        {
            if ((err = GetDirEntryByName(dh, path, len, de, glob)) != 0)
                return err;
        }

        /* Move up the buffer */
        path += len;
        pathlen -= len;

        /* A '/' here is either the path separator or the directory we just
         * went up. Either way, we have to ignore it */
        if (pathlen > 0 && path[0] == '/')
        {
            path++;
            pathlen--;
        }

        if (pathlen > 0)
        {
            /* More to do, so this entry had better be a directory */
            if (!(de->e.entry.attr & ATTR_DIRECTORY))
            {
                D(bug("[fat] '%.*s' is not a directory,"
                    " so can't go any further\n", len, path));
                return ERROR_OBJECT_WRONG_TYPE;
            }

            InitDirHandle(dh->ioh.sb, FIRST_FILE_CLUSTER(de), dh, TRUE,
                glob);
        }
    }

    /* Nothing left, so we've found it */
    D(bug("[fat] found the entry, returning it\n"));
    return 0;
}

LONG UpdateDirEntry(struct DirEntry *de, struct Globals *glob)
{
    struct DirHandle dh;
    LONG err = 0;
    ULONG nwritten;

    D(bug("[fat] writing dir entry %ld in dir starting at cluster %ld\n",
        de->index, de->cluster));

    InitDirHandle(glob->sb, de->cluster, &dh, FALSE, glob);

    err =
        WriteFileChunk(&(dh.ioh), de->pos, sizeof(struct FATDirEntry),
        (UBYTE *) &(de->e.entry), &nwritten);
    if (err != 0)
    {
        D(bug("[fat] dir entry update failed\n"));
        ReleaseDirHandle(&dh, glob);
        return err;
    }

    ReleaseDirHandle(&dh, glob);

    return 0;
}

LONG AllocDirEntry(struct DirHandle *dh, ULONG gap, struct DirEntry *de,
    struct Globals *glob)
{
    ULONG nwant;
    LONG err;
    ULONG nfound;
    BOOL clusteradded = FALSE;

    /* Find out how many entries we need */
    nwant = gap + 1;

    D(bug("[fat] need to find room for %ld contiguous entries\n", nwant));

    /* Get back to the start of the dir */
    RESET_DIRHANDLE(dh);

    /* Search the directory until we find a large enough gap */
    nfound = 0;
    de->index = -1;
    while (nfound < nwant)
    {
        ULONG next = de->index + 1;

        err = GetDirEntry(dh, next, de, glob);

        if (err == ERROR_OBJECT_NOT_FOUND)
        {
            /* We ran off the end. A FAT12/16 root cannot grow, and no
             * directory goes past 2^16 entries (GetDirEntry() does not set
             * de->index for those). Any other directory was exactly full
             * without an end marker, which is valid: write the marker at
             * the first missing entry, which adds a cluster, and carry on
             * as if it had been there. */
            if (dh->ioh.first_cluster == 0 || next >= 0x10000)
            {
                D(bug("[fat] ran off the end of the directory, no space left\n"));
                return ERROR_NO_FREE_STORE;
            }
            D(bug("[fat] directory full without an end marker,"
                " adding one at entry %ld\n", next));
            SetMem(&de->e.entry, 0, sizeof(struct FATDirEntry));
            if ((err = UpdateDirEntry(de, glob)) != 0)
                return err;
            clusteradded = TRUE;
        }

        /* Return any other error direct */
        else if (err != 0)
            return err;

        /* If it's unused, make a note */
        if (de->e.entry.name[0] == 0xe5)
        {
            nfound++;
            continue;
        }

        /* If we hit end-of-directory, then we can shortcut it */
        if (de->e.entry.name[0] == 0x00)
        {
            ULONG last;

            if (de->index + nwant >= 0x10000)
            {
                D(bug("[fat] hit end-of-directory marker,"
                    " but there's not enough room left after it\n"));
                return ERROR_NO_FREE_STORE;
            }

            D(bug("[fat] found end-of-directory marker,"
                " making space after it\n"));

            last = de->index + nwant;
            do
            {
                err = GetDirEntry(dh, de->index + 1, de, glob);
                if (err == ERROR_OBJECT_NOT_FOUND)
                {
                    /* FAT12/16 roots cannot grow. An exactly full root
                     * needs no end marker beyond its last entry. */
                    if (dh->ioh.first_cluster == 0)
                    {
                        if (de->index == last)
                            break;
                        return ERROR_NO_FREE_STORE;
                    }
                    clusteradded = TRUE;
                }
                else if (err != 0)
                    return err;
                de->e.entry.name[0] = 0x00;
                if ((err = UpdateDirEntry(de, glob)) != 0)
                    return err;
            }
            while (de->index != last);

            D(bug("[fat] new end-of-directory is entry %ld\n", de->index));

            /* Clear all remaining entries in any new cluster added */
            if (clusteradded)
            {
                while ((err = GetDirEntry(dh, de->index + 1, de, glob)) == 0)
                {
                    SetMem(&de->e.entry, 0, sizeof(struct FATDirEntry));
                    if ((err = UpdateDirEntry(de, glob)) != 0)
                        return err;
                }
                if (err != ERROR_OBJECT_NOT_FOUND)
                    return err;
            }

            /* Get the previous entry; this is the base (short name) entry */
            if ((err = GetDirEntry(dh, last - 1, de, glob)) != 0)
                return err;

            break;
        }

        /* Anything else is an in-use entry, so reset our count */
        nfound = 0;
    }

    D(bug("[fat] found a gap, base (short name) entry is %ld\n",
        de->index));
    return 0;
}

LONG CreateDirEntry(struct DirHandle *dh, STRPTR name, ULONG namelen,
    UBYTE attr, ULONG cluster, struct DirEntry *de, struct Globals *glob)
{
    ULONG gap, original_len = namelen;
    LONG err;

    D(
        bug("[fat] creating dir entry (name '");
        RawPutChars(name, namelen);
        bug("' attr 0x%02x cluster %ld)\n", attr, cluster);
    )

    /* Use the same spelling for collision checks and the on-disk name.
     * Keep normal lookups exact, including names written by other systems. */
    if ((err = NormalizeDirEntryName(&name, &namelen)) != 0)
        return err;
    if (namelen != original_len)
    {
        err = GetDirEntryByName(dh, name, namelen, de, glob);
        if (err == 0)
            return ERROR_OBJECT_EXISTS;
        if (err != ERROR_OBJECT_NOT_FOUND)
            return err;
    }

    /* Find out how many extra entries we need for the long name */
    gap = NumLongNameEntries(name, namelen);

    /* Search for a suitable unused entry */
    err = AllocDirEntry(dh, gap, de, glob);
    if (err != 0)
        return err;

    /* Build the entry */
    FillDirEntry(de, attr, cluster, glob);

    if ((err = SetDirEntryName(de, name, namelen)) != 0)
        return err;

    if ((err = UpdateDirEntry(de, glob)) != 0)
    {
        D(bug(
            "[fat] couldn't update base directory entry, creation failed\n"));
        DeleteDirEntry(de, glob);
        return err;
    }

    D(bug("[fat] created dir entry %ld\n", de->index));

    return 0;
}

void FillDirEntry(struct DirEntry *de, UBYTE attr, ULONG cluster,
    struct Globals *glob)
{
    struct DateStamp ds;
    UWORD cdate, ctime;

    de->e.entry.attr = attr;
    de->e.entry.nt_res = 0;

    DateStamp(&ds);
    cdate = de->e.entry.create_date;
    ctime = de->e.entry.create_time;
    ConvertDOSDate(&ds, &cdate,
        &ctime, glob);
    de->e.entry.create_date = cdate;
    de->e.entry.create_time = ctime;

    de->e.entry.write_date = cdate;
    de->e.entry.write_time = ctime;
    de->e.entry.last_access_date = cdate;
    de->e.entry.create_time_tenth = ds.ds_Tick % (TICKS_PER_SECOND * 2)
        / (TICKS_PER_SECOND / 10);

    de->e.entry.first_cluster_lo = AROS_WORD2LE(cluster & 0xffff);
    de->e.entry.first_cluster_hi = AROS_WORD2LE(cluster >> 16);

    de->e.entry.file_size = 0;
}

LONG DeleteDirEntry(struct DirEntry *de, struct Globals *glob)
{
    struct DirHandle dh;
    struct DirEntry short_entry = *de;
    UBYTE checksum;
    ULONG order = 1;
    LONG err = 0;

    InitDirHandle(glob->sb, de->cluster, &dh, FALSE, glob);
    CALC_SHORT_NAME_CHECKSUM(de->e.entry.name, checksum);
    /* Leave the data-owning short entry present if long-name cleanup fails. */
    while (de->index != 0)
    {
        err = GetDirEntry(&dh, de->index - 1, de, glob);
        if (err != 0)
            break;
        if ((de->e.entry.attr & ATTR_LONG_NAME_MASK) != ATTR_LONG_NAME ||
            (de->e.long_entry.order & ~0x40) != order ||
            de->e.long_entry.checksum != checksum)
            break;
        de->e.entry.name[0] = 0xe5;
        err = UpdateDirEntry(de, glob);
        if (err != 0)
            break;
        order++;
    }
    if (err == 0)
    {
        short_entry.e.entry.name[0] = 0xe5;
        err = UpdateDirEntry(&short_entry, glob);
    }
    *de = short_entry;
    ReleaseDirHandle(&dh, glob);
    return err;
}

static void fill_fib_common(struct Globals *glob, struct FileInfoBlock *fib,
    LONG entry_type, ULONG attr, ULONG size, const UBYTE *name, ULONG name_len,
    const struct DateStamp *date, const UBYTE *shortname, ULONG short_len)
{
    struct FSSuper *sb = glob->sb;
    int copylen;

    fib->fib_DirEntryType = entry_type;
    fib->fib_Size = size;
    fib->fib_NumBlocks = ((size + (sb->clustersize - 1))
        >> sb->clustersize_bits) << sb->cluster_sectors_bits;
    fib->fib_EntryType = entry_type;
    fib->fib_DiskKey = 0xfffffffflu;

    CopyMem((APTR)date, &fib->fib_Date, sizeof(struct DateStamp));

    copylen = name_len <= 106 ? (int)name_len : 106;
    fib->fib_FileName[0] = (UBYTE)copylen;
    CopyMem((APTR)name, &fib->fib_FileName[1], copylen);
    fib->fib_FileName[copylen + 1] = '\0';
    D(bug("\t\tname (len %ld) %s\n", (long)copylen, fib->fib_FileName + 1));

    fib->fib_Protection = 0;
    if (attr & ATTR_READ_ONLY)
        fib->fib_Protection |= (FIBF_DELETE | FIBF_WRITE);
    if (attr & ATTR_ARCHIVE)
        fib->fib_Protection |= FIBF_ARCHIVE;

    fib->fib_Comment[0] = 0;
#if DEBUG_NAMES
    if (shortname != NULL)
    {
        copylen = short_len <= 78 ? (int)short_len : 78;
        fib->fib_Comment[0] = (UBYTE)copylen;
        CopyMem((APTR)shortname, &fib->fib_Comment[1], copylen);
        fib->fib_Comment[copylen + 1] = '\0';
    }
#else
    (void)shortname;
    (void)short_len;
#endif
}

LONG FillFIB(struct ExtFileLock *fl, struct FileInfoBlock *fib,
    struct Globals *glob)
{
    struct FSSuper *sb = glob->sb;
    struct GlobalLock *gl = (fl != NULL ? fl->gl : &sb->info->root_lock);
    struct DateStamp date;
    LONG entry_type;
    const UBYTE *shortname = NULL;
    ULONG short_len = 0;

    D(bug("\tFilling FIB data.\n"));
    memset(&date, 0, sizeof(date));

    if (gl == &sb->info->root_lock)
    {
        D(bug("\t\ttype: root directory\n"));
        entry_type = ST_ROOT;
        CopyMem(&sb->volume.create_time, &date, sizeof(struct DateStamp));
    }
    else
    {
        struct DirHandle dh;
        struct DirEntry de;

        entry_type = (gl->attr & ATTR_DIRECTORY) ? ST_USERDIR : ST_FILE;
        D(bug("\t\ttype: %s\n",
            entry_type == ST_USERDIR ? "directory" : "file"));

        InitDirHandle(sb, gl->dir_cluster, &dh, FALSE, glob);
        if (GetDirEntry(&dh, gl->dir_entry, &de, glob) == 0)
            ConvertFATDate(de.e.entry.write_date, de.e.entry.write_time,
                &date, glob);
        ReleaseDirHandle(&dh, glob);
    }

    D(bug("\t\tsize: %ld\n", gl->size));
#if DEBUG_NAMES
    shortname = &gl->shortname[1];
    short_len = gl->shortname[0];
#endif
    fill_fib_common(glob, fib, entry_type, gl->attr, gl->size,
        &gl->name[1], gl->name[0], &date, shortname, short_len);

    return 0;
}

LONG FillFIBFromDirEntry(struct DirEntry *de, struct FileInfoBlock *fib,
    struct Globals *glob)
{
    UBYTE name[FAT_MAX_LONG_FILENAME + 2];
    struct DateStamp date;
    ULONG size = AROS_LE2LONG(de->e.entry.file_size);
    ULONG attr = de->e.entry.attr;
    ULONG len = 0;
    const UBYTE *shortname = NULL;
    ULONG short_len = 0;
#if DEBUG_NAMES
    UBYTE shortbuf[FAT_MAX_SHORT_NAME + 2];
#endif

    D(bug("\tFilling FIB data from dir entry.\n"));

    ConvertFATDate(de->e.entry.write_date, de->e.entry.write_time,
        &date, glob);
    GetDirEntryShortName(de, (STRPTR)&name[1], &len, glob);
#if DEBUG_NAMES
    CopyMem(&name[1], &shortbuf[1], len);
    shortname = &shortbuf[1];
    short_len = len;
#endif
    GetDirEntryLongName(de, (STRPTR)&name[1], &len);

    fill_fib_common(glob, fib,
        (attr & ATTR_DIRECTORY) ? ST_USERDIR : ST_FILE,
        attr, size, &name[1], len, &date, shortname, short_len);

    return 0;
}
