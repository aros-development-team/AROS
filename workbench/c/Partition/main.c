/*
    Copyright (C) 2003-2026, The AROS Development Team. All rights reserved.
*/

/******************************************************************************

    NAME

        Partition

    SYNOPSIS

        DEVICE, UNIT/N, SYSSIZE/K/N, SYSTYPE/K, SYSNAME/K, WORKSIZE/K/N,
        MAXWORK/S, WORKTYPE/K, WORKNAME/K, BOOTSIZE/K/N, BOOTTYPE/K,
        BOOTNAME/K, WIPE/S, FORCE/S, QUIET/S, SCHEME/k

    LOCATION

        C:

    FUNCTION

        Partition creates either one or two AROS partitions on a given drive.
        Existing partitions will be kept unless the WIPE option is specified
        (or a serious bug occurs, for which we take no responsibility).
        Partitions created by this command must be formatted before they can
        be used.

        By default, a single SFS System partition is created using the
        largest amount of free space possible. A smaller size can be chosen
        using the SYSSIZE argument. To also create a Work partition, either
        WORKSIZE or MAXWORK must additionally be specified. The WORKSIZE
        argument allows the size of the Work partition to be specified,
        while setting the MAXWORK switch makes the Work partition as large
        as possible.

        The filesystems used by the System and Work partitions may be
        specified using the SYSTYPE and WORKTYPE arguments respectively.
        The available options are "SFS" (Smart Filesystem, the default), and
        "FFSIntl" (the traditional so-called Fast Filesystem). An NTFS system
        partition can be selected with SYSTYPE=NTFS and SCHEME=GPT.

        A partition is never made larger than its filesystem supports:
        124 GB (126976 MB) for SFS and 4 GB (4096 MB) for FFSIntl. Partitions
        sized automatically are limited to that, and a larger SYSSIZE or
        WORKSIZE is refused. A BOOTSIZE partition must hold a FAT32 volume:
        at least about 33 MB with 512-byte sectors, and fewer than 2^32
        sectors.

        The DOS device names used for the System and Work partitions may be
        specified using the SYSNAME and WORKNAME arguments respectively.
        By default, these are DH0 and DH1.

        If you wish to use only AROS on the drive you run this command on,
        you can specify the WIPE option, which destroys all existing
        partitions on the drive. Be very careful with this option: it
        deletes all other operating systems and data on the drive, and could
        be disastrous if the wrong drive is accidentally partitioned.

        If the drive does not already contain an extended partition, one is
        created using the largest available region of free space. The AROS
        partitions are then created as a logical partition within. This is
        in order to make the addition of further partitions easier.

    INPUTS

        DEVICE   -- Device driver name (ata.device by default)
        UNIT     -- The drive's unit number (0 by default, which is the primary
                    master when using ata.device)
        SYSSIZE  -- The System (boot) partition size in megabytes.
        SYSTYPE  -- The file system to use for the system partition, either
                    "SFS" (the default) or "FFSIntl".
        SYSNAME  -- The name to use for the system partition (defaults to DH0).
        WORKSIZE -- The Work (secondary) partition size in megabytes. To use
                    this option, SYSSIZE must also be specified.
        MAXWORK  -- Make the Work partition as large as possible. To use this
                    option, SYSSIZE must also be specified.
        WORKTYPE -- The file system to use for the work partition, either
                    "SFS" (the default) or "FFSIntl".
        WORKNAME -- The name to use for the work partition (defaults to DH1).
        WIPE     -- Destroy all other partitions on the drive, including those
                    used by other operating systems (CAUTION!).
        FORCE    -- Do not ask for confirmation before partitioning the drive.
        QUIET    -- Do not print any output. This option can only be used when
                    FORCE is also specified.
        BOOTSIZE -- Size in megabytes of an optional boot partition.
        BOOTTYPE -- "fat32" for an EFI system partition: type 0xEF on
                    MBR, or the EFI system partition GUID on GPT.
        SCHEME   -- Specify the partition scheme to use 
                        mbr - (default)
                        gpt - 
                        rdb - Create only RDB partitions, no MBR or EBR
                              partitions will be created.

    RESULT

        Standard DOS error codes.

    NOTES

        Using HDToolBox instead of this command may sometimes be safer, as
        it shows where partitions will be created on the drive before
        changes are written to disk. However, HDToolBox can be unreliable.

    EXAMPLE

        Partition ata.device 1 SYSSIZE 200 MAXWORK

    BUGS

    SEE ALSO
        
        Sys:System/Format, SFSFormat

******************************************************************************/

#include <utility/tagitem.h>
#include <libraries/partition.h>
#include <devices/trackdisk.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/partition.h>
#include <proto/ptedit.h>
#include <proto/utility.h>
#include <libraries/uuid.h>
#include <string.h>

#include <aros/debug.h>

#include "args.h"
#include "../../fs/ntfs/ntfs_format.h"

#define MB (1024LL * 1024LL)
#define MIN_SIZE 50 /* Minimum disk space allowed in MBs */
#define MAX_FFS_SIZE (4L * 1024)
#define MAX_SFS_SIZE (124L * 1024)
#define MAX_SIZE(A) (((A) == &ntfs) ? NTFS_FORMAT_MAX_MIB : \
    (((A) == &sfs0) ? MAX_SFS_SIZE : MAX_FFS_SIZE))

const TEXT version_string[] = "$VER: Partition 42.4 (08.11.2026)";

static const struct PartitionType fat32 = { "FAT\2", 4 };
static const struct PartitionType dos3 = { "DOS\3", 4 };
static const struct PartitionType sfs0 = { "SFS\0", 4 };
static const struct PartitionType ntfs = { "NTF\1", 4 };


/*** Prototypes *************************************************************/
static VOID FindLargestGap(struct PartitionHandle *root, QUAD *gapLowBlock,
    QUAD *gapHighBlock);
