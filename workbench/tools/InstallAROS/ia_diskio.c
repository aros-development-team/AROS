/*
    Copyright (C) 2018-2023, The AROS Development Team. All rights reserved.
*/

#define INTUITION_NO_INLINE_STDARG

#include <aros/debug.h>

#include <libraries/mui.h>

#include <dos/dos.h>
#include <exec/types.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <clib/alib_protos.h>

#include <intuition/gadgetclass.h>
#include <intuition/icclass.h>
#include <gadgets/colorwheel.h>

#include <libraries/asl.h>
#include <libraries/expansionbase.h>

#include <devices/trackdisk.h>
#include <devices/scsidisk.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/dos.h>
#include <proto/partition.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <proto/utility.h>

#include "ia_locale.h"
#include "ia_install.h"
#include "ia_stage.h"
#include "ia_stage_intern.h"
#include "ia_option.h"
#include "ia_bootloader.h"
#include <dos/filesystemids.h>
#include "../../fs/ntfs/ntfs_format.h"
#include "ia_diskio.h"
#include "ia_log.h"

extern struct ExpansionBase *ExpansionBase;

extern Object *optObjCycleSysUnits;
extern Object *optObjCycleWorkUnits;

extern Object *optObjCheckSysSize;
extern Object *optObjCheckSizeWork;
extern Object *sys_size;
extern Object *work_size;

ULONG AskRetry(Class * CLASS, Object * self, CONST_STRPTR message, CONST_STRPTR file, CONST_STRPTR opt1,
    CONST_STRPTR opt2, CONST_STRPTR opt3);

char * GetDevNameForVolume(char *volumeName)
{
    struct DosList *dl;
    char *devName = NULL;

    /* Get the work drives device name */
    dl = LockDosList(LDF_VOLUMES | LDF_READ);
    dl = FindDosEntry(dl, volumeName, LDF_VOLUMES | LDF_READ);
    UnLockDosList(LDF_VOLUMES | LDF_READ);

    if (dl != NULL)
    {
        APTR voltask = dl->dol_Task;
        D(bug("[InstallAROS:IO] %s: dosentry for '%s' @ %p\n", __func__, volumeName, dl));
        dl = LockDosList(LDF_DEVICES|LDF_READ);
        if (dl) {
            while((dl = NextDosEntry(dl, LDF_DEVICES)))
            {
                if (dl->dol_Task == voltask)
                {
                    struct FileSysStartupMsg *fsstartup = (struct FileSysStartupMsg *)BADDR(dl->dol_misc.dol_handler.dol_Startup);
                    D(bug("[InstallAROS:IO] %s:     device entry '%s' @ %p\n", __func__, AROS_BSTR_ADDR(dl->dol_Name), dl));
                    devName = AROS_BSTR_ADDR(dl->dol_Name);
                    D(bug("[InstallAROS:IO] %s:     devName '%s'\n", __func__, devName));
                }
            }
            UnLockDosList(LDF_VOLUMES|LDF_READ);
        }
    }
    return devName;
}

BOOL GetVolumeForDevName(char *devName, char *buffer)
{
    BPTR tmpLock;
    BOOL retVal = FALSE;

    if ((tmpLock = Lock(devName, SHARED_LOCK)) != BNULL)
    {
        if (NameFromLock(tmpLock, buffer, 100))
        {
            D(bug("[InstallAROS:IO] %s: '%s' = '%s'\n", __func__, devName, buffer));
            retVal = TRUE;
        }
        UnLock(tmpLock);
    }
    return retVal;
}

/* Return the unit number of the drive that's likely to be the first in the
 * system, or zero if none found */
ULONG GuessFirstHD(CONST_STRPTR device)
{
    struct PartitionHandle *ph;
    ULONG i;
    BOOL found = FALSE;

    for (i = 0; i < 8 && !found; i++)
    {
        ph = OpenRootPartition(device, i);
        if (ph != NULL)
        {
            found = TRUE;
            CloseRootPartition(ph);
        }
    }
    if (!found)
        i = 1;

    return i - 1;
}

