/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_IMAGE_H
#define NTFS_LOG_IMAGE_H

#include "ntfs_log.h"

struct NTFSImageIO {
    struct NTFSLogSource volume;
    int (*write)(void *, uint64_t, const void *, uint32_t);
    int (*flush)(void *);
};

struct NTFSLogImage;
struct NTFSLogReplay;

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
unsigned NTFSLogImageBitmapBits(const struct NTFSLogImage *, uint64_t, uint32_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageRetiredIndex(const struct NTFSLogImage *, const struct NTFSLogImage *,
                            uint64_t, uint64_t, uint64_t, unsigned);
int NTFSLogImageRange(const struct NTFSLogImage *, uint64_t, unsigned);
int NTFSLogImageSameStream(const struct NTFSLogImage *, const struct NTFSLogImage *);
int NTFSLogImageCanRecover(const struct NTFSLogImage *);
int NTFSLogImageFinishRecovery(const struct NTFSLogImage *, uint64_t, uint32_t);

struct NTFSLogHomeSector {
    uint64_t at;
    const uint8_t *data; /* Sector in an overlay block, held through publication. */
};

/* Returns 1 after publishing, 0 when the format cannot be safely closed
 * in place, or -1 after a write or flush error. */
int NTFSLogImageCloseMountRecovery(const struct NTFSLogImage *, uint64_t, uint32_t,
                                  const struct NTFSLogHomeSector *, unsigned);

/* Returns -1 for hibernation, 0 for invalid metadata, 1 for supported data. */
int NTFSLogImageCheckRecovery(const struct NTFSLogImage *);
int NTFSLogImageCheckMount(const struct NTFSLogImage *);
int NTFSLogImageCheckWritableMount(const struct NTFSLogImage *, const uint8_t *);
int NTFSLogImageCheckMountRecord(const uint8_t *, uint64_t);
struct NTFSLogReplay *NTFSPrepareLogRecovery(const struct NTFSImageIO *, unsigned, int *hibernated);
struct NTFSLogReplay *NTFSPrepareMountLogRecovery(const struct NTFSImageIO *, enum NTFSMountReplayStatus *);
void NTFSFreeLogRecovery(struct NTFSLogReplay *);
void NTFSOverlayLogRecovery(const struct NTFSLogReplay *, uint64_t, void *, uint32_t);
int NTFSRecoverLogImage(const struct NTFSImageIO *, uint64_t applied[2], int *hibernated);

#endif
