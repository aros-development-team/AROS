/*
 * Copyright (C) 2012-2026, The AROS Development Team
 * All right reserved.
 * Author: Jason S. McMullan <jason.mcmullan@gmail.com>
 *
 * Licensed under the AROS PUBLIC LICENSE (APL) Version 1.1
 */

/*
 * Prepares a USB device (or an image of one) to boot AROS on Sam4xx
 * machines: writes a Rigid Disk Block with bootable DOS\3 partitions,
 * stores the Parthenope second level loader in the RDB boot block list
 * (where U-Boot looks for it) and copies the AROS files to the first
 * partition.
 *
 * ADFlib formats the volumes and copies the files. The RDB itself is
 * written here, because ADFlib has no support for boot blocks, the
 * bootable flag or DOS types other than DOS\0 and DOS\1, and the header
 * adfCreateHd() writes would point the RDB at an empty filesystem.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <string.h>

#include <sys/types.h>
#include <sys/stat.h>

#include <adf/adflib.h>

#define SZ_1G           (1UL << 30)

#define BLOCK_SIZE      512
#define RDB_LONGS       64              /* RDSK and PART blocks */
#define BOOT_DATA       (BLOCK_SIZE - 5 * 4)

/* The geometry previous versions of this tool always used. */
#define RDB_SECTORS     61
#define RDB_HEADS       126

#define BLOCK_FREE      0xffffffffU     /* Not available for boot code */
#define BLOCK_ERASE     0xfffffffeU     /* Free, to be cleared */
#define BLOCK_END       0xffffffffU     /* End of a block list */

/* Offsets in the RDSK block */
#define RDSK_BOOTBLOCKLIST  0x28
#define RDSK_BLOCKLO        0x80
#define RDSK_BLOCKHI        0x84

struct partdef {
    const char *name;
    uint32_t startCyl, lenCyl;
    int bootable;
};

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* Fills in the checksum of a block whose size field is already set. */
static void setChecksum(uint8_t *buf)
{
    uint32_t sum = 0, longs = get32(buf + 4), i;

    put32(buf + 8, 0);
    for (i = 0; i < longs && i < BLOCK_SIZE / 4; i++)
        sum += get32(buf + i * 4);
    put32(buf + 8, -sum);
}

/* A block with a known size and a correct checksum. */
static int isValidBlock(const uint8_t *buf)
{
    uint32_t sum = 0, longs = get32(buf + 4), i;

    if (get32(buf) == 0 || longs == 0 || longs > BLOCK_SIZE / 4)
        return 0;
    for (i = 0; i < longs; i++)
        sum += get32(buf + i * 4);
    return sum == 0;
}

static int writeBlock(struct AdfDevice *dev, uint32_t block, const uint8_t *buf)
{
    return adfDevWriteBlock(dev, block, BLOCK_SIZE, buf) == ADF_RC_OK ? 0 : -1;
}

static int usage(const char *program)
{
    printf("Usage:\n"
           "%s /dev/sdb /path/to/Parthenope [/path/to/AROS]\n"
           "\n"
           "With the AROS directory the device is partitioned and formatted\n"
           "(erasing it) and the files are copied to the boot partition.\n"
           "Without it only the Parthenope boot code is replaced.\n"
           , program);
    return EXIT_FAILURE;
}

static void *openmem(const char *name, size_t *sizep)
{
    off_t size;
    ssize_t len;
    int fd;
    void *mem;

    fd = open(name, O_RDONLY);
    if (fd < 0)
        return NULL;

    size = lseek(fd, 0, SEEK_END);
    if (size < 0 || lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return NULL;
    }
    mem = malloc(size);
    if (mem == NULL) {
        close(fd);
        return NULL;
    }

    len = read(fd, mem, size);
    close(fd);
    if (len != size) {
        free(mem);
        return NULL;
    }

    *sizep = size;
    return mem;
}

/*
 * Writes an RDSK block and PART blocks for the given partitions and
 * clears the rest of the RDB area (the first two cylinders).
 */