/* Return TRUE if we suspect a floppy disk */
BOOL myCheckFloppy(struct DosEnvec * DriveEnv)
{
    switch (DriveEnv->de_HighCyl)
    {
    case 79:
        /* Standard Floppy size
           for PC floppies, DD = 9, HD = 18
           for Amiga floppies, DD = 11, HD = 22
         */
        if ((DriveEnv->de_BlocksPerTrack == 18) ||
            (DriveEnv->de_BlocksPerTrack == 9) ||
            (DriveEnv->de_BlocksPerTrack == 22) ||
            (DriveEnv->de_BlocksPerTrack == 11))
            return TRUE;

        break;
    case 2890:
        /* Standard Zip (95Mb) */
        if ((DriveEnv->de_BlocksPerTrack == 60) ||
            (DriveEnv->de_BlocksPerTrack == 68))
            return TRUE;
    case 196601:
    case 196607:
        /* Standard Zip & LS120 sizes */
        if (DriveEnv->de_BlocksPerTrack == 1)
            return TRUE;
    default:
        break;
    }
    /* OK - shouldn't be a floppy... */
    return FALSE;
}

char *CheckPartition(struct PartitionHandle *part, char **name)
{
    struct PartitionType *type = NULL;
    struct PartitionType pttype;
    char *success = NULL;

    D(bug("[InstallAROS:IO] %s: checking PARTITION\n", __func__));

    *name = AllocVec(100, MEMF_CLEAR | MEMF_PUBLIC);

    GetPartitionAttrsTags
        (part,
        PT_NAME, (IPTR)*name, PT_TYPE, (IPTR) & pttype, TAG_DONE);

    type = &pttype;
    D(bug("[InstallAROS:IO] %s: Type Len = %u\n", __func__, type->id_len));
    if (type->id_len == 4)
    {
        D(bug("[InstallAROS:IO] %s: Found RDB Partition!\n", __func__));
        D(bug("[InstallAROS:IO] %s: type '%c%c%c%c'\n", __func__, type->id[0], type->id[1], type->id[2], type->id[3]));
        if ((type->id[0] == 68) && (type->id[1] == 79)
            && (type->id[2] == 83))
        {
            D(bug("[InstallAROS:IO] %s: Found AFFS Partition! '%s'\n", __func__, *name));
            success = *name;
        }
        else if ((type->id[0] == 83) && (type->id[1] == 70)
            && (type->id[2] == 83))
        {
            D(bug("[InstallAROS:IO] %s: Found SFS Partition! '%s'\n", __func__, *name));
            success = *name;
        }
        else if (!memcmp(type->id, "NTF\1", 4))
        {
            success = *name;
        }
    }
    else if (type->id_len == 3)
    {
        D(bug("[InstallAROS:IO] %s: type '%c%c%c'\n", __func__, type->id[0], type->id[1], type->id[2]));
    }
    else if (type->id_len == 2)
    {
        D(bug("[InstallAROS:IO] %s: type '%c%c'\n", __func__, type->id[0], type->id[1]));
    }
    return  success;
}

/* Returns the first AROS-supported filesystem's name */
char *FindPartition(struct PartitionHandle *root)
{
    struct PartitionHandle *partition = NULL;
    char *success = NULL;
    char *name = NULL;

    D(bug("[InstallAROS:IO] %s()\n", __func__));
    
    if (root->table)
    {
        ForeachNode(&root->table->list, partition)
        {
            D(bug("[InstallAROS:IO] %s: checking part\n", __func__));

            if (OpenPartitionTable(partition) == 0)
            {
                D(bug("[InstallAROS:IO] %s: checking Child Parts... \n", __func__));
                success = FindPartition(partition);
                ClosePartitionTable(partition);
                D(bug("[InstallAROS:IO] %s: Children Done...\n", __func__));
            }
            else
            {
                success = CheckPartition(partition, &name);
            }
            if (success != NULL)
            {
                D(bug("[InstallAROS:IO] %s: Found '%s'\n", __func__, success));
                break;
            }
        }
    }
    else
    {
        success = CheckPartition(root, &name);
    }

    D(bug("[InstallAROS:IO] %s: Scan finished\n", __func__));

    if ((!success) && (name))
        FreeVec(name);

    D(bug("[InstallAROS:IO] %s: returning %p\n", __func__, success));

    return success;
}