static VOID CheckGap(struct PartitionHandle *root, QUAD partLimitBlock,
    QUAD *gapLowBlock, QUAD *gapHighBlock);
static struct PartitionHandle *CreateMBRPartition(
    struct PartitionHandle *parent, ULONG lowcyl, ULONG highcyl, UBYTE id);
static struct PartitionHandle *CreateRDBPartition(
    struct PartitionHandle *parent, ULONG lowcyl, ULONG highcyl,
    CONST_STRPTR name, BOOL bootable, const struct PartitionType *type);
static ULONG MBsToCylinders(ULONG size, struct DosEnvec *de);
static LONG RecurviseDestroyPartitions(struct PartitionHandle *root);

/* Can the FAT handler format a FAT32 volume of this many sectors? Its
   formatter counts sectors in 32 bits and needs at least 65525 data
   clusters; the smallest cluster it falls back to is one sector, after
   32 reserved sectors and two FATs. */
static BOOL FAT32SizeOK(UQUAD sectors, ULONG sectorSize)
{
    UQUAD data, fatSize;

    if (sectorSize < 512 || sectors > 0xffffffffULL || sectors <= 32)
        return FALSE;
    data = sectors - 32;
    fatSize = (data * 4 + 8 + sectorSize + 8 - 1) / (sectorSize + 8);
    return 2 * fatSize < data && data - 2 * fatSize >= 65525;
}

static const TEXT *TypeName(const struct PartitionType *type)
{
    if (type == &ntfs)
        return "NTFS";
    return type == &sfs0 ? "SFS" : "FFSIntl";
}

static LONG BlockToCyl(struct DosEnvec *de, QUAD block)
{
    return (LONG)(block / (QUAD)(de->de_Surfaces * de->de_BlocksPerTrack));
}

static UQUAD CylToBlock(struct DosEnvec *de, LONG cyl)
{
    return (UQUAD)(cyl * (de->de_Surfaces * de->de_BlocksPerTrack));
}

/* GPT holds an RDB container plus optional firmware/boot partitions.
 * SYS and Work retain the same RDB filesystem settings as MBR installs. */
static struct PartitionHandle *CreateGPTPartition(struct PartitionHandle *root,
    UQUAD first, UQUAD blocks, CONST_STRPTR name, const uuid_t *id, BOOL bootable)
{
    struct DosEnvec de = root->de;
    struct PartitionType type;

    if (!blocks || first > 0xffffffffULL || blocks > 0xffffffffULL - first)
        return NULL;
    CopyMem(id, type.id, sizeof(*id));
    type.id_len = sizeof(*id);
    de.de_Surfaces = 1;
    de.de_BlocksPerTrack = 1;
    de.de_LowCyl = first;
    de.de_HighCyl = first + blocks - 1;
    de.de_Reserved = 2;
    de.de_BootPri = 0;
    return AddPartitionTags(root, PT_DOSENVEC, (IPTR)&de, PT_TYPE, (IPTR)&type,
        PT_NAME, (IPTR)name, PT_BOOTABLE, bootable, PT_AUTOMOUNT, TRUE, TAG_DONE);
}

