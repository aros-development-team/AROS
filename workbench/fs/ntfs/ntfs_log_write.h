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
#define NTFS_NATIVE_COMMENT_MAX 79u
#define NTFS_NATIVE_DELETE_WRITE_MASK 5u
#define NTFS_NATIVE_ARCHIVE_MASK 16u
#define NTFS_RESIZE_RECORDS 2u
#define NTFS_NATIVE_RECORDS 3u
#define NTFS_NATIVE_INDEX_BYTES 4096u
#define NTFS_NATIVE_INDEX_PREFIX 1536u
#define NTFS_NATIVE_FINAL_INDEX_PREFIX 1744u
#define NTFS_NATIVE_EARLY_INDEX_PREFIX 1344u
/* A staged descriptor adds a volume bitmap edit to the INDX log page.
 * Leave room there for the closing records. */
#define NTFS_NATIVE_SECURITY_INDEX_PREFIX (NTFS_NATIVE_INDEX_PREFIX - 32u)
/* Reserve room for local edits on small indexes. Repack larger trees densely. */
#define NTFS_NATIVE_INDEX_PREFIX_BLOCKS 512u
#define NTFS_NATIVE_INDEX_MAX_BLOCKS 2048u
#define NTFS_NATIVE_INDEX_BITMAPS 2u

/* The prefixes above leave room for one LCN in an INDX update. The
 * record lists every cluster of the block, and on smaller clusters
 * the extra LCNs take room from its redo and undo images. */
static inline unsigned NTFSNativeIndexLimit(unsigned prefix, uint32_t cluster_bytes)
{
    const unsigned clusters = cluster_bytes && cluster_bytes < NTFS_NATIVE_INDEX_BYTES ?
        NTFS_NATIVE_INDEX_BYTES / cluster_bytes : 1;

    return (prefix - (clusters - 1) * 4u) & ~7u;
}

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
#define NTFS_NATIVE_BITMAPS_PER_PAGE 12u
/* A resize can keep the complete mapping across multiple FILE records. */
#define NTFS_NATIVE_FILE_RUNS NTFS_NATIVE_FILE_BYTES
#define NTFS_NATIVE_BITMAP_PAGES 96u
#define NTFS_NATIVE_BITMAPS (NTFS_NATIVE_BITMAPS_PER_PAGE * NTFS_NATIVE_BITMAP_PAGES)
#define NTFS_NATIVE_BITMAPS_LOCAL (4u * NTFS_NATIVE_BITMAPS_PER_PAGE)
/* Preserve the inline allocation plan for the simpler metadata edits. */
#define NTFS_NATIVE_DATA_RUNS (NTFS_NATIVE_BITMAPS_LOCAL - 1u)

struct NTFSNativeBitmaps {
    struct NTFSNativeBitmap maps[NTFS_NATIVE_BITMAPS_LOCAL], *extra;
    unsigned count, extra_capacity;
};

static inline const struct NTFSNativeBitmap *NTFSNativeBitmapAt(const struct NTFSNativeBitmaps *bitmaps, unsigned i)
{
    return i < NTFS_NATIVE_BITMAPS_LOCAL ? &bitmaps->maps[i] : &bitmaps->extra[i - NTFS_NATIVE_BITMAPS_LOCAL];
}

struct NTFSNativeDataRun {
    uint64_t lcn, clusters;
};

/* valid and old_valid are the valid (initialized) lengths of a data
 * stream. Windows can leave them below the size. */
struct NTFSNativeAllocation {
    uint64_t old_size, size, old_clusters, clusters, old_valid, valid;
    unsigned resident_offset, count;
    struct NTFSNativeDataRun *extended_runs;
    struct NTFSNativeDataRun runs[NTFS_NATIVE_DATA_RUNS];
};

static inline const struct NTFSNativeDataRun *NTFSNativeRunList(const struct NTFSNativeAllocation *plan)
{
    return plan->extended_runs ? plan->extended_runs : plan->runs;
}

/* A growth allocates a quarter of the records in use, at least
 * NTFS_NATIVE_MFT_GROW_RECORDS. Publishing preallocated records takes
 * at most that many. The bitmap bytes of the largest growth can start
 * inside one sector and end inside another. */
#define NTFS_NATIVE_MFT_GROW_RECORDS 64u
#define NTFS_NATIVE_MFT_GROW_MAX 16384u
#define NTFS_NATIVE_MFT_GROW_TAIL (NTFS_NATIVE_MFT_GROW_MAX / 8 / 512 + 2)

struct NTFSNativeMFTGrowth {
    struct NTFSNativeDataRun records;
    uint64_t first_record, bitmap_lcn, bitmap_clusters;
    uint64_t existing_at[NTFS_NATIVE_MFT_GROW_RECORDS];
    unsigned existing_records;
    struct {
        uint64_t sector_at;
        unsigned offset, bytes;
    } bitmap_tail[NTFS_NATIVE_MFT_GROW_TAIL];
    unsigned bitmap_sectors;
};