static int writeRDB(struct AdfDevice *dev, const struct partdef *parts,
                    int nparts)
{
    const struct AdfDevGeometry *geo = &dev->geometry;
    uint32_t cylBlocks = geo->heads * geo->sectors;
    uint32_t blockHi = cylBlocks * 2 - 1;
    uint8_t buf[BLOCK_SIZE];
    uint8_t *zero;
    uint32_t i, chunk = 64;
    int p;

    /* Clear the RDB area */
    zero = calloc(chunk, BLOCK_SIZE);
    if (zero == NULL)
        return -1;
    for (i = 0; i <= blockHi; i += chunk) {
        uint32_t n = (blockHi - i + 1 < chunk) ? blockHi - i + 1 : chunk;
        if (adfDevWriteBlock(dev, i, n * BLOCK_SIZE, zero) != ADF_RC_OK) {
            free(zero);
            return -1;
        }
    }
    free(zero);

    /* RDSK */
    memset(buf, 0, sizeof(buf));
    memcpy(buf + 0x00, "RDSK", 4);
    put32(buf + 0x04, RDB_LONGS);
    put32(buf + 0x10, BLOCK_SIZE);              /* blockBytes */
    put32(buf + 0x18, BLOCK_END);               /* badBlockList */
    put32(buf + 0x1c, 1);                       /* partitionList */
    put32(buf + 0x20, BLOCK_END);               /* fileSysHdrList */
    put32(buf + 0x24, BLOCK_END);               /* driveInit */
    for (i = RDSK_BOOTBLOCKLIST; i < 0x40; i += 4)
        put32(buf + i, BLOCK_END);              /* bootBlockList, reserved */
    put32(buf + 0x40, geo->cylinders);
    put32(buf + 0x44, geo->sectors);
    put32(buf + 0x48, geo->heads);
    put32(buf + RDSK_BLOCKLO, 0);
    put32(buf + RDSK_BLOCKHI, blockHi);
    put32(buf + 0x88, 2);                       /* loCylinder */
    put32(buf + 0x8c, geo->cylinders - 1);      /* hiCylinder */
    put32(buf + 0x90, cylBlocks);
    memcpy(buf + 0xa0, "ADFlib  ", 8);
    memcpy(buf + 0xa8, "harddisk.adf    ", 16);
    memcpy(buf + 0xb8, "v1.0", 4);
    setChecksum(buf);
    if (writeBlock(dev, 0, buf) < 0)
        return -1;

    /* PART, at blocks 1..nparts */
    for (p = 0; p < nparts; p++) {
        size_t len = strlen(parts[p].name);

        if (len > 31)
            len = 31;
        memset(buf, 0, sizeof(buf));
        memcpy(buf + 0x00, "PART", 4);
        put32(buf + 0x04, RDB_LONGS);
        put32(buf + 0x10, (p < nparts - 1) ? (uint32_t)p + 2 : BLOCK_END);
        put32(buf + 0x14, parts[p].bootable ? 1 : 0);   /* PBFF_BOOTABLE */
        buf[0x24] = len;
        memcpy(buf + 0x25, parts[p].name, len);
        /* DosEnvec */
        put32(buf + 0x80, 16);                  /* de_TableSize */
        put32(buf + 0x84, BLOCK_SIZE / 4);      /* de_SizeBlock */
        put32(buf + 0x8c, geo->heads);          /* de_Surfaces */
        put32(buf + 0x90, 1);                   /* de_SectorPerBlock */
        put32(buf + 0x94, geo->sectors);        /* de_BlocksPerTrack */
        put32(buf + 0x98, 2);                   /* de_Reserved */
        put32(buf + 0xa4, parts[p].startCyl);   /* de_LowCyl */
        put32(buf + 0xa8, parts[p].startCyl + parts[p].lenCyl - 1);
        put32(buf + 0xac, 100);                 /* de_NumBuffers */
        put32(buf + 0xb4, 0x00ffffff);          /* de_MaxTransfer */
        put32(buf + 0xb8, 0xfffffffe);          /* de_Mask */
        memcpy(buf + 0xc0, "DOS\3", 4);         /* de_DosType */
        put32(buf + 0xcc, 2);                   /* de_BootBlocks */
        setChecksum(buf);
        if (writeBlock(dev, p + 1, buf) < 0)
            return -1;
    }

    return 0;
}

/*
 * Stores the boot code in BOOT blocks in the RDB area and links them from
 * the RDSK boot block list. Blocks holding other valid RDB blocks are
 * left alone; old BOOT blocks and invalid blocks are reused, and those not
 * needed are cleared.
 */