static LONG CreateGPTLayout(struct PartitionHandle *root, ULONG sysSize,
    ULONG workSize, const struct PartitionType *sysType, const struct PartitionType *workType)
{
    static const uuid_t bios = MAKE_UUID(0x21686148, 0x6449, 0x6E6F, 0x744E, 0x656564454649ULL);
    static const uuid_t esp = MAKE_UUID(0xC12A7328, 0xF81F, 0x11D2, 0xBA4B, 0x00A0C93EC93BULL);
    static const uuid_t rdbID = MAKE_UUID(0x5244534B, 0xBB67, 0x46C5, 0xAA4A, 0xF502CA018E5EULL);
    struct PartitionHandle *ph, *next;
    UQUAD first = 0, last = 0, low = 0, high = 0, candidate;
    UQUAD blocksize = root->de.de_SizeBlock << 2;
    UQUAD align, biosblocks, bootblocks = 0, sysblocks, workblocks, available;
    BOOL hasBIOS = FALSE, hasESP = FALSE;
    LONG error;
    ULONG reserved = 0;
    ULONG bootSize = ARG(BOOTSIZE) ? *(LONG *)ARG(BOOTSIZE) : 0;

    if (root->table->type != PHPTT_GPT || blocksize > MB || MB % blocksize)
        return ERROR_BAD_NUMBER;
    if (ARG(BOOTSIZE) && (!bootSize ||
        Stricmp((CONST_STRPTR)ARG(BOOTTYPE), "fat32")))
        return ERROR_BAD_NUMBER;
    GetPartitionTableAttrsTags(root, PTT_FIRSTUSABLE, (IPTR)&first,
        PTT_LASTUSABLE, (IPTR)&last, TAG_DONE);
    if (!first || last < first)
        return ERROR_NOT_IMPLEMENTED;
    /* Keep placement within the DosEnvec interface's addressable range. */
    if (last >= 0xffffffffULL)
        last = 0xfffffffeULL;
    if (first > last)
        return ERROR_DISK_FULL;
    align = MB / blocksize;

    ForeachNode(&root->table->list, next)
    {
        struct PartitionType type = { { 0 }, 0 };
        GetPartitionAttrsTags(next, PT_TYPE, (IPTR)&type, TAG_DONE);
        if (type.id_len == sizeof(uuid_t))
        {
            if (!memcmp(type.id, &bios, sizeof(bios)))
                hasBIOS = TRUE;
            if (!memcmp(type.id, &esp, sizeof(esp)))
                hasESP = TRUE;
        }
    }
    biosblocks = hasBIOS ? 0 : align;

    /* Find the largest aligned gap; handles need not be ordered by LBA. */
    candidate = first;
    for (;;)
    {
        UQUAD start = ((candidate + align - 1) / align) * align;
        UQUAD limit = last + 1;
        ForeachNode(&root->table->list, next)
        {
            UQUAD a = 0, b = 0;
            GetPartitionAttrsTags(next, PT_STARTBLOCK, (IPTR)&a, PT_ENDBLOCK, (IPTR)&b, TAG_DONE);
            if (a < start && b >= start)
                limit = start;
            else if (a >= start && a < limit)
                limit = a;
        }
        limit = (limit / align) * align;
        if (limit > start && limit - start > high - low)
        {
            low = start;
            high = limit;
        }
        /* Visit each partition end in increasing order, including gaps
         * before the first partition and after the last. */
        limit = last + 1;
        ForeachNode(&root->table->list, next)
        {
            UQUAD end = 0;
            GetPartitionAttrsTags(next, PT_ENDBLOCK, (IPTR)&end, TAG_DONE);
            if (end >= candidate && end < limit)
                limit = end;
        }
        if (limit == last + 1)
            break;
        candidate = limit + 1;
    }
    bootblocks = hasESP ? 0 : (UQUAD)bootSize * MB / blocksize;
    if (bootblocks && !FAT32SizeOK(bootblocks, blocksize))
    {
        PutStr("ERROR: BOOTSIZE is outside the size range of a FAT32 volume on this drive.\n");
        return ERROR_BAD_NUMBER;
    }
    available = high - low;
    if (available <= biosblocks || bootblocks > available - biosblocks)
        return ERROR_DISK_FULL;
    available -= biosblocks + bootblocks;
    /* One aligned MiB includes the RDB metadata reserved area. */
    if (available <= align)
        return ERROR_DISK_FULL;
    available -= align;
    sysblocks = sysSize ? (UQUAD)sysSize * MB / blocksize : available;
    if (sysblocks > (UQUAD)MAX_SIZE(sysType) * MB / blocksize)
        sysblocks = (UQUAD)MAX_SIZE(sysType) * MB / blocksize;
    workblocks = ARG(MAXWORK) && sysblocks <= available ? available - sysblocks :
        (UQUAD)workSize * MB / blocksize;
    if (workblocks > (UQUAD)MAX_SIZE(workType) * MB / blocksize)
        workblocks = (UQUAD)MAX_SIZE(workType) * MB / blocksize;
    if (sysblocks < MIN_SIZE * MB / blocksize || sysblocks > available ||
        workblocks > available - sysblocks)
        return ERROR_DISK_FULL;

    if (biosblocks)
    {
        ph = CreateGPTPartition(root, low, biosblocks, "BIOS boot", &bios, FALSE);
        if (!ph)
            return ERROR_NO_FREE_STORE;
        low += biosblocks;
    }
    if (bootblocks)
    {
        ph = CreateGPTPartition(root, low, bootblocks,
            ARG(BOOTNAME) ? (CONST_STRPTR)ARG(BOOTNAME) : (CONST_STRPTR)"EFI", &esp, FALSE);
        if (!ph)
            return ERROR_NO_FREE_STORE;
        low += bootblocks;
    }
    ph = CreateGPTPartition(root, low, align + sysblocks + workblocks,
        "AROS RDB", &rdbID, FALSE);
    if (!ph)
        return ERROR_NO_FREE_STORE;
    SetPartitionAttrsTags(ph, PT_AUTOMOUNT, FALSE, TAG_DONE);
    error = CreatePartitionTable(ph, PHPTT_RDB);
    if (error)
        return error;
    GetPartitionTableAttrsTags(ph, PTT_RESERVED, (IPTR)&reserved, TAG_DONE);
    if (reserved > align)
        error = ERROR_DISK_FULL;
    else if (!CreateRDBPartition(ph, align, align + sysblocks - 1,
        (CONST_STRPTR)ARG(SYSNAME), TRUE, sysType))
        error = ERROR_NO_FREE_STORE;
    else if (workblocks && !CreateRDBPartition(ph, align + sysblocks,
        align + sysblocks + workblocks - 1,
        (CONST_STRPTR)ARG(WORKNAME), FALSE, workType))
        error = ERROR_NO_FREE_STORE;
    /* Publish the container only after its RDB has been saved. */
    if (!error)
        error = WritePartitionTable(ph);
    ClosePartitionTable(ph);
    if (!error)
        error = WritePartitionTable(root);
    return error;
}

