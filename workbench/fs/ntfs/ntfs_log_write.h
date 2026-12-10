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
#define NTFS_NATIVE_INDEX_BYTES 4096u
#define NTFS_NATIVE_INDEX_PREFIX 1536u
#define NTFS_NATIVE_EARLY_INDEX_PREFIX 1344u
#define NTFS_NATIVE_INDEX_MAX_BLOCKS 512u
#define NTFS_NATIVE_INDEX_BITMAPS 2u

struct NTFSStagedWrite {
    uint64_t record;
    unsigned offset, bytes;
    uint8_t data[1024];
};

struct NTFSResidentWrite {
    uint64_t reference, vcn, lcn;
    uint16_t sector_in_cluster, sectors_per_cluster, attribute_offset, value_offset, bytes;
    const uint8_t *before_record, *after, *after_record;
    int raw_file;
    int mft_mirror;
};

struct NTFSNativeBitmap {
    uint64_t reference, vcn, lcn, at;
    uint32_t bit, count, type;
    uint16_t sectors_per_cluster;
    int allocate;
};

#define NTFS_NATIVE_INLINE_BITMAPS 6u
#define NTFS_NATIVE_BITMAPS 12u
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

#define NTFS_NATIVE_MFT_GROW_RECORDS 64u

struct NTFSNativeMFTGrowth {
    struct NTFSNativeDataRun records;
    uint64_t first_record, bitmap_lcn;
    uint64_t existing_at[NTFS_NATIVE_MFT_GROW_RECORDS];
    unsigned existing_records;
    struct {
        uint64_t sector_at;
        unsigned offset, bytes;
    } bitmap_tail[2];
    unsigned bitmap_sectors;
};

enum NTFSNativeResize {
    NTFS_NATIVE_RESIZE_UNSUPPORTED, NTFS_NATIVE_RESIZE_COMPLETE, NTFS_NATIVE_RESIZE_NO_SPACE
};

