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

int NTFSLogIsFixedFilePatch(const uint8_t *, unsigned, const struct NTFSLogPatch *);
int NTFSLogIsFixedIndexPatch(const uint8_t *, unsigned, const struct NTFSLogPatch *, uint64_t);
int NTFSLogPatchFile(uint8_t *, unsigned, const struct NTFSLogPatch *);
int NTFSLogPatchIndex(uint8_t *, unsigned, const struct NTFSLogPatch *);

int NTFSLogValidateIndex(uint8_t *, unsigned);
typedef int (*NTFSVisitIndexKey)(void *, const uint8_t *, unsigned, const uint8_t *);
int NTFSLogVisitIndexKeys(uint8_t *, unsigned, int resident, NTFSVisitIndexKey, void *);

#endif