static int writeBOOT(struct AdfDevice *dev, const uint8_t *code, size_t size)
{
    uint8_t rdsk[BLOCK_SIZE], buf[BLOCK_SIZE];
    uint32_t lo, hi, i, n, sectors, *next, *link;
    uint32_t list = BLOCK_END;

    if (size & 3) {
        fprintf(stderr, "Boot code size must be a multiple of 4\n");
        return -1;
    }
    if (size == 0) {
        fprintf(stderr, "Boot code is empty\n");
        return -1;
    }

    if (adfDevReadBlock(dev, 0, BLOCK_SIZE, rdsk) != ADF_RC_OK ||
        memcmp(rdsk, "RDSK", 4) != 0 || !isValidBlock(rdsk)) {
        fprintf(stderr, "No valid Rigid Disk Block found\n");
        return -1;
    }

    lo = get32(rdsk + RDSK_BLOCKLO);
    hi = get32(rdsk + RDSK_BLOCKHI);
    if (hi < lo || hi >= dev->sizeBlocks) {
        fprintf(stderr, "Invalid RDB area %u-%u\n", lo, hi);
        return -1;
    }

    /* For each block of the RDB area, the next block of the chain */
    next = malloc((hi - lo + 1) * sizeof(next[0]));
    if (next == NULL)
        return -1;

    sectors = (size + BOOT_DATA - 1) / BOOT_DATA;
    link = &list;
    for (n = 0, i = lo; i <= hi; i++) {
        next[i - lo] = BLOCK_FREE;
        if (adfDevReadBlock(dev, i, BLOCK_SIZE, buf) != ADF_RC_OK)
            continue;                   /* Skip unreadable blocks */
        if (isValidBlock(buf) && memcmp(buf, "BOOT", 4) != 0)
            continue;                   /* In use */
        if (n < sectors) {
            *link = i;
            link = &next[i - lo];
            n++;
        } else
            next[i - lo] = BLOCK_ERASE;
    }
    *link = BLOCK_END;

    if (n < sectors) {
        fprintf(stderr, "Needed %u blocks for the boot code, only found %u\n",
                sectors, n);
        free(next);
        return -1;
    }

    /* Clear the unused blocks */
    memset(buf, 0, sizeof(buf));
    for (i = lo; i <= hi; i++) {
        if (next[i - lo] == BLOCK_ERASE && writeBlock(dev, i, buf) < 0) {
            free(next);
            return -1;
        }
    }

    /*
     * Write the boot code. Every block is a full 128 longs, the last one
     * padded with 0xff, as earlier versions of this tool wrote them.
     */
    for (i = list; size > 0; i = next[i - lo]) {
        size_t bytes = (size > BOOT_DATA) ? BOOT_DATA : size;

        memset(buf, 0xff, sizeof(buf));
        memcpy(buf + 0x00, "BOOT", 4);
        put32(buf + 0x04, BLOCK_SIZE / 4);
        put32(buf + 0x0c, 7);           /* hostID */
        put32(buf + 0x10, next[i - lo]);
        memcpy(buf + 0x14, code, bytes);
        setChecksum(buf);
        if (writeBlock(dev, i, buf) < 0) {
            free(next);
            return -1;
        }
        code += bytes;
        size -= bytes;
    }
    free(next);

    put32(rdsk + RDSK_BOOTBLOCKLIST, list);
    setChecksum(rdsk);
    return writeBlock(dev, 0, rdsk);
}

/* Entries that could not be created, e.g. names over 30 characters */
static int skipped;

static int copyToVolume(struct AdfVolume *vol, const char *path, int depth)
{
    struct dirent *de;
    DIR *dir = opendir(path);
    char here[PATH_MAX];
    int files = 0, rc = 0;

    if (dir == NULL) {
        perror(path);
        return -1;
    }

    if (getcwd(here, sizeof(here)) == NULL || chdir(path) < 0) {
        perror(path);
        closedir(dir);
        return -1;
    }

    while (rc >= 0 && (de = readdir(dir))) {
        struct stat st;
        if (strcmp(de->d_name,".") == 0 ||
            strcmp(de->d_name,"..") == 0)
            continue;
        if (stat(de->d_name, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                printf("D %*c%s", depth * 2, ' ', de->d_name);
                if (adfCreateDir(vol, vol->curDirPtr, de->d_name) == ADF_RC_OK) {
                    if (adfChangeDir(vol, de->d_name) == ADF_RC_OK) {
                        printf("\n");
                        rc = copyToVolume(vol, de->d_name, depth+1);
                        if (rc >= 0)
                            files+=rc;
                        adfParentDir(vol);
                    } else {
                        printf(": Can't ChDir\n");
                        skipped++;
                    }
                } else {
                    printf(": Can't create\n");
                    skipped++;
                }
            } else if (S_ISREG(st.st_mode)) {
                int fd = open(de->d_name, O_RDONLY);
                printf("F %*c%s\n", depth * 2, ' ', de->d_name);
                if (fd >= 0) {
                    struct AdfFile *file = adfFileOpen(vol, de->d_name,
                                                       ADF_FILE_MODE_WRITE);
                    if (file) {
                        uint8_t buff[4096];
                        ssize_t len;
                        while ((len = read(fd, buff, sizeof(buff))) > 0) {
                            if (adfFileWrite(file, len, buff) != (uint32_t)len) {
                                printf("  %s: write failed\n", de->d_name);
                                rc = -1;
                                break;
                            }
                        }
                        adfFileClose(file);
                        if (rc >= 0)
                            files++;
                    } else {
                        printf("  %s: can't create\n", de->d_name);
                        skipped++;
                    }
                    close(fd);
                }
            }
        }
    }

    closedir(dir);
    if (chdir(here) < 0)
        perror(here);

    return rc < 0 ? rc : files;
}

