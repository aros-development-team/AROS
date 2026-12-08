/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_WRITE_H
#define NTFS_LOG_WRITE_H

#include "ntfs_log_image.h"

/* Native commit/repair validates log pages without building a replay overlay. */
#define NTFS_NATIVE_LOG_BYTES (64u * 1024 * 1024)
#define NTFS_WRITE_LOG_PAGE 4096u
#define NTFS_WRITE_LOG_HOME ((2u + NTFS_LOG1_TAIL_PAGES) * NTFS_WRITE_LOG_PAGE)

/* Both supported native layouts use 4 KiB restart and record pages. */
static inline unsigned NTFSNativeLogHome(unsigned major)
{
    return major == 2 ? (2u + NTFS_LOG2_TAIL_PAGES) * NTFS_WRITE_LOG_PAGE : NTFS_WRITE_LOG_HOME;
}

static inline unsigned NTFSNativeLogTail(unsigned major, unsigned copy)
{
    return (2u + copy * (major == 2 ? NTFS_LOG2_TAIL_PAGES / 2u : 1u)) * NTFS_WRITE_LOG_PAGE;
}
#define NTFS_STAGE_MAX_WRITES 256u
#define NTFS_NATIVE_FILE_BYTES 1024u
#define NTFS_RESIZE_RECORDS 2u
#define NTFS_NATIVE_RECORDS 3u

struct NTFSStagedWrite {
    uint64_t record;
    unsigned offset, bytes;
    uint8_t data[1024];
};

struct NTFSResidentWrite {
    uint64_t reference, vcn, lcn;
    uint16_t sector_in_cluster, sectors_per_cluster, value_offset, bytes;
    const uint8_t *before_record, *after, *after_record;
    int raw_file;
};

struct NTFSNativeBitmap {
    uint64_t reference, vcn, lcn, at;
    uint32_t bit, count, type;
    uint16_t sectors_per_cluster;
    int allocate;
};

#define NTFS_NATIVE_BITMAPS 6u
/* Reserve one operation for the MFT bitmap when deleting a file. */
#define NTFS_NATIVE_DATA_RUNS (NTFS_NATIVE_BITMAPS - 1u)

struct NTFSNativeBitmaps {
    struct NTFSNativeBitmap maps[NTFS_NATIVE_BITMAPS];
    unsigned count;
};

struct NTFSNativeDataRun {
    uint64_t lcn, clusters;
};

struct NTFSNativeAllocation {
    uint64_t old_size, size, old_clusters, clusters;
    unsigned resident_offset, count;
    struct NTFSNativeDataRun runs[NTFS_NATIVE_DATA_RUNS];
};

enum NTFSNativeResize {
    NTFS_NATIVE_RESIZE_UNSUPPORTED, NTFS_NATIVE_RESIZE_COMPLETE, NTFS_NATIVE_RESIZE_NO_SPACE
};

