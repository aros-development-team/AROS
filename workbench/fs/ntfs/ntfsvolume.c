/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#define _FILE_OFFSET_BITS 64
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef __AROS__
#include <proto/dos.h>
#endif

#include "volume_image.h"
#include "ntfs_format.h"
#include "ntfs_journal_disk.h"

/* Stage the image in an exclusively created sibling directory. AROS
 * open(O_EXCL) currently tests for existence before it opens a new file.
 */
static int ReserveDirectory(const char *path, char **directory, char **temporary)
{
    const char *separator = strrchr(path, '/');
    struct timeval now;
    size_t prefix, extent;
    unsigned i;
    uint32_t tag;

#ifdef __AROS__
    const char *colon = strrchr(path, ':');
    if (colon && (!separator || colon > separator))
        separator = colon;
#endif
    prefix = separator ? (size_t)(separator - path + 1) : 0;
    if (gettimeofday(&now, NULL) != 0)
        return 0;
    tag = (uint32_t)now.tv_sec ^ ((uint32_t)now.tv_usec << 12) ^ (uint32_t)getpid();
    extent = prefix + 24;
    *directory = malloc(extent);
    *temporary = malloc(extent + 8);
    if (!*directory || !*temporary)
        return 0;
    memcpy(*directory, path, prefix);
    for (i = 0; i < 16; ++i) {
        snprintf(*directory + prefix, extent - prefix, ".ntfsvol-%08lx-%02x",
                 (unsigned long)tag, i);
        if (mkdir(*directory, 0700) == 0) {
            snprintf(*temporary, extent + 8, "%s/image", *directory);
            return 1;
        }
        if (errno != EEXIST)
            break;
    }
    return 0;
}

/* DOS Rename refuses an occupied destination. POSIX rename replaces it. */
static int PublishImage(const char *temporary, const char *path)
{
#ifdef __AROS__
    if (!Rename((CONST_STRPTR)temporary, (CONST_STRPTR)path)) {
        fprintf(stderr, "%s: could not publish image (DOS error %ld)\n", path, (long)IoErr());
        return 0;
    }
    return 1;
#else
    if (link(temporary, path) != 0) {
        perror(path);
        return 0;
    }
    return 1;
#endif
}

static int WriteImage(void *context, uint64_t offset, const void *data, uint32_t bytes)
{
    FILE *file = context;

#ifdef __AROS__
    if (fseeko64(file, offset, SEEK_SET) != 0)
#else
    if (fseeko(file, offset, SEEK_SET) != 0)
#endif
        return 0;
    return fwrite(data, 1, bytes, file) == bytes;
}

#ifndef __AROS__
static int ExtendImage(void *context, uint64_t bytes)
{
    FILE *file = context;

    return ftruncate(fileno(file), bytes) == 0;
}
#endif

static int FlushImage(void *context)
{
    return fflush(context) == 0;
}

static int CreateImage(const char *path, const char *label, const char *size, const char *start)
{
    char *end, *directory = NULL, *temporary = NULL;
    unsigned long mib;
    uint64_t bytes, partition_start;
    struct stat existing;
    struct timeval now;
    int ok = 0, reserved = 0;
    FILE *out;
    struct NTFSFormatOutput output = { .write = WriteImage, .flush = FlushImage };

    errno = 0;
    mib = strtoul(size, &end, 10);
    if (*end || errno || mib < NTFS_FORMAT_MIN_MIB || mib > NTFS_FORMAT_MAX_MIB) {
        fprintf(stderr, "Image size must be %u to %u MiB\n", NTFS_FORMAT_MIN_MIB, NTFS_FORMAT_MAX_MIB);
        return 0;
    }
    bytes = (uint64_t)mib * 1024 * 1024;
#ifndef __AROS__
    output.extend = ExtendImage;
#endif
    errno = 0;
    partition_start = strtoull(start, &end, 10);
    if (!*start || *end || errno || strspn(start, "0123456789") != strlen(start) ||
        !JournalPartitionStartFits(partition_start, bytes + NTFS_JOURNAL_UNITS * IMAGE_CLUSTER)) {
        fputs("Partition start must be a decimal 512-byte sector on a 4 KiB boundary within the device address range\n",
              stderr);
        return 0;
    }
    if (!NTFSFormatLabel(label)) {
        fputs("Use a 1 to 29 character label with ASCII letters, digits, spaces, '-' or '_'\n", stderr);
        return 0;
    }
    if (stat(path, &existing) == 0) {
        errno = EEXIST;
        perror(path);
        return 0;
    }
    reserved = ReserveDirectory(path, &directory, &temporary);
    if (!reserved) {
        perror(path);
        goto done;
    }
    output.buffer = malloc(NTFS_FORMAT_BUFFER_BYTES);
    if (!output.buffer || gettimeofday(&now, NULL) != 0) {
        perror(temporary);
        goto done;
    }
    output.time = ((uint64_t)now.tv_sec + 11644473600ULL) * 10000000 + now.tv_usec * 10;
    output.serial = ((uint64_t)now.tv_sec << 32) | ((uint32_t)now.tv_usec << 12) |
        ((uint32_t)getpid() & 4095u);
    out = fopen(temporary, "w+b");
    if (!out) {
        perror(temporary);
        goto done;
    }
    output.context = out;
    ok = FormatNTFS(&output, bytes, label, partition_start) && CheckVolumeImage(out);
    if (fclose(out) != 0)
        ok = 0;
    if (!ok)
        fprintf(stderr, "The new NTFS image could not be created and checked: %s\n", path);
    else
        ok = PublishImage(temporary, path);

done:
    free(output.buffer);
    if (reserved) {
        remove(temporary);
        rmdir(directory);
    }
    free(temporary);
    free(directory);
    return ok;
}

int main(int argc, char **argv)
{
    FILE *image;
    int ok;

    if (argc >= 4 && argc <= 6 && !strcmp(argv[1], "format"))
        return CreateImage(argv[2], argv[3], argc >= 5 ? argv[4] : "64", argc == 6 ? argv[5] : "0") ? 0 : 20;

    if (argc != 3 || strcmp(argv[1], "check") != 0) {
        fputs("Usage: NTFSVolume check IMAGE\n"
              "       NTFSVolume format NEW_IMAGE LABEL [SIZE_MIB [START_SECTOR]]\n"
              "START_SECTOR binds the journal to its destination partition in 512-byte sectors (default 0).\n",
              stderr);
        return 20;
    }
    image = fopen(argv[2], "rb");
    if (!image) {
        perror(argv[2]);
        return 20;
    }
    ok = CheckVolumeImage(image);
    if (fclose(image) != 0) {
        perror(argv[2]);
        return 20;
    }
    return ok ? 0 : 20;
}