struct FileSysStartupMsg *getDiskFSSM(CONST_STRPTR path)
{
    struct DosList *dl;
    struct DeviceNode *dn;
    TEXT dname[32];
    UBYTE i;

    D(bug("[InstallAROS:IO] %s('%s')\n", __func__, path));

    for (i = 0; (path[i]) && (path[i] != ':'); i++)
        dname[i] = path[i];
    if (path[i] == ':')
    {
        dname[i] = 0;
        dl = LockDosList(LDF_READ);
        if (dl)
        {
            dn = (struct DeviceNode *)FindDosEntry(dl, dname, LDF_DEVICES);
            UnLockDosList(LDF_READ);
            if (dn)
            {
                if (IsFileSystem(dname))
                {
                    return (struct FileSysStartupMsg *)BADDR(dn->
                        dn_Startup);
                }
                else
                    printf(_(MSG_NOTFILESYSTEM), dname);
            }
        }
    }
    else
        printf(_(MSG_NOTDEVICE), path);
    return NULL;
}

/* Find the size of the partition behind DOS device devname ("DH0" or
   "DH0:") and the largest partition its filesystem supports, both in bytes.
   *maxBytes is 0 for a filesystem InstallAROS does not format. Returns FALSE
   if devname is not a mounted disk device. */
BOOL GetPartitionLimit(CONST_STRPTR devname, UQUAD *sizeBytes, UQUAD *maxBytes,
    CONST_STRPTR *fsname, ULONG *type)
{
    struct DosList *dl;
    struct DeviceNode *dn;
    struct FileSysStartupMsg *fssm;
    struct DosEnvec *de;
    TEXT dname[32];
    BOOL found = FALSE;
    UWORD i;

    for (i = 0; devname[i] && devname[i] != ':' && i < sizeof(dname) - 1; i++)
        dname[i] = devname[i];
    dname[i] = '\0';
    if (i == 0)
        return FALSE;

    dl = LockDosList(LDF_DEVICES | LDF_READ);
    dn = (struct DeviceNode *)FindDosEntry(dl, dname, LDF_DEVICES);
    fssm = dn ? BADDR(dn->dn_Startup) : NULL;
    if (fssm && TypeOfMem(fssm) && TypeOfMem(BADDR(fssm->fssm_Environ)))
    {
        ULONG dostype;

        de = BADDR(fssm->fssm_Environ);
        *sizeBytes = ((UQUAD)de->de_HighCyl - de->de_LowCyl + 1)
            * de->de_Surfaces * de->de_BlocksPerTrack * de->de_SizeBlock * 4;
        dostype = de->de_TableSize >= DE_DOSTYPE ? de->de_DosType : 0;
        if (type)
            *type = dostype;
        *maxBytes = 0;
        *fsname = NULL;
        if ((dostype & 0xffffff00) == 0x444f5300 && (dostype & 0xff) <= 7)
        {
            *maxBytes = (UQUAD)MAX_FFS_SIZE << 20;
            *fsname = "FFS";
        }
        else if (dostype == 0x53465300 || dostype == 0x53465302)
        {
            *maxBytes = (UQUAD)MAX_SFS_SIZE << 20;
            *fsname = "SFS";
        }
        else if (dostype == ID_AROS_NTFS_DISK)
        {
            *maxBytes = NTFS_FORMAT_MAX_PARTITION_BYTES;
            *fsname = "NTFS";
        }
        found = TRUE;
    }
    UnLockDosList(LDF_DEVICES | LDF_READ);

    return found;
}