struct NTFSNativeFileEdit {
    unsigned source_instance;
    struct NTFSResidentWrite changes[NTFS_NATIVE_RECORDS];
    uint8_t before[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
    uint8_t after[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
};

struct NTFSNativeIndexPosition {
    unsigned ordinal, vcn;
};

struct NTFSNativeIndexPositions {
    unsigned count;
    struct NTFSNativeIndexPosition entries[];
};

struct NTFSNativeIndexPreimage {
    const uint8_t *data, *second;
    unsigned bytes, second_bytes;
};

struct NTFSNativeIndexReplacement {
    struct NTFSNativeAllocation allocation;
    struct NTFSNativeIndexPositions *positions;
    struct NTFSNativeIndexEdit *in_place, *second_in_place;
    unsigned replaced;
    unsigned pivot_ordinal;
    unsigned old_pivot;
    uint64_t vcn;
    uint8_t blocks[];
};

#define NTFS_NATIVE_NAME_EDITS (NTFS_NATIVE_FILE_BYTES / 88u)
#define NTFS_NATIVE_NAME_DUP_BYTES 56u
#define NTFS_NATIVE_RESIZE_PAGES (1u + NTFS_NATIVE_NAME_EDITS)
#define NTFS_NATIVE_TX_PAGES (NTFS_NATIVE_RESIZE_PAGES + 1u)

struct NTFSNativeIndexEdit {
    uint64_t reference, physical, vcn;
    unsigned bytes, ordinal_base, name_count;
    int bitmap_first, compact;
    uint16_t name_offsets[NTFS_NATIVE_NAME_EDITS];
    uint8_t before[NTFS_NATIVE_INDEX_BYTES], after[NTFS_NATIVE_INDEX_BYTES];
    uint8_t original[NTFS_NATIVE_INDEX_BYTES], home[NTFS_NATIVE_INDEX_BYTES];
};

/* A mounted handler recognizes the clean log it last published. */
struct NTFSNativeWriteState {
    uint64_t closed_lsn, log_size;
    uint16_t restart_tag;
};

struct NTFSNativeIO {
    struct NTFSImageIO image;
    int (*read_log)(void *, uint64_t, void *, uint32_t);
    int (*scan_floor)(void *, const struct NTFSLogImage *, uint64_t *);
    struct NTFSNativeWriteState *state;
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
    NTFS_NATIVE_DELETE_STALE,
    NTFS_NATIVE_DELETE_REPACK
};

struct NTFSNativeName {
    uint64_t parent;
    const uint8_t *text;
    unsigned units, name_space;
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
    NTFS_NATIVE_CREATE_CANCELLED,
    NTFS_NATIVE_CREATE_MFT_FULL,
    NTFS_NATIVE_CREATE_STALE
};

typedef int (*NTFSReserveCreated)(void *, uint64_t, unsigned, uint64_t, const uint8_t *);

enum NTFSNativeCreate NTFSCommitCreate(const struct NTFSNativeIO *, const struct NTFSNativeNewFile *,
                                       NTFSReserveCreated, void *, uint8_t *, int64_t *, unsigned *,
                                       struct NTFSNativeIndexPositions **);
enum NTFSNativeCreate NTFSCommitLink(const struct NTFSNativeIO *, const struct NTFSNativeNewFile *,
                                     uint64_t, uint16_t, uint8_t *, unsigned *, int64_t *,
                                     struct NTFSNativeIndexPositions **);
int NTFSLogImageLoadLink(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, uint64_t *);
int NTFSLogImageLoadLinkLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, const struct NTFSNativeName *,
                             struct NTFSNativeIndexEdit *, const uint8_t *, unsigned);
unsigned NTFSNativeDOSAlias(const uint8_t *, uint64_t, uint8_t *);
int NTFSLogImageLinkTarget(const uint8_t *, const uint8_t *, struct NTFSNativeNewFile *);
enum NTFSNativeCreate NTFSLogImagePlanLink(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t,
                                           const struct NTFSNativeNewFile *, unsigned *, struct NTFSNativeIndexEdit *,
                                           struct NTFSNativeBitmaps *, struct NTFSNativeIndexReplacement **, const uint8_t *);
enum NTFSNativeCreate NTFSLogImageFindCreateSlot(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t *);
enum NTFSNativeCreate NTFSCommitMFTGrowth(const struct NTFSNativeIO *, int64_t *);
enum NTFSNativeCreate NTFSLogImagePlanMFTGrowth(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                               struct NTFSNativeMFTGrowth *, struct NTFSNativeBitmaps *,
                                               const uint8_t *);
int NTFSLogImageMFTMirrorHome(const struct NTFSLogImage *, uint64_t);
int NTFSLogImageInitMFTGrowth(const struct NTFSLogImage *, const struct NTFSNativeMFTGrowth *, int);
int NTFSLogImageLoadCreateParent(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t *);
int NTFSLogImageCreateTarget(const uint8_t *, struct NTFSNativeNewFile *);
enum NTFSNativeCreate NTFSLogImagePlanCreate(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, const struct NTFSNativeNewFile *, struct NTFSNativeBitmaps *,
                                             unsigned *, struct NTFSNativeIndexReplacement **, const uint8_t *);

enum NTFSNativeCreate NTFSLogImagePlanSplitCreate(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                  uint64_t, const struct NTFSNativeNewFile *,
                                                  struct NTFSNativeBitmaps *, unsigned *,
                                                  struct NTFSNativeIndexReplacement **, const uint8_t *);

enum NTFSNativeCreate NTFSLogImagePlanIndexCreate(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                  uint64_t, const struct NTFSNativeNewFile *,
                                                  struct NTFSNativeBitmap *, unsigned *,
                                                  struct NTFSNativeIndexEdit *, const uint8_t *, unsigned);
int NTFSLogImageCheckIndexMount(const struct NTFSLogImage *, struct NTFSNativeIndexEdit *const *,
                                unsigned, const uint8_t *);

struct NTFSLogImage *NTFSOpenNativeLogImage(const struct NTFSNativeIO *);
enum NTFSNativeResize NTFSCommitNativeResize(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                             uint64_t, uint64_t, const uint8_t *, uint8_t *, int64_t *);
int NTFSLogImageLoadNamespaceFile(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, unsigned);
int NTFSLogImageUnlinkInstance(const uint8_t *, const uint8_t *, unsigned *);
int NTFSLogImageLoadParentLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                               unsigned, struct NTFSNativeIndexEdit **, const uint8_t *, unsigned);
struct NTFSNativeResizeRoot {
    uint8_t before[NTFS_NATIVE_FILE_BYTES], after[NTFS_NATIVE_FILE_BYTES];
};

struct NTFSNativeResizeIndexes {
    struct NTFSNativeResizeRoot *roots[NTFS_NATIVE_NAME_EDITS];
    struct NTFSNativeIndexEdit *leaves[NTFS_NATIVE_NAME_EDITS];
    struct NTFSResidentWrite changes[NTFS_NATIVE_RESIZE_PAGES];
    unsigned leaf_count;
};

