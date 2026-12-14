/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Distributed under the same terms as AROS itself.
 */
#ifndef NTFS_LOG_PATCH_H
#define NTFS_LOG_PATCH_H

#include "ntfs_log_plan.h"

struct NTFSLogPatch {
    const uint8_t *data;
    unsigned operation;
    unsigned bytes;
    unsigned replaced;
    unsigned record_offset;
    unsigned attribute_offset;
};

enum NTFSLogPatchShape {
    NTFS_LOG_PATCH_UNSAFE,
    NTFS_LOG_PATCH_FIXED,
    NTFS_LOG_PATCH_RESIDENT_TAIL,
    NTFS_LOG_PATCH_ALLOCATION,
    NTFS_LOG_PATCH_MOVING_ALLOCATION,
    NTFS_LOG_PATCH_STRUCTURE,
    NTFS_LOG_PATCH_INDEX_IMAGE,
    NTFS_LOG_PATCH_FILE_IMAGE,
    NTFS_LOG_PATCH_NEW_IMAGE
};

enum NTFSLogPatchShape NTFSLogFilePatchShape(const uint8_t *, unsigned, const struct NTFSLogPatch *, const uint8_t *);
typedef int (*NTFSLogIndexNameOrder)(void *, const uint8_t *, unsigned, const uint8_t *, unsigned, int *);
int NTFSLogMatchesIndexEdit(const uint8_t *, unsigned, const struct NTFSLogPatch *, const uint8_t *, uint64_t, int);
int NTFSLogMatchesFileNameEdit(const uint8_t *, unsigned, const struct NTFSLogPatch *, const uint8_t *, int);
int NTFSLogIndexNamesInOrder(const uint8_t *, unsigned, unsigned, int, NTFSLogIndexNameOrder, void *);
int NTFSLogMatchesIndexImages(const uint8_t *, unsigned, const struct NTFSLogUpdate *, uint64_t, int);
int NTFSLogReparseLeafInOrder(const uint8_t *, unsigned);
int NTFSLogIsFixedIndexPatch(const uint8_t *, unsigned, const struct NTFSLogPatch *, uint64_t);
int NTFSLogPatchFile(uint8_t *, unsigned, const struct NTFSLogPatch *);
int NTFSLogPatchIndex(uint8_t *, unsigned, const struct NTFSLogPatch *);

int NTFSLogValidateIndex(uint8_t *, unsigned);
typedef int (*NTFSVisitIndexKey)(void *, const uint8_t *, unsigned, const uint8_t *);
int NTFSLogVisitIndexKeys(uint8_t *, unsigned, int resident, NTFSVisitIndexKey, void *);

#endif