/* Size in MB from a size field, saturated at 0x7fffffff so that a value
   too large for a LONG (including one MUI wrapped negative) is reported as
   too big rather than turning into a small or negative size. */
static LONG SizeInMB(Object *field, BOOL inGB)
{
    STRPTR text = NULL;
    UQUAD size = 0;

    GET(field, MUIA_String_Contents, &text);
    for (; text != NULL && *text >= '0' && *text <= '9'; text++)
    {
        size = size * 10 + (*text - '0');
        if (size > 0x7fffffff)
            return 0x7fffffff;
    }
    if (inGB)
        size *= 1024;

    return size > 0x7fffffff ? 0x7fffffff : (LONG)size;
}

LONG GetPartitionSize(BOOL get_work)
{
    LONG size = -1;

    if (!get_work)
    {
        if ((BOOL) XOPTOGET(optObjCheckSysSize, MUIA_Selected))
            size = SizeInMB(sys_size,
                XOPTOGET(optObjCycleSysUnits, MUIA_Cycle_Active) == 1);
    }
    else
    {
        if ((BOOL) XOPTOGET(optObjCheckSizeWork, MUIA_Selected))
            size = SizeInMB(work_size,
                XOPTOGET(optObjCycleWorkUnits, MUIA_Cycle_Active) == 1);
    }

    return size;
}

BOOL SkipPath(char *matchName, struct List *SkipList)
{
    struct Node *matchNode;
    ForeachNode(SkipList, matchNode)
    {
        if (!strcmp(matchName, matchNode->ln_Name))
        {
            D(bug("[InstallAROS:IO] %s: %s\n", __func__, matchName));
            return TRUE;
        }
    }
    return FALSE;
}

LONG CountFiles(CONST_STRPTR directory, struct List *SkipList, CONST_STRPTR fileMask, BOOL recursive)
{
    UBYTE *buffer = NULL;
    TEXT matchString[3 * strlen(fileMask)];
    BPTR dirLock = BNULL;
    LONG fileCount = 0;

    D(bug("[InstallAROS:IO] %s: Entry, directory: %s, mask: %s\n", __func__, directory,
            fileMask));

    /* Check if directory exists */
    dirLock = Lock(directory, SHARED_LOCK);

    if (dirLock == BNULL)
    {
        return -1;
    }

    buffer = AllocVec(kExallBufSize, MEMF_CLEAR | MEMF_PUBLIC);

    if (buffer == NULL)
    {
        UnLock(dirLock);
        return -1;
    }

    if (ParsePatternNoCase(fileMask, matchString, 3 * strlen(fileMask)) < 0)
    {
        UnLock(dirLock);
        FreeVec(buffer);
        return -1;
    }

    struct ExAllData *ead = (struct ExAllData *)buffer;
    struct ExAllControl *eac = AllocDosObject(DOS_EXALLCONTROL, NULL);
    eac->eac_LastKey = 0;

    BOOL loop;
    struct ExAllData *oldEad = ead;

    do
    {
        ead = oldEad;
        loop = ExAll(dirLock, ead, kExallBufSize, ED_COMMENT, eac);

        if (!loop && IoErr() != ERROR_NO_MORE_ENTRIES)
        {
            LOG_Printf("WARNING: cannot count '%s' [ioerr=%ld]", directory,
                (LONG)IoErr());
            break;
        }

        if (eac->eac_Entries != 0)
        {
            do
            {
                ULONG entryPathLen = strlen(directory) + strlen(ead->ed_Name) + 2;
                TEXT entryPath[entryPathLen];

                sprintf(entryPath, "%s", directory);
                AddPart(entryPath, ead->ed_Name, entryPathLen);

                if ((!SkipList) || (!SkipPath(entryPath, SkipList)))
                {
                    if (ead->ed_Type == ST_FILE
                        && MatchPatternNoCase(matchString, ead->ed_Name))
                        fileCount++;

                    if (ead->ed_Type == ST_USERDIR && recursive)
                    {
                        LONG subFileCount =
                            CountFiles(entryPath, SkipList, fileMask, recursive);

                        if (subFileCount >= 0)
                            fileCount += subFileCount;
                        else
                        {
                            /* Error at lower level */
                            FreeDosObject(DOS_EXALLCONTROL, eac);
                            UnLock(dirLock);
                            FreeVec(buffer);
                            return -1;
                        }
                    }
                }
                ead = ead->ed_Next;
            }
            while (ead != NULL);
        }
    }
    while (loop);

    FreeDosObject(DOS_EXALLCONTROL, eac);
    UnLock(dirLock);
    FreeVec(buffer);

    return fileCount;
}