struct NTFSNativeFileEdit {
    struct NTFSResidentWrite changes[NTFS_NATIVE_RECORDS];
    uint8_t before[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
    uint8_t after[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
};

struct NTFSNativeIO {
    struct NTFSImageIO image;
    int (*read_log)(void *, uint64_t, void *, uint32_t);
};

enum NTFSNativeRename {
    NTFS_NATIVE_RENAME_UNSUPPORTED,
    NTFS_NATIVE_RENAME_COMPLETE,
    NTFS_NATIVE_RENAME_UNCHANGED,
    NTFS_NATIVE_RENAME_EXISTS,
    NTFS_NATIVE_RENAME_NO_SPACE,
    NTFS_NATIVE_RENAME_LOOP,
    NTFS_NATIVE_RENAME_STALE
};

enum NTFSNativeDelete {
    NTFS_NATIVE_DELETE_UNSUPPORTED,
    NTFS_NATIVE_DELETE_COMPLETE,
    NTFS_NATIVE_DELETE_NOT_EMPTY,
    NTFS_NATIVE_DELETE_STALE
};

struct NTFSNativeName {
    uint64_t parent;
    const uint8_t *text;
    unsigned units;
};

struct NTFSNativeNewFile {
    struct NTFSNativeName name;
    uint64_t time;
    int directory;
};

enum NTFSNativeCreate {
    NTFS_NATIVE_CREATE_UNSUPPORTED,
    NTFS_NATIVE_CREATE_COMPLETE,
    NTFS_NATIVE_CREATE_EXISTS,
    NTFS_NATIVE_CREATE_NO_SPACE,
    NTFS_NATIVE_CREATE_CANCELLED
};

typedef int (*NTFSReserveCreated)(void *, uint64_t, unsigned, const uint8_t *);

enum NTFSNativeCreate NTFSCommitCreate(const struct NTFSNativeIO *, const struct NTFSNativeNewFile *,
                                       NTFSReserveCreated, void *, uint8_t *);
enum NTFSNativeCreate NTFSLogImageFindCreateSlot(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t *);
int NTFSLogImageLoadCreateParent(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t *);
int NTFSLogImageCreateTarget(const uint8_t *, struct NTFSNativeNewFile *);
enum NTFSNativeCreate NTFSLogImagePlanCreate(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, const struct NTFSNativeNewFile *, struct NTFSNativeBitmap *,
                                             unsigned *);

struct NTFSLogImage *NTFSOpenNativeLogImage(const struct NTFSNativeIO *);
enum NTFSNativeResize NTFSCommitNativeResize(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                             uint64_t, uint64_t, const uint8_t *, uint8_t *, int64_t *);
int NTFSLogImageLoadFileAndParent(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t);
int NTFSLogImagePlanResize(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, unsigned);
int NTFSLogImageAllocationEdit(const uint8_t *, const uint8_t *);
enum NTFSNativeResize NTFSLogImagePlanAllocation(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                uint64_t, uint64_t, const uint8_t *, struct NTFSNativeAllocation *,
                                                struct NTFSNativeBitmaps *);
enum NTFSNativeDelete NTFSCommitDelete(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t *);
unsigned NTFSLogImageDeleteRecordCount(const uint8_t *);
enum NTFSNativeDelete NTFSLogImagePlanDelete(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, struct NTFSNativeBitmaps *, int);
enum NTFSNativeRename NTFSCommitRename(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t,
                                       const uint8_t *, unsigned, unsigned *);
enum NTFSNativeRename NTFSLogImagePlanRename(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, const struct NTFSNativeName *, unsigned *, unsigned *);
int NTFSLogImageRenameTarget(const uint8_t *, const uint8_t *, struct NTFSNativeName *, unsigned *);
int NTFSLogImageLoadRenameParent(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, uint64_t *);
int NTFSCommitResidentWrite(const struct NTFSNativeIO *, uint64_t, uint16_t,
                             unsigned, const uint8_t *, unsigned, uint8_t *);
int NTFSStageResidentWrites(const struct NTFSImageIO *, const struct NTFSStagedWrite *, unsigned);
enum NTFSResidentRecovery {
    NTFS_RESIDENT_RECOVERY_NONE,
    NTFS_RESIDENT_RECOVERY_COMPLETE,
    NTFS_RESIDENT_RECOVERY_IO_ERROR,
    NTFS_RESIDENT_RECOVERY_REJECTED /* Identified an AROS transaction but could not verify recovery. */
};
enum NTFSResidentRecovery NTFSRecoverResidentWrite(const struct NTFSNativeIO *);
int NTFSLogImageDescribeResident(const struct NTFSLogImage *, struct NTFSResidentWrite *,
                                 const uint8_t *, uint64_t);
int NTFSLogImageResidentWrite(const struct NTFSLogImage *, struct NTFSResidentWrite *,
                             uint8_t *, uint64_t, unsigned, const uint8_t *, unsigned);
int NTFSLogImageWriteLSN(const struct NTFSLogImage *, uint64_t *);
int NTFSLogImageWriteLog(const struct NTFSLogImage *, const uint8_t *, uint8_t *, unsigned,
                         const uint8_t *, unsigned, int);
int NTFSLogImageNativePlacement(const struct NTFSLogImage *);
int NTFSLogImageWriteLogSectors(const struct NTFSLogImage *, uint64_t, const uint8_t *, unsigned);
int NTFSLogImagePublishRestart(const struct NTFSLogImage *, unsigned, const uint8_t *);
int NTFSLogImagePublishRestarts(const struct NTFSLogImage *, const uint8_t *);
int NTFSLogImageFlush(const struct NTFSLogImage *);

#endif