/*** Functions **************************************************************/
int main(void)
{
    struct PartitionHandle *diskPart = NULL, *sysPart, *workPart,
        *root = NULL, *partition, *activePart = NULL, *extPartition = NULL, *parent = NULL;
    TEXT choice = 'N';
    CONST_STRPTR device;
    const struct PartitionType *sysType = NULL, *workType = NULL;
    LONG error = 0, sysSize = 0, workSize = 0, sysHighCyl, lowCyl, highCyl,
        reqHighCyl, unit, hasActive = FALSE;
    QUAD rootLowBlock = 1, rootHighBlock = 0; /* Blocks relative to disk start */
    QUAD lowBlock, highBlock, rootBlocks, extBlocks;
    ULONG rdbCyls = 0, usableCyls, sysCyls = 0, workCyls = 0;
    ULONG scheme = PHPTT_MBR;
    UWORD partCount = 0;

    /* Read and check arguments */
    if (!ReadArguments())
        error = IoErr();

    if (error == 0)
    {
        if (((ARG(BOOTSIZE) != (IPTR)NULL && ARG(BOOTTYPE) == (IPTR)NULL)) ||
            ((ARG(BOOTSIZE) == (IPTR)NULL && ARG(BOOTTYPE) != (IPTR)NULL)))
        {
            PutStr("ERROR: BOOTSIZE and BOOTTYPE must be specified together.\n");
            error = ERROR_REQUIRED_ARG_MISSING;
        }

        if (ARG(BOOTTYPE) &&
            Stricmp((CONST_STRPTR)ARG(BOOTTYPE), "fat32") != 0)
        {
            PutStr("ERROR: BOOTTYPE must be 'fat32'.\n");
            error = ERROR_BAD_TEMPLATE;
        }

        if (ARG(WORKSIZE) != (IPTR)NULL && ARG(SYSSIZE) == (IPTR)NULL)
        {
            PutStr("ERROR: Cannot specify WORKSIZE without SYSSIZE.\n");
            error = ERROR_REQUIRED_ARG_MISSING;
        }

        if (ARG(WORKSIZE) != (IPTR)NULL && ARG(MAXWORK))
        {
            PutStr("ERROR: Cannot specify both WORKSIZE and MAXWORK.\n");
            error = ERROR_TOO_MANY_ARGS;
        }

        if (ARG(QUIET) && !ARG(FORCE))
        {
            PutStr("ERROR: Cannot specify QUIET without FORCE.\n");
            error = ERROR_REQUIRED_ARG_MISSING;
        }

        if (ARG(SYSTYPE) != (IPTR)NULL &&
            Stricmp((CONST_STRPTR)ARG(SYSTYPE), "FFSIntl") != 0 &&
            Stricmp((CONST_STRPTR)ARG(SYSTYPE), "SFS") != 0 &&
            Stricmp((CONST_STRPTR)ARG(SYSTYPE), "NTFS") != 0)
        {
            PutStr("ERROR: SYSTYPE must be 'FFSIntl', 'SFS' or 'NTFS'.\n");
            error = ERROR_REQUIRED_ARG_MISSING;
        }

        if (ARG(WORKTYPE) != (IPTR)NULL &&
            Stricmp((CONST_STRPTR)ARG(WORKTYPE), "FFSIntl") != 0 &&
            Stricmp((CONST_STRPTR)ARG(WORKTYPE), "SFS") != 0)
        {
            PutStr("ERROR: WORKTYPE must be either 'FFSIntl' or 'SFS'.\n");
            error = ERROR_REQUIRED_ARG_MISSING;
        }
    }

    if (error == 0)
    {
        if (ARG(SCHEME))
        {
            if (Stricmp((CONST_STRPTR)ARG(SCHEME), "rdb") == 0)
            {
                if (ARG(BOOTSIZE))
                {
                    PutStr("BOOTSIZE option is invalid with RDB partitioning scheme\n");
                    error = ERROR_OBJECT_WRONG_TYPE;
                }
                scheme = PHPTT_RDB;
            }
            else if (Stricmp((CONST_STRPTR)ARG(SCHEME), "gpt") == 0)
                scheme = PHPTT_GPT;
        }

        /* Get DOSType for each partition */
        sysType = &dos3;
        if (ARG(SYSTYPE)) {
            if (Stricmp((CONST_STRPTR)ARG(SYSTYPE), "SFS") == 0)
                sysType = &sfs0;
            else if (Stricmp((CONST_STRPTR)ARG(SYSTYPE), "NTFS") == 0)
                sysType = &ntfs;
        }
        if (sysType == &ntfs && scheme != PHPTT_GPT) {
            PutStr("ERROR: Use SCHEME=GPT to create an aligned NTFS system partition.\n");
            FreeArguments();
            return RETURN_FAIL;
        }

        if (ARG(WORKTYPE) == (IPTR)NULL ||
            Stricmp((CONST_STRPTR)ARG(WORKTYPE), "FFSIntl") != 0)
            workType = &sfs0;
        else
            workType = &dos3;

        device = (CONST_STRPTR) ARG(DEVICE);
        unit   = *(LONG *)ARG(UNIT);
        if (ARG(SYSSIZE) != (IPTR)NULL)
            sysSize = *(LONG *)ARG(SYSSIZE);
        if (ARG(WORKSIZE) != (IPTR)NULL)
            workSize = *(LONG *)ARG(WORKSIZE);

        /* Refuse sizes the chosen filesystems cannot hold */
        if (sysSize < 0 || sysSize > MAX_SIZE(sysType))
        {
            Printf("ERROR: SYSSIZE must be at most %ld MB for %s.\n",
                MAX_SIZE(sysType), TypeName(sysType));
            error = ERROR_BAD_NUMBER;
        }
        if (workSize < 0 || workSize > MAX_SIZE(workType))
        {
            Printf("ERROR: WORKSIZE must be at most %ld MB for %s.\n",
                MAX_SIZE(workType), TypeName(workType));
            error = ERROR_BAD_NUMBER;
        }
        if (ARG(BOOTSIZE) && *(LONG *)ARG(BOOTSIZE) <= 0)
        {
            PutStr("ERROR: BOOTSIZE must be a positive size.\n");
            error = ERROR_BAD_NUMBER;
        }

        D(bug("[C:Partition] Using %s, unit %ld\n", device, unit));
    }

    if (error == 0)
    {
        if (!ARG(FORCE))
        {
            Printf("About to partition %s unit %d.\n", device, unit);
            if (ARG(WIPE))
                Printf("This will DESTROY ALL DATA on the drive!\n");
            Printf("Are you sure? (y/N)"); Flush(Output());

            Read(Input(), &choice, 1);
        }
        else
        {
            choice = 'y';
        }

        if (choice != 'y' && choice != 'Y') return RETURN_WARN;

        if (!ARG(QUIET))
        {
            Printf("Partitioning drive...");
            Flush(Output());
        }

        D(bug("[C:Partition] Partitioning drive...\n"));
    }

    if (error == 0)
    {
        D(bug("[C:Partition] Open root partition\n"));
        if ((root = OpenRootPartition(device, unit)) == NULL)
        {
            error = ERROR_UNKNOWN;
            Printf("*** Could not open root partition of device %s, unit %d!\n", device, unit);
            PutStr("Make sure that you provided correct device name and unit number.\n");
            PutStr("For example primary master IDE device will most likely map to\n");
            PutStr("ata.device, unit 0 and secondary slave to ata.device, unit 3\n");
        }
    }

    /* Destroy any existing partition table if requested */
    if (error == 0 && ARG(WIPE))
    {
        if (OpenPartitionTable(root) == 0)
        {
            D(bug("[C:Partition] WIPE partitions\n"));
            error = RecurviseDestroyPartitions(root);
        }
    }

    if (error == 0)
    {
        /* Open the existing partition table, or create it if none exists */
        D(bug("[C:Partition] Opening existing root partition table..."));
        LONG openError = OpenPartitionTable(root);
        if (openError != 0 && openError != 1 && !ARG(WIPE))
        {
            error = openError;
            PutStr("*** ERROR: Cannot read the existing partition table; it has not been replaced.\n");
            CloseRootPartition(root);
            root = NULL;
        }
        else if (openError != 0)
        {
            D(bug("failed\n[C:Partition] Creating %s root partition table\n",
                  ARG(SCHEME) ? (char *)ARG(SCHEME) : "MBR"));

            /* Create a root partition table */
            error = CreatePartitionTable(root, scheme);
            if (error != 0)
            {
                PutStr("*** ERROR: Creating root partition table failed.\n");
                CloseRootPartition(root);
                root = NULL;
            }
        }
        else
            D(bug("ok\n"));
    }

    if (error == 0 && (root->table->type == PHPTT_GPT || scheme == PHPTT_GPT))
    {
        if (root->table->type != PHPTT_GPT ||
            (ARG(SCHEME) && scheme != root->table->type))
        {
            PutStr("*** ERROR: The requested scheme differs from the existing partition table. Use WIPE to replace it.\n");
            error = ERROR_OBJECT_WRONG_TYPE;
        }
        else
            error = CreateGPTLayout(root, sysSize, workSize, sysType, workType);
        ClosePartitionTable(root);
        CloseRootPartition(root);
        if (!ARG(QUIET) && !error)
            Printf("Partitioning completed\n");
        PrintFault(error, NULL);
        return error ? RETURN_FAIL : RETURN_OK;
    }

    if ((error == 0) && ARG(BOOTSIZE))
    {
        struct PartitionHandle *bootPart = NULL;
        LONG bootSize = *(LONG *)ARG(BOOTSIZE);

        /* Find largest gap in root partition */
        FindLargestGap(root, &rootLowBlock, &rootHighBlock);

        /* Create Boot partition if it doesn't exist */
        if (bootPart == NULL)
        {
            ULONG fstype = 0xef; /* EFI system partition */

            D(bug("[C:Partition] Creating Boot partition (%u MB)\n", bootSize));

            if (Stricmp((CONST_STRPTR)ARG(BOOTTYPE), "fat32") == 0)
            {
                lowCyl = BlockToCyl(&root->de, rootLowBlock - 1) + 1;
                reqHighCyl = lowCyl + MBsToCylinders(bootSize, &root->de);
                highCyl = BlockToCyl(&root->de, rootHighBlock + 1) - 1;

                if (!FAT32SizeOK((UQUAD)(reqHighCyl - lowCyl + 1)
                    * root->de.de_Surfaces * root->de.de_BlocksPerTrack,
                    root->de.de_SizeBlock << 2))
                {
                    PutStr("ERROR: BOOTSIZE is outside the size range of a FAT32 volume on this drive.\n");
                    error = ERROR_BAD_NUMBER;
                }
                else if (reqHighCyl < highCyl)
                {
                    D(bug("[C:Partition] Boot Part loCyl = %u, HiCyl = %u\n", lowCyl, reqHighCyl));
                    bootPart =
                        CreateMBRPartition(root, lowCyl, reqHighCyl, fstype);
                    if (bootPart)
                    {
                        D(bug("[C:Partition] Boot Partition handle @ 0x%p\n", bootPart));

                        if (!activePart)
                            activePart = bootPart;
                        rootLowBlock = CylToBlock(&root->de, reqHighCyl + 1) - 1;
                        partCount++;
                    }
                }
                else
                {
                    error = ERROR_DISK_FULL;
                }
            }
            else
            {
                // Unsupported boot partition format
            }
        }
    }

    if (error == 0)
    {
        /* Find largest gap in root partition */
        FindLargestGap(root, &rootLowBlock, &rootHighBlock);

        if (scheme != PHPTT_RDB)
        {
            /* Look for extended partition and count partitions */
            ForeachNode(&root->table->list, partition)
            {
                if (OpenPartitionTable(partition) == 0)
                {
                    if (partition->table->type == PHPTT_EBR)
                    {
                        extPartition = partition;
                        if (!activePart)
                            activePart = extPartition;
                    }
                    else
                        ClosePartitionTable(partition);
                }

                if (!hasActive)
                    GetPartitionAttrsTags(partition,
                        PT_ACTIVE, (IPTR) &hasActive, TAG_DONE);

                partCount++;
            }

            /* Create extended partition if it doesn't exist */
            if (extPartition == NULL)
            {
                int ebrtype = 0x5;  // default to EBR-CHS

                D(bug("[C:Partition] Creating EBR partition\n"));

                lowCyl = BlockToCyl(&root->de, rootLowBlock - 1) + 1;
                highCyl = BlockToCyl(&root->de, rootHighBlock + 1) - 1;
#if (0)
                /* If the partition is > 8Gb use EBR-LBA */
                ebrtype = 0xF;
#endif
                D(bug("[C:Partition] EBR loCyl = %u, HiCyl = %u\n", lowCyl, highCyl));

                extPartition =
                    CreateMBRPartition(root, lowCyl, highCyl, ebrtype);
                if (extPartition != NULL)
                {
                    D(bug("[C:Partition] EBR container handle @ 0x%p\n", extPartition));

                    error = CreatePartitionTable(extPartition, PHPTT_EBR);
                    if (error != 0)
                    {
                        PutStr("*** ERROR: Creating extended partition table failed.\n");
                        extPartition = NULL;
                    }
                    if (extPartition && !activePart)
                        activePart = extPartition;
                    rootLowBlock = 1;
                    rootHighBlock = 0;
                    partCount++;
                }
                else
                {
                    D(bug("[C:Partition] Failed to create EBR container\n"));
                    error = ERROR_DISK_FULL;
                }
            }
        }
    }

    if (error == 0)
    {
        QUAD extLowBlock = 1,  extHighBlock = 0; /* Block relative to EBR start */

        /* Find largest gap in extended partition */
        if (extPartition != NULL)
        {
            FindLargestGap(extPartition, &extLowBlock, &extHighBlock);
        }

        /* Choose whether to create primary or logical partition */
        rootBlocks = rootHighBlock - rootLowBlock + 1;
        extBlocks = extHighBlock - extLowBlock + 1;
        D(bug("[C:Partition] root blocks = %u, ext blocks = %u\n", rootBlocks, extBlocks));

        if (extBlocks > rootBlocks || partCount == 4)
        {
            parent = extPartition;
            lowBlock = extLowBlock;
            highBlock = extHighBlock;
        }
        else
        {
            parent = root;
            lowBlock = rootLowBlock;
            highBlock = rootHighBlock;
        }

        D(bug("[C:Partition] lowBlock = %u, highBlock = %u\n", lowBlock, highBlock));

        /* Convert block range to cylinders */
        lowCyl = BlockToCyl(&parent->de, lowBlock - 1) + 1;
        highCyl = BlockToCyl(&parent->de, highBlock + 1) - 1;

        D(bug("[C:Partition] Target loCyl = %u, HiCyl = %u\n", lowCyl, highCyl));

        /* Size both partitions in whole cylinders, never more than their
           filesystems can hold. Inside an MBR/EBR container the RDB
           virtual disk starts with the RDB's own area: ptedit reserves two
           cylinders, doubled until they hold at least 256 blocks. */
        rdbCyls = 0;
        if (scheme != PHPTT_RDB)
        {
            UQUAD cylBlocks = (UQUAD)parent->de.de_Surfaces
                * parent->de.de_BlocksPerTrack;

            rdbCyls = 2;
            while (cylBlocks != 0 && rdbCyls * cylBlocks < 256)
                rdbCyls <<= 1;
        }
        usableCyls = highCyl >= lowCyl + (LONG)rdbCyls
            ? (ULONG)(highCyl - lowCyl + 1) - rdbCyls : 0;

        sysCyls = sysSize != 0
            ? MBsToCylinders(sysSize, &parent->de) : usableCyls;
        if (sysCyls > MBsToCylinders(MAX_SIZE(sysType), &parent->de))
            sysCyls = MBsToCylinders(MAX_SIZE(sysType), &parent->de);

        if (sysCyls <= usableCyls)
        {
            workCyls = ARG(MAXWORK)
                ? usableCyls - sysCyls : MBsToCylinders(workSize, &parent->de);
            if (workCyls > MBsToCylinders(MAX_SIZE(workType), &parent->de))
                workCyls = MBsToCylinders(MAX_SIZE(workType), &parent->de);
        }

        D(bug("[C:Partition] sys cyls = %u, work cyls = %u, usable = %u\n",
              sysCyls, workCyls, usableCyls));

        if (sysCyls == 0 || sysCyls > usableCyls
            || workCyls > usableCyls - sysCyls
            || sysCyls + workCyls < MBsToCylinders(MIN_SIZE, &parent->de))
            error = ERROR_DISK_FULL;
        else
            highCyl = lowCyl + rdbCyls + sysCyls + workCyls - 1;
    }

    if (error == 0 && scheme != PHPTT_RDB)
    {
        /* Create RDB virtual disk */
        D(bug("[C:Partition] Creating RDB virtual disk\n"));
        diskPart = CreateMBRPartition(parent, lowCyl, highCyl, 0x30);
        if (diskPart == NULL)
        {
            PutStr("*** ERROR: Not enough disk space.\n");
            error = ERROR_UNKNOWN;
        }
    }

    if (error == 0 && scheme != PHPTT_RDB)
    {
        /* Create RDB partition table inside virtual-disk partition */
        D(bug("[C:Partition] Creating RDB partition table\n"));
        error = CreatePartitionTable(diskPart, PHPTT_RDB);
        if (error != 0)
        {
            PutStr(
                "*** ERROR: Creating RDB partition table failed. Aborting.\n");
        }
    }

    if (error == 0)
    {
        if (scheme == PHPTT_RDB)
        {
            diskPart = parent;

            /* Create partitions in the RDB table */
            sysHighCyl = lowCyl + sysCyls - 1;

            /* Create System partition (defaults to FFSIntl) */
            sysPart = CreateRDBPartition(diskPart, lowCyl, sysHighCyl, (APTR)ARG(SYSNAME),
                TRUE, sysType);
            if (sysPart == NULL)
                error = ERROR_UNKNOWN;

            if (error == 0 && workCyls != 0)
            {
                /* Create Work partition (defaults to SFS) */
                workPart = CreateRDBPartition(diskPart, sysHighCyl + 1, highCyl,
                    (APTR)ARG(WORKNAME), FALSE, workType);
                if (workPart == NULL)
                    error = ERROR_UNKNOWN;
            }
        }
        else
        {
            /* Create partitions in the RDB table, after its own area */
            ULONG reserved = 0, firstCyl, cylBlocks = diskPart->de.de_Surfaces
                * diskPart->de.de_BlocksPerTrack;

            GetPartitionTableAttrsTags(diskPart, PTT_RESERVED, (IPTR)&reserved,
                TAG_DONE);
            firstCyl = (reserved + cylBlocks - 1) / cylBlocks;
            sysHighCyl = firstCyl + sysCyls - 1;

            /* Create System partition (defaults to FFSIntl) */
            sysPart = CreateRDBPartition(diskPart, firstCyl, sysHighCyl, (APTR)ARG(SYSNAME),
                TRUE, sysType);
            if (sysPart == NULL)
                error = ERROR_UNKNOWN;

            if (error == 0 && workCyls != 0)
            {
                /* Create Work partition (defaults to SFS) */
                workPart = CreateRDBPartition(diskPart, sysHighCyl + 1, 0,
                    (APTR)ARG(WORKNAME), FALSE, workType);
                if (workPart == NULL)
                    error = ERROR_UNKNOWN;
            }
        }
    }

    if (error == 0)
    {
        /* If the MBR has no active partition set, mark the boot partition, or
         * extended partition active to prevent broken BIOSes from treating
         * the disk as unbootable */

        if (!hasActive && activePart)
            SetPartitionAttrsTags(activePart, PT_ACTIVE, TRUE, TAG_DONE);

        /* Write children before publishing them in their parent tables.
         * With SCHEME=rdb, diskPart and root refer to the same table. */
        error = WritePartitionTable(diskPart);
        if (error == 0 && parent == extPartition)
            error = WritePartitionTable(extPartition);
        if (error == 0 && diskPart != root)
            error = WritePartitionTable(root);
    }

    if (root != NULL)
    {
        /* Closing the root table recursively discards all child tables,
         * including on an earlier creation or write failure. */
        ClosePartitionTable(root);
        CloseRootPartition(root);
    }

    if (!ARG(QUIET) && error == 0) Printf("Partitioning completed\n");

    PrintFault(error, NULL);
    return (error == 0) ? RETURN_OK : RETURN_FAIL;
}