static int createDevice(struct AdfDevice *dev, const uint8_t *code,
                        size_t size, const char *arosdir)
{
    struct AdfDevGeometry *geo = &dev->geometry;
    struct partdef parts[2] = {
        { .name = "DH0", .bootable = 1 },
        { .name = "DH1" },
    };
    struct AdfPartition part[2];
    const struct AdfPartition *partList[2] = { &part[0], &part[1] };
    struct AdfVolume *vol;
    uint32_t lastcyl;
    int nparts = 2, p, files;
    char *info;

    /* Use the geometry previous versions used, whatever the device reports */
    geo->sectors = RDB_SECTORS;
    geo->heads = RDB_HEADS;
    geo->cylinders = dev->sizeBlocks / (RDB_SECTORS * RDB_HEADS);
    dev->class = ADF_DEVCLASS_HARDDISK;

    if (geo->cylinders < 3) {
        fprintf(stderr, "%s: device too small (%u blocks)\n", dev->name,
                dev->sizeBlocks);
        return -1;
    }

    /* A 1GB boot partition, and a work partition with the rest */
    lastcyl = SZ_1G / BLOCK_SIZE / geo->sectors / geo->heads;
    if (lastcyl >= geo->cylinders) {
        lastcyl = geo->cylinders;
        nparts = 1;
    }
    parts[0].startCyl = 2;
    parts[0].lenCyl = lastcyl - parts[0].startCyl;
    parts[1].startCyl = lastcyl;
    parts[1].lenCyl = geo->cylinders - lastcyl;

    for (p = 0; p < nparts; p++) {
        part[p].startCyl = parts[p].startCyl;
        part[p].lenCyl = parts[p].lenCyl;
        part[p].volName = (char *)parts[p].name;
        part[p].volType = ADF_DOSFS_FFS | ADF_DOSFS_INTL;  /* DOS\3 */
    }

    /* Format the volumes. The RDB adfCreateHd() writes is replaced below. */
    if (adfCreateHd(dev, nparts, partList) != ADF_RC_OK) {
        fprintf(stderr, "%s: can't create the partitions\n", dev->name);
        return -1;
    }
    if (writeRDB(dev, parts, nparts) < 0) {
        fprintf(stderr, "%s: can't write the Rigid Disk Block\n", dev->name);
        return -1;
    }
    /* Add Parthenope to the boot blocks */
    if (writeBOOT(dev, code, size) < 0)
        return -1;
    printf("SLB written\n");

    vol = adfVolMount(dev, 0, ADF_ACCESS_MODE_READWRITE);
    if (vol == NULL) {
        fprintf(stderr, "%s: can't mount the boot partition\n", dev->name);
        return -1;
    }
    files = copyToVolume(vol, arosdir, 0);
    if (files >= 0)
        printf("Copied %d files\n", files);
    if (skipped)
        printf("%d files or directories (and their contents) could not be "
               "created, see above\n", skipped);
    info = adfVolGetInfo(vol);
    if (info) {
        printf("%s", info);
        free(info);
    }
    adfVolUnMount(vol);

    return files < 0 ? -1 : 0;
}

int main(int argc, char **argv)
{
    size_t size;
    uint8_t *code;
    struct AdfDevice *dev;
    int rc;

    if (argc != 3 && argc != 4) {
        return usage(argv[0]);
    }

    code = openmem(argv[2], &size);
    if (!code) {
        perror(argv[2]);
        return EXIT_FAILURE;
    }

    if (adfLibInit() != ADF_RC_OK) {
        free(code);
        return EXIT_FAILURE;
    }

    /*
     * Plain file I/O for devices too: ADFlib's Linux native driver refuses
     * devices whose reported geometry does not cover their size exactly,
     * which is the case for most USB devices, and the geometry is set here.
     */
    dev = adfDevOpenWithDriver("dump", argv[1], ADF_ACCESS_MODE_READWRITE);
    if (dev == NULL) {
        fprintf(stderr, "%s: can't open\n", argv[1]);
        rc = -1;
    } else if (argc == 3) {
        rc = writeBOOT(dev, code, size);
        if (rc == 0)
            printf("SLB updated\n");
        adfDevClose(dev);
    } else {
        rc = createDevice(dev, code, size, argv[3]);
        adfDevClose(dev);
    }

    free(code);
    adfLibCleanUp();

    return rc < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