LONG InternalCopyFiles(Class * CLASS, Object * self, CONST_STRPTR srcDir, CONST_STRPTR dstDir, struct List *SkipList,
    CONST_STRPTR fileMask, BOOL recursive, LONG totalFiles, LONG totalFilesCopied)
{
    struct InstallStage_DATA *data = INST_DATA(CLASS, self);
    UBYTE *buffer = NULL;
    TEXT matchString[3 * strlen(fileMask)];
    BPTR srcDirLock = BNULL, dstDirLock = BNULL;
    LONG totalFilesCopiedThis = 0;

    /* Check entry condition */
    if (data->inst_success != MUIV_Inst_InProgress)
        return totalFilesCopied;

    /* Check if source directory exists */
    do
    {
        srcDirLock = Lock(srcDir, SHARED_LOCK);

        if (srcDirLock == BNULL)
        {
            ULONG retry =
                AskRetry(CLASS, self, _(MSG_FINDRETRY), srcDir,
                _(MSG_YES), _(MSG_SKIP), _(MSG_QUIT));
            switch (retry)
            {
            case 0:            /*retry */
                break;
            case 1:            /* skip */
                return -1;
            default:           /* quit */
                DoMethod(self, MUIM_IC_QuitInstall);
                return -1;
            }
        }
    }
    while (srcDirLock == BNULL);

    /* Check if destination directory exists and create it */
    dstDirLock = Lock(dstDir, SHARED_LOCK);

    if (dstDirLock != BNULL)
        UnLock(dstDirLock);
    else
    {
        dstDirLock = RecursiveCreateDir(dstDir);
        if (dstDirLock != BNULL)
            UnLock(dstDirLock);
        else
        {
            /* Without this the whole drawer is skipped and the install
               still reports success */
            LOG_Printf("ERROR: cannot create '%s' [ioerr=%ld]", dstDir,
                (LONG)IoErr());

            if (AskRetry(CLASS, self, _(MSG_COULDNTWRITE), dstDir,
                    _(MSG_RETRY), _(MSG_SKIP), _(MSG_CANCEL)) == 2)
                DoMethod(self, MUIM_IC_QuitInstall);

            UnLock(srcDirLock);
            return -1;
        }
    }

    /* Allocate buffer for ExAll */
    buffer = AllocVec(kExallBufSize, MEMF_CLEAR | MEMF_PUBLIC);

    if (buffer == NULL)
    {
        UnLock(srcDirLock);
        return -1;
    }

    if (ParsePatternNoCase(fileMask, matchString, 3 * strlen(fileMask)) < 0)
    {
        UnLock(srcDirLock);
        FreeVec(buffer);
        return -1;
    }

    struct ExAllData *ead = (struct ExAllData *)buffer;
    struct ExAllControl *eac = AllocDosObject(DOS_EXALLCONTROL, NULL);
    eac->eac_LastKey = 0;

    BOOL loop;
    struct ExAllData *oldEad = ead;


    /* Main copy file loop */
    do
    {
        ead = oldEad;
        loop = ExAll(srcDirLock, ead, kExallBufSize, ED_COMMENT, eac);

        if (!loop && IoErr() != ERROR_NO_MORE_ENTRIES)
        {
            /* Anything left in this directory is silently lost otherwise */
            LOG_Printf("ERROR: cannot scan '%s' [ioerr=%ld]", srcDir,
                (LONG)IoErr());

            if (AskRetry(CLASS, self, _(MSG_SCANRETRY), srcDir,
                    _(MSG_YES), _(MSG_SKIP), _(MSG_QUIT)) == 2)
                DoMethod(self, MUIM_IC_QuitInstall);
            break;
        }

        if (eac->eac_Entries != 0)
        {
            do
            {
                ULONG srcLen = strlen(srcDir);
                ULONG newSrcLen = srcLen + strlen(ead->ed_Name) + 2;
                TEXT srcPath[newSrcLen];

                sprintf(srcPath, "%s", srcDir);
                AddPart(srcPath, ead->ed_Name, newSrcLen);

                if ((!SkipList) || (!SkipPath(srcPath, SkipList)))
                {
                    if (((ead->ed_Type == ST_FILE)
                            && MatchPatternNoCase(matchString, ead->ed_Name))
                        || ((ead->ed_Type == ST_USERDIR) && recursive))
                    {
                        ULONG dstLen = strlen(dstDir);
                        ULONG newDstLen = dstLen + strlen(ead->ed_Name) + 2;
                        TEXT sdtPath[newDstLen];

                        sprintf(sdtPath, "%s", dstDir);
                        AddPart(sdtPath, ead->ed_Name, newDstLen);

                        if (ead->ed_Type == ST_FILE)
                        {
                            totalFilesCopiedThis +=
                                (ULONG) DoMethod(self, MUIM_IC_CopyFile,
                                srcPath, sdtPath);

                            if (totalFiles > 0)
                            {
                                SET(data->gauge2, MUIA_Gauge_Current,
                                    (LONG) ((100.0 / totalFiles) *
                                        (totalFilesCopied +
                                            totalFilesCopiedThis)));
                            }
                        }

                        if (ead->ed_Type == ST_USERDIR)
                        {

                            LONG totalFilesCopiedSub =
                                InternalCopyFiles(CLASS, self, srcPath, sdtPath,
                                SkipList, fileMask,
                                recursive, totalFiles,
                                totalFilesCopied + totalFilesCopiedThis);
                            if (totalFilesCopiedSub >= 0)
                                totalFilesCopiedThis += totalFilesCopiedSub;
                            else
                            {
                                /* Do nothing. It will be caught at level of Install__MUIM_IC_CopyFiles */
                            }
                        }
                    }
                }
                ead = ead->ed_Next;
            }
            while ((ead != NULL)
                && (data->inst_success == MUIV_Inst_InProgress));
        }
    }
    while ((loop) && (data->inst_success == MUIV_Inst_InProgress));

    FreeDosObject(DOS_EXALLCONTROL, eac);
    UnLock(srcDirLock);
    FreeVec(buffer);

    return totalFilesCopiedThis;
}