/* Find the low and high cylinder values for the largest gap on the disk */
static VOID FindLargestGap(struct PartitionHandle *root, QUAD *gapLowBlock,
    QUAD *gapHighBlock)
{
    struct PartitionHandle *partition;
    LONG reservedBlocks = 0;
    QUAD partLimitBlock;

    /* Check gap between start of disk and first partition, or until end of
       disk if there are no partitions */
    GetPartitionTableAttrsTags(root, PTT_RESERVED, (IPTR) &reservedBlocks,
        TAG_DONE);
    partLimitBlock = reservedBlocks;
    CheckGap(root, partLimitBlock, gapLowBlock, gapHighBlock);

    /* Check gap between each partition and the next one (or end of disk for
       the last partition)*/
    ForeachNode(&root->table->list, partition)
    {
        partLimitBlock = (partition->de.de_HighCyl + 1)
            * partition->de.de_Surfaces
            * partition->de.de_BlocksPerTrack;
        CheckGap(root, partLimitBlock, gapLowBlock, gapHighBlock);
    }

    return;
}

/* Check if the gap between the end of the current partition and the start of
   the next one is bigger than the biggest gap previously found. If so, it is
   stored as the new biggest gap. */
static VOID CheckGap(struct PartitionHandle *root, QUAD partLimitBlock,
    QUAD *gapLowBlock, QUAD *gapHighBlock)
{
    struct PartitionHandle *nextPartition;
    QUAD lowBlock, nextLowBlock;

    /* Search partitions for next partition by disk position */
    nextLowBlock = (root->de.de_HighCyl - root->de.de_LowCyl + 1)
        * root->de.de_Surfaces * root->de.de_BlocksPerTrack; /* End of disk */
    ForeachNode(&root->table->list, nextPartition)
    {
        lowBlock = nextPartition->de.de_LowCyl
           * nextPartition->de.de_Surfaces
           * nextPartition->de.de_BlocksPerTrack;
        if (lowBlock >= partLimitBlock && lowBlock < nextLowBlock)
        {
            nextLowBlock = lowBlock;
        }
    }

    /* Check if the gap between the current pair of partitions is the
       biggest gap so far */
    if (nextLowBlock - partLimitBlock > *gapHighBlock - *gapLowBlock + 1)
    {
        *gapLowBlock = partLimitBlock;
        *gapHighBlock = nextLowBlock - 1;
    }

    return;
}