enum NTFSNativeResize {
    NTFS_NATIVE_RESIZE_UNSUPPORTED, NTFS_NATIVE_RESIZE_COMPLETE, NTFS_NATIVE_RESIZE_NO_SPACE,
    NTFS_NATIVE_RESIZE_MFT_FULL
};

#define NTFS_NATIVE_SECURITY_BYTES 768u

struct NTFSNativeFileEdit {
    unsigned source_instance;
    struct NTFSResidentWrite changes[NTFS_NATIVE_RECORDS];
    uint8_t before[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
    uint8_t after[NTFS_NATIVE_RECORDS][NTFS_NATIVE_FILE_BYTES];
    /* A created or renamed directory can move its descriptor to staged
     * clusters. Recovery names the logged FILE image holding their runs. */
    const uint8_t *saved_file;
    struct NTFSNativeAllocation security;
    uint8_t security_data[NTFS_NATIVE_SECURITY_BYTES];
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
#define NTFS_NATIVE_TX_PAGES (NTFS_NATIVE_RESIZE_PAGES + NTFS_NATIVE_BITMAP_PAGES)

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
                                       NTFSReserveCreated, void *, uint8_t *, int64_t *, int64_t *, unsigned *,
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
                                                  struct NTFSNativeBitmaps *, unsigned *,
                                                  struct NTFSNativeIndexEdit *, const uint8_t *, unsigned);
int NTFSLogImageCheckIndexMount(const struct NTFSLogImage *, struct NTFSNativeIndexEdit *const *,
                                unsigned, const uint8_t *);

struct NTFSLogImage *NTFSOpenNativeLogImage(const struct NTFSNativeIO *);
enum NTFSNativeResize NTFSCommitNativeResize(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                             uint64_t, uint64_t, const uint8_t *, uint8_t *, int64_t *);
enum NTFSNativeResize NTFSCommitNativeValidWrite(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t,
                                                 uint64_t, const uint8_t *, unsigned, uint8_t *);
int NTFSLogImageLoadNamespaceFile(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, unsigned);
int NTFSLogImageUnlinkInstance(const uint8_t *, const uint8_t *, unsigned *);
int NTFSLogImageLoadParentLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                               unsigned, struct NTFSNativeIndexEdit **, const uint8_t *, unsigned);
struct NTFSNativeResizeRoot {
    uint8_t before[NTFS_NATIVE_FILE_BYTES], after[NTFS_NATIVE_FILE_BYTES];
};

struct NTFSNativeResizeExtent {
    uint64_t reference;
    uint8_t before[NTFS_NATIVE_FILE_BYTES], after[NTFS_NATIVE_FILE_BYTES];
};

struct NTFSNativeListReplacement {
    struct NTFSNativeAllocation allocation;
    uint8_t value[];
};

struct NTFSNativeResizeIndexes {
    struct NTFSNativeResizeRoot *roots[NTFS_NATIVE_NAME_EDITS];
    struct NTFSNativeIndexEdit *leaves[NTFS_NATIVE_NAME_EDITS];
    struct NTFSResidentWrite changes[NTFS_NATIVE_RESIZE_PAGES];
    struct NTFSNativeDataRun *allocation_runs;
    struct NTFSNativeResizeExtent *data_extents[NTFS_NATIVE_NAME_EDITS], *name_extent;
    struct NTFSNativeListReplacement *replacement_list;
    int64_t list_cluster_delta;
    unsigned data_extent_count, leaf_count;
};

unsigned NTFSLogImageLoadResizeIndexes(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t,
                                        uint16_t, struct NTFSNativeResizeIndexes *);
int NTFSLogImageHasAttributeList(const uint8_t *);
unsigned NTFSLogImagePlanListedDelete(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, unsigned,
                                      struct NTFSNativeResizeIndexes *, struct NTFSNativeBitmaps *, int, int64_t *);
int NTFSLogImageIsNameExtent(const uint8_t *);
int NTFSLogImageRestoreResizeRoot(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                 struct NTFSNativeResizeIndexes *, uint64_t, const uint8_t *);
struct NTFSNativeIndexNameUndo {
    uint64_t lsn, vcn;
    unsigned count;
    struct {
        const uint8_t *undo, *redo;
        unsigned offset;
    } names[NTFS_NATIVE_NAME_EDITS];
};

int NTFSLogImageRestoreResizeLeaf(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                 struct NTFSNativeResizeIndexes *, uint64_t, const uint8_t *, unsigned,
                                 const struct NTFSNativeIndexNameUndo *);
int NTFSLogImagePlanResize(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, unsigned,
                           struct NTFSNativeResizeIndexes *);