void AddSkipListEntry(struct List *SkipList, char *SkipEntry)
{
    struct Node *entry = AllocVec(sizeof(struct Node), MEMF_CLEAR);
    entry->ln_Name = AllocVec(strlen(SkipEntry) + 1, MEMF_CLEAR);
    strcpy(entry->ln_Name, SkipEntry);
    AddTail(SkipList, entry);
}

void ClearSkipList(struct List *SkipList)
{
    struct Node *entry, *tmp;
    ForeachNodeSafe(SkipList, entry, tmp)
    {
        Remove(entry);
        FreeVec(entry->ln_Name);
        FreeVec(entry);
    }
}

LONG CopyDirArray(Class * CLASS, Object * self, CONST_STRPTR sourcePath,
    CONST_STRPTR destinationPath, CONST_STRPTR directories[], struct List *SkipList)
{
    struct InstallStage_DATA *data = INST_DATA(CLASS, self);
    LONG numdirs = 0, dir_count = 0;
    BPTR lock = BNULL;

    while (directories[numdirs] != NULL)
        numdirs++;

    numdirs = (numdirs - 1) / 2;

    D(bug("[InstallAROS:IO] %s: Copying %d Dirs...\n", __func__, numdirs);)

    while ((directories[dir_count] != NULL)
        && (data->inst_success == MUIV_Inst_InProgress))
    {
        ULONG newSrcLen =
            strlen(sourcePath) + strlen(directories[dir_count]) + 2;
        ULONG newDstLen =
            strlen(destinationPath) + strlen(directories[dir_count + 1]) +
            2;

        TEXT srcDirs[newSrcLen + strlen(".info")];
        TEXT dstDirs[newDstLen + strlen(".info")];

        sprintf(srcDirs, "%s", sourcePath);
        sprintf(dstDirs, "%s", destinationPath);
        AddPart(srcDirs, directories[dir_count], newSrcLen);
        AddPart(dstDirs, directories[dir_count + 1], newDstLen);

        SET(data->actioncurrent, MUIA_Text_Contents, strchr(srcDirs,
                ':') + 1);

        /* OK Now copy the contents */
        DoMethod(self, MUIM_IC_CopyFiles, srcDirs, dstDirs, SkipList, data->install_Pattern, TRUE);

        if (data->inst_success == MUIV_Inst_InProgress)
        {
            /* Check if folder has an icon */
            CopyMem(".info", srcDirs + strlen(srcDirs),
                strlen(".info") + 1);
            CopyMem(".info", dstDirs + strlen(dstDirs),
                strlen(".info") + 1);
            /* If the icon already exists in the destination, don't overwrite it.
               It may contain snapshotted position and/or edited tooltypes.
               TODO: may be consider replacing icon's image here using icon.library ? */
            if ((lock = Lock(dstDirs, SHARED_LOCK)) != BNULL)
            {
                UnLock(lock);
            }
            else
            {
                if ((lock = Lock(srcDirs, SHARED_LOCK)) != BNULL)
                {
                    UnLock(lock);
                    DoMethod(self, MUIM_IC_CopyFile, srcDirs, dstDirs);
                }
            }
        }

        /* Folder copied */
        dir_count += 2;
    }

    return dir_count / 2;       /* Return no. of copied dirs */
}