static struct PartitionHandle *CreateMBRPartition
(
    struct PartitionHandle *parent, ULONG lowcyl, ULONG highcyl, UBYTE id
)
{
    struct DriveGeometry    parentDG    = {0};
    struct DosEnvec         parentDE    = {0},
                            partitionDE = {0};
    struct PartitionType    type        = {{id},  1};
    struct PartitionHandle *partition;
    IPTR reserved, leadIn = 0;
    ULONG maxcyl;
    
    GetPartitionAttrsTags
    (
        parent,
        
        PT_DOSENVEC, (IPTR) &parentDE,
        PT_GEOMETRY, (IPTR) &parentDG,
        
        TAG_DONE
    );
    
    GetPartitionTableAttrsTags
    (
        parent,
        PTT_RESERVED, (IPTR) &reserved,
        PTT_MAXLEADIN, (IPTR) &leadIn,
        TAG_DONE
    );
        
    if (lowcyl == 0)
    {
        lowcyl = (reserved - 1) /
            (parentDG.dg_Heads * parentDG.dg_TrackSectors) + 1;
    }
    
    if (leadIn != 0)
    {
        lowcyl += (leadIn - 1) /
            (parentDG.dg_Heads * parentDG.dg_TrackSectors) + 1;
    }

    maxcyl = parentDE.de_HighCyl - parentDE.de_LowCyl;
    if (highcyl == 0 || highcyl > maxcyl)
    {
        highcyl = maxcyl;
    }
    
    CopyMem(&parentDE, &partitionDE, sizeof(struct DosEnvec));
    
    partitionDE.de_SizeBlock = parentDG.dg_SectorSize >> 2;
    partitionDE.de_Reserved  = 2;
    partitionDE.de_HighCyl   = highcyl;
    partitionDE.de_LowCyl    = lowcyl;
    
    partition = AddPartitionTags
    (
        parent,
        PT_DOSENVEC, (IPTR) &partitionDE,
        PT_TYPE,     (IPTR) &type,
        TAG_DONE
    );
    
    return partition;
}