enum NTFSNativeResize NTFSCommitNativeSparseFill(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                                 uint64_t, const uint8_t *, unsigned, uint8_t *, int64_t *);
#define NTFS_NATIVE_COMPRESSION_CLUSTERS 16u
struct NTFSNativeCompressedChange {
    uint64_t offset, end; /* UINT64_MAX offset resizes EOF. */
    unsigned stored;
};
enum NTFSNativeResize NTFSCommitNativeCompressedEdit(const struct NTFSNativeIO *, uint64_t, uint16_t,
                           const struct NTFSNativeCompressedChange *, const uint8_t *, uint8_t *, int64_t *);
int NTFSLogImageIsCompressed(const uint8_t *);
int NTFSLogImageCompressedEdit(const uint8_t *, const uint8_t *);
enum NTFSNativeResize NTFSLogImagePlanCompressedWrite(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                           uint64_t, const struct NTFSNativeCompressedChange *, const uint8_t *,
                           struct NTFSNativeAllocation *, struct NTFSNativeBitmaps *,
                           struct NTFSNativeResizeIndexes *, int64_t *);
enum NTFSNativeResize NTFSCommitNativeSparseGrowth(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t, uint8_t *);
int NTFSLogImageSparseGrowth(const uint8_t *, const uint8_t *, uint64_t *);
int NTFSLogImagePlanSparseGrowth(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t, uint64_t,
                                 struct NTFSNativeResizeIndexes *, int *);
int NTFSLogImageCanFillSparse(const uint8_t *);
int NTFSLogImageSparseFillEdit(const uint8_t *, const uint8_t *);
enum NTFSNativeResize NTFSLogImagePlanSparseFill(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                uint64_t, uint64_t, unsigned, const uint8_t *,
                                                struct NTFSNativeAllocation *, struct NTFSNativeAllocation *,
                                                struct NTFSNativeBitmaps *, struct NTFSNativeResizeIndexes *);
enum NTFSNativeResize NTFSCommitNativeSparseShrink(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t,
                                                   uint8_t *, int64_t *);
int NTFSLogImageSparseShrinkEdit(const uint8_t *, const uint8_t *);
enum NTFSNativeResize NTFSLogImagePlanSparseShrink(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                  uint64_t, uint64_t, const uint8_t *,
                                                  struct NTFSNativeAllocation *, struct NTFSNativeBitmaps *,
                                                  struct NTFSNativeResizeIndexes *);
int NTFSLogImageAllocationEdit(const struct NTFSLogImage *, const uint8_t *, const uint8_t *);
int NTFSLogImageDateEdit(const uint8_t *, const uint8_t *, uint64_t *);
int NTFSLogImagePlanDate(const struct NTFSLogImage *, struct NTFSNativeFileEdit *, uint64_t,
                         uint64_t, struct NTFSNativeResizeIndexes *, int *);
enum NTFSNativeResize NTFSLogImagePlanAllocation(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                uint64_t, uint64_t, uint64_t, const uint8_t *,
                                                struct NTFSNativeAllocation *, struct NTFSNativeBitmaps *,
                                                struct NTFSNativeResizeIndexes *);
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
                                       struct NTFSNativeIndexPositions **, struct NTFSNativeIndexPositions **,
                                       struct NTFSNativeIndexPositions **);
enum NTFSNativeRename NTFSLogImagePlanRename(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                             uint64_t, const struct NTFSNativeName *, unsigned *, unsigned *,
                                             struct NTFSNativeIndexEdit *, struct NTFSNativeIndexEdit *, struct NTFSNativeBitmaps *,
                                             struct NTFSNativeIndexReplacement **, const uint8_t *,
                                             struct NTFSNativeIndexReplacement **, const uint8_t *,
                                             struct NTFSNativeIndexReplacement **);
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
enum NTFSNativeResize NTFSCommitDOSMetadata(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                            const uint8_t *, unsigned, uint32_t, uint8_t *, int *);
enum NTFSNativeResize NTFSLogImagePlanDOSMetadata(const struct NTFSLogImage *, uint64_t, uint16_t,
                                                  const uint8_t *, unsigned, uint32_t, struct NTFSResidentWrite *,
                                                  uint8_t *, uint8_t *);
int NTFSLogImageRecoverDOSMetadata(const struct NTFSLogImage *, uint64_t, struct NTFSResidentWrite *,
                                   const uint8_t *, const uint8_t *, uint8_t *);
enum NTFSNativeResize NTFSCommitNativeProtection(const struct NTFSNativeIO *, uint64_t, uint16_t,
                                                 uint32_t, uint8_t *, int *);
int NTFSLogImageProtectionEdit(const struct NTFSLogImage *, const uint8_t *, const uint8_t *, uint64_t, uint32_t *);
enum NTFSNativeResize NTFSLogImagePlanProtection(const struct NTFSLogImage *, struct NTFSNativeFileEdit *,
                                                  uint64_t, uint32_t, struct NTFSNativeResizeIndexes *, int *);
int NTFSCommitNativeDate(const struct NTFSNativeIO *, uint64_t, uint16_t, uint64_t, uint8_t *, int *);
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