BOOL FormatPartition(CONST_STRPTR device, CONST_STRPTR name, ULONG dostype)
{
    BOOL success = FALSE;
    UQUAD size, maximum;
    ULONG type;
    CONST_STRPTR filesystem;

    if (GetPartitionLimit(device, &size, &maximum, &filesystem, &type))
    {
        if (type == ID_NTFS_DISK)
        {
            /* A generic NTFS mount defaults to read-only, including after format. */
            SetIoErr(ERROR_DISK_WRITE_PROTECTED);
            return FALSE;
        }
        if (type == ID_AROS_NTFS_DISK)
            dostype = type;
    }
    if (Inhibit(device, DOSTRUE))
    {
        LONG error;

        success = Format(device, name, dostype);
        error = IoErr();
        Inhibit(device, DOSFALSE);
        if (!success)
            SetIoErr(error);
    }

    return success;
}

BPTR RecursiveCreateDir(CONST_STRPTR dirpath)
{
    /* Will create directory even if top level directory does not exist */

    BPTR lock = BNULL;
    ULONG lastdirseparator = 0;
    ULONG dirpathlen = strlen(dirpath);
    STRPTR tmpdirpath = AllocVec(dirpathlen + 2, MEMF_CLEAR | MEMF_PUBLIC);

    D(bug("[InstallAROS:IO] %s('%s')\n", __func__, dirpath);)

    CopyMem(dirpath, tmpdirpath, dirpathlen);

    /* Recurvice directory creation */
    while (TRUE)
    {
        if (lastdirseparator >= dirpathlen)
            break;

        for (; lastdirseparator < dirpathlen; lastdirseparator++)
            if (tmpdirpath[lastdirseparator] == '/')
                break;

        tmpdirpath[lastdirseparator] = '\0';    /* cut */

        /* Unlock any lock from previous interation. Last iteration lock will be returned. */
        if (lock != BNULL)
        {
            UnLock(lock);
            lock = BNULL;
        }

        /* Check if directory exists */
        lock = Lock(tmpdirpath, SHARED_LOCK);
        if (lock == BNULL)
        {
            lock = CreateDir(tmpdirpath);
            if (lock == BNULL)
                break;          /* Error with creation */
        }

        tmpdirpath[lastdirseparator] = '/';     /* restore */
        lastdirseparator++;
    }

    FreeVec(tmpdirpath);
    return lock;
}

