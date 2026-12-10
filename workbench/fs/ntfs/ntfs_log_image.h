/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_IMAGE_H
#define NTFS_LOG_IMAGE_H

#include "ntfs_log.h"

/* Windows can set this flag on a clean, freshly formatted NTFS volume. */
#define NTFS_VOLUME_FLAG_WINDOWS 0x0080u

struct NTFSImageIO {
    struct NTFSLogSource volume;
    int (*write)(void *, uint64_t, const void *, uint32_t);
    int (*flush)(void *);
};

struct NTFSLogImage;
struct NTFSLogReplay;
struct NTFSLogWalk;
struct NTFSLogTailRepair;
struct NTFSLogAppend;
struct NTFSLogNameCollation;

#define NTFS_MOUNT_LOG_BYTES (16u * 1024 * 1024)

enum NTFSMountReplayStatus {
    NTFS_MOUNT_REPLAY_NONE,
    NTFS_MOUNT_REPLAY_SKIPPED,
    NTFS_MOUNT_REPLAY_READY,
    NTFS_MOUNT_REPLAY_CLOSE_FAILED
};
struct NTFSLogGeometry {
    uint64_t clusters;
    uint32_t cluster_bytes;
    uint32_t index_bytes;
};

struct NTFSLogImage *NTFSOpenLogImage(const struct NTFSImageIO *);
void NTFSCloseLogImage(struct NTFSLogImage *);
const struct NTFSLogSource *NTFSLogImageSource(const struct NTFSLogImage *);

const struct NTFSLogGeometry *NTFSLogImageGeometry(const struct NTFSLogImage *);
int NTFSLogImageRead(const struct NTFSLogImage *, uint64_t, void *, uint32_t);
int NTFSLogImageWrite(const struct NTFSLogImage *, uint64_t, const void *, uint32_t);
int NTFSLogImageTarget(const struct NTFSLogImage *, uint64_t, uint32_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageOwnsIndexBlock(const struct NTFSLogImage *, uint64_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageCheckDirectoryLeaf(struct NTFSLogNameCollation *, uint64_t, const uint8_t *, unsigned);
int NTFSLogImageOwnsReparseIndexBlock(const struct NTFSLogImage *, uint64_t, uint64_t, uint64_t, unsigned);
unsigned NTFSLogImageBitmapBits(const struct NTFSLogImage *, uint64_t, uint32_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageRecordBitmapClear(const struct NTFSLogImage *, uint64_t, uint64_t);
unsigned NTFSLogResidentDirectoryIndexOffset(uint8_t *, uint64_t);
/* 1 absent, 0 present, -1 for a stale reference or an unverified index. */
int NTFSLogImageDirectoryOmitsRecord(const struct NTFSLogImage *, uint64_t, uint64_t);
int NTFSLogImageRetiredIndex(const struct NTFSLogImage *, const struct NTFSLogImage *,
                            uint64_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageOverwriteRanges(const struct NTFSLogImage *, uint64_t reference, uint64_t size,
                               uint64_t offset, uint32_t bytes, int (*write)(void *, uint64_t, uint32_t), void *);
int NTFSLogImageRange(const struct NTFSLogImage *, uint64_t, unsigned);
int NTFSLogImageSameStream(const struct NTFSLogImage *, const struct NTFSLogImage *);
int NTFSLogImageCanRecover(const struct NTFSLogImage *);
int NTFSLogImageApplyTailRepair(const struct NTFSLogImage *, const struct NTFSLogTailRepair *);
int NTFSLogImageDiscardTail(struct NTFSLogImage *, struct NTFSLogWalk *);
int NTFSLogImageFinishRecovery(const struct NTFSLogImage *, uint64_t, uint32_t);

struct NTFSEFSStream;
struct NTFSEFSInput {
    struct NTFSLogSource encrypted;
    uint64_t size, valid;
    const uint8_t *metadata;
    unsigned metadata_bytes;
};

struct NTFSEFSStream *NTFSOpenEFSStream(const struct NTFSLogImage *, uint64_t);
const struct NTFSEFSInput *NTFSGetEFSInput(const struct NTFSEFSStream *);
void NTFSCloseEFSStream(struct NTFSEFSStream *);

struct NTFSLogHomeSector {
    uint64_t at;
    const uint8_t *data; /* Sector in an overlay block, held through publication. */
};

/* Returns 1 after publishing, 0 when the format cannot be safely closed
 * in place, or -1 after a write or flush error. */
int NTFSLogImageCloseMountRecovery(const struct NTFSLogImage *, uint64_t, uint32_t,
                                  const struct NTFSLogHomeSector *, unsigned, const struct NTFSLogTailRepair *,
                                  const struct NTFSLogAppend *, int);

/* Returns -1 for hibernation, 0 for invalid metadata, 1 for supported data. */
int NTFSLogImageCheckRecovery(const struct NTFSLogImage *);
int NTFSLogImageCheckMount(const struct NTFSLogImage *);
int NTFSLogImageCheckWritableMount(const struct NTFSLogImage *, const uint8_t *);
int NTFSLogImageCheckMountRecord(const uint8_t *, uint64_t);
struct NTFSLogNameCollation *NTFSLogImageOpenCollation(const struct NTFSLogImage *);
int NTFSLogCompareIndexKeys(void *, const uint8_t *, unsigned, const uint8_t *, unsigned, int *);
int NTFSLogCompareIndexNames(void *, const uint8_t *, unsigned, const uint8_t *, unsigned, int *);
typedef int (*NTFSLogBitmapProof)(const void *, uint64_t, unsigned, unsigned);
int NTFSLogImageCheckAllocationReplay(const struct NTFSLogImage *, uint64_t, const uint8_t *,
                                      NTFSLogBitmapProof, const void *);
struct NTFSLogReplay *NTFSPrepareLogRecovery(const struct NTFSImageIO *, unsigned, int *hibernated);
struct NTFSLogReplay *NTFSPrepareMountLogRecovery(const struct NTFSImageIO *, enum NTFSMountReplayStatus *);
void NTFSFreeLogRecovery(struct NTFSLogReplay *);
void NTFSOverlayLogRecovery(const struct NTFSLogReplay *, uint64_t, void *, uint32_t);
int NTFSRecoverLogImage(const struct NTFSImageIO *, uint64_t applied[2], int *hibernated);

#endif