/* partition.library fills the root partition handle's DosEnvec with its
   platform defaults (PartitionDefaultNumBuffers()), so take the buffer count
   from there rather than hardcoding one; fall back to the value inherited
   from the parent entry if the root has none. */
static ULONG LibraryDefaultNumBuffers(struct PartitionHandle *ph, ULONG inherited)
{
    struct DosEnvec rootDE = {0};

    while (ph != NULL && ph->root != NULL)
        ph = ph->root;
    if (ph != NULL)
        GetPartitionAttrsTags(ph, PT_DOSENVEC, (IPTR) &rootDE, TAG_DONE);
    return rootDE.de_NumBuffers != 0 ? rootDE.de_NumBuffers : inherited;
}

static struct PartitionHandle *CreateRDBPartition
(
    struct PartitionHandle *parent, ULONG lowcyl, ULONG highcyl,
    CONST_STRPTR name, BOOL bootable, const struct PartitionType *type
)
{
    struct DriveGeometry    parentDG    = {0};
    struct DosEnvec         parentDE    = {0},
                            partitionDE = {0};
    struct PartitionHandle *partition;
    ULONG maxcyl;
        
    GetPartitionAttrsTags
    (
        parent,
        
        PT_DOSENVEC, (IPTR) &parentDE,
        PT_GEOMETRY, (IPTR) &parentDG,
        
        TAG_DONE
    );
    
    if (lowcyl == 0)
    {
        ULONG reserved;
        
        GetPartitionTableAttrsTags
        (
            parent, PTT_RESERVED, (IPTR) &reserved, TAG_DONE
        );
        
        lowcyl = (reserved - 1)
            / (parentDG.dg_Heads * parentDG.dg_TrackSectors) + 1;
    }
    
    maxcyl = parentDE.de_HighCyl - parentDE.de_LowCyl;
    if (highcyl == 0 || highcyl > maxcyl)
    {
        highcyl = maxcyl;
    }
    
    CopyMem(&parentDE, &partitionDE, sizeof(struct DosEnvec));
    
    partitionDE.de_SizeBlock      = parentDG.dg_SectorSize >> 2;
    partitionDE.de_Surfaces       = parentDG.dg_Heads;
    partitionDE.de_BlocksPerTrack = parentDG.dg_TrackSectors;

    /* Never create a partition larger than its filesystem can hold */
    maxcyl = MBsToCylinders(MAX_SIZE(type), &partitionDE);
    if (lowcyl > highcyl || maxcyl == 0)
        return NULL;
    if (highcyl - lowcyl + 1 > maxcyl)
        highcyl = lowcyl + maxcyl - 1;

    partitionDE.de_BufMemType     = parentDG.dg_BufMemType;
    partitionDE.de_TableSize      = DE_DOSTYPE;
    partitionDE.de_Reserved       = 2;
    partitionDE.de_HighCyl        = highcyl;
    partitionDE.de_LowCyl         = lowcyl;
    partitionDE.de_NumBuffers     = LibraryDefaultNumBuffers(parent, parentDE.de_NumBuffers);
    partitionDE.de_MaxTransfer    = 0xFFFFFF;
    partitionDE.de_Mask           = 0xFFFFFFFE;

    D(bug("[C:Partition] SizeBlock %ld\n", partitionDE.de_SizeBlock ));
    D(bug("[C:Partition] Surfaces %ld\n", partitionDE.de_Surfaces));
    D(bug("[C:Partition] BlocksPerTrack %ld\n", partitionDE.de_BlocksPerTrack));
    D(bug("[C:Partition] BufMemType %ld\n", partitionDE.de_BufMemType));
    D(bug("[C:Partition] TableSize %ld\n", partitionDE.de_TableSize));
    D(bug("[C:Partition] Reserved %ld\n", partitionDE.de_Reserved));
    D(bug("[C:Partition] HighCyl %ld\n", partitionDE.de_HighCyl));
    D(bug("[C:Partition] LowCyl %ld\n", partitionDE.de_LowCyl));

    partition = AddPartitionTags
    (
        parent,
        
        PT_DOSENVEC, (IPTR) &partitionDE,
        PT_TYPE,     (IPTR) type,
        PT_NAME,     (IPTR) name,
        PT_BOOTABLE,        bootable,
        PT_AUTOMOUNT,       TRUE,
        
        TAG_DONE
    );
    
    return partition;
}