BOOL BackUpFile(CONST_STRPTR filepath,CONST_STRPTR backuppath, APTR buffer, ULONG buffsize,
    struct InstallC_UndoRecord * undorecord)
{
    ULONG filepathlen = strlen(filepath);
    ULONG backuppathlen = strlen(backuppath);
    ULONG i = 0;
    STRPTR tmp = NULL;
    STRPTR pathpart = NULL;
    BPTR lock = BNULL, from = BNULL, to = BNULL;
    BOOL err = FALSE;

    if (undorecord == NULL)
        return FALSE;

    undorecord->undo_src =
        AllocVec(filepathlen + backuppathlen + 3, MEMF_CLEAR | MEMF_PUBLIC);
    undorecord->undo_dst =
        AllocVec(filepathlen + 2, MEMF_CLEAR | MEMF_PUBLIC);

    /* Create backup file name */
    tmp = AllocVec(filepathlen + 2, MEMF_CLEAR | MEMF_PUBLIC);
    CopyMem(filepath, tmp, filepathlen);
    for (i = 0; i < filepathlen; i++)
        if (tmp[i] == ':')
            tmp[i] = '/';       /* Substitute : with / */
    sprintf(undorecord->undo_src, "%s/%s", backuppath, tmp);
    FreeVec(tmp);

    /* Create source file name */
    CopyMem(filepath, undorecord->undo_dst, filepathlen);

    /* Create backup file path */
    tmp =
        AllocVec(strlen(undorecord->undo_src) + 2,
        MEMF_CLEAR | MEMF_PUBLIC);
    CopyMem(undorecord->undo_src, tmp, strlen(undorecord->undo_src));
    pathpart = PathPart(tmp);
    if (pathpart == NULL)
    {
        FreeVec(tmp);
        return FALSE;
    }
    *pathpart = '\0';           /* 'cut' string at end of path */

    D(bug("[InstallAROS:IO] %s: Backup '%s' @ '%s'\n", __func__, undorecord->undo_dst,
            undorecord->undo_src);)

    undorecord->undo_method = MUIM_IC_CopyFile;

    /* Create backup directory */
    if ((lock = Lock(tmp, SHARED_LOCK)) != BNULL)
    {
        D(bug("[InstallAROS:IO] %s: Dir '%s' Exists - no need to create\n", __func__, tmp);)
        UnLock(lock);
    }
    else
    {
        lock = RecursiveCreateDir(tmp);
        if (lock != BNULL)
            UnLock(lock);
        else
        {
            D(bug("[InstallAROS:IO] %s: Failed to create %s dir!!\n", __func__, tmp));
            FreeVec(tmp);
            return FALSE;
        }
    }

    FreeVec(tmp);

    /* Copy file */
    if ((from = Open(undorecord->undo_dst, MODE_OLDFILE)) != BNULL)
    {
        if ((to = Open(undorecord->undo_src, MODE_NEWFILE)) != BNULL)
        {
            LONG s = 0;

            do
            {
                if ((s = Read(from, buffer, buffsize)) == -1)
                {
                    err = TRUE;
                    break;
                };

                if (Write(to, buffer, s) == -1)
                {
                    err = TRUE;
                    break;
                };

            }
            while (s == buffsize && !err);

            Close(to);
        }

        Close(from);
    }

    return !err;
}