unsigned NTFSLogImageLoadResizeIndexes(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t,
                                        uint16_t, struct NTFSNativeResizeIndexes *);
int NTFSLogImageRestoreResizeRoot(struct NTFSNativeFileEdit *, struct NTFSNativeResizeIndexes *,
                                 uint64_t, const uint8_t *);
struct NTFSNativeIndexNameUndo {
    uint64_t lsn, vcn;
    unsigned count;
    struct {
        const uint8_t *data;
        unsigned offset;
    } names[NTFS_NATIVE_NAME_EDITS];
};

int NTFSLogImageRestoreResizeLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                 struct NTFSNativeResizeIndexes *, uint64_t, const uint8_t *, unsigned,
                                 const struct NTFSNativeIndexNameUndo *);
int NTFSLogImagePlanResize(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, unsigned,
                           struct NTFSNativeResizeIndexes *);
int NTFSLogImageAllocationEdit(const uint8_t *, const uint8_t *);
enum NTFSNativeResize NTFSLogImagePlanAllocation(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                uint64_t, uint64_t, const uint8_t *, struct NTFSNativeAllocation *,
                                                struct NTFSNativeBitmaps *, struct NTFSNativeResizeIndexes *);
enum NTFSNativeDelete NTFSCommitDelete(const struct NTFSNativeIO *, uint64_t, uint16_t, unsigned, int64_t *,
                                       unsigned *, unsigned *, struct NTFSNativeIndexPositions **);
unsigned NTFSLogImageDeleteRecordCount(const uint8_t *);
int NTFSLogImageLoadDeleteParent(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, unsigned);
int NTFSLogImageCompactAfterDelete(struct NTFSNativeFileEdit *, const struct NTFSNativeIndexEdit *);
enum NTFSNativeDelete NTFSLogImagePlanDelete(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, unsigned, struct NTFSNativeBitmaps *, int, struct NTFSNativeIndexEdit *,
                                             struct NTFSNativeIndexReplacement **, const uint8_t *,
                                             const struct NTFSNativeIndexPreimage *);
enum NTFSNativeRename NTFSCommitRename(const struct NTFSNativeIO *, uint64_t, uint16_t, unsigned, uint64_t,
                                       const uint8_t *, unsigned, unsigned *, uint64_t *, unsigned *, unsigned *, int64_t *,
                                       struct NTFSNativeIndexPositions **, struct NTFSNativeIndexPositions **);
enum NTFSNativeRename NTFSLogImagePlanRename(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, const struct NTFSNativeName *, unsigned *, unsigned *,
                                             struct NTFSNativeIndexEdit *, struct NTFSNativeIndexEdit *, struct NTFSNativeBitmaps *,
                                             struct NTFSNativeIndexReplacement **, const uint8_t *,
                                             struct NTFSNativeIndexReplacement **, const uint8_t *);
int NTFSLogImageRenameTargetRepacked(const struct NTFSLogImage *, const uint8_t *, const uint8_t *, uint64_t);
int NTFSLogImageLoadRenameLeaves(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                 const struct NTFSNativeName *, struct NTFSNativeIndexEdit **,
                                 struct NTFSNativeIndexEdit **);
int NTFSLogImageLoadRenameTarget(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                 const struct NTFSNativeName *, struct NTFSNativeIndexEdit **);
int NTFSLogImageRecoverRenameLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                  const struct NTFSNativeName *, struct NTFSNativeIndexEdit **,
                                  uint64_t, const uint8_t *, unsigned, int, int);
int NTFSLogImageRenameTarget(struct NTFSNativeFileEdit *, const uint8_t *, struct NTFSNativeName *, unsigned *);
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
int NTFSValidateCleanWriteLog(const struct NTFSLogSource *, const struct NTFSLogRestart *);
int NTFSLogImageWriteLSN(const struct NTFSLogImage *, uint64_t *);
int NTFSLogImageWriteLog(const struct NTFSLogImage *, const uint8_t *, uint8_t *, unsigned,
                         const uint8_t *, unsigned, unsigned, int);
int NTFSLogImageNativePlacement(const struct NTFSLogImage *);
int NTFSLogImageWriteLogSectors(const struct NTFSLogImage *, uint64_t, const uint8_t *, unsigned);
int NTFSLogImagePublishRestart(const struct NTFSLogImage *, unsigned, const uint8_t *, unsigned);
int NTFSLogImagePublishRestarts(const struct NTFSLogImage *, const uint8_t *, unsigned);
int NTFSLogImageFlush(const struct NTFSLogImage *);

#endif
