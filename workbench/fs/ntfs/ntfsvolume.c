/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */

#define _FILE_OFFSET_BITS 64
#define _XOPEN_SOURCE 700

#include <errno.h>
#include <inttypes.h>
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
#include "ntfs_log_image.h"
#include "ntfs_log_plan.h"
#include "ntfs_log_write.h"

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
        !JournalPartitionStartFits(partition_start, bytes + NTFS_JOURNAL_TAIL_UNITS * IMAGE_CLUSTER)) {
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

static int CountLogRedo(void *context, const struct NTFSLogTarget *target,
                        const struct NTFSLogRecord *record, const struct NTFSLogUpdate *update, int undo)
{
    uint64_t *redo = context;

    (void)target;
    (void)record;
    (void)update;
    if (!undo)
        ++*redo;
    return 1;
}

static int ReadImage(void *context, uint64_t offset, void *data, uint32_t bytes)
{
    FILE *file = context;

#ifdef __AROS__
    if (fseeko64(file, offset, SEEK_SET) != 0)
#else
    if (fseeko(file, offset, SEEK_SET) != 0)
#endif
        return 0;
    return fread(data, 1, bytes, file) == bytes;
}

static int InspectImageLog(FILE *file)
{
    struct stat file_info;
    struct NTFSImageIO io;
    struct NTFSLogImage *image;
    const struct NTFSLogSource *source;
    struct NTFSLogWalk *walk;
    struct NTFSLogAnalysis analysis;
    uint8_t header[NTFS_LOG_SECTOR_BYTES];
    uint32_t bytes;
    void *scratch;
    enum NTFSLogState state;
    int ok = 0;

    if (fstat(fileno(file), &file_info) != 0 || file_info.st_size < 0)
        return 0;
    io = (struct NTFSImageIO){ .volume = { file, file_info.st_size, ReadImage } };
    image = NTFSOpenLogImage(&io);
    if (!image) {
        fputs("Could not locate the native NTFS log in this image\n", stderr);
        return 0;
    }
    source = NTFSLogImageSource(image);
    if (!NTFSReadLogHeader(source, header) ||
        !(bytes = NTFSLogScratchBytes(header)) || !(scratch = malloc(bytes)))
        goto done;
    state = NTFSInspectRecoveryLog(source, header, scratch, bytes);
    free(scratch);
    if (state == NTFS_LOG_CLEAN) {
        puts("The native NTFS log is clean");
        ok = 1;
    } else if (state == NTFS_LOG_PENDING) {
        walk = NTFSOpenLogWalk(source, NULL, 0);
        puts("The native NTFS log requires recovery");
        if (walk) {
            uint64_t redo = 0;
            int matched = NTFSVisitLogUpdates(walk, &analysis, CountLogRedo, &redo, NULL);

            if (!matched && !NTFSAnalyzeLog(walk, &analysis)) {
                NTFSCloseLogWalk(walk);
                goto done;
            }
            printf("Checkpoint LSN 0x%" PRIx64 ", last LSN 0x%" PRIx64 "\n"
                   "Records to examine for redo from LSN 0x%" PRIx64 ": %" PRIu64 "\n"
                   "Dirty pages at the checkpoint: %" PRIu32 "\n"
                   "Unfinished transactions with undo work: %" PRIu32 " (%" PRIu64 " records)\n",
                   analysis.checkpoint, analysis.newest, analysis.redo_start, analysis.records,
                   analysis.dirty_pages, analysis.transactions, analysis.undo_records);
            if (matched)
                printf("Redo records with a matching dirty page: %" PRIu64 "\n", redo);
            else
                puts("Could not match the redo records to their targets");
            ok = 1;
        }
        NTFSCloseLogWalk(walk);
    }

done:
    if (!ok)
        fputs("Could not analyze the native NTFS log\n", stderr);
    NTFSCloseLogImage(image);
    return ok;
}

static int CopyImage(FILE *in, FILE *out, uint64_t bytes)
{
    const unsigned capacity = 65536;
    void *buffer = malloc(capacity);
    int ok = 0;

    if (!buffer)
        return 0;
    while (bytes) {
        unsigned part = bytes < capacity ? bytes : capacity;

        if (fread(buffer, 1, part, in) != part || fwrite(buffer, 1, part, out) != part)
            goto done;
        bytes -= part;
    }
    ok = fgetc(in) == EOF && !ferror(in) && fflush(out) == 0;
done:
    free(buffer);
    return ok;
}

static int SameSource(const struct stat *original, const struct stat *after)
{
#if defined(__linux__) && !defined(__AROS__)
    if (original->st_mtim.tv_nsec != after->st_mtim.tv_nsec ||
        original->st_ctim.tv_nsec != after->st_ctim.tv_nsec)
        return 0;
#endif
    return original->st_size == after->st_size && original->st_mtime == after->st_mtime &&
        original->st_ctime == after->st_ctime;
}

/* Recovery covers the volume and its backup boot sector. On an AROS
 * formatted partition it leaves the idle journal after them alone. */
static uint64_t RecoveryBytes(FILE *image, uint64_t bytes)
{
    const struct NTFSLogSource partition = { image, bytes, ReadImage };
    uint8_t boot[512];
    uint64_t sectors;

    if (!ReadImage(image, 0, boot, sizeof(boot)))
        return bytes;
    sectors = NTFSGet64(boot + 40);
    if (sectors < UINT64_MAX / 512 && sectors + 1 < bytes / 512 &&
        NTFSAROSJournalIdle(&partition, sectors))
        return (sectors + 1) * 512;
    return bytes;
}

static int EditImage(const char *source, const char *path, const struct NTFSStagedWrite *changes,
                     unsigned count)
{
    char *directory = NULL, *temporary = NULL;
    FILE *in = NULL, *out = NULL;
    struct stat original, after;
    struct NTFSNativeIO io;
    enum NTFSResidentRecovery native = NTFS_RESIDENT_RECOVERY_NONE;
    uint64_t applied[2];
    int hibernated = 0;
    int ok = 0, reserved = 0, edited;

    in = fopen(source, "rb");
    if (!in || fstat(fileno(in), &original) != 0 || !S_ISREG(original.st_mode) || original.st_size <= 0) {
        fprintf(stderr, "Could not open a regular NTFS volume image at %s\n", source);
        goto done;
    }
    if (stat(path, &after) == 0) {
        errno = EEXIST;
        perror(path);
        goto done;
    }
    reserved = ReserveDirectory(path, &directory, &temporary);
    if (!reserved || !(out = fopen(temporary, "w+b"))) {
        perror(path);
        goto done;
    }
    if (!CopyImage(in, out, original.st_size) || fstat(fileno(in), &after) != 0 ||
        !SameSource(&original, &after)) {
        fputs("Could not make a stable copy of the source NTFS image\n", stderr);
        goto done;
    }
    io = (struct NTFSNativeIO){ .image = {
        .volume = { out, count ? original.st_size : RecoveryBytes(out, original.st_size), ReadImage },
        .write = WriteImage, .flush = FlushImage
    } };
    if (count) {
        edited = NTFSStageResidentWrites(&io.image, changes, count);
    } else {
        /* Recover the handler's interrupted publications before walking
         * Windows records. Incomplete preparations have no redo to read. */
        native = NTFSRecoverResidentWrite(&io);
        if (native == NTFS_RESIDENT_RECOVERY_NONE)
            edited = NTFSRecoverLogImage(&io.image, applied, &hibernated);
        else
            edited = native == NTFS_RESIDENT_RECOVERY_COMPLETE;
    }
    if (!edited || fflush(out) != 0) {
        fputs(count ? "Could not stage the native NTFS transaction on the image copy\n" :
              hibernated ? "Recovery is unavailable for images containing hiberfil.sys\n" :
              native == NTFS_RESIDENT_RECOVERY_REJECTED ? "Could not verify the interrupted AROS NTFS log\n" :
              "Could not recover the native NTFS log on the image copy\n", stderr);
        goto done;
    }
#ifndef __AROS__
    if (fsync(fileno(out)) != 0) {
        perror(path);
        goto done;
    }
#endif
    ok = fclose(out) == 0;
    out = NULL;
    if (ok)
        ok = PublishImage(temporary, path);
    else
        perror(path);
    if (ok && count == 1)
        puts("Staged one NTFS overwrite in the native log for replay");
    else if (ok && count)
        printf("Staged %u NTFS overwrites in one native transaction\n", count);
    if (ok && !count) {
        if (native == NTFS_RESIDENT_RECOVERY_COMPLETE)
            puts("Recovered the interrupted AROS NTFS log on the image copy");
        else
            printf("Applied %" PRIu64 " redo and %" PRIu64 " undo records to the image copy\n",
                   applied[0], applied[1]);
    }
done:
    if (out)
        fclose(out);
    if (in)
        fclose(in);
    if (reserved) {
        remove(temporary);
        rmdir(directory);
    }
    free(temporary);
    free(directory);
    return ok;
}

static int ReadStagedWrite(struct NTFSStagedWrite *change, const char *record, const char *offset,
                           const char *payload)
{
    unsigned long start;
    FILE *data;
    char *end;
    int ok;

    errno = 0;
    change->record = strtoull(record, &end, 10);
    if (errno || !*record || *end || change->record > UINT32_MAX || strspn(record, "0123456789") != strlen(record)) {
        fputs("RECORD must be an unsigned 32-bit record number\n", stderr);
        return 0;
    }
    errno = 0;
    start = strtoul(offset, &end, 10);
    if (errno || !*offset || *end || start >= sizeof(change->data) || strspn(offset, "0123456789") != strlen(offset)) {
        fprintf(stderr, "OFFSET must be between 0 and %u bytes\n", (unsigned)sizeof(change->data) - 1);
        return 0;
    }
    change->offset = start;
    data = fopen(payload, "rb");
    if (!data) {
        perror(payload);
        return 0;
    }
    change->bytes = fread(change->data, 1, sizeof(change->data), data);
    ok = change->bytes && fgetc(data) == EOF && !ferror(data);
    if (fclose(data) != 0)
        ok = 0;
    if (!ok) {
        fprintf(stderr, "DATAFILE must contain 1 to %u bytes and be readable\n", (unsigned)sizeof(change->data));
        return 0;
    }
    return 1;
}

static int StageImage(const char *source, const char *path, unsigned count, char *const *args)
{
    struct NTFSStagedWrite *changes;
    unsigned i;
    int ok = 0;

    if (count > NTFS_STAGE_MAX_WRITES) {
        fprintf(stderr, "Stage-overwrite accepts up to %u records at once\n", NTFS_STAGE_MAX_WRITES);
        return 0;
    }
    changes = malloc(count * sizeof(*changes));
    if (!changes)
        return 0;
    for (i = 0; i < count; ++i)
        if (!ReadStagedWrite(&changes[i], args[3 * i], args[3 * i + 1], args[3 * i + 2]))
            goto done;
    ok = EditImage(source, path, changes, count);
done:
    free(changes);
    return ok;
}

int main(int argc, char **argv)
{
    FILE *image;
    int ok;

    if (argc == 4 && !strcmp(argv[1], "recover"))
        return EditImage(argv[2], argv[3], NULL, 0) ? 0 : 20;
    if (argc >= 7 && (argc - 4) % 3 == 0 && !strcmp(argv[1], "stage-overwrite"))
        return StageImage(argv[2], argv[3], (argc - 4) / 3, argv + 4) ? 0 : 20;

    if (argc >= 4 && argc <= 6 && !strcmp(argv[1], "format"))
        return CreateImage(argv[2], argv[3], argc >= 5 ? argv[4] : "64", argc == 6 ? argv[5] : "0") ? 0 : 20;

    if (argc != 3 || (strcmp(argv[1], "check") && strcmp(argv[1], "log"))) {
        fputs("Usage: NTFSVolume check IMAGE\n"
              "       NTFSVolume log IMAGE\n"
              "       NTFSVolume recover IMAGE NEW_IMAGE\n"
              "       NTFSVolume stage-overwrite IMAGE NEW_IMAGE RECORD OFFSET DATAFILE [RECORD OFFSET DATAFILE ...]\n"
              "       NTFSVolume format NEW_IMAGE LABEL [SIZE_MIB [START_SECTOR]]\n"
              "START_SECTOR binds the journal to its destination partition in 512-byte sectors (default 0).\n"
              "Recover takes an offline raw NTFS 3.1 volume image with an LFS 1.1 or 2.0 log.\n"
              "Stage-overwrite requires a clean log and writes one transaction for distinct resident records.\n"
              "Use recover to apply the staged transaction. An ntfs-3g mount may discard it.\n",
              stderr);
        return 20;
    }
    image = fopen(argv[2], "rb");
    if (!image) {
        perror(argv[2]);
        return 20;
    }
    ok = !strcmp(argv[1], "log") ? InspectImageLog(image) : CheckVolumeImage(image);
    if (fclose(image) != 0) {
        perror(argv[2]);
        return 20;
    }
    return ok ? 0 : 20;
}