/* Convert a size in megabytes into a cylinder count. The figure returned
   is rounded down to avoid breaching maximum filesystem sizes. */
static ULONG MBsToCylinders(ULONG size, struct DosEnvec *de)
{
    UQUAD bytes;
    ULONG cyls = 0;

    if (size != 0)
    {
        bytes = size * MB;
        cyls = bytes / (UQUAD)(de->de_SizeBlock * sizeof(ULONG))
            / de->de_BlocksPerTrack / de->de_Surfaces;
    }
    return cyls;
}

#define ZEROBUFFSIZE    4096

/* Go through whole partition tree and WIPE each and every entry */
static LONG RecurviseDestroyPartitions(struct PartitionHandle *root)
{
    LONG error = 0;

    if (root->table)
    {
        struct PartitionHandle *partition;
        ForeachNode(&root->table->list, partition)
        {
            if (OpenPartitionTable(partition) == 0)
            {
                error = RecurviseDestroyPartitions(partition);
            }
            else
            {
                APTR buffer = AllocMem(ZEROBUFFSIZE, MEMF_CLEAR);
                if (buffer == NULL)
                    return ERROR_NO_FREE_STORE;
                /* Damage first blocks of partition. Do not discard its
                 * parent table if the requested wipe fails. */
                error = WritePartitionDataQ(partition, buffer, ZEROBUFFSIZE, 0);
                FreeMem(buffer, ZEROBUFFSIZE);
                if (error)
                    return error == TDERR_WriteProt
                        ? ERROR_DISK_WRITE_PROTECTED : ERROR_UNKNOWN;
            }
            if (error)
                return error;
        }
    }

    return DestroyPartitionTable(root);
}
